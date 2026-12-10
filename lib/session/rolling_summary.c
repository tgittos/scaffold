#define LOG_MODULE     LOG_MOD_CONTEXT
#define LOG_MODULE_STR "context"
#include "../util/log.h"
#include "rolling_summary.h"
#include "../llm/llm_provider.h"
#include "../llm/llm_client.h"
#include "token_manager.h"
#include "../network/streaming.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cJSON.h>

#define SUMMARY_INITIAL_BUFFER_SIZE 8192
#define SUMMARY_MAX_RESPONSE_TOKENS 500

void rolling_summary_init(RollingSummary* summary) {
    if (summary == NULL) return;

    summary->summary_text = NULL;
    summary->estimated_tokens = 0;
    summary->messages_summarized = 0;
    summary->files_read = NULL;
    summary->files_modified = NULL;
}

void rolling_summary_cleanup(RollingSummary* summary) {
    if (summary == NULL) return;

    free(summary->summary_text);
    free(summary->files_read);
    free(summary->files_modified);
    rolling_summary_init(summary);
}

static int list_contains(const char* list, const char* path, size_t path_len) {
    for (const char* p = list; p != NULL && *p != '\0'; ) {
        const char* end = strchr(p, '\n');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len == path_len && strncmp(p, path, path_len) == 0) return 1;
        p = end ? end + 1 : NULL;
    }
    return 0;
}

static void list_add(char** list, const char* path, size_t path_len) {
    if (path == NULL || path_len == 0 || memchr(path, '\n', path_len) != NULL ||
        list_contains(*list, path, path_len)) {
        return;
    }
    size_t old_len = *list ? strlen(*list) : 0;
    char* grown = realloc(*list, old_len + path_len + 2);
    if (grown == NULL) return;
    if (old_len > 0) grown[old_len++] = '\n';
    memcpy(grown + old_len, path, path_len);
    grown[old_len + path_len] = '\0';
    *list = grown;
}

static void list_add_patch_paths(char** list, const char* patch) {
    static const char* const markers[] = {
        "*** Update File: ", "*** Add File: ", "*** Delete File: ",
    };
    for (const char* line = patch; line != NULL && *line != '\0'; ) {
        const char* end = strchr(line, '\n');
        size_t len = end ? (size_t)(end - line) : strlen(line);
        for (size_t m = 0; m < sizeof(markers) / sizeof(*markers); m++) {
            size_t marker_len = strlen(markers[m]);
            if (len > marker_len && strncmp(line, markers[m], marker_len) == 0) {
                list_add(list, line + marker_len, len - marker_len);
            }
        }
        line = end ? end + 1 : NULL;
    }
}

