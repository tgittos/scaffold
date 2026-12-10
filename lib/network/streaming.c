#include "streaming.h"
#include <cJSON.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>

DARRAY_DEFINE(StreamingToolUseArray, StreamingToolUse)

#define INITIAL_LINE_BUFFER_CAPACITY 1024
#define INITIAL_TEXT_CAPACITY 4096
#define INITIAL_THINKING_CAPACITY 2048
#define INITIAL_TOOL_CAPACITY 4
#define INITIAL_TOOL_ARGS_CAPACITY 1024

#define BUFFER_GROWTH_FACTOR 2

static int ensure_capacity(char** buffer, size_t* capacity, size_t current_len, size_t additional_len) {
    if (buffer == NULL || capacity == NULL) {
        return -1;
    }

    if (additional_len > SIZE_MAX - current_len - 1) {
        return -1;
    }
    size_t needed = current_len + additional_len + 1;

    if (needed <= *capacity) {
        return 0;
    }

    size_t new_capacity = *capacity;
    while (new_capacity < needed) {
        if (new_capacity > SIZE_MAX / BUFFER_GROWTH_FACTOR) {
            return -1;
        }
        new_capacity *= BUFFER_GROWTH_FACTOR;
    }

    char* new_buffer = realloc(*buffer, new_capacity);
    if (new_buffer == NULL) {
        return -1;
    }

    *buffer = new_buffer;
    *capacity = new_capacity;
    return 0;
}

static int streaming_append_char(StreamingContext* ctx, char c) {
    if (ctx == NULL) {
        return -1;
    }

    if (ensure_capacity(&ctx->line_buffer, &ctx->line_buffer_capacity,
                       ctx->line_buffer_len, 1) != 0) {
        return -1;
    }

    ctx->line_buffer[ctx->line_buffer_len++] = c;
    ctx->line_buffer[ctx->line_buffer_len] = '\0';
    return 0;
}

static void free_tool_use(StreamingToolUse* tool) {
    if (tool == NULL) {
        return;
    }
    free(tool->id);
    tool->id = NULL;
    free(tool->name);
    tool->name = NULL;
    free(tool->arguments_json);
    tool->arguments_json = NULL;
    tool->arguments_capacity = 0;
}


StreamingContext* streaming_context_create(void) {
    StreamingContext* ctx = calloc(1, sizeof(StreamingContext));
    if (ctx == NULL) {
        return NULL;
    }

    ctx->state = STREAM_STATE_IDLE;
    ctx->current_tool_index = -1;

    ctx->line_buffer = malloc(INITIAL_LINE_BUFFER_CAPACITY);
    if (ctx->line_buffer == NULL) {
        streaming_context_free(ctx);
        return NULL;
    }
    ctx->line_buffer[0] = '\0';
    ctx->line_buffer_len = 0;
    ctx->line_buffer_capacity = INITIAL_LINE_BUFFER_CAPACITY;

    ctx->text_content = malloc(INITIAL_TEXT_CAPACITY);
    if (ctx->text_content == NULL) {
        streaming_context_free(ctx);
        return NULL;
    }
    ctx->text_content[0] = '\0';
    ctx->text_len = 0;
    ctx->text_capacity = INITIAL_TEXT_CAPACITY;

    ctx->thinking_content = malloc(INITIAL_THINKING_CAPACITY);
    if (ctx->thinking_content == NULL) {
        streaming_context_free(ctx);
        return NULL;
    }
    ctx->thinking_content[0] = '\0';
    ctx->thinking_len = 0;
    ctx->thinking_capacity = INITIAL_THINKING_CAPACITY;

    if (StreamingToolUseArray_init_capacity(&ctx->tool_uses, INITIAL_TOOL_CAPACITY) != 0) {
        streaming_context_free(ctx);
        return NULL;
    }

    ctx->input_tokens = 0;
    ctx->output_tokens = 0;
    ctx->stop_reason = NULL;
    ctx->error_message = NULL;

    ctx->current_event_type = NULL;
    ctx->on_text_chunk = NULL;
    ctx->on_thinking_chunk = NULL;
    ctx->on_tool_use_start = NULL;
    ctx->on_tool_use_delta = NULL;
    ctx->on_stream_end = NULL;
    ctx->on_error = NULL;
    ctx->on_sse_data = NULL;
    ctx->user_data = NULL;

    return ctx;
}

