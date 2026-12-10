/*
 * mcp_sse_parser.h - Server-Sent Events parser for MCP HTTP transports
 */

#ifndef MCP_SSE_PARSER_H
#define MCP_SSE_PARSER_H

#include <stddef.h>

/* Called once per dispatched event. `event` is "message" when the stream gave
 * no event name. Both strings are valid only for the duration of the call. */
typedef void (*McpSseEventFn)(const char *event, const char *data, void *user_data);

typedef struct {
    char *line;         /* partial trailing line carried between feeds */
    size_t line_len;
    size_t line_cap;
    char *event;        /* event name of the event being assembled */
    char *data;         /* data lines of the event being assembled, '\n'-joined */
    size_t data_len;
    int has_data;
    int last_was_cr;    /* previous chunk ended in '\r'; swallow a following '\n' */
} McpSseParser;

void mcp_sse_parser_init(McpSseParser *parser);

/* Feeds stream bytes; dispatches every event completed by a blank line.
 * Returns 0 on success, -1 on allocation failure. */
int mcp_sse_parser_feed(McpSseParser *parser, const char *chunk, size_t len,
                        McpSseEventFn on_event, void *user_data);

/* Dispatches a final event the stream ended without terminating. */
int mcp_sse_parser_finish(McpSseParser *parser, McpSseEventFn on_event, void *user_data);

void mcp_sse_parser_free(McpSseParser *parser);

/* Scans a complete text/event-stream body for the JSON-RPC response (result or
 * error) whose id equals `id`; other events (progress, logging) are skipped.
 * Returns a malloc'd copy of the event data, or NULL when none matches. */
char *mcp_sse_find_response(const char *body, size_t len, double id);

#endif /* MCP_SSE_PARSER_H */
