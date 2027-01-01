#include "output_formatter.h"
#include "status_line.h"
#include "terminal.h"
#include "terminal_width.h"
#include "tui/text/text_c.h"
#include "json_output.h"
#include "tui/app/ui.h"
#include "../llm/model_capabilities.h"
#include "../util/interrupt.h"
#include "../tools/tool_extension.h"
#include <cJSON.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

static bool g_json_output_mode = false;

void set_json_output_mode(bool enabled) {
    g_json_output_mode = enabled;
}

bool get_json_output_mode(void) {
    return g_json_output_mode;
}

static char *extract_json_string(const char *json, const char *key) {
    if (!json || !key) {
        return NULL;
    }

    char pattern[256];
    memset(pattern, 0, sizeof(pattern));  /* Zero-initialize for Valgrind */
    int ret = snprintf(pattern, sizeof(pattern), "\"%s\":", key);
    if (ret < 0 || ret >= (int)sizeof(pattern)) {
        return NULL;
    }

    const char *key_pos = strstr(json, pattern);
    if (!key_pos) {
        return NULL;
    }

    const char *start = key_pos + strlen(pattern);

    while (*start && (*start == ' ' || *start == '\t' || *start == '\n' || *start == '\r')) {
        start++;
    }

    if (*start != '"') {
        return NULL;
    }
    start++;

    const char *end = start;

    while (*end) {
        if (*end == '"') {
            break;
        } else if (*end == '\\' && *(end + 1)) {
            end += 2;
        } else {
            end++;
        }
    }

    if (*end != '"') {
        return NULL;
    }

    if (end < start) {
        return NULL;  /* Invalid range */
    }

    size_t len = (size_t)(end - start);
    char *result = malloc(len + 1);
    if (!result) {
        return NULL;
    }

    if (len > 0) {
        memcpy(result, start, len);
    }
    result[len] = '\0';

    return result;
}

/* Strips <tool_call> XML blocks and memory-tool JSON patterns from response
 * text so raw markup never reaches the terminal display. */
static void filter_tool_call_markup(char *str) {
    if (!str) return;

    char *src = str;
    char *dst = str;

    while (*src) {
        if (strncmp(src, "<tool_call>", 11) == 0) {
            const char *end_tag = strstr(src, "</tool_call>");
            if (end_tag) {
                src = (char*)(end_tag + 12);
                continue;
            } else {
                *dst++ = *src++;
            }
        }
        else if (strncmp(src, "{\"type\":", 8) == 0) {
            const char *memory_check = strstr(src, "\"memory\":");
            if (memory_check && memory_check < src + 100) {
                int brace_count = 0;
                const char *json_end = src;
                while (*json_end != '\0') {
                    if (*json_end == '{') brace_count++;
                    else if (*json_end == '}') {
                        brace_count--;
                        if (brace_count == 0) {
                            src = (char*)(json_end + 1);
                            while (*src && (*src == ' ' || *src == '\n' || *src == '\r' || *src == '\t')) {
                                src++;
                            }
                            break;
                        }
                    }
                    json_end++;
                }
                continue;
            } else {
                *dst++ = *src++;
            }
        } else {
            *dst++ = *src++;
        }
    }
    *dst = '\0';
}


static void separate_thinking_and_response(const char *content, char **thinking, char **response) {
    *thinking = NULL;
    *response = NULL;

    if (!content) {
        return;
    }

    const char *think_start = strstr(content, "<think>");
    const char *think_end = strstr(content, "</think>");

    if (think_start && think_end && think_end > think_start) {
        think_start += 7;
        size_t think_len = (size_t)(think_end - think_start);
        *thinking = malloc(think_len + 1);
        if (*thinking) {
            memcpy(*thinking, think_start, think_len);
            (*thinking)[think_len] = '\0';
        }

        const char *response_start = think_end + 8;
        while (*response_start && (*response_start == ' ' || *response_start == '\t' ||
               *response_start == '\n' || *response_start == '\r')) {
            response_start++;
        }

        if (*response_start) {
            size_t response_len = strlen(response_start);
            *response = malloc(response_len + 1);
            if (*response) {
                strcpy(*response, response_start);
                filter_tool_call_markup(*response);
            }
        }
    } else {
        size_t content_len = strlen(content);
        *response = malloc(content_len + 1);
        if (*response) {
            strcpy(*response, content);
            filter_tool_call_markup(*response);
        }
    }
}