void streaming_context_free(StreamingContext* ctx) {
    if (ctx == NULL) {
        return;
    }

    free(ctx->line_buffer);
    ctx->line_buffer = NULL;

    free(ctx->text_content);
    ctx->text_content = NULL;

    free(ctx->thinking_content);
    ctx->thinking_content = NULL;

    cJSON_Delete(ctx->reasoning_blocks);
    ctx->reasoning_blocks = NULL;

    for (size_t i = 0; i < ctx->tool_uses.count; i++) {
        free_tool_use(&ctx->tool_uses.data[i]);
    }
    StreamingToolUseArray_destroy(&ctx->tool_uses);

    free(ctx->stop_reason);
    ctx->stop_reason = NULL;
    free(ctx->error_message);
    ctx->error_message = NULL;

    free(ctx->current_event_type);
    ctx->current_event_type = NULL;

    free(ctx);
}


int streaming_process_chunk(StreamingContext* ctx, const char* data, size_t len) {
    if (ctx == NULL || data == NULL) {
        return -1;
    }

    for (size_t i = 0; i < len; i++) {
        char c = data[i];

        if (c == '\n') {
            if (ctx->line_buffer_len > 0) {
                if (streaming_process_sse_line(ctx, ctx->line_buffer, ctx->line_buffer_len) != 0) {
                    return -1;
                }
            }
            ctx->line_buffer_len = 0;
            ctx->line_buffer[0] = '\0';
        } else if (c != '\r') {
            if (streaming_append_char(ctx, c) != 0) {
                return -1;
            }
        }
    }

    return 0;
}

int streaming_process_sse_line(StreamingContext* ctx, const char* line, size_t len) {
    if (ctx == NULL || line == NULL || len == 0) {
        return 0;
    }

    if (len >= 6 && strncmp(line, "data: ", 6) == 0) {
        const char* payload = line + 6;
        size_t payload_len = len - 6;

        // OpenAI uses "[DONE]" as the stream termination sentinel
        if (payload_len == 6 && strncmp(payload, "[DONE]", 6) == 0) {
            streaming_emit_complete(ctx, ctx->stop_reason ? ctx->stop_reason : "complete");
            return 0;
        }

        ctx->state = STREAM_STATE_READING_DATA;

        if (ctx->on_sse_data != NULL && payload_len > 0) {
            ctx->on_sse_data(payload, payload_len, ctx->user_data);
        }

        return 0;
    }

    if (len >= 7 && strncmp(line, "event: ", 7) == 0) {
        ctx->state = STREAM_STATE_READING_EVENT;
        free(ctx->current_event_type);
        const char* event_start = line + 7;
        size_t event_len = len - 7;
        while (event_len > 0 && (event_start[event_len - 1] == ' ' || event_start[event_len - 1] == '\t')) {
            event_len--;
        }
        ctx->current_event_type = strndup(event_start, event_len);
        return 0;
    }

    if (len >= 4 && strncmp(line, "id: ", 4) == 0) {
        return 0;
    }

    // SSE spec: lines starting with ':' are comments, used as keep-alive pings
    if (line[0] == ':') {
        return 0;
    }

    return 0;
}


static const char TOOL_OPEN[] = "<tool_call>";
static const char TOOL_CLOSE[] = "</tool_call>";

/* Length of the longest suffix of buf[0..len) that is a proper prefix of tag. */
static size_t partial_tag_len(const char* buf, size_t len, const char* tag) {
    size_t max = strlen(tag) - 1;
    for (size_t k = len < max ? len : max; k > 0; k--) {
        if (memcmp(buf + len - k, tag, k) == 0) return k;
    }
    return 0;
}

