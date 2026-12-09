/*
 * mcp_sse_parser.c - Server-Sent Events parser for MCP HTTP transports
 */

#define LOG_MODULE     LOG_MOD_MCP
#define LOG_MODULE_STR "mcp"
#include "../util/log.h"
#include "mcp_sse_parser.h"
#include <cJSON.h>
#include <stdlib.h>
#include <string.h>

#define SSE_MAX_BYTES (16u * 1024 * 1024)

void mcp_sse_parser_init(McpSseParser *parser) {
    if (parser) {
        memset(parser, 0, sizeof(*parser));
    }
}

void mcp_sse_parser_free(McpSseParser *parser) {
    if (!parser) {
        return;
    }
    free(parser->line);
    free(parser->event);
    free(parser->data);
    memset(parser, 0, sizeof(*parser));
}

static int append_data_line(McpSseParser *parser, const char *value, size_t len) {
    size_t extra = len + (parser->has_data ? 1 : 0);
    if (parser->data_len + extra > SSE_MAX_BYTES) {
        return -1;
    }
    char *grown = realloc(parser->data, parser->data_len + extra + 1);
    if (!grown) {
        return -1;
    }
    parser->data = grown;
    if (parser->has_data) {
        parser->data[parser->data_len++] = '\n';
    }
    memcpy(parser->data + parser->data_len, value, len);
    parser->data_len += len;
    parser->data[parser->data_len] = '\0';
    parser->has_data = 1;
    return 0;
}

static void dispatch_event(McpSseParser *parser, McpSseEventFn on_event, void *user_data) {
    if (parser->has_data && on_event) {
        on_event(parser->event ? parser->event : "message", parser->data, user_data);
    }
    free(parser->event);
    parser->event = NULL;
    parser->data_len = 0;
    parser->has_data = 0;
    if (parser->data) {
        parser->data[0] = '\0';
    }
}

static int process_line(McpSseParser *parser, const char *line, size_t len,
                        McpSseEventFn on_event, void *user_data) {
    if (len == 0) {
        dispatch_event(parser, on_event, user_data);
        return 0;
    }
    if (line[0] == ':') {
        return 0;
    }

    const char *colon = memchr(line, ':', len);
    size_t name_len = colon ? (size_t)(colon - line) : len;
    const char *value = colon ? colon + 1 : line + len;
    size_t value_len = colon ? len - name_len - 1 : 0;
    if (value_len > 0 && value[0] == ' ') {
        value++;
        value_len--;
    }

    if (name_len == 5 && strncmp(line, "event", 5) == 0) {
        char *name = strndup(value, value_len);
        if (!name) {
            return -1;
        }
        free(parser->event);
        parser->event = name;
    } else if (name_len == 4 && strncmp(line, "data", 4) == 0) {
        return append_data_line(parser, value, value_len);
    }
    return 0;
}

static int append_line_byte(McpSseParser *parser, char c) {
    if (parser->line_len + 1 > SSE_MAX_BYTES) {
        return -1;
    }
    if (parser->line_len + 1 > parser->line_cap) {
        size_t cap = parser->line_cap ? parser->line_cap * 2 : 256;
        char *grown = realloc(parser->line, cap);
        if (!grown) {
            return -1;
        }
        parser->line = grown;
        parser->line_cap = cap;
    }
    parser->line[parser->line_len++] = c;
    return 0;
}

int mcp_sse_parser_feed(McpSseParser *parser, const char *chunk, size_t len,
                        McpSseEventFn on_event, void *user_data) {
    if (!parser || (!chunk && len > 0)) {
        return -1;
    }

    for (size_t i = 0; i < len; i++) {
        char c = chunk[i];

        if (parser->last_was_cr) {
            parser->last_was_cr = 0;
            if (c == '\n') {
                continue;
            }
        }

        if (c == '\r' || c == '\n') {
            parser->last_was_cr = (c == '\r');
            if (process_line(parser, parser->line, parser->line_len, on_event, user_data) != 0) {
                return -1;
            }
            parser->line_len = 0;
        } else if (append_line_byte(parser, c) != 0) {
            return -1;
        }
    }
    return 0;
}

int mcp_sse_parser_finish(McpSseParser *parser, McpSseEventFn on_event, void *user_data) {
    if (!parser) {
        return -1;
    }
    if (parser->line_len > 0) {
        if (process_line(parser, parser->line, parser->line_len, on_event, user_data) != 0) {
            return -1;
        }
        parser->line_len = 0;
    }
    dispatch_event(parser, on_event, user_data);
    return 0;
}

typedef struct {
    double id;
    char *found;
} FindResponseCtx;

static void find_response_cb(const char *event, const char *data, void *user_data) {
    (void)event;
    FindResponseCtx *ctx = user_data;
    if (ctx->found) {
        return;
    }

    cJSON *json = cJSON_Parse(data);
    if (!json) {
        return;
    }
    cJSON *id = cJSON_GetObjectItem(json, "id");
    int is_response = cJSON_GetObjectItem(json, "result") || cJSON_GetObjectItem(json, "error");
    if (is_response && cJSON_IsNumber(id) && id->valuedouble == ctx->id) {
        ctx->found = strdup(data);
    }
    cJSON_Delete(json);
}

char *mcp_sse_find_response(const char *body, size_t len, double id) {
    if (!body) {
        return NULL;
    }

    McpSseParser parser;
    mcp_sse_parser_init(&parser);
    FindResponseCtx ctx = { .id = id, .found = NULL };

    if (mcp_sse_parser_feed(&parser, body, len, find_response_cb, &ctx) != 0 ||
        mcp_sse_parser_finish(&parser, find_response_cb, &ctx) != 0) {
        LOG_ERROR("SSE parser: allocation failure");
    }
    mcp_sse_parser_free(&parser);
    return ctx.found;
}