int parse_api_response(const char *json_response, ParsedResponse *result) {
    if (!json_response || !result) {
        return -1;
    }

    char *model_name = extract_json_string(json_response, "model");
    int ret = parse_api_response_with_model(json_response, model_name, result);

    if (model_name) {
        free(model_name);
    }

    return ret;
}

int parse_anthropic_response(const char *json_response, ParsedResponse *result) {
    if (!json_response || !result) {
        return -1;
    }

    result->thinking_content = NULL;
    result->response_content = NULL;
    result->reasoning_blocks = NULL;
    result->prompt_tokens = -1;
    result->completion_tokens = -1;
    result->total_tokens = -1;

    cJSON *root = cJSON_Parse(json_response);
    if (!root) {
        return -1;
    }

    cJSON *content_array = cJSON_GetObjectItem(root, "content");
    if (!content_array || !cJSON_IsArray(content_array)) {
        cJSON_Delete(root);
        return -1;
    }

    /* Anthropic responses may contain multiple thinking/text content blocks */
    char *accumulated_thinking = NULL;
    char *accumulated_text = NULL;
    cJSON *reasoning_blocks = NULL;

    cJSON *block = NULL;
    cJSON_ArrayForEach(block, content_array) {
        cJSON *type = cJSON_GetObjectItem(block, "type");
        if (!type || !cJSON_IsString(type)) {
            continue;
        }

        const char *type_str = type->valuestring;

        if (strcmp(type_str, "thinking") == 0 || strcmp(type_str, "redacted_thinking") == 0) {
            if (reasoning_blocks == NULL) reasoning_blocks = cJSON_CreateArray();
            if (reasoning_blocks) cJSON_AddItemToArray(reasoning_blocks, cJSON_Duplicate(block, 1));
        }

        if (strcmp(type_str, "thinking") == 0) {
            cJSON *thinking = cJSON_GetObjectItem(block, "thinking");
            if (thinking && cJSON_IsString(thinking) && thinking->valuestring) {
                if (accumulated_thinking == NULL) {
                    accumulated_thinking = strdup(thinking->valuestring);
                } else {
                    size_t old_len = strlen(accumulated_thinking);
                    size_t new_len = strlen(thinking->valuestring);
                    char *new_thinking = realloc(accumulated_thinking, old_len + new_len + 2);
                    if (new_thinking) {
                        accumulated_thinking = new_thinking;
                        strcat(accumulated_thinking, "\n");
                        strcat(accumulated_thinking, thinking->valuestring);
                    }
                }
            }
        } else if (strcmp(type_str, "text") == 0) {
            cJSON *text = cJSON_GetObjectItem(block, "text");
            if (text && cJSON_IsString(text) && text->valuestring) {
                if (accumulated_text == NULL) {
                    accumulated_text = strdup(text->valuestring);
                } else {
                    size_t old_len = strlen(accumulated_text);
                    size_t new_len = strlen(text->valuestring);
                    char *new_text = realloc(accumulated_text, old_len + new_len + 2);
                    if (new_text) {
                        accumulated_text = new_text;
                        strcat(accumulated_text, "\n");
                        strcat(accumulated_text, text->valuestring);
                    }
                }
            }
        }
    }

    result->thinking_content = accumulated_thinking;
    if (reasoning_blocks) {
        result->reasoning_blocks = cJSON_PrintUnformatted(reasoning_blocks);
        cJSON_Delete(reasoning_blocks);
    }

    /* Some models embed <think> tags in text instead of using dedicated thinking blocks */
    if (accumulated_text) {
        if (strstr(accumulated_text, "<think>") && strstr(accumulated_text, "</think>")) {
            char *inner_thinking = NULL;
            char *inner_response = NULL;
            separate_thinking_and_response(accumulated_text, &inner_thinking, &inner_response);

            if (inner_thinking) {
                if (result->thinking_content == NULL) {
                    result->thinking_content = inner_thinking;
                } else {
                    size_t old_len = strlen(result->thinking_content);
                    size_t new_len = strlen(inner_thinking);
                    char *merged = realloc(result->thinking_content, old_len + new_len + 2);
                    if (merged) {
                        result->thinking_content = merged;
                        strcat(result->thinking_content, "\n");
                        strcat(result->thinking_content, inner_thinking);
                    }
                    free(inner_thinking);
                }
            }

            result->response_content = inner_response;
            free(accumulated_text);
        } else {
            result->response_content = accumulated_text;
        }
    }

    cJSON *usage = cJSON_GetObjectItem(root, "usage");
    if (usage) {
        cJSON *input_tokens = cJSON_GetObjectItem(usage, "input_tokens");
        cJSON *output_tokens = cJSON_GetObjectItem(usage, "output_tokens");

        if (input_tokens && cJSON_IsNumber(input_tokens)) {
            result->prompt_tokens = input_tokens->valueint;
        }
        if (output_tokens && cJSON_IsNumber(output_tokens)) {
            result->completion_tokens = output_tokens->valueint;
        }
        if (result->prompt_tokens > 0 && result->completion_tokens > 0) {
            result->total_tokens = result->prompt_tokens + result->completion_tokens;
        }
    }

    cJSON_Delete(root);
    return 0;
}