/* Passes new text to on_text_chunk, skipping <tool_call> blocks that a
 * model wrote as plain text. A possible tag start at the end is held until
 * more text arrives and released by `final`; an unclosed block stays hidden. */
static void release_text(StreamingContext* ctx, int final) {
    while (ctx->text_shown < ctx->text_len) {
        const char* from = ctx->text_content + ctx->text_shown;
        const char* hit = strstr(from, ctx->in_tool_markup ? TOOL_CLOSE : TOOL_OPEN);
        if (ctx->in_tool_markup && hit == NULL && !final) return;
        size_t end = hit ? (size_t)(hit - ctx->text_content) : ctx->text_len;
        if (hit == NULL && !final) end -= partial_tag_len(from, ctx->text_len - ctx->text_shown, TOOL_OPEN);
        if (!ctx->in_tool_markup && end > ctx->text_shown && ctx->on_text_chunk != NULL) {
            ctx->on_text_chunk(from, end - ctx->text_shown, ctx->user_data);
        }
        ctx->text_shown = end;
        if (hit == NULL) return;
        ctx->text_shown += strlen(ctx->in_tool_markup ? TOOL_CLOSE : TOOL_OPEN);
        ctx->in_tool_markup = !ctx->in_tool_markup;
    }
}

void streaming_emit_text(StreamingContext* ctx, const char* text, size_t len) {
    if (ctx == NULL || text == NULL || len == 0) {
        return;
    }

    if (ensure_capacity(&ctx->text_content, &ctx->text_capacity,
                       ctx->text_len, len) != 0) {
        ctx->state = STREAM_STATE_ERROR;
        return;
    }

    memcpy(ctx->text_content + ctx->text_len, text, len);
    ctx->text_len += len;
    ctx->text_content[ctx->text_len] = '\0';

    release_text(ctx, 0);
}

void streaming_emit_thinking(StreamingContext* ctx, const char* text, size_t len) {
    if (ctx == NULL || text == NULL || len == 0) {
        return;
    }

    if (ensure_capacity(&ctx->thinking_content, &ctx->thinking_capacity,
                       ctx->thinking_len, len) != 0) {
        ctx->state = STREAM_STATE_ERROR;
        return;
    }

    memcpy(ctx->thinking_content + ctx->thinking_len, text, len);
    ctx->thinking_len += len;
    ctx->thinking_content[ctx->thinking_len] = '\0';

    if (ctx->on_thinking_chunk != NULL) {
        ctx->on_thinking_chunk(text, len, ctx->user_data);
    }
}

void streaming_emit_tool_start(StreamingContext* ctx, const char* id, const char* name) {
    if (ctx == NULL || id == NULL || name == NULL) {
        return;
    }

    StreamingToolUse new_tool = {0};
    new_tool.id = strdup(id);
    new_tool.name = strdup(name);
    new_tool.arguments_json = malloc(INITIAL_TOOL_ARGS_CAPACITY);

    if (new_tool.id == NULL ||
        new_tool.name == NULL ||
        new_tool.arguments_json == NULL) {
        free(new_tool.id);
        free(new_tool.name);
        free(new_tool.arguments_json);
        return;
    }

    new_tool.arguments_json[0] = '\0';
    new_tool.arguments_capacity = INITIAL_TOOL_ARGS_CAPACITY;

    if (StreamingToolUseArray_push(&ctx->tool_uses, new_tool) != 0) {
        free(new_tool.id);
        free(new_tool.name);
        free(new_tool.arguments_json);
        return;
    }

    ctx->current_tool_index = (ssize_t)(ctx->tool_uses.count - 1);

    if (ctx->on_tool_use_start != NULL) {
        ctx->on_tool_use_start(id, name, ctx->user_data);
    }
}

