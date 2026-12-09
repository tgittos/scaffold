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
    int enabled;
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

typedef struct MCPServerState {
    MCPServerConfig* config;     /* Borrowed from MCPClientConfig; not owned */
    MCPTransport* transport;     /* Transport abstraction for communication */
    MCPProtocolEra era;          /* Resolved once by mcp_negotiate_protocol() */
    char protocol_version[16];   /* Version in use for this connection */
    char connect_error[256];     /* Why the last connect attempt failed; empty otherwise */
    int initialized;
    ToolFunctionArray tools;
    pthread_mutex_t request_mutex; /* Serializes concurrent tool calls to this server */
} MCPServerState;

DARRAY_DECLARE(MCPServerStateArray, MCPServerState)

typedef struct {
    MCPServerConfigArray servers;
    char* config_path;
} MCPClientConfig;

typedef struct {
    MCPClientConfig config;
    MCPServerStateArray servers;
    int initialized;
} MCPClient;

int mcp_client_init(MCPClient* client);
int mcp_client_load_config(MCPClient* client, const char* config_path);
int mcp_client_connect_servers(MCPClient* client);
int mcp_client_disconnect_servers(MCPClient* client);

/* Tools are registered with a "mcp_<server>_<tool>" naming convention to avoid collisions. */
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
 * replacing any server of the same name entirely. `source` is only logged.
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
