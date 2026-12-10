#ifndef MCP_CLIENT_H
#define MCP_CLIENT_H

#include <pthread.h>
#include <stddef.h>
#include "tools/tools_system.h"
#include "util/ptrarray.h"
#include "util/darray.h"

#include <cJSON.h>

/* Forward declaration for transport */
typedef struct MCPTransport MCPTransport;
struct McpSignIn;

typedef enum {
    MCP_SERVER_STDIO,
    MCP_SERVER_SSE,
    MCP_SERVER_HTTP
} MCPServerType;

typedef struct {
    char* key;
    char* value;
} KeyValue;

DARRAY_DECLARE(KeyValueArray, KeyValue)

typedef struct MCPServerConfig {
    char* name;
    MCPServerType type;
    char* command;               // stdio only
    char* url;                   // SSE/HTTP only
    StringArray args;            // stdio only
    KeyValueArray env_vars;      // stdio only
    KeyValueArray headers;       // SSE/HTTP only
    int enabled;                 /* 0: never started; skip_reason says why */
    char* source;                /* File the entry came from; NULL for programmatic configs */
    char* skip_reason;           /* Set when enabled is 0 */
    char* oauth_client_id;       /* HTTP/SSE: pre-registered OAuth client; NULL means dynamic registration */
    char* oauth_client_secret;   /* HTTP/SSE: secret of that client; NULL for a public client */
    char* oauth_scope;           /* HTTP/SSE: scope to request instead of the server's own advice */
} MCPServerConfig;

DARRAY_DECLARE(MCPServerConfigArray, MCPServerConfig)

/* Protocol versions the client speaks: the modern per-request-metadata era and
 * the newest legacy (initialize handshake) revision it offers. */
#define MCP_PROTOCOL_VERSION_MODERN "2026-07-28"
#define MCP_PROTOCOL_VERSION_LEGACY "2025-11-25"

typedef enum {
    MCP_ERA_UNKNOWN,   /* not negotiated yet */
    MCP_ERA_MODERN,    /* _meta on every request, no handshake */
    MCP_ERA_LEGACY     /* initialize handshake, no _meta */
} MCPProtocolEra;

typedef enum {
    MCP_STATUS_CONNECTING,   /* not settled yet (the zero value) */
    MCP_STATUS_CONNECTED,
    MCP_STATUS_NEEDS_AUTH,   /* the server answered 401/403 */
    MCP_STATUS_FAILED,
    MCP_STATUS_SKIPPED       /* never started, e.g. an untrusted project */
} MCPServerStatus;

typedef struct MCPServerState {
    MCPServerConfig* config;     /* Borrowed from MCPClientConfig; not owned */
    MCPTransport* transport;     /* Transport abstraction for communication */
    MCPProtocolEra era;          /* Resolved once by mcp_negotiate_protocol() */
    char protocol_version[16];   /* Version in use for this connection */
    char connect_error[256];     /* Why the connect attempt failed or was skipped; empty otherwise */
    char auth_scope[256];        /* Scope the server demanded in its last 401/403; survives a reset */
    int initialized;
    MCPServerStatus status;      /* Guarded by MCPClient.lock; the other fields are written only
                                  * by the connecting thread and read once status has settled */
    int tools_registered;        /* Guarded by MCPClient.lock */
    const int* cancel;           /* The client's cancel flag, handed to the transport */
    ToolFunctionArray tools;
    pthread_mutex_t request_mutex; /* Serializes concurrent tool calls to this server */
} MCPServerState;

DARRAY_DECLARE(MCPServerStateArray, MCPServerState)

typedef struct {
    MCPServerConfigArray servers;
    char* config_path;
} MCPClientConfig;

typedef struct MCPClient MCPClient;

/* Called once, on the thread that settled the last server. */
typedef void (*MCPSettledFn)(MCPClient* client, void* ctx);

/* `servers` has one entry per configured server, in config order, from the first
 * connect call on; the array never moves afterwards. Threads started by
 * mcp_client_start_connect() touch only their own entry and the fields guarded
 * by `lock`. */
struct MCPClient {
    MCPClientConfig config;
    MCPServerStateArray servers;
    int initialized;
    pthread_mutex_t lock;
    size_t pending;              /* Servers not settled yet; guarded by lock */
    MCPSettledFn on_settled;
    void* on_settled_ctx;
    pthread_t* threads;          /* One per server; joined by mcp_client_disconnect_servers() */
    void* jobs;                  /* Per-thread arguments; freed with the threads */
    size_t thread_count;
    int prepared;
    int cancel;                  /* Set (atomically) to abort connects in flight before they are joined */
    int sign_in_available;       /* 1 when a user can answer a sign-in prompt (interactive session); decides the wording of needs-sign-in reasons */
    struct McpSignIn* signin;    /* The sign-in in progress or last finished; freed by mcp_client_cleanup() */
    pthread_t action_thread;     /* The last mcp_client_start_action() job; joined by mcp_client_cleanup() */
    int action_started;
};