void streaming_emit_tool_delta(StreamingContext* ctx, const char* id, const char* json_delta, size_t len) {
    if (ctx == NULL || id == NULL || json_delta == NULL || len == 0) {
        return;
    }

    // Fast path: use cached index; fall back to linear search on mismatch
    ssize_t idx = ctx->current_tool_index;
    if (idx < 0 || (size_t)idx >= ctx->tool_uses.count) {
        for (size_t i = 0; i < ctx->tool_uses.count; i++) {
            if (ctx->tool_uses.data[i].id != NULL && strcmp(ctx->tool_uses.data[i].id, id) == 0) {
                idx = (ssize_t)i;
                ctx->current_tool_index = (ssize_t)i;
                break;
            }
        }
    }

    if (idx < 0 || (size_t)idx >= ctx->tool_uses.count) {
        return;
    }

    StreamingToolUse* tool = &ctx->tool_uses.data[idx];

    if (tool->id == NULL || strcmp(tool->id, id) != 0) {
        return;
    }

    size_t current_len = strlen(tool->arguments_json);
    size_t needed = current_len + len + 1;
    if (needed > tool->arguments_capacity) {
        size_t new_capacity = tool->arguments_capacity;
        while (new_capacity < needed) {
            if (new_capacity > SIZE_MAX / BUFFER_GROWTH_FACTOR) {
                ctx->state = STREAM_STATE_ERROR;
                return;
            }
            new_capacity *= BUFFER_GROWTH_FACTOR;
        }
        char* new_buffer = realloc(tool->arguments_json, new_capacity);
        if (new_buffer == NULL) {
            ctx->state = STREAM_STATE_ERROR;
            return;
        }
        tool->arguments_json = new_buffer;
        tool->arguments_capacity = new_capacity;
    }

    memcpy(tool->arguments_json + current_len, json_delta, len);
    tool->arguments_json[current_len + len] = '\0';

    if (ctx->on_tool_use_delta != NULL) {
        ctx->on_tool_use_delta(id, json_delta, ctx->user_data);
    }
}

void streaming_replace_tool_arguments(StreamingContext* ctx, const char* id, const char* arguments) {
    if (ctx == NULL || id == NULL || arguments == NULL) {
        return;
    }

    /* Find tool by id */
    ssize_t idx = -1;
    for (size_t i = 0; i < ctx->tool_uses.count; i++) {
        if (ctx->tool_uses.data[i].id != NULL && strcmp(ctx->tool_uses.data[i].id, id) == 0) {
            idx = (ssize_t)i;
            break;
        }
    }
    if (idx < 0) return;

    StreamingToolUse* tool = &ctx->tool_uses.data[idx];
    size_t len = strlen(arguments);
    size_t needed = len + 1;

    if (needed > tool->arguments_capacity) {
        char* new_buf = realloc(tool->arguments_json, needed);
        if (new_buf == NULL) return;
        tool->arguments_json = new_buf;
        tool->arguments_capacity = needed;
    }

    memcpy(tool->arguments_json, arguments, len);
    tool->arguments_json[len] = '\0';
}

void streaming_emit_complete(StreamingContext* ctx, const char* stop_reason) {
    if (ctx == NULL) {
        return;
    }

    /* A stream that errored (in-band error event) stays in the error state:
     * servers commonly follow the error with a [DONE] sentinel, and callers
     * rely on STREAM_STATE_ERROR to distinguish a failed round from an
     * empty-but-successful one. */
    release_text(ctx, 1);
    if (ctx->state == STREAM_STATE_ERROR) {
        return;
    }

    ctx->state = STREAM_STATE_COMPLETE;

    if (stop_reason != NULL) {
        free(ctx->stop_reason);
        ctx->stop_reason = strdup(stop_reason);
    }

    if (ctx->on_stream_end != NULL) {
        ctx->on_stream_end(stop_reason, ctx->user_data);
    }
}

void streaming_emit_error(StreamingContext* ctx, const char* error) {
    if (ctx == NULL) {
        return;
    }

    ctx->state = STREAM_STATE_ERROR;

    if (error != NULL) {
        free(ctx->error_message);
        ctx->error_message = strdup(error);
    }

    if (ctx->on_error != NULL) {
        ctx->on_error(error, ctx->user_data);
    }
}