int parse_api_response_with_model(const char *json_response, const char *model_name, ParsedResponse *result) {
    if (!json_response || !result) {
        return -1;
    }

    result->thinking_content = NULL;
    result->response_content = NULL;
    result->reasoning_blocks = NULL;
    result->prompt_tokens = -1;
    result->completion_tokens = -1;
    result->total_tokens = -1;

    cJSON *root = cJSON_Parse(json_response);
    if (!root) {
        return -1;
    }

    cJSON *choices = cJSON_GetObjectItem(root, "choices");
    if (!choices || !cJSON_IsArray(choices) || cJSON_GetArraySize(choices) == 0) {
        cJSON_Delete(root);
        return -1;
    }

    cJSON *first_choice = cJSON_GetArrayItem(choices, 0);
    if (!first_choice) {
        cJSON_Delete(root);
        return -1;
    }

    cJSON *message = cJSON_GetObjectItem(first_choice, "message");
    if (!message) {
        cJSON_Delete(root);
        return -1;
    }

    cJSON *reasoning_details = cJSON_GetObjectItem(message, "reasoning_details");
    if (cJSON_IsArray(reasoning_details) && cJSON_GetArraySize(reasoning_details) > 0) {
        result->reasoning_blocks = cJSON_PrintUnformatted(reasoning_details);
    }

    cJSON *content = cJSON_GetObjectItem(message, "content");
    if (!content) {
        /* Tool-call-only responses have no content field */
        cJSON *tool_calls = cJSON_GetObjectItem(message, "tool_calls");
        if (tool_calls) {
            cJSON *usage = cJSON_GetObjectItem(root, "usage");
            if (usage) {
                cJSON *prompt = cJSON_GetObjectItem(usage, "prompt_tokens");
                cJSON *completion = cJSON_GetObjectItem(usage, "completion_tokens");
                cJSON *total = cJSON_GetObjectItem(usage, "total_tokens");
                if (prompt && cJSON_IsNumber(prompt)) result->prompt_tokens = prompt->valueint;
                if (completion && cJSON_IsNumber(completion)) result->completion_tokens = completion->valueint;
                if (total && cJSON_IsNumber(total)) result->total_tokens = total->valueint;
            }
            cJSON_Delete(root);
            return 0;
        }
        cJSON_Delete(root);
        return -1;
    }

    if (cJSON_IsNull(content)) {
        /* null content is valid for tool-call-only responses */
    } else if (cJSON_IsString(content) && content->valuestring) {
        char *raw_content = strdup(content->valuestring);
        if (!raw_content) {
            cJSON_Delete(root);
            return -1;
        }

        ModelRegistry* registry = get_model_registry();
        if (registry && model_name) {
            ModelCapabilities* model = detect_model_capabilities(registry, model_name);
            if (model && model->process_response) {
                int ret = model->process_response(raw_content, result);
                free(raw_content);
                if (ret != 0) {
                    cJSON_Delete(root);
                    return -1;
                }
            } else {
                separate_thinking_and_response(raw_content, &result->thinking_content, &result->response_content);
                free(raw_content);
            }
        } else {
            separate_thinking_and_response(raw_content, &result->thinking_content, &result->response_content);
            free(raw_content);
        }
    } else {
        cJSON_Delete(root);
        return -1;
    }

    cJSON *usage = cJSON_GetObjectItem(root, "usage");
    if (usage) {
        cJSON *prompt = cJSON_GetObjectItem(usage, "prompt_tokens");
        cJSON *completion = cJSON_GetObjectItem(usage, "completion_tokens");
        cJSON *total = cJSON_GetObjectItem(usage, "total_tokens");
        if (prompt && cJSON_IsNumber(prompt)) result->prompt_tokens = prompt->valueint;
        if (completion && cJSON_IsNumber(completion)) result->completion_tokens = completion->valueint;
        if (total && cJSON_IsNumber(total)) result->total_tokens = total->valueint;
    }

    cJSON_Delete(root);
    return 0;
}

