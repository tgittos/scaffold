#ifndef MOCK_MCP_HTTP_SERVER_H
#define MOCK_MCP_HTTP_SERVER_H

/* Local MCP server speaking one protocol era over HTTP, for transport tests. */
typedef enum {
    MOCK_MCP_MODERN,            /* server/discover answers; tools/list replies as an event stream */
    MOCK_MCP_LEGACY_STREAMABLE, /* initialize + Mcp-Session-Id */
    MOCK_MCP_LEGACY_SSE,        /* POST on the base URL is 405; GET /sse opens the HTTP+SSE stream */
    MOCK_MCP_AUTH,              /* every request is 401 */
    MOCK_MCP_OAUTH              /* modern MCP at /mcp behind a Bearer token, plus its own OAuth server (see below) */
} MockMcpMode;

int mock_mcp_http_start(MockMcpMode mode);   /* returns the listening port, or -1 */
void mock_mcp_http_set_mode(MockMcpMode mode);
void mock_mcp_http_stop(void);

/* Headers and body of the most recent POST whose body contains `needle`, or NULL. */
const char *mock_mcp_http_last_headers(const char *needle);
const char *mock_mcp_http_last_body(const char *needle);
void mock_mcp_http_clear_captures(void);

/* MOCK_MCP_OAUTH: /mcp answers 401 (with a resource_metadata challenge) unless the Bearer token is
 * the valid one; the .well-known paths serve protected-resource and authorization-server metadata with
 * the server itself as issuer; POST /register returns client "dcr-client"; POST /token returns
 * "access-1"/"refresh-1" for a code and "access-2"/"refresh-2" for refresh token "refresh-1"
 * (invalid_grant otherwise, or always when refresh is disabled). */
void mock_mcp_oauth_set_valid_token(const char *token);
void mock_mcp_oauth_set_refresh_enabled(int enabled);
void mock_mcp_oauth_set_forbidden(int on);   /* a valid token gets 403 insufficient_scope, scope "mcp.write" */
int mock_mcp_oauth_hits(const char *path);   /* requests seen for a path since start */

#endif