static const char* string_field(const cJSON* object, const char* key) {
    const cJSON* item = cJSON_GetObjectItem(object, key);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

static void track_tool_call(RollingSummary* summary, const cJSON* call) {
    const cJSON* function = cJSON_GetObjectItem(call, "function");
    const char* name = string_field(function, "name");
    const char* arguments = string_field(function, "arguments");
    if (name == NULL || arguments == NULL) return;

    cJSON* args = cJSON_Parse(arguments);
    const char* path = string_field(args, "path");
    if (strcmp(name, "read_file") == 0 || strcmp(name, "search_files") == 0) {
        if (path) list_add(&summary->files_read, path, strlen(path));
    } else if (strcmp(name, "write_file") == 0) {
        if (path) list_add(&summary->files_modified, path, strlen(path));
    } else if (strcmp(name, "apply_patch") == 0) {
        list_add_patch_paths(&summary->files_modified, string_field(args, "patch"));
    }
    cJSON_Delete(args);
}

void rolling_summary_track_files(RollingSummary* summary,
                                 const ConversationMessage* messages,
                                 int message_count) {
    if (summary == NULL || messages == NULL) return;

    for (int i = 0; i < message_count; i++) {
        const ConversationMessage* msg = &messages[i];
        if (msg->role == NULL || strcmp(msg->role, "assistant") != 0 || msg->content == NULL) {
            continue;
        }
        cJSON* root = cJSON_Parse(msg->content);
        const cJSON* calls = cJSON_GetObjectItem(root, "tool_calls");
        if (cJSON_IsArray(calls)) {
            const cJSON* call = NULL;
            cJSON_ArrayForEach(call, calls) {
                track_tool_call(summary, call);
            }
        }
        cJSON_Delete(root);
    }
}

static size_t append_list_line(char* out, const char* label, const char* list) {
    if (list == NULL || *list == '\0') return 0;
    size_t n = 0;
    n += (size_t)sprintf(out + n, "%s: ", label);
    for (const char* p = list; *p != '\0'; p++) {
        if (*p == '\n') {
            out[n++] = ',';
            out[n++] = ' ';
        } else {
            out[n++] = *p;
        }
    }
    out[n++] = '\n';
    out[n] = '\0';
    return n;
}

char* rolling_summary_render(const RollingSummary* summary) {
    if (summary == NULL) return NULL;

    const char* text = summary->summary_text;
    int has_text = text != NULL && *text != '\0';
    size_t read_len = summary->files_read ? strlen(summary->files_read) : 0;
    size_t modified_len = summary->files_modified ? strlen(summary->files_modified) : 0;
    if (!has_text && read_len == 0 && modified_len == 0) return NULL;

    /* Each separator grows from 1 to 2 bytes; labels and newlines fit in 64. */
    char* out = malloc((has_text ? strlen(text) : 0) + 2 * (read_len + modified_len) + 64);
    if (out == NULL) return NULL;

    size_t n = 0;
    out[0] = '\0';
    if (has_text) n += (size_t)sprintf(out, "%s\n", text);
    n += append_list_line(out + n, "Files read", summary->files_read);
    append_list_line(out + n, "Files modified", summary->files_modified);
    return out;
}

static char* format_messages_for_summary(const ConversationMessage* messages, int message_count) {
    if (messages == NULL || message_count <= 0) {
        return NULL;
    }

    size_t buffer_size = SUMMARY_INITIAL_BUFFER_SIZE;
    for (int i = 0; i < message_count; i++) {
        if (messages[i].content != NULL) {
            buffer_size += strlen(messages[i].content) + 64;
        }
    }

    char* buffer = malloc(buffer_size);
    if (buffer == NULL) {
        return NULL;
    }
    buffer[0] = '\0';

    size_t offset = 0;
    for (int i = 0; i < message_count; i++) {
        const ConversationMessage* msg = &messages[i];

        if (msg->role != NULL && strcmp(msg->role, "tool") == 0) {
            continue;
        }

        const char* role = msg->role ? msg->role : "unknown";
        const char* content = msg->content ? msg->content : "";

        const size_t max_content_length = 800;
        char truncated_content[max_content_length + 4];  // +4 for "..." and null
        if (strlen(content) > max_content_length) {
            strncpy(truncated_content, content, max_content_length - 3);
            truncated_content[max_content_length - 3] = '\0';
            strcat(truncated_content, "...");
            content = truncated_content;
        }

        int written = snprintf(buffer + offset, buffer_size - offset,
                              "**%s**: %s\n\n", role, content);
        if (written < 0 || (size_t)written >= buffer_size - offset) {
            break;
        }
        offset += written;
    }

    return buffer;
}

static char* build_summary_prompt(const char* formatted_messages, const char* existing_summary) {
    const char* prompt_template =
        "Summarize this conversation segment being compacted for context management.\n\n"
        "MESSAGES:\n%s\n"
        "EXISTING SUMMARY (merge with above if present):\n%s\n\n"
        "Provide a concise summary (under 500 tokens) capturing:\n"
        "- Key decisions made\n"
        "- Constraints or requirements established\n"
        "- User preferences expressed\n"
        "- Technical context needed to continue\n\n"
        "Focus on information needed to continue the conversation effectively.";

    const char* existing = existing_summary ? existing_summary : "None";

    size_t prompt_size = strlen(prompt_template) + strlen(formatted_messages) + strlen(existing) + 1;
    char* prompt = malloc(prompt_size);
    if (prompt == NULL) {
        return NULL;
    }

    snprintf(prompt, prompt_size, prompt_template, formatted_messages, existing);
    return prompt;
}

static char* extract_content_from_response(const char* response_data, int api_type) {
    if (response_data == NULL) {
        return NULL;
    }

    cJSON* root = cJSON_Parse(response_data);
    if (root == NULL) {
        LOG_ERROR("Failed to parse summary response JSON");
        return NULL;
    }

    char* content = NULL;

    if (api_type == 1) {
        cJSON* content_array = cJSON_GetObjectItem(root, "content");
        if (cJSON_IsArray(content_array) && cJSON_GetArraySize(content_array) > 0) {
            cJSON* first_block = cJSON_GetArrayItem(content_array, 0);
            cJSON* text = cJSON_GetObjectItem(first_block, "text");
            if (cJSON_IsString(text) && text->valuestring != NULL) {
                content = strdup(text->valuestring);
            }
        }
    } else {
        cJSON* choices = cJSON_GetObjectItem(root, "choices");
        if (cJSON_IsArray(choices) && cJSON_GetArraySize(choices) > 0) {
            cJSON* first_choice = cJSON_GetArrayItem(choices, 0);
            cJSON* message = cJSON_GetObjectItem(first_choice, "message");
            if (message != NULL) {
                cJSON* text = cJSON_GetObjectItem(message, "content");
                if (cJSON_IsString(text) && text->valuestring != NULL) {
                    content = strdup(text->valuestring);
                }
            }
        }
    }

    cJSON_Delete(root);
    return content;
}

static char* build_api_request_json(int api_type, const char* model, const char* prompt) {
    cJSON* root = cJSON_CreateObject();
    if (root == NULL) {
        return NULL;
    }

    cJSON_AddStringToObject(root, "model", model);
    cJSON_AddNumberToObject(root, "max_tokens", SUMMARY_MAX_RESPONSE_TOKENS);

    if (api_type == 1) {
        cJSON* messages = cJSON_CreateArray();
        cJSON* user_msg = cJSON_CreateObject();
        cJSON_AddStringToObject(user_msg, "role", "user");
        cJSON_AddStringToObject(user_msg, "content", prompt);
        cJSON_AddItemToArray(messages, user_msg);
        cJSON_AddItemToObject(root, "messages", messages);
    } else {
        cJSON* messages = cJSON_CreateArray();
        cJSON* user_msg = cJSON_CreateObject();
        cJSON_AddStringToObject(user_msg, "role", "user");
        cJSON_AddStringToObject(user_msg, "content", prompt);
        cJSON_AddItemToArray(messages, user_msg);
        cJSON_AddItemToObject(root, "messages", messages);
    }

    char* json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json_str;
}

int generate_rolling_summary(
    const char* api_url,
    const char* api_key,
    int api_type,
    const char* model,
    const ConversationMessage* messages,
    int message_count,
    const char* existing_summary,
    char** out_summary
) {
    if (api_url == NULL || model == NULL || messages == NULL ||
        message_count <= 0 || out_summary == NULL) {
        return -1;
    }

    *out_summary = NULL;

    // Skip summary generation for local AI without authentication
    // (they may not support the chat completions format needed for summarization)
    if (api_key == NULL && api_type == 2) {
        LOG_INFO("Skipping rolling summary: local AI without authentication");
        return -1;
    }

    char* formatted_messages = format_messages_for_summary(messages, message_count);
    if (formatted_messages == NULL) {
        LOG_ERROR("Failed to format messages for summary");
        return -1;
    }

    char* prompt = build_summary_prompt(formatted_messages, existing_summary);
    free(formatted_messages);
    if (prompt == NULL) {
        LOG_ERROR("Failed to build summary prompt");
        return -1;
    }

    LOG_INFO("Generating rolling summary for %d messages", message_count);
    LOG_DEBUG("Summary prompt: %.200s...", prompt);

    char* post_data = build_api_request_json(api_type, model, prompt);
    free(prompt);
    if (post_data == NULL) {
        LOG_ERROR("Failed to build API request JSON");
        return -1;
    }

    LOG_DEBUG("Summary API request: %s", post_data);

    const char* hdrs[8] = {0};
    ProviderRegistry* provider_reg = get_provider_registry();
    LLMProvider* provider = provider_reg
        ? detect_provider_for_url(provider_reg, api_url)
        : NULL;
    if (provider && provider->build_headers) {
        provider->build_headers(provider, api_key, hdrs, 8);
    } else {
        static _Thread_local char auth_hdr[512];
        if (api_key) {
            snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s", api_key);
            hdrs[0] = auth_hdr;
        }
    }

    struct HTTPResponse response = {0};
    int result = llm_client_send(api_url, hdrs, post_data, &response);
    free(post_data);

    if (result != 0) {
        LOG_ERROR("Summary API request failed with code %d", result);
        cleanup_response(&response);
        return -1;
    }

    if (response.data == NULL || response.size == 0) {
        LOG_ERROR("Empty response from summary API");
        cleanup_response(&response);
        return -1;
    }

    LOG_DEBUG("Summary API response: %.500s...", response.data);

    char* summary_content = extract_content_from_response(response.data, api_type);
    cleanup_response(&response);

    if (summary_content == NULL) {
        LOG_ERROR("Failed to extract summary content from response");
        return -1;
    }

    LOG_DEBUG("Generated summary: %.200s...", summary_content);

    *out_summary = summary_content;
    return 0;
}