void cleanup_parsed_response(ParsedResponse *response) {
    if (response) {
        if (response->thinking_content) {
            free(response->thinking_content);
            response->thinking_content = NULL;
        }
        if (response->response_content) {
            free(response->response_content);
            response->response_content = NULL;
        }
        free(response->reasoning_blocks);
        response->reasoning_blocks = NULL;
    }
}


static bool system_info_group_active = false;


void print_formatted_response_improved(const ParsedResponse *response) {
    if (!response) {
        return;
    }

    if (g_json_output_mode) {
        return;
    }

    /* A whole response is the same events as a streamed one, in one piece. */
    if (response->thinking_content) {
        ui_thinking_delta(response->thinking_content, strlen(response->thinking_content));
    }
    if (response->response_content) {
        ui_text_delta(response->response_content, strlen(response->response_content));
    }
    ui_round_end(response->prompt_tokens, response->completion_tokens);

    status_line_update_tokens(response->prompt_tokens, response->completion_tokens);
    if (response->response_content && response->completion_tokens > 0) {
        status_line_set_last_response_tokens(response->completion_tokens);
    }
}


static bool is_informational_check(const char *tool_name, const char *arguments) {
    if (!tool_name || !arguments) return false;

    /* Common informational commands that are expected to sometimes "fail" */
    if (strcmp(tool_name, "shell_execute") == 0 || strcmp(tool_name, "shell") == 0) {
        /* Version checks, which commands, etc. */
        if (strstr(arguments, "--version") || strstr(arguments, "which ") ||
            strstr(arguments, "command -v") || strstr(arguments, "type ")) {
            return true;
        }
    }

    return false;
}

/* A tool row is one line: runs of whitespace, newlines included, become one space. */
static char *collapse_whitespace(const char *text) {
    char *out = malloc(strlen(text) + 1);
    if (!out) return NULL;
    size_t n = 0;
    for (const char *p = text; *p; p++) {
        if (isspace((unsigned char)*p)) {
            if (n > 0 && out[n - 1] != ' ') out[n++] = ' ';
        } else {
            out[n++] = *p;
        }
    }
    out[n] = '\0';
    return out;
}

