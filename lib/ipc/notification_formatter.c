#include "notification_formatter.h"
#include "message_store.h"
#include "../util/common_utils.h"
#include <cJSON.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define INITIAL_CAPACITY 8
#define MAX_MESSAGES_PER_TYPE 20

/**
 * Format a subagent completion message for the LLM.
 * Returns a newly allocated formatted string, or NULL if not a subagent message.
 */
static char* format_subagent_completion(const char* content) {
    if (content == NULL || strstr(content, "subagent_completion") == NULL) {
        return NULL;
    }

    cJSON* root = cJSON_Parse(content);
    if (root == NULL) {
        return NULL;
    }

    cJSON* type = cJSON_GetObjectItem(root, "type");
    if (!cJSON_IsString(type) || strcmp(type->valuestring, "subagent_completion") != 0) {
        cJSON_Delete(root);
        return NULL;
    }

    cJSON* subagent_id = cJSON_GetObjectItem(root, "subagent_id");
    cJSON* status = cJSON_GetObjectItem(root, "status");
    cJSON* task = cJSON_GetObjectItem(root, "task");
    cJSON* result = cJSON_GetObjectItem(root, "result");
    cJSON* error = cJSON_GetObjectItem(root, "error");

    const char* id_str = cJSON_IsString(subagent_id) ? subagent_id->valuestring : "unknown";
    const char* status_str = cJSON_IsString(status) ? status->valuestring : "unknown";
    const char* task_str = cJSON_IsString(task) ? task->valuestring : NULL;

    /* Strip ANSI from result/error */
    char* clean_result = NULL;
    char* clean_error = NULL;
    if (cJSON_IsString(result) && result->valuestring) {
        clean_result = strip_ansi(result->valuestring);
    }
    if (cJSON_IsString(error) && error->valuestring) {
        clean_error = strip_ansi(error->valuestring);
    }

    /* Build formatted output */
    size_t buf_size = 1024;
    if (task_str) buf_size += strlen(task_str);
    if (clean_result) buf_size += strlen(clean_result) + 100;
    if (clean_error) buf_size += strlen(clean_error) + 100;

    char* formatted = malloc(buf_size);
    if (formatted == NULL) {
        free(clean_result);
        free(clean_error);
        cJSON_Delete(root);
        return NULL;
    }

    char* ptr = formatted;
    int written;

    written = snprintf(ptr, buf_size, "[Subagent %s %s]", id_str, status_str);
    ptr += written;
    size_t remaining = buf_size - written;

    if (task_str && remaining > 0) {
        written = snprintf(ptr, remaining, "\nTask: %s", task_str);
        ptr += written;
        remaining -= written;
    }

    if (strcmp(status_str, "completed") == 0 && clean_result && remaining > 0) {
        written = snprintf(ptr, remaining, "\nOutput: %s", clean_result);
        ptr += written;
        remaining -= written;
    } else if (strcmp(status_str, "failed") == 0 && clean_error && remaining > 0) {
        written = snprintf(ptr, remaining, "\nError: %s", clean_error);
        ptr += written;
        remaining -= written;
    } else if (strcmp(status_str, "timeout") == 0 && remaining > 0) {
        written = snprintf(ptr, remaining, "\nSubagent timed out before completing.");
        ptr += written;
    }

    free(clean_result);
    free(clean_error);
    cJSON_Delete(root);

    return formatted;
}

/**
 * Format a background task completion message for the LLM.
 * Returns a newly allocated formatted string, or NULL if not a task message.
 */
static char* format_task_completion(const char* content) {
    if (content == NULL || strstr(content, "task_completion") == NULL) {
        return NULL;
    }
    cJSON* root = cJSON_Parse(content);
    cJSON* type = root ? cJSON_GetObjectItem(root, "type") : NULL;
    if (!cJSON_IsString(type) || strcmp(type->valuestring, "task_completion") != 0) {
        cJSON_Delete(root);
        return NULL;
    }
    cJSON* id = cJSON_GetObjectItem(root, "task_id");
    cJSON* command = cJSON_GetObjectItem(root, "command");
    cJSON* exit_code = cJSON_GetObjectItem(root, "exit_code");
    cJSON* sig = cJSON_GetObjectItem(root, "signal");
    cJSON* elapsed = cJSON_GetObjectItem(root, "elapsed_seconds");
    cJSON* path = cJSON_GetObjectItem(root, "output_path");
    cJSON* tail = cJSON_GetObjectItem(root, "tail");

    char outcome[64];
    if (cJSON_IsNumber(sig)) {
        snprintf(outcome, sizeof(outcome), "was killed by signal %d", sig->valueint);
    } else {
        snprintf(outcome, sizeof(outcome), "exited with code %d",
                 cJSON_IsNumber(exit_code) ? exit_code->valueint : -1);
    }
    const char* tail_str = cJSON_IsString(tail) ? tail->valuestring : "";
    const char* command_str = cJSON_IsString(command) ? command->valuestring : "";
    const char* path_str = cJSON_IsString(path) ? path->valuestring : "";
    size_t size = 256 + strlen(tail_str) + strlen(command_str) + strlen(path_str);
    char* formatted = malloc(size);
    if (formatted != NULL) {
        snprintf(formatted, size, "[Background task %s finished: %s after %ds]\nCommand: %s\nFull output: %s\nLast lines:\n%s",
                 cJSON_IsString(id) ? id->valuestring : "unknown", outcome,
                 cJSON_IsNumber(elapsed) ? elapsed->valueint : 0, command_str, path_str, tail_str);
    }
    cJSON_Delete(root);
    return formatted;
}

