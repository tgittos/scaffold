/*
 * mcp_transport.h - MCP Transport Abstraction
 *
 * Provides a strategy pattern for MCP server communication.
 * Each transport type (STDIO, HTTP, SSE) implements this interface.
 */

#ifndef MCP_TRANSPORT_H
#define MCP_TRANSPORT_H

#include "mcp_client.h"
#include <sys/types.h>  /* for pid_t */

/*
 * Forward declaration for transport structure.
 */
typedef struct MCPTransport MCPTransport;

/*
 * Transport vtable - defines operations for each transport type.
 */
typedef struct MCPTransportOps {
    /*
     * Connect to the server. For STDIO, this forks the process.
     * For HTTP, this is a no-op (connection is per-request).
     *
     * Returns: 0 on success, -1 on error.
     */
    int (*connect)(MCPTransport *transport, const MCPServerConfig *config);

    /*
     * Disconnect from the server. For STDIO, this terminates the process.
     * For HTTP, this is a no-op.
     *
     * Returns: 0 on success, -1 on error.
     */
    int (*disconnect)(MCPTransport *transport);

    /*
     * Send a request and receive its response.
     *
     * Parameters:
     *   transport - The transport instance
     *   request   - Single-line JSON-RPC message. A message without an "id" is
     *               a notification: it is sent, *response is set to NULL and
     *               the call returns 0.
     *   response  - Output parameter for response (caller must free)
     *
     * HTTP failures that carry no JSON-RPC body come back as synthesized
     * JSON-RPC error responses (MCP_RPC_AUTH_REQUIRED for 401/403,
     * MCP_RPC_HTTP_ERROR otherwise) with return 0.
     *
     * Returns: 0 on success, -1 on error.
     */
    int (*send_request)(MCPTransport *transport, const char *request, char **response);

    /*
     * Switch an HTTP transport to the deprecated HTTP+SSE transport: GET the
     * server URL, read the "endpoint" event, and take responses from the
     * event stream. NULL for transports without that mode.
     *
     * Returns: 0 on success, -1 on error.
     */
    int (*open_legacy_sse)(MCPTransport *transport);

    /*
     * Non-blocking liveness check. For STDIO, reports whether the child process
     * is still running (a process found exited is reaped). A process whose
     * stdout has reached EOF counts as not alive. NULL means the
     * transport has no process of its own and is always alive.
     *
     * Returns: 1 if alive, 0 if not.
     */
    int (*is_alive)(MCPTransport *transport);

    /*
     * Free resources associated with the transport.
     */
    void (*destroy)(MCPTransport *transport);
} MCPTransportOps;

/*
 * Transport instance - contains vtable and transport-specific state.
 */
struct MCPTransport {
    const MCPTransportOps *ops;
    const MCPServerConfig *config;  /* Borrowed, not owned */
    void *data;                     /* Transport-specific state */
    int connected;
    char protocol_version[16];      /* Sent as MCP-Protocol-Version when non-empty */
    const int *cancel;              /* Owner-set flag; once non-zero, requests fail at once. NULL: never cancelled */
    /* Bearer token source for HTTP requests; NULL for none. With `force`, the token is
     * refreshed even if it has not expired. Returns 0 when a token was written, 1 when no
     * sign-in is stored for the server (the transport then stops asking), -1 on failure. */
    int (*auth_token)(const MCPServerConfig *config, int force, char *out, size_t out_size);
    char auth_scope[256];           /* scope named by the last 401/403 challenge; empty when none */
};

static inline int mcp_transport_cancelled(const MCPTransport *transport) {
    return transport && transport->cancel && __atomic_load_n(transport->cancel, __ATOMIC_ACQUIRE);
}

/* JSON-RPC error codes synthesized by transports for HTTP-level failures. */
#define MCP_RPC_AUTH_REQUIRED (-32001)
#define MCP_RPC_HTTP_ERROR    (-32003)

/* Fields of an outgoing JSON-RPC message that transports need. */
typedef struct {
    int has_id;
    double id;
    char method[96];
    char name[256];     /* params.name, or params.uri for resources/read */
} McpRequestInfo;

/* Returns 0 if `request` parses as a JSON object, -1 otherwise. */
int mcp_request_info_parse(const char *request, McpRequestInfo *info);

/* Builds a JSON-RPC error response string. Caller must free. */
char *mcp_make_error_response(int code, const char *message, long http_status);

/*
 * STDIO transport-specific data.
 * Shared definition to ensure consistent struct layout.
 */
typedef struct {
    pid_t process_id;
    int stdin_fd;
    int stdout_fd;
    char *read_buf;       /* Bytes read past the last complete line */
    size_t read_len;
    size_t read_cap;
    int eof;              /* stdout reached EOF or failed to read */
} StdioTransportData;

/*
 * HTTP transport-specific data.
 */
typedef struct McpSseStream McpSseStream;

typedef struct {
    char **headers;       /* Cached headers array (config headers) */
    size_t header_count;
    char *session_id;     /* Mcp-Session-Id issued by a legacy Streamable HTTP server */
    char *post_url;       /* HTTP+SSE message endpoint; NULL outside that mode */
    McpSseStream *stream; /* HTTP+SSE event stream; NULL outside that mode */
    int no_oauth;         /* auth_token reported no stored sign-in; not asked again */
} HttpTransportData;

/*
 * Create a transport for the given server type.
 *
 * Parameters:
 *   type - MCP_SERVER_STDIO, MCP_SERVER_HTTP, or MCP_SERVER_SSE
 *
 * Returns: New transport instance, or NULL on error. Caller must free with destroy().
 */
MCPTransport *mcp_transport_create(MCPServerType type);

/*
 * STDIO transport - communicates via child process stdin/stdout.
 */
extern const MCPTransportOps mcp_transport_stdio_ops;

/*
 * HTTP transport - communicates via HTTP POST requests.
 */
extern const MCPTransportOps mcp_transport_http_ops;

#endif /* MCP_TRANSPORT_H */