char* extract_arg_summary(const char *tool_name, const char *arguments) {
    if (!arguments || strlen(arguments) == 0) {
        return NULL;
    }

    cJSON *json = cJSON_Parse(arguments);
    if (!json) {
        return NULL;
    }

    char summary[256];
    memset(summary, 0, sizeof(summary));
    const char *value = NULL;
    const char *label = NULL;

    cJSON *path = cJSON_GetObjectItem(json, "path");
    cJSON *file_path = cJSON_GetObjectItem(json, "file_path");
    cJSON *directory_path = cJSON_GetObjectItem(json, "directory_path");
    cJSON *command = cJSON_GetObjectItem(json, "command");
    cJSON *url = cJSON_GetObjectItem(json, "url");
    cJSON *query = cJSON_GetObjectItem(json, "query");
    cJSON *pattern = cJSON_GetObjectItem(json, "pattern");
    cJSON *key = cJSON_GetObjectItem(json, "key");
    cJSON *collection = cJSON_GetObjectItem(json, "collection");
    cJSON *text = cJSON_GetObjectItem(json, "text");
    char composed[sizeof(summary)] = {0};

    if (tool_name && strcmp(tool_name, "vector_db") == 0) {
        /* "<operation> <index_name>" then whichever argument names what is read or written */
        const char *operation = cJSON_GetStringValue(cJSON_GetObjectItem(json, "operation"));
        const char *index_name = cJSON_GetStringValue(cJSON_GetObjectItem(json, "index_name"));
        const char *session_id = cJSON_GetStringValue(cJSON_GetObjectItem(json, "session_id"));
        const char *quoted = cJSON_GetStringValue(query);
        if (quoted == NULL) quoted = cJSON_GetStringValue(text);
        cJSON *ids = cJSON_GetObjectItem(json, "ids");
        char *ids_str = cJSON_IsArray(ids) ? cJSON_PrintUnformatted(ids) : NULL;
        const char *pdf_path = cJSON_GetStringValue(cJSON_GetObjectItem(json, "pdf_path"));

        size_t n = 0;
        if (operation) n += snprintf(composed + n, sizeof(composed) - n, "%s", operation);
        if (index_name && n < sizeof(composed))
            n += snprintf(composed + n, sizeof(composed) - n, " %s", index_name);
        if (quoted && n < sizeof(composed))
            n += snprintf(composed + n, sizeof(composed) - n, " \"%s\"", quoted);
        else if (ids_str && n < sizeof(composed))
            n += snprintf(composed + n, sizeof(composed) - n, " %s", ids_str);
        else if (pdf_path && n < sizeof(composed))
            n += snprintf(composed + n, sizeof(composed) - n, " %s", pdf_path);
        if (session_id && n < sizeof(composed))
            snprintf(composed + n, sizeof(composed) - n, " session %s", session_id);
        free(ids_str);

        value = composed[0] == ' ' ? composed + 1 : composed;
        label = "";
    } else if (tool_name && strcmp(tool_name, "forget_memory") == 0) {
        cJSON *memory_id = cJSON_GetObjectItem(json, "memory_id");
        if (cJSON_IsNumber(memory_id)) {
            snprintf(composed, sizeof(composed), "%.0f", memory_id->valuedouble);
            value = composed;
            label = "#";
        }
    } else if (tool_name && strcmp(tool_name, "python") == 0) {
        value = cJSON_GetStringValue(cJSON_GetObjectItem(json, "code"));
        label = "";
    } else if (tool_name && strcmp(tool_name, "apply_patch") == 0) {
        /* the files the patch touches, from its "*** <Op> File: <path>" headers */
        const char *patch = cJSON_GetStringValue(cJSON_GetObjectItem(json, "patch"));
        size_t n = 0;
        for (const char *p = patch; p && (p = strstr(p, " File: ")) != NULL && n < sizeof(composed); ) {
            p += strlen(" File: ");
            size_t len = strcspn(p, "\r\n");
            n += snprintf(composed + n, sizeof(composed) - n, "%s%.*s", n ? ", " : "", (int)len, p);
            p += len;
        }
        value = composed;
        label = "";
    } else if (tool_name && (strcmp(tool_name, "shell") == 0 || strcmp(tool_name, "shell_execute") == 0)) {
        if (command && cJSON_IsString(command)) {
            value = cJSON_GetStringValue(command);
            label = "";
        }
    } else if (tool_name && strcmp(tool_name, "search_files") == 0) {
        cJSON *search_pattern = cJSON_GetObjectItem(json, "pattern");
        if (search_pattern && cJSON_IsString(search_pattern)) {
            const char *pattern_val = cJSON_GetStringValue(search_pattern);
            const char *path_val = path && cJSON_IsString(path) ? cJSON_GetStringValue(path) : ".";
            size_t budget = tool_summary_budget(tool_name);
            /* " → /" and the closing "/" take 5 cells beside the path */
            size_t overhead = ui_text_width(path_val) + 5;
            size_t pattern_cells = budget > overhead + 4 ? budget - overhead : 4;
            char pattern_shown[sizeof(summary) - 8];  /* room for " → /" and "/" */
            ui_text_truncate(pattern_shown, sizeof(pattern_shown), pattern_val, pattern_cells, "...");
            snprintf(summary, sizeof(summary), "%s → /%s/", path_val, pattern_shown);
            cJSON_Delete(json);
            return strdup(summary);
        }
    } else if (tool_name && strstr(tool_name, "write") != NULL) {
        if (path && cJSON_IsString(path)) {
            value = cJSON_GetStringValue(path);
            label = "";
        } else if (file_path && cJSON_IsString(file_path)) {
            value = cJSON_GetStringValue(file_path);
            label = "";
        }
    } else if (path && cJSON_IsString(path)) {
        value = cJSON_GetStringValue(path);
        label = "";
    } else if (file_path && cJSON_IsString(file_path)) {
        value = cJSON_GetStringValue(file_path);
        label = "";
    } else if (directory_path && cJSON_IsString(directory_path)) {
        value = cJSON_GetStringValue(directory_path);
        label = "";
    } else if (command && cJSON_IsString(command)) {
        value = cJSON_GetStringValue(command);
        label = "";
    } else if (url && cJSON_IsString(url)) {
        value = cJSON_GetStringValue(url);
        label = "";
    } else if (query && cJSON_IsString(query)) {
        value = cJSON_GetStringValue(query);
        label = "query: ";
    } else if (pattern && cJSON_IsString(pattern)) {
        value = cJSON_GetStringValue(pattern);
        label = "pattern: ";
    } else if (key && cJSON_IsString(key)) {
        value = cJSON_GetStringValue(key);
        label = "key: ";
    } else if (collection && cJSON_IsString(collection)) {
        value = cJSON_GetStringValue(collection);
        label = "collection: ";
    } else if (text && cJSON_IsString(text)) {
        value = cJSON_GetStringValue(text);
        label = "text: ";
    } else if (cJSON_IsString(cJSON_GetObjectItem(json, "operation")) ||
               cJSON_IsString(cJSON_GetObjectItem(json, "action"))) {
        /* "<operation> <what it acts on>" */
        const char *operation = cJSON_GetStringValue(cJSON_GetObjectItem(json, "operation"));
        if (operation == NULL) operation = cJSON_GetStringValue(cJSON_GetObjectItem(json, "action"));
        static const char *const targets[] = {
            "goal_id", "action_id", "name", "recipient_id", "channel", "package", NULL
        };
        const char *target = NULL;
        for (int i = 0; targets[i] && target == NULL; i++) {
            target = cJSON_GetStringValue(cJSON_GetObjectItem(json, targets[i]));
        }
        snprintf(composed, sizeof(composed), "%s%s%s", operation, target ? " " : "", target ? target : "");
        value = composed;
        label = "";
    } else if (cJSON_IsString(cJSON_GetObjectItem(json, "subagent_id"))) {
        value = cJSON_GetStringValue(cJSON_GetObjectItem(json, "subagent_id"));
        label = "";
    } else {
        cJSON *mode = cJSON_GetObjectItem(json, "mode");
        if (mode && cJSON_IsString(mode)) {
            value = cJSON_GetStringValue(mode);
            label = "";
        }
    }

    if (value == NULL && tool_name != NULL) {
        const char *match_arg = tool_extension_get_match_arg(tool_name);
        if (match_arg != NULL) {
            cJSON *matched = cJSON_GetObjectItem(json, match_arg);
            if (matched && cJSON_IsString(matched)) {
                value = cJSON_GetStringValue(matched);
                label = "";
            }
        }
    }

    if (value == NULL) {
        cJSON *task = cJSON_GetObjectItem(json, "task");
        if (task && cJSON_IsString(task)) {
            value = cJSON_GetStringValue(task);
            label = "";
        }
    }

    if (value == NULL) {
        cJSON *subject = cJSON_GetObjectItem(json, "subject");
        cJSON *taskId = cJSON_GetObjectItem(json, "taskId");
        cJSON *status = cJSON_GetObjectItem(json, "status");
        cJSON *content_field = cJSON_GetObjectItem(json, "content");

        if (subject && cJSON_IsString(subject)) {
            value = cJSON_GetStringValue(subject);
            label = "";
        } else if (taskId && cJSON_IsString(taskId)) {
            const char *task_id_val = cJSON_GetStringValue(taskId);
            if (status && cJSON_IsString(status)) {
                const char *status_val = cJSON_GetStringValue(status);
                snprintf(summary, sizeof(summary), "#%s → %s", task_id_val, status_val);
                cJSON_Delete(json);
                return strdup(summary);
            } else {
                value = task_id_val;
                label = "#";
            }
        } else if (content_field && cJSON_IsString(content_field)) {
            value = cJSON_GetStringValue(content_field);
            label = "";
        }
    }

    if (value && strlen(value) > 0) {
        size_t budget = tool_summary_budget(tool_name);
        size_t label_width = ui_text_width(label);
        size_t value_cells = budget > label_width + 4 ? budget - label_width : 4;
        char value_shown[sizeof(summary) - 16];  /* room for the longest label */
        char *one_line = collapse_whitespace(value);
        ui_text_truncate(value_shown, sizeof(value_shown), one_line ? one_line : value, value_cells, "...");
        free(one_line);
        snprintf(summary, sizeof(summary), "%s%s", label ? label : "", value_shown);
    }

    cJSON_Delete(json);

    if (strlen(summary) > 0) {
        return strdup(summary);
    }
    return NULL;
}