static int bundle_add_message(notification_bundle_t* bundle, const char* sender_id,
                              const char* content, const char* channel_id, int is_channel) {
    if (bundle->count >= bundle->capacity) {
        size_t new_capacity = bundle->capacity * 2;
        notification_message_t* new_messages = realloc(bundle->messages,
                                                        new_capacity * sizeof(notification_message_t));
        if (new_messages == NULL) {
            return -1;
        }
        bundle->messages = new_messages;
        bundle->capacity = new_capacity;
    }

    notification_message_t* msg = &bundle->messages[bundle->count];
    msg->sender_id = sender_id ? strdup(sender_id) : NULL;
    msg->content = content ? strdup(content) : NULL;
    msg->channel_id = channel_id ? strdup(channel_id) : NULL;
    msg->is_channel_message = is_channel;

    if ((sender_id && !msg->sender_id) || (content && !msg->content) ||
        (channel_id && !msg->channel_id)) {
        free(msg->sender_id);
        free(msg->content);
        free(msg->channel_id);
        return -1;
    }

    bundle->count++;
    return 0;
}

notification_bundle_t* notification_bundle_create(const char* agent_id, Services* services) {
    if (agent_id == NULL) {
        return NULL;
    }

    notification_bundle_t* bundle = calloc(1, sizeof(notification_bundle_t));
    if (bundle == NULL) {
        return NULL;
    }

    bundle->messages = calloc(INITIAL_CAPACITY, sizeof(notification_message_t));
    if (bundle->messages == NULL) {
        free(bundle);
        return NULL;
    }
    bundle->capacity = INITIAL_CAPACITY;
    bundle->count = 0;

    message_store_t* store = services_get_message_store(services);
    if (store == NULL) {
        return bundle;
    }

    size_t direct_count = 0;
    DirectMessage** direct_msgs = message_receive_direct(store, agent_id, MAX_MESSAGES_PER_TYPE, &direct_count);
    if (direct_msgs != NULL) {
        for (size_t i = 0; i < direct_count; i++) {
            bundle_add_message(bundle, direct_msgs[i]->sender_id, direct_msgs[i]->content, NULL, 0);
        }
        direct_message_free_list(direct_msgs, direct_count);
    }

    size_t channel_count = 0;
    ChannelMessage** channel_msgs = channel_receive_all(store, agent_id, MAX_MESSAGES_PER_TYPE, &channel_count);
    if (channel_msgs != NULL) {
        for (size_t i = 0; i < channel_count; i++) {
            bundle_add_message(bundle, channel_msgs[i]->sender_id, channel_msgs[i]->content,
                               channel_msgs[i]->channel_id, 1);
        }
        channel_message_free_list(channel_msgs, channel_count);
    }

    return bundle;
}

void notification_bundle_destroy(notification_bundle_t* bundle) {
    if (bundle == NULL) {
        return;
    }

    for (size_t i = 0; i < bundle->count; i++) {
        free(bundle->messages[i].sender_id);
        free(bundle->messages[i].content);
        free(bundle->messages[i].channel_id);
    }
    free(bundle->messages);
    free(bundle);
}

char* notification_format_for_llm(const notification_bundle_t* bundle) {
    if (bundle == NULL || bundle->count == 0) {
        return NULL;
    }

    size_t total_size = 256;
    for (size_t i = 0; i < bundle->count; i++) {
        total_size += 128;
        if (bundle->messages[i].content) {
            total_size += strlen(bundle->messages[i].content);
        }
        if (bundle->messages[i].sender_id) {
            total_size += strlen(bundle->messages[i].sender_id);
        }
        if (bundle->messages[i].channel_id) {
            total_size += strlen(bundle->messages[i].channel_id);
        }
    }

    char* result = malloc(total_size);
    if (result == NULL) {
        return NULL;
    }

    char* ptr = result;
    int written = snprintf(ptr, total_size, "[harness notice] Delivered by scaffold, not typed by the user:\n\n");
    ptr += written;
    size_t remaining = total_size - written;

    for (size_t i = 0; i < bundle->count && remaining > 1; i++) {
        const notification_message_t* msg = &bundle->messages[i];
        int len;

        /* Check if this is a subagent completion message */
        char* subagent_formatted = format_subagent_completion(msg->content);
        char* task_formatted = subagent_formatted ? NULL : format_task_completion(msg->content);
        if (task_formatted != NULL) {
            len = snprintf(ptr, remaining, "%s\n", task_formatted);
            free(task_formatted);
        } else if (subagent_formatted != NULL) {
            len = snprintf(ptr, remaining, "%s\n", subagent_formatted);
            free(subagent_formatted);
        } else if (msg->is_channel_message) {
            len = snprintf(ptr, remaining, "Channel #%s from %s: \"%s\"\n",
                          msg->channel_id ? msg->channel_id : "unknown",
                          msg->sender_id ? msg->sender_id : "unknown",
                          msg->content ? msg->content : "");
        } else {
            len = snprintf(ptr, remaining, "Direct from %s: \"%s\"\n",
                          msg->sender_id ? msg->sender_id : "unknown",
                          msg->content ? msg->content : "");
        }

        /* Handle snprintf return: if len >= remaining, output was truncated */
        if (len > 0) {
            size_t written = ((size_t)len < remaining) ? (size_t)len : remaining - 1;
            ptr += written;
            remaining -= written;
        }
    }

    if (remaining > 64) {
        snprintf(ptr, remaining, "\nHandle these before anything else. A task reported finished here is no longer running.\n");
    }

    return result;
}

int notification_bundle_total_count(const notification_bundle_t* bundle) {
    if (bundle == NULL) {
        return 0;
    }
    return (int)bundle->count;
}
