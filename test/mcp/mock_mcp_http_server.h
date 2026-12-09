#ifndef MOCK_MCP_HTTP_SERVER_H
#define MOCK_MCP_HTTP_SERVER_H

/* Local MCP server speaking one protocol era over HTTP, for transport tests. */
typedef enum {
    MOCK_MCP_MODERN,            /* server/discover answers; tools/list replies as an event stream */
    MOCK_MCP_LEGACY_STREAMABLE, /* initialize + Mcp-Session-Id */
    MOCK_MCP_LEGACY_SSE,        /* POST on the base URL is 405; GET /sse opens the HTTP+SSE stream */
    MOCK_MCP_AUTH               /* every request is 401 */
} MockMcpMode;

int mock_mcp_http_start(MockMcpMode mode);   /* returns the listening port, or -1 */
void mock_mcp_http_set_mode(MockMcpMode mode);
void mock_mcp_http_stop(void);

/* Headers and body of the most recent POST whose body contains `needle`, or NULL. */
const char *mock_mcp_http_last_headers(const char *needle);
const char *mock_mcp_http_last_body(const char *needle);
void mock_mcp_http_clear_captures(void);

#endif