void log_tool_execution_improved(const char *tool_name, const char *arguments, bool success, const char *result) {
    if (!tool_name) return;

    if (g_json_output_mode) {
        return;
    }

    /* If interrupted, always show as failure */
    bool was_interrupted = interrupt_requested();
    if (was_interrupted) {
        success = false;
    }

    if (strcmp(tool_name, "todo_write") == 0 && !was_interrupted) {
        char summary[256];
        memset(summary, 0, sizeof(summary));
        int task_count = 0;
        char first_task[40 * 4 + 1];
        memset(first_task, 0, sizeof(first_task));

        if (arguments) {
            cJSON *json = cJSON_Parse(arguments);
            if (json) {
                cJSON *todos = cJSON_GetObjectItem(json, "todos");
                if (todos && cJSON_IsArray(todos)) {
                    task_count = cJSON_GetArraySize(todos);

                    if (task_count > 0) {
                        cJSON *first = cJSON_GetArrayItem(todos, 0);
                        if (first) {
                            cJSON *content = cJSON_GetObjectItem(first, "content");
                            if (!content) content = cJSON_GetObjectItem(first, "title");
                            if (content && cJSON_IsString(content)) {
                                const char *text = cJSON_GetStringValue(content);
                                if (text) {
                                    ui_text_truncate(first_task, sizeof(first_task), text, 40, "...");
                                }
                            }
                        }
                    }
                }
                cJSON_Delete(json);
            }
        }

        if (task_count > 0 && first_task[0] != '\0') {
            if (task_count == 1) {
                snprintf(summary, sizeof(summary), "1 task: \"%s\"", first_task);
            } else {
                snprintf(summary, sizeof(summary), "%d tasks: \"%s\"%s",
                         task_count, first_task,
                         task_count > 1 ? ", ..." : "");
            }
        } else if (task_count > 0) {
            snprintf(summary, sizeof(summary), "%d task%s", task_count, task_count == 1 ? "" : "s");
        } else {
            snprintf(summary, sizeof(summary), "updated");
        }

        char line[512];
        snprintf(line, sizeof(line), TERM_GREEN "✓" TERM_RESET " todo_write" TERM_DIM " (%s)" TERM_RESET, summary);
        ui_tool_line(line);
        return;
    }

    bool is_info_check = !success && is_informational_check(tool_name, arguments);
    char *arg_summary = extract_arg_summary(tool_name, arguments);
    char context[128];
    memset(context, 0, sizeof(context));

    if (arg_summary && strlen(arg_summary) > 0) {
        snprintf(context, sizeof(context), " (%s)", arg_summary);
    }

    if (arg_summary) {
        free(arg_summary);
    }

    char line[512];
    if (success) {
        snprintf(line, sizeof(line), TERM_GREEN "✓" TERM_RESET " %s" TERM_DIM "%s" TERM_RESET, tool_name, context);
        ui_tool_line(line);
    } else if (is_info_check) {
        snprintf(line, sizeof(line), TERM_YELLOW "◦" TERM_RESET " %s" TERM_DIM "%s" TERM_RESET, tool_name, context);
        ui_tool_line(line);
    } else {
        snprintf(line, sizeof(line), TERM_RED "✗" TERM_RESET " %s" TERM_DIM "%s" TERM_RESET, tool_name, context);
        ui_tool_line(line);
        if (result && strlen(result) > 0) {
            char error_shown[70 * 4 + 1];
            ui_text_truncate(error_shown, sizeof(error_shown), result, 70, "...");
            snprintf(line, sizeof(line), TERM_RED "  └─ Error: %s" TERM_RESET, error_shown);
            ui_tool_line(line);
        }
    }
}