typedef struct {
    int connecting, connected, needs_auth, failed, skipped;
} MCPStatusCounts;

/* A copy of one server's status, safe to hold while connects continue. */
typedef struct {
    char name[128];
    char source[256];            /* Config file the server came from; may be empty */
    MCPServerStatus status;
    char reason[256];            /* Why it failed, needs sign-in or was skipped; empty otherwise */
    char auth_scope[256];        /* Scope the server asked for when it refused; empty otherwise */
    char log_path[512];          /* stderr log of a stdio server; empty for HTTP/SSE */
    size_t tool_count;
} MCPServerInfo;

int mcp_client_init(MCPClient* client);
int mcp_client_load_config(MCPClient* client, const char* config_path);
/* Connects every server in turn and fetches its tools. Never prints; outcomes are in
 * the per-server status. Returns 0, or -1 on invalid arguments. */
int mcp_client_connect_servers(MCPClient* client);

/* Same work on one thread per server, returning at once. `on_settled`, if set, runs
 * on the last thread to finish, after every server has a final status. */
int mcp_client_start_connect(MCPClient* client, MCPSettledFn on_settled, void* ctx);

/* Servers by status, and a copy of each (malloc'd array; caller frees with free()).
 * Both are safe to call while connects run. */
MCPStatusCounts mcp_client_counts(MCPClient* client);
MCPServerInfo* mcp_client_snapshot(MCPClient* client, size_t* count);
const char* mcp_status_label(MCPServerStatus status);

/* "MCP: 3 connected, 4 need sign-in, 1 failed" with zero counts omitted, plus
 * " — /mcp for details" when `hint` is set. Writes "" and returns 0 when there are
 * no servers; returns 1 otherwise. */
int mcp_format_summary(const MCPStatusCounts* counts, int hint, char* out, size_t out_size);

/* $SCAFFOLD_HOME/logs/mcp-<name>.log with unsafe characters in the name replaced by '_'.
 * Returns 0, or -1 when the home directory is unknown or `out` is too small. */
int mcp_server_log_path(const char* name, char* out, size_t out_size);
int mcp_client_disconnect_servers(MCPClient* client);

/* Disconnects server `name` and connects it again, publishing its new status; tools of a
 * server that comes up are registered by the next mcp_client_register_tools(). Blocks for
 * the connect. Returns 0, or -1 when the server is unknown or still connecting. */
int mcp_client_reconnect_server(MCPClient* client, const char* name);

/* Runs fn(arg) on a thread that mcp_client_cleanup() waits for (after aborting connects), for
 * work that reconnects servers and must not block the UI. Waits for the previous job first.
 * Returns 0, or -1 when the thread cannot start. */
int mcp_client_start_action(MCPClient* client, void (*fn)(void*), void* arg);

/* Deletes the stored sign-in of server `name` and reconnects it, which leaves it needing
 * sign-in. Returns what the reconnect returns. */
int mcp_client_sign_out(MCPClient* client, const char* name);

/* Registers the tools of every connected server not registered yet; call it again
 * to pick up servers that connected since. Must be called by the one thread that
 * reads `registry`, and not while another thread is reading it.
 * Tools are registered with a "mcp_<server>_<tool>" naming convention to avoid collisions. */
int mcp_client_register_tools(MCPClient* client, ToolRegistry* registry);

/* Routes the call to the correct server by parsing the "mcp_<server>_<tool>" prefix. */
int mcp_client_execute_tool(MCPClient* client, const ToolCall* tool_call, ToolResult* result);

int mcp_connect_server(MCPServerState* server);
int mcp_disconnect_server(MCPServerState* server);

/* Caller must free *response. */
int mcp_send_request(MCPServerState* server, const char* method, const char* params, char** response);

/* Caller must free *tools. */
int mcp_parse_tools(const char* response, ToolFunction** tools, int* tool_count);

/* Parses a JSON file; NULL when it is missing, empty or malformed. Caller must cJSON_Delete. */
cJSON* mcp_client_read_json_file(const char* path);

/* Builds a server config from each entry of an mcpServers object and adds it,
 * replacing any server of the same name entirely. `source` is recorded on each server.
 * Returns the number of servers added, or -1 on invalid arguments. */
int mcp_client_add_servers_json(MCPClient* client, const cJSON* servers, const char* source);

/* Adds `config`, taking ownership; an existing server of the same name is replaced. */
int mcp_client_upsert_server_config(MCPClient* client, MCPServerConfig config);

/* Expands ${VAR} and ${VAR:-default} syntax. Caller must free the result. */
char* mcp_expand_env_vars(const char* input);

void mcp_client_cleanup(MCPClient* client);
void mcp_cleanup_server_config(MCPServerConfig* config);
void mcp_cleanup_server_state(MCPServerState* server);

#endif // MCP_CLIENT_H
