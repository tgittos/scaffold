#include "../model_capabilities.h"
#include "../../tools/tools_system.h"
#include <cJSON.h>
#include <stdlib.h>
#include <string.h>

char* claude_format_assistant_tool_message(const char* response_content,
                                           const char* reasoning_blocks,
                                           const ToolCall* tool_calls,
                                           int tool_call_count) {
    if (tool_call_count <= 0 || tool_calls == NULL) {
        return response_content ? strdup(response_content) : NULL;
    }

    cJSON* message = cJSON_CreateObject();
    cJSON* content = cJSON_CreateArray();
    if (message == NULL || content == NULL) {
        cJSON_Delete(message);
        cJSON_Delete(content);
        return NULL;
    }
    cJSON_AddStringToObject(message, "role", "assistant");
    cJSON_AddItemToObject(message, "content", content);

    /* Thinking and redacted_thinking blocks go back unchanged and first:
     * the API checks their signatures and their position. */
    cJSON* blocks = reasoning_blocks ? cJSON_Parse(reasoning_blocks) : NULL;
    if (cJSON_IsArray(blocks)) {
        while (cJSON_GetArraySize(blocks) > 0) {
            cJSON_AddItemToArray(content, cJSON_DetachItemFromArray(blocks, 0));
        }
    }
    cJSON_Delete(blocks);

    if (response_content != NULL && response_content[0] != '\0') {
        cJSON* text = cJSON_CreateObject();
        cJSON_AddStringToObject(text, "type", "text");
        cJSON_AddStringToObject(text, "text", response_content);
        cJSON_AddItemToArray(content, text);
    }

    for (int i = 0; i < tool_call_count; i++) {
        cJSON* tool = cJSON_CreateObject();
        cJSON_AddStringToObject(tool, "type", "tool_use");
        cJSON_AddStringToObject(tool, "id", tool_calls[i].id ? tool_calls[i].id : "");
        cJSON_AddStringToObject(tool, "name", tool_calls[i].name ? tool_calls[i].name : "");
        cJSON* input = tool_calls[i].arguments ? cJSON_Parse(tool_calls[i].arguments) : NULL;
        if (!cJSON_IsObject(input)) {
            cJSON_Delete(input);
            input = cJSON_CreateObject();
        }
        cJSON_AddItemToObject(tool, "input", input);
        cJSON_AddItemToArray(content, tool);
    }

    char* out = cJSON_PrintUnformatted(message);
    cJSON_Delete(message);
    return out;
}