void display_system_info_group_start(void) {
    if (g_json_output_mode) {
        return;
    }

    if (!system_info_group_active) {
        ui_printf(UI_OUT, "\n" TERM_YELLOW TERM_BOLD "▼ System Information" TERM_RESET "\n");
        ui_printf(UI_OUT, TERM_YELLOW TERM_SEP_LIGHT_40 TERM_RESET "\n");
        system_info_group_active = true;
    }
}

void display_system_info_group_end(void) {
    if (g_json_output_mode) {
        return;
    }

    if (system_info_group_active) {
        system_info_group_active = false;
    }
}

void log_system_info(const char *category, const char *message) {
    if (!category || !message) return;

    if (g_json_output_mode) {
        return;
    }

    ui_printf(UI_OUT, TERM_YELLOW "  %s:" TERM_RESET " %s\n", category, message);
    ui_print_flush(UI_OUT);
}

void cleanup_output_formatter(void) {
    cleanup_model_registry_singleton();
}

/* The streaming display is a stream of UI events; spacing between what they
 * produce is decided by the transcript, not here. */
void display_streaming_init(void) {}

void display_streaming_text(const char* text, size_t len) {
    if (text == NULL || len == 0 || g_json_output_mode) {
        return;
    }
    ui_text_delta(text, len);
}

void display_streaming_thinking(const char* text, size_t len) {
    if (text == NULL || len == 0 || g_json_output_mode) {
        return;
    }
    ui_thinking_delta(text, len);
}

void display_streaming_tool_start(const char* id, const char* tool_name) {
    (void)id;        /* the running tool row comes from spinner_start() */
    (void)tool_name;
}

void display_streaming_tool_delta(const char* id, const char* json_delta, size_t len) {
    (void)id;
    (void)json_delta;
    (void)len;
}

void display_streaming_tool_result(const char* id, const char* name,
                                   const char* arguments, const char* result,
                                   int success) {
    (void)id;
    log_tool_execution_improved(name, arguments, success, result);
}

void display_streaming_complete(int input_tokens, int output_tokens) {
    if (g_json_output_mode) {
        return;
    }
    ui_round_end(input_tokens, output_tokens);
    status_line_update_tokens(input_tokens, output_tokens);
    if (output_tokens > 0) {
        status_line_set_last_response_tokens(output_tokens);
    }
}

void display_streaming_error(const char* error) {
    if (error != NULL) {
        ui_notice(UI_ERROR, "Error: %s", error);
    }
}

void display_message_notification(int count) {
    if (g_json_output_mode || count <= 0) {
        return;
    }
    if (count == 1) {
        ui_notice(UI_WARN, TERM_SYM_ACTIVE " 1 new message");
    } else {
        ui_notice(UI_WARN, TERM_SYM_ACTIVE " %d new messages", count);
    }
}

void display_message_notification_clear(void) {}

#define AGENT_TASK_DISPLAY_MAX 60

void display_agents_launched(int count, const char **tasks) {
    if (g_json_output_mode || count <= 0 || !tasks) return;

    char lines[1024];
    int pos = snprintf(lines, sizeof(lines), TERM_SYM_ACTIVE " %d agent%s launched", count, count > 1 ? "s" : "");
    for (int i = 0; i < count && pos > 0 && (size_t)pos < sizeof(lines); i++) {
        const char *connector = (i == count - 1) ? TERM_TREE_LAST : TERM_TREE_BRANCH;
        char shown[AGENT_TASK_DISPLAY_MAX * 4 + 1];
        ui_text_truncate(shown, sizeof(shown), tasks[i] ? tasks[i] : "", AGENT_TASK_DISPLAY_MAX, "...");
        pos += snprintf(lines + pos, sizeof(lines) - (size_t)pos, "\n  %s %s", connector, shown);
    }
    ui_notice(UI_INFO, "%s", lines);
}

void display_agent_completed(const char *task, int elapsed_secs, bool success) {
    if (g_json_output_mode) return;

    char t[AGENT_TASK_DISPLAY_MAX * 4 + 1];
    ui_text_truncate(t, sizeof(t), task ? task : "unknown", AGENT_TASK_DISPLAY_MAX, "...");
    if (success) {
        ui_notice(UI_INFO, TERM_SYM_ACTIVE " Agent \"%s\" completed (%ds)", t, elapsed_secs);
    } else {
        ui_notice(UI_ERROR, TERM_SYM_ACTIVE " Agent \"%s\" failed (%ds)", t, elapsed_secs);
    }
}

void display_task_completed(const char *command, int elapsed_secs, bool success) {
    if (g_json_output_mode) return;

    char c[AGENT_TASK_DISPLAY_MAX * 4 + 1];
    ui_text_truncate(c, sizeof(c), command ? command : "unknown", AGENT_TASK_DISPLAY_MAX, "...");
    if (success) {
        ui_notice(UI_INFO, TERM_SYM_ACTIVE " Task \"%s\" finished (%ds)", c, elapsed_secs);
    } else {
        ui_notice(UI_ERROR, TERM_SYM_ACTIVE " Task \"%s\" failed (%ds)", c, elapsed_secs);
    }
}

/* Outside JSON mode the turn's end reports the cancellation, once. */
void display_cancellation_message(int tools_completed, int tools_total, bool json_mode) {
    if (!json_mode) {
        return;
    }
    char message[128];
    snprintf(message, sizeof(message), "Operation cancelled (%d/%d tools completed)",
             tools_completed, tools_total);
    json_output_system("cancelled", message);
}
