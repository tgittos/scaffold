#define LOG_MODULE     LOG_MOD_MCP
#define LOG_MODULE_STR "mcp"
#include "../util/log.h"
#include "mcp_client.h"
#include "mcp_discover.h"
#include "mcp_oauth.h"
#include "mcp_signin.h"
#include "mcp_transport.h"
#include "build/version.h"
#include <cJSON.h>
#include "../util/app_home.h"
#include "../ui/tui/app/ui.h"
#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

DARRAY_DEFINE(KeyValueArray, KeyValue)
DARRAY_DEFINE(MCPServerConfigArray, MCPServerConfig)
DARRAY_DEFINE(MCPServerStateArray, MCPServerState)

static atomic_int g_request_id = 1;

/* Caller transfers ownership of key and value; freed on failure */
static int keyvalue_array_add(KeyValueArray* arr, char* key, char* value) {
    if (!arr || !key || !value) {
        free(key);
        free(value);
        return -1;
    }

    KeyValue kv = { .key = key, .value = value };
    if (KeyValueArray_push(arr, kv) != 0) {
        free(key);
        free(value);
        return -1;
    }
    return 0;
}

static void keyvalue_array_cleanup(KeyValueArray* arr) {
    if (!arr) return;
    for (size_t i = 0; i < arr->count; i++) {
        free(arr->data[i].key);
        free(arr->data[i].value);
    }
    KeyValueArray_destroy(arr);
}

static void parse_json_to_keyvalue_array(cJSON* obj, KeyValueArray* arr) {
    if (!obj || !cJSON_IsObject(obj) || !arr) return;
    cJSON* entry = NULL;
    cJSON_ArrayForEach(entry, obj) {
        if (cJSON_IsString(entry)) {
            char* key = strdup(entry->string);
            char* value = mcp_expand_env_vars(cJSON_GetStringValue(entry));
            keyvalue_array_add(arr, key, value);
        }
    }
}

static void free_tool_function(ToolFunction* tool) {
    if (!tool) return;
    free(tool->name);
    free(tool->description);
    for (int i = 0; i < tool->parameter_count; i++) {
        free(tool->parameters[i].name);
        free(tool->parameters[i].type);
        free(tool->parameters[i].description);
    }
    free(tool->parameters);
}

int mcp_client_init(MCPClient* client) {
    if (!client) {
        LOG_ERROR("MCP client is NULL");
        return -1;
    }

    memset(client, 0, sizeof(MCPClient));

    if (MCPServerConfigArray_init(&client->config.servers) != 0) {
        LOG_ERROR("Failed to initialize server config array");
        return -1;
    }

    if (MCPServerStateArray_init(&client->servers) != 0) {
        LOG_ERROR("Failed to initialize server state array");
        MCPServerConfigArray_destroy(&client->config.servers);
        return -1;
    }

    if (pthread_mutex_init(&client->lock, NULL) != 0) {
        MCPServerStateArray_destroy(&client->servers);
        MCPServerConfigArray_destroy(&client->config.servers);
        return -1;
    }

    client->initialized = 1;

    LOG_INFO("MCP client initialized");
    return 0;
}

char* mcp_expand_env_vars(const char* input) {
    if (!input) {
        return NULL;
    }

    size_t input_len = strlen(input);
    size_t output_size = input_len * 2 + 1;
    char* output = malloc(output_size);
    if (!output) {
        return NULL;
    }

    size_t output_pos = 0;
    size_t i = 0;

    while (i < input_len) {
        if (input[i] == '$' && i + 1 < input_len && input[i + 1] == '{') {
            size_t var_start = i + 2;
            size_t var_end = var_start;
            int brace_count = 1;

            while (var_end < input_len && brace_count > 0) {
                if (input[var_end] == '{') {
                    brace_count++;
                } else if (input[var_end] == '}') {
                    brace_count--;
                }
                var_end++;
            }

            if (brace_count == 0) {
                size_t var_len = var_end - var_start - 1;
                char* var_expr = malloc(var_len + 1);
                if (!var_expr) {
                    free(output);
                    return NULL;
                }
                strncpy(var_expr, input + var_start, var_len);
                var_expr[var_len] = '\0';

                char* default_sep = strstr(var_expr, ":-");
                char* var_name = var_expr;
                char* default_value = NULL;

                if (default_sep) {
                    *default_sep = '\0';
                    default_value = default_sep + 2;
                }

                const char* env_value = getenv(var_name);
                const char* replacement = env_value ? env_value : (default_value ? default_value : "");

                size_t replacement_len = strlen(replacement);

                while (output_pos + replacement_len >= output_size) {
                    output_size *= 2;
                    char* new_output = realloc(output, output_size);
                    if (!new_output) {
                        free(output);
                        free(var_expr);
                        return NULL;
                    }
                    output = new_output;
                }

                strcpy(output + output_pos, replacement);
                output_pos += replacement_len;

                free(var_expr);
                i = var_end;
            } else {
                output[output_pos++] = input[i++];
            }
        } else {
            if (output_pos >= output_size - 1) {
                output_size *= 2;
                char* new_output = realloc(output, output_size);
                if (!new_output) {
                    free(output);
                    return NULL;
                }
                output = new_output;
            }
            output[output_pos++] = input[i++];
        }
    }

    output[output_pos] = '\0';
    return output;
}

cJSON* mcp_client_read_json_file(const char* path) {
    if (!path) {
        return NULL;
    }

    FILE* file = fopen(path, "r");
    if (!file) {
        return NULL;
    }

    fseek(file, 0, SEEK_END);
    long file_size = ftell(file);
    fseek(file, 0, SEEK_SET);

    if (file_size <= 0) {
        fclose(file);
        LOG_WARN("MCP config file is empty: %s", path);
        return NULL;
    }

    char* text = malloc((size_t)file_size + 1);
    if (!text) {
        fclose(file);
        return NULL;
    }

    size_t read_size = fread(text, 1, (size_t)file_size, file);
    fclose(file);
    text[read_size] = '\0';

    cJSON* root = cJSON_Parse(text);
    free(text);
    if (!root) {
        LOG_WARN("Failed to parse MCP config JSON: %s", path);
    }
    return root;
}

/* Fills `config` from one mcpServers entry. `type` is optional: a command means
 * stdio, a url means Streamable HTTP, and "sse" selects the deprecated HTTP+SSE
 * transport. Returns 0 on success, -1 if the entry names no usable server. */
static int parse_server_config(const cJSON* server_item, MCPServerConfig* config) {
    memset(config, 0, sizeof(*config));

    if (StringArray_init(&config->args, free) != 0 ||
        KeyValueArray_init(&config->env_vars) != 0 ||
        KeyValueArray_init(&config->headers) != 0) {
        LOG_ERROR("Failed to initialize arrays for server config");
        mcp_cleanup_server_config(config);
        return -1;
    }

    config->name = strdup(server_item->string);
    if (!config->name) {
        mcp_cleanup_server_config(config);
        return -1;
    }

    const cJSON* command_item = cJSON_GetObjectItem(server_item, "command");
    if (cJSON_IsString(command_item)) {
        config->command = mcp_expand_env_vars(cJSON_GetStringValue(command_item));
    }

    const cJSON* url_item = cJSON_GetObjectItem(server_item, "url");
    if (cJSON_IsString(url_item)) {
        config->url = mcp_expand_env_vars(cJSON_GetStringValue(url_item));
    }

    const cJSON* type_item = cJSON_GetObjectItem(server_item, "type");
    if (cJSON_IsString(type_item)) {
        const char* type_str = cJSON_GetStringValue(type_item);
        if (strcmp(type_str, "stdio") == 0) {
            config->type = MCP_SERVER_STDIO;
        } else if (strcmp(type_str, "sse") == 0) {
            config->type = MCP_SERVER_SSE;
        } else if (strcmp(type_str, "http") == 0 || strcmp(type_str, "streamable-http") == 0) {
            config->type = MCP_SERVER_HTTP;
        } else {
            LOG_WARN("Unknown server type '%s' for server %s", type_str, config->name);
            mcp_cleanup_server_config(config);
            return -1;
        }
    } else if (config->command) {
        config->type = MCP_SERVER_STDIO;
    } else if (config->url) {
        config->type = MCP_SERVER_HTTP;
    } else {
        LOG_WARN("Server %s has neither command nor url", config->name);
        mcp_cleanup_server_config(config);
        return -1;
    }

    const cJSON* args_item = cJSON_GetObjectItem(server_item, "args");
    if (cJSON_IsArray(args_item)) {
        const cJSON* arg_item = NULL;
        cJSON_ArrayForEach(arg_item, args_item) {
            if (cJSON_IsString(arg_item)) {
                char* expanded = mcp_expand_env_vars(cJSON_GetStringValue(arg_item));
                if (expanded && StringArray_push(&config->args, expanded) != 0) {
                    free(expanded);
                }
            }
        }
    }

    parse_json_to_keyvalue_array(cJSON_GetObjectItem(server_item, "env"), &config->env_vars);
    parse_json_to_keyvalue_array(cJSON_GetObjectItem(server_item, "headers"), &config->headers);

    const cJSON* oauth = cJSON_GetObjectItem(server_item, "oauth");
    if (cJSON_IsObject(oauth)) {
        const cJSON* id = cJSON_GetObjectItem(oauth, "clientId");
        const cJSON* secret = cJSON_GetObjectItem(oauth, "clientSecret");
        const cJSON* scope = cJSON_GetObjectItem(oauth, "scope");
        if (cJSON_IsString(id) && id->valuestring[0]) config->oauth_client_id = mcp_expand_env_vars(id->valuestring);
        if (cJSON_IsString(secret) && secret->valuestring[0]) config->oauth_client_secret = mcp_expand_env_vars(secret->valuestring);
        if (cJSON_IsString(scope) && scope->valuestring[0]) config->oauth_scope = strdup(scope->valuestring);
    }

    config->enabled = 1;
    return 0;
}

int mcp_client_upsert_server_config(MCPClient* client, MCPServerConfig config) {
    if (!client || !config.name) {
        return -1;
    }

    for (size_t i = 0; i < client->config.servers.count; i++) {
        if (strcmp(client->config.servers.data[i].name, config.name) == 0) {
            mcp_cleanup_server_config(&client->config.servers.data[i]);
            client->config.servers.data[i] = config;
            return 0;
        }
    }
    return MCPServerConfigArray_push(&client->config.servers, config);
}

int mcp_client_add_servers_json(MCPClient* client, const cJSON* servers, const char* source) {
    if (!client || !cJSON_IsObject(servers)) {
        return -1;
    }

    int added = 0;
    const cJSON* server_item = NULL;
    cJSON_ArrayForEach(server_item, servers) {
        MCPServerConfig config;
        if (!cJSON_IsObject(server_item) || parse_server_config(server_item, &config) != 0) {
            continue;
        }

        const char* type_name = config.type == MCP_SERVER_STDIO ? "stdio" :
                                config.type == MCP_SERVER_SSE ? "sse" : "http";
        char* name_copy = strdup(config.name);
        config.source = source ? strdup(source) : NULL;
        if (mcp_client_upsert_server_config(client, config) != 0) {
            LOG_ERROR("Failed to add server config %s", name_copy ? name_copy : "");
            mcp_cleanup_server_config(&config);
        } else {
            LOG_INFO("Configured MCP server: %s (type: %s, from %s)",
                     name_copy ? name_copy : "", type_name, source ? source : "unknown");
            added++;
        }
        free(name_copy);
    }
    return added;
}

int mcp_client_load_config(MCPClient* client, const char* config_path) {
    if (!client || !config_path) {
        LOG_ERROR("Invalid parameters for MCP config loading");
        return -1;
    }

    cJSON* root = mcp_client_read_json_file(config_path);
    if (!root) {
        LOG_ERROR("Failed to read MCP config file: %s", config_path);
        return -1;
    }

    cJSON* mcp_servers = cJSON_GetObjectItem(root, "mcpServers");
    if (!cJSON_IsObject(mcp_servers)) {
        cJSON_Delete(root);
        LOG_ERROR("No mcpServers object found in config");
        return -1;
    }

    mcp_client_add_servers_json(client, mcp_servers, config_path);
    cJSON_Delete(root);

    free(client->config.config_path);
    client->config.config_path = strdup(config_path);

    LOG_INFO("Loaded %zu MCP servers from config", client->config.servers.count);
    return 0;
}

int mcp_connect_server(MCPServerState* server) {
    if (!server || !server->config || !server->config->enabled) {
        LOG_ERROR("Invalid server or server disabled");
        return -1;
    }

    LOG_INFO("Connecting to MCP server: %s", server->config->name);

    server->transport = mcp_transport_create(server->config->type);
    if (!server->transport) {
        LOG_ERROR("Failed to create transport for MCP server %s", server->config->name);
        return -1;
    }

    server->transport->cancel = server->cancel;
    if (server->config->type != MCP_SERVER_STDIO) {
        server->transport->auth_token = mcp_oauth_access_token;
    }

    if (server->transport->ops->connect(server->transport, server->config) != 0) {
        LOG_ERROR("Failed to connect transport for MCP server %s", server->config->name);
        server->transport->ops->destroy(server->transport);
        server->transport = NULL;
        return -1;
    }

    if (pthread_mutex_init(&server->request_mutex, NULL) != 0) {
        LOG_ERROR("Failed to init request mutex for MCP server %s", server->config->name);
        server->transport->ops->destroy(server->transport);
        server->transport = NULL;
        return -1;
    }

    server->initialized = 1;

    if (mcp_negotiate_protocol(server) != 0) {
        LOG_ERROR("Protocol negotiation failed for MCP server %s: %s", server->config->name,
                  server->connect_error);
        return -1;
    }

    LOG_INFO("Connected to MCP server: %s", server->config->name);

    return 0;
}

int mcp_disconnect_server(MCPServerState* server) {
    if (!server || !server->initialized) {
        return 0;
    }

    LOG_INFO("Disconnecting MCP server: %s",
                 server->config ? server->config->name : "unknown");

    if (server->transport) {
        server->transport->ops->disconnect(server->transport);
    }

    /* Note: initialized stays true so cleanup can destroy the mutex.
     * Full teardown (initialized = 0, mutex destroy) is mcp_cleanup_server_state's job. */

    LOG_INFO("Disconnected MCP server: %s",
                 server->config ? server->config->name : "unknown");
    return 0;
}

/* The per-request envelope of the modern protocol era: version, client identity and
 * capabilities. No client feature is implemented yet, so no capability is declared. */
static cJSON* mcp_meta_build(const MCPServerState* server) {
    cJSON* meta = cJSON_CreateObject();
    cJSON* info = cJSON_CreateObject();
    if (!meta || !info) {
        cJSON_Delete(meta);
        cJSON_Delete(info);
        return NULL;
    }

    cJSON_AddStringToObject(meta, "io.modelcontextprotocol/protocolVersion",
                            server->protocol_version[0] ? server->protocol_version
                                                        : MCP_PROTOCOL_VERSION_MODERN);
    cJSON_AddStringToObject(info, "name", "scaffold");
    cJSON_AddStringToObject(info, "version", RALPH_VERSION);
    cJSON_AddItemToObject(meta, "io.modelcontextprotocol/clientInfo", info);
    cJSON_AddItemToObject(meta, "io.modelcontextprotocol/clientCapabilities", cJSON_CreateObject());
    return meta;
}

int mcp_send_request(MCPServerState* server, const char* method, const char* params, char** response) {
    if (!server || !server->initialized || !method || !response) {
        LOG_ERROR("Invalid parameters for MCP request");
        return -1;
    }

    if (!server->transport) {
        LOG_ERROR("No transport for MCP server %s",
                     server->config ? server->config->name : "unknown");
        return -1;
    }

    int is_notification = strncmp(method, "notifications/", 14) == 0;

    cJSON* request = cJSON_CreateObject();
    cJSON_AddStringToObject(request, "jsonrpc", "2.0");
    cJSON_AddStringToObject(request, "method", method);
    if (!is_notification) {
        cJSON_AddNumberToObject(request, "id", atomic_fetch_add(&g_request_id, 1));
    }

    cJSON* params_json = params ? cJSON_Parse(params) : NULL;
    if (params && !params_json) {
        LOG_ERROR("Failed to parse params JSON for method %s", method);
        cJSON_Delete(request);
        return -1;
    }

    if (server->era != MCP_ERA_LEGACY) {
        if (!params_json) {
            params_json = cJSON_CreateObject();
        }
        cJSON* meta = mcp_meta_build(server);
        if (!cJSON_IsObject(params_json) || !meta ||
            !cJSON_AddItemToObject(params_json, "_meta", meta)) {
            LOG_ERROR("Failed to attach _meta to %s", method);
            cJSON_Delete(meta);
            cJSON_Delete(params_json);
            cJSON_Delete(request);
            return -1;
        }
    }
    if (params_json) {
        cJSON_AddItemToObject(request, "params", params_json);
    }

    /* Line-delimited transports require a single-line message. */
    char* request_str = cJSON_PrintUnformatted(request);
    cJSON_Delete(request);

    if (!request_str) {
        LOG_ERROR("Failed to serialize JSON-RPC request");
        return -1;
    }

    LOG_DEBUG("Sending MCP request to %s: %s", server->config->name, method);

    int result = server->transport->ops->send_request(server->transport, request_str, response);
    free(request_str);

    if (result == 0) {
        LOG_DEBUG("Received MCP response from %s", server->config->name);
    }

    return result;
}

/* Asks the server for its tools and stores them in server->tools. */
static int fetch_tools(MCPServerState* server) {
    char* response = NULL;
    if (mcp_send_request(server, "tools/list", NULL, &response) != 0 || !response) {
        snprintf(server->connect_error, sizeof(server->connect_error), "tools/list failed");
        return -1;
    }

    ToolFunction* tools = NULL;
    int tool_count = 0;
    int rc = mcp_parse_tools(response, &tools, &tool_count);
    free(response);
    if (rc != 0) {
        snprintf(server->connect_error, sizeof(server->connect_error), "tools/list returned an invalid reply");
        return -1;
    }

    for (int i = 0; i < tool_count; i++) {
        if (ToolFunctionArray_push(&server->tools, tools[i]) != 0) {
            LOG_ERROR("Failed to add tool to array");
            free_tool_function(&tools[i]);
        }
    }
    free(tools);
    LOG_INFO("Server %s provides %zu tools", server->config->name, server->tools.count);
    return 0;
}

/* One entry per configured server, in config order. Runs once, before any thread
 * starts, so the array never moves while workers hold pointers into it. */
static int prepare_servers(MCPClient* client) {
    if (client->prepared) {
        return 0;
    }
    for (size_t i = 0; i < client->config.servers.count; i++) {
        MCPServerState state;
        memset(&state, 0, sizeof(state));
        state.config = &client->config.servers.data[i];
        state.cancel = &client->cancel;
        if (ToolFunctionArray_init(&state.tools) != 0 ||
            MCPServerStateArray_push(&client->servers, state) != 0) {
            ToolFunctionArray_destroy(&state.tools);
            return -1;
        }
    }
    client->pending = client->servers.count;
    client->prepared = 1;
    return 0;
}

/* The reason shown for a server that must be signed in to. A run without a user cannot
 * sign in, so it names the way to do it later. */
static void needs_sign_in_reason(const MCPClient* client, int more_scope, char* out, size_t out_size) {
    snprintf(out, out_size, "%s%s", more_scope ? "needs additional permissions" : "needs sign-in",
             client->sign_in_available ? "" : " (run scaffold and use /mcp)");
}

/* Connects server `index` and publishes its final status. Everything but the status
 * is written before the lock is taken, so a reader that sees a settled status under
 * the lock sees the rest of the entry too. */
static void connect_one(MCPClient* client, size_t index, int initial) {
    MCPServerState* server = &client->servers.data[index];
    MCPServerConfig* config = server->config;
    char reason[sizeof(server->connect_error)] = "";
    MCPServerStatus status = MCP_STATUS_CONNECTED;
    int reset = 0;
    char auth_scope[sizeof(server->auth_scope)] = "";

    if (!config->enabled || !config->name) {
        status = MCP_STATUS_SKIPPED;
        snprintf(reason, sizeof(reason), "%s", config->skip_reason ? config->skip_reason : "disabled");
    } else if (mcp_connect_server(server) != 0 || fetch_tools(server) != 0) {
        snprintf(reason, sizeof(reason), "%s", server->connect_error[0] ? server->connect_error : "connection failed");
        status = strstr(reason, "needs authorization") ? MCP_STATUS_NEEDS_AUTH : MCP_STATUS_FAILED;
        if (status == MCP_STATUS_NEEDS_AUTH) {
            if (server->transport) {
                snprintf(auth_scope, sizeof(auth_scope), "%s", server->transport->auth_scope);
            }
            needs_sign_in_reason(client, strstr(reason, "insufficient_scope") != NULL, reason, sizeof(reason));
        }
        LOG_ERROR("MCP server %s: %s", config->name, reason);
        reset = 1;
    }

    /* The entry is reset and its final status published in one critical section, so
     * a reader never sees it half-cleared. */
    pthread_mutex_lock(&client->lock);
    if (reset) {
        const int* cancel = server->cancel;
        mcp_cleanup_server_state(server);
        server->config = config;
        server->cancel = cancel;
        ToolFunctionArray_init(&server->tools);
        snprintf(server->auth_scope, sizeof(server->auth_scope), "%s", auth_scope);
    }
    if (status != MCP_STATUS_CONNECTED) {
        snprintf(server->connect_error, sizeof(server->connect_error), "%s", reason);
    }
    server->status = status;
    /* A later reconnect is not part of the startup count and prints no summary. */
    int last = initial && client->pending > 0 && --client->pending == 0;
    MCPSettledFn on_settled = client->on_settled;
    void* ctx = client->on_settled_ctx;
    pthread_mutex_unlock(&client->lock);

    if (last && on_settled) {
        on_settled(client, ctx);
    }
}

int mcp_client_connect_servers(MCPClient* client) {
    if (!client || !client->initialized) {
        LOG_ERROR("MCP client not initialized");
        return -1;
    }
    if (prepare_servers(client) != 0) {
        return -1;
    }
    for (size_t i = 0; i < client->servers.count; i++) {
        connect_one(client, i, 1);
    }
    LOG_INFO("Connected to %d/%zu MCP servers", mcp_client_counts(client).connected, client->servers.count);
    return 0;
}

typedef struct {
    MCPClient* client;
    size_t index;
} ConnectJob;

/* Settles every server as failed so the summary still prints. */
static void fail_all_servers(MCPClient* client, const char* reason) {
    pthread_mutex_lock(&client->lock);
    for (size_t i = 0; i < client->servers.count; i++) {
        MCPServerState* server = &client->servers.data[i];
        snprintf(server->connect_error, sizeof(server->connect_error), "%s", reason);
        server->status = MCP_STATUS_FAILED;
    }
    client->pending = 0;
    MCPSettledFn on_settled = client->on_settled;
    void* ctx = client->on_settled_ctx;
    pthread_mutex_unlock(&client->lock);
    if (on_settled) {
        on_settled(client, ctx);
    }
}

static void* connect_thread(void* arg) {
    ConnectJob* job = arg;
    connect_one(job->client, job->index, 1);
    return NULL;
}

int mcp_client_start_connect(MCPClient* client, MCPSettledFn on_settled, void* ctx) {
    if (!client || !client->initialized || client->threads) {
        return -1;
    }
    if (prepare_servers(client) != 0) {
        return -1;
    }
    size_t n = client->servers.count;
    if (n == 0) {
        return 0;
    }

    client->on_settled = on_settled;
    client->on_settled_ctx = ctx;
    client->threads = calloc(n, sizeof(pthread_t));
    ConnectJob* jobs = calloc(n, sizeof(ConnectJob));
    if (!client->threads || !jobs) {
        free(client->threads);
        free(jobs);
        client->threads = NULL;
        fail_all_servers(client, "out of memory");
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        jobs[i] = (ConnectJob){ client, i };
        if (pthread_create(&client->threads[client->thread_count], NULL, connect_thread, &jobs[i]) == 0) {
            client->thread_count++;
        } else {
            connect_one(client, i, 1);
        }
    }
    /* Jobs outlive the threads that read them: they are freed with the client. */
    client->jobs = jobs;
    return 0;
}

MCPStatusCounts mcp_client_counts(MCPClient* client) {
    MCPStatusCounts counts = {0};
    if (!client) {
        return counts;
    }
    pthread_mutex_lock(&client->lock);
    for (size_t i = 0; i < client->servers.count; i++) {
        switch (client->servers.data[i].status) {
            case MCP_STATUS_CONNECTING: counts.connecting++; break;
            case MCP_STATUS_CONNECTED:  counts.connected++; break;
            case MCP_STATUS_NEEDS_AUTH: counts.needs_auth++; break;
            case MCP_STATUS_FAILED:     counts.failed++; break;
            case MCP_STATUS_SKIPPED:    counts.skipped++; break;
        }
    }
    pthread_mutex_unlock(&client->lock);
    return counts;
}

const char* mcp_status_label(MCPServerStatus status) {
    switch (status) {
        case MCP_STATUS_CONNECTING: return "connecting";
        case MCP_STATUS_CONNECTED:  return "connected";
        case MCP_STATUS_NEEDS_AUTH: return "needs sign-in";
        case MCP_STATUS_FAILED:     return "failed";
        case MCP_STATUS_SKIPPED:    return "skipped";
    }
    return "unknown";
}

int mcp_format_summary(const MCPStatusCounts* counts, int hint, char* out, size_t out_size) {
    if (!out || out_size == 0) {
        return 0;
    }
    out[0] = '\0';
    if (!counts) {
        return 0;
    }
    const struct { int n; const char* label; } parts[] = {
        { counts->connecting, "connecting" },
        { counts->connected, "connected" },
        { counts->needs_auth, "need sign-in" },
        { counts->failed, "failed" },
        { counts->skipped, "skipped" },
    };
    size_t len = (size_t)snprintf(out, out_size, "MCP:");
    int any = 0;
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) {
        if (parts[i].n > 0 && len < out_size) {
            len += (size_t)snprintf(out + len, out_size - len, "%s %d %s", any ? "," : "", parts[i].n, parts[i].label);
            any = 1;
        }
    }
    if (!any) {
        out[0] = '\0';
        return 0;
    }
    if (hint && len < out_size) {
        snprintf(out + len, out_size - len, " \xe2\x80\x94 /mcp for details");
    }
    return 1;
}

int mcp_server_log_path(const char* name, char* out, size_t out_size) {
    if (!name || !out) {
        return -1;
    }
    char file[160];
    size_t n = (size_t)snprintf(file, sizeof(file), "logs/mcp-");
    for (const char* p = name; *p && n + 5 < sizeof(file); p++) {
        unsigned char c = (unsigned char)*p;
        file[n++] = (isalnum(c) || c == '.' || c == '-' || c == '_') ? (char)c : '_';
    }
    snprintf(file + n, sizeof(file) - n, ".log");

    char* path = app_home_path(file);
    if (!path) {
        return -1;
    }
    int fits = snprintf(out, out_size, "%s", path) < (int)out_size;
    free(path);
    return fits ? 0 : -1;
}

MCPServerInfo* mcp_client_snapshot(MCPClient* client, size_t* count) {
    if (count) {
        *count = 0;
    }
    if (!client || !count) {
        return NULL;
    }
    pthread_mutex_lock(&client->lock);
    size_t n = client->servers.count;
    MCPServerInfo* infos = calloc(n ? n : 1, sizeof(MCPServerInfo));
    for (size_t i = 0; infos && i < n; i++) {
        const MCPServerState* s = &client->servers.data[i];
        const MCPServerConfig* config = &client->config.servers.data[i];
        MCPServerInfo* info = &infos[i];
        info->status = s->status;
        snprintf(info->name, sizeof(info->name), "%s", config->name ? config->name : "");
        snprintf(info->source, sizeof(info->source), "%s", config->source ? config->source : "");
        if (s->status != MCP_STATUS_CONNECTING) {
            snprintf(info->reason, sizeof(info->reason), "%s", s->connect_error);
            info->tool_count = s->tools.count;
            snprintf(info->auth_scope, sizeof(info->auth_scope), "%s", s->auth_scope);
        }
        if (config->type == MCP_SERVER_STDIO && config->enabled && config->name) {
            mcp_server_log_path(config->name, info->log_path, sizeof(info->log_path));
        }
    }
    pthread_mutex_unlock(&client->lock);
    *count = infos ? n : 0;
    return infos;
}

int mcp_client_reconnect_server(MCPClient* client, const char* name) {
    if (!client || !name || !client->initialized || !client->prepared) {
        return -1;
    }
    pthread_mutex_lock(&client->lock);
    MCPServerState* server = NULL;
    size_t index = 0;
    for (size_t i = 0; i < client->servers.count; i++) {
        const char* n = client->servers.data[i].config->name;
        if (n && strcmp(n, name) == 0) {
            server = &client->servers.data[i];
            index = i;
            break;
        }
    }
    if (!server || server->status == MCP_STATUS_CONNECTING) {
        pthread_mutex_unlock(&client->lock);
        return -1;
    }
    /* From here no new tool call picks this server; a call already running holds the
     * request mutex, which is waited out before the transport goes away. */
    server->status = MCP_STATUS_CONNECTING;
    int in_use = server->initialized;
    pthread_mutex_unlock(&client->lock);
    if (in_use) {
        pthread_mutex_lock(&server->request_mutex);
        pthread_mutex_unlock(&server->request_mutex);
    }

    pthread_mutex_lock(&client->lock);
    MCPServerConfig* config = server->config;
    const int* cancel = server->cancel;
    mcp_cleanup_server_state(server);
    server->config = config;
    server->cancel = cancel;
    ToolFunctionArray_init(&server->tools);
    pthread_mutex_unlock(&client->lock);

    connect_one(client, index, 0);
    return 0;
}

typedef struct {
    void (*fn)(void*);
    void* arg;
} ActionJob;

static void* action_thread_main(void* p) {
    ActionJob job = *(ActionJob*)p;
    free(p);
    job.fn(job.arg);
    return NULL;
}

int mcp_client_start_action(MCPClient* client, void (*fn)(void*), void* arg) {
    if (!client || !fn) {
        return -1;
    }
    if (client->action_started) {
        pthread_join(client->action_thread, NULL);
        client->action_started = 0;
    }
    ActionJob* job = malloc(sizeof(*job));
    if (!job) {
        return -1;
    }
    *job = (ActionJob){ fn, arg };
    if (pthread_create(&client->action_thread, NULL, action_thread_main, job) != 0) {
        free(job);
        return -1;
    }
    client->action_started = 1;
    return 0;
}

int mcp_client_sign_out(MCPClient* client, const char* name) {
    if (!client || !name || !client->prepared) {
        return -1;
    }
    for (size_t i = 0; i < client->config.servers.count; i++) {
        const MCPServerConfig* config = &client->config.servers.data[i];
        if (config->name && strcmp(config->name, name) == 0) {
            mcp_oauth_sign_out(config);
            return mcp_client_reconnect_server(client, name);
        }
    }
    return -1;
}

int mcp_client_disconnect_servers(MCPClient* client) {
    if (!client) {
        return 0;
    }

    LOG_INFO("Disconnecting from %zu MCP servers", client->servers.count);

    /* Connects in flight see the flag within ~100 ms and fail, so the joins return promptly. */
    __atomic_store_n(&client->cancel, 1, __ATOMIC_RELEASE);
    for (size_t i = 0; i < client->thread_count; i++) {
        pthread_join(client->threads[i], NULL);
    }
    free(client->threads);
    free(client->jobs);
    client->threads = NULL;
    client->jobs = NULL;
    client->thread_count = 0;

    for (size_t i = 0; i < client->servers.count; i++) {
        mcp_cleanup_server_state(&client->servers.data[i]);
    }

    MCPServerStateArray_destroy(&client->servers);
    client->prepared = 0;

    LOG_INFO("Disconnected from all MCP servers");
    return 0;
}

int mcp_parse_tools(const char* response, ToolFunction** tools, int* tool_count) {
    if (!response || !tools || !tool_count) {
        LOG_ERROR("Invalid parameters for MCP tool parsing");
        return -1;
    }

    *tools = NULL;
    *tool_count = 0;

    cJSON* json = cJSON_Parse(response);
    if (!json) {
        LOG_ERROR("Failed to parse MCP tools response JSON");
        return -1;
    }

    cJSON* result = cJSON_GetObjectItem(json, "result");
    if (!result) {
        LOG_ERROR("No result field in MCP tools response");
        cJSON_Delete(json);
        return -1;
    }

    cJSON* tools_array = cJSON_GetObjectItem(result, "tools");
    if (!tools_array || !cJSON_IsArray(tools_array)) {
        LOG_ERROR("No tools array in MCP response");
        cJSON_Delete(json);
        return -1;
    }

    int count = cJSON_GetArraySize(tools_array);
    if (count == 0) {
        cJSON_Delete(json);
        return 0;
    }

    ToolFunction* tool_functions = malloc(count * sizeof(ToolFunction));
    if (!tool_functions) {
        LOG_ERROR("Failed to allocate memory for MCP tools");
        cJSON_Delete(json);
        return -1;
    }

    int parsed_count = 0;
    cJSON* tool_item = NULL;
    cJSON_ArrayForEach(tool_item, tools_array) {
        if (!cJSON_IsObject(tool_item)) {
            continue;
        }

        ToolFunction* func = &tool_functions[parsed_count];
        memset(func, 0, sizeof(ToolFunction));

        cJSON* name_item = cJSON_GetObjectItem(tool_item, "name");
        if (!name_item || !cJSON_IsString(name_item)) {
            continue;
        }
        func->name = strdup(cJSON_GetStringValue(name_item));
        if (!func->name) {
            continue;
        }

        cJSON* desc_item = cJSON_GetObjectItem(tool_item, "description");
        if (desc_item && cJSON_IsString(desc_item)) {
            func->description = strdup(cJSON_GetStringValue(desc_item));
        }

        cJSON* input_schema = cJSON_GetObjectItem(tool_item, "inputSchema");
        if (input_schema && cJSON_IsObject(input_schema)) {
            cJSON* properties = cJSON_GetObjectItem(input_schema, "properties");
            cJSON* required = cJSON_GetObjectItem(input_schema, "required");

            if (properties && cJSON_IsObject(properties)) {
                int param_count = cJSON_GetArraySize(properties);
                if (param_count > 0) {
                    func->parameters = malloc(param_count * sizeof(ToolParameter));
                    if (func->parameters) {
                        func->parameter_count = 0;

                        cJSON* prop_item = NULL;
                        cJSON_ArrayForEach(prop_item, properties) {
                            if (!cJSON_IsObject(prop_item)) {
                                continue;
                            }

                            ToolParameter* param = &func->parameters[func->parameter_count];
                            memset(param, 0, sizeof(ToolParameter));

                            param->name = strdup(prop_item->string);
                            if (!param->name) {
                                continue;
                            }

                            cJSON* type_item = cJSON_GetObjectItem(prop_item, "type");
                            if (type_item && cJSON_IsString(type_item)) {
                                param->type = strdup(cJSON_GetStringValue(type_item));
                            }

                            cJSON* desc_param = cJSON_GetObjectItem(prop_item, "description");
                            if (desc_param && cJSON_IsString(desc_param)) {
                                param->description = strdup(cJSON_GetStringValue(desc_param));
                            }

                            if (required && cJSON_IsArray(required) && param->name) {
                                cJSON* req_item = NULL;
                                cJSON_ArrayForEach(req_item, required) {
                                    if (cJSON_IsString(req_item) &&
                                        strcmp(cJSON_GetStringValue(req_item), param->name) == 0) {
                                        param->required = 1;
                                        break;
                                    }
                                }
                            }

                            func->parameter_count++;
                        }
                    }
                }
            }
        }

        parsed_count++;
    }

    cJSON_Delete(json);

    *tools = tool_functions;
    *tool_count = parsed_count;

    LOG_DEBUG("Parsed %d MCP tools", parsed_count);
    return 0;
}

static ToolParameter* deep_copy_parameters(const ToolParameter* src, int count) {
    if (!src || count <= 0) {
        return NULL;
    }

    ToolParameter* dst = malloc(count * sizeof(ToolParameter));
    if (!dst) {
        return NULL;
    }

    for (int i = 0; i < count; i++) {
        memset(&dst[i], 0, sizeof(ToolParameter));
        dst[i].name = src[i].name ? strdup(src[i].name) : NULL;
        dst[i].type = src[i].type ? strdup(src[i].type) : NULL;
        dst[i].description = src[i].description ? strdup(src[i].description) : NULL;
        dst[i].required = src[i].required;
        dst[i].enum_count = 0;
        dst[i].enum_values = NULL;
        dst[i].items_schema = src[i].items_schema ? strdup(src[i].items_schema) : NULL;

        if (src[i].enum_count > 0 && src[i].enum_values) {
            dst[i].enum_values = malloc(src[i].enum_count * sizeof(char*));
            if (dst[i].enum_values) {
                dst[i].enum_count = src[i].enum_count;
                for (int j = 0; j < src[i].enum_count; j++) {
                    dst[i].enum_values[j] = src[i].enum_values[j] ? strdup(src[i].enum_values[j]) : NULL;
                }
            }
        }
    }

    return dst;
}

static int registry_has_tool(const ToolRegistry* registry, const char* name) {
    for (size_t i = 0; i < registry->functions.count; i++) {
        if (strcmp(registry->functions.data[i].name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

int mcp_client_register_tools(MCPClient* client, ToolRegistry* registry) {
    if (!client || !registry) {
        LOG_ERROR("Invalid parameters for MCP tool registration");
        return -1;
    }

    pthread_mutex_lock(&client->lock);
    for (size_t i = 0; i < client->servers.count; i++) {
        MCPServerState* server = &client->servers.data[i];
        if (server->status != MCP_STATUS_CONNECTED || server->tools_registered) {
            continue;
        }
        int complete = 1;

        for (size_t j = 0; j < server->tools.count; j++) {
            ToolFunction* tool = &server->tools.data[j];

            char prefixed_name[256];
            snprintf(prefixed_name, sizeof(prefixed_name), "mcp_%s_%s", server->config->name, tool->name);

            /* A failed earlier pass may have registered some of this server's tools. */
            if (registry_has_tool(registry, prefixed_name)) {
                continue;
            }

            ToolFunction reg_tool = {0};
            reg_tool.name = strdup(prefixed_name);
            if (!reg_tool.name) {
                LOG_ERROR("Failed to allocate memory for tool name: %s", prefixed_name);
                complete = 0;
                continue;
            }
            reg_tool.description = tool->description ? strdup(tool->description) : NULL;
            /* NULL execute_func signals MCP dispatch via mcp_client_execute_tool */
            reg_tool.execute_func = NULL;
            reg_tool.thread_safe = 1; /* Per-server mutex serializes I/O */
            reg_tool.parameter_count = tool->parameter_count;
            reg_tool.parameters = deep_copy_parameters(tool->parameters, tool->parameter_count);

            if (ToolFunctionArray_push(&registry->functions, reg_tool) != 0) {
                LOG_ERROR("Failed to grow tool registry for MCP tool: %s", prefixed_name);
                free_tool_function(&reg_tool);
                complete = 0;
                break;
            }

            LOG_INFO("Registered MCP tool: %s", prefixed_name);
        }
        server->tools_registered = complete;
    }
    pthread_mutex_unlock(&client->lock);

    return 0;
}

static void fill_error_result(ToolResult* result, const ToolCall* tool_call, const char* message) {
    result->tool_call_id = strdup(tool_call->id);
    result->result = strdup(message);
    result->success = 0;
}

/* A connected server that now refuses us (revoked token, scope the tool needs) goes back to
 * needing sign-in; its tools stay registered but fail until the user signs in again. */
static void note_auth_required(MCPClient* client, MCPServerState* server, int more_scope) {
    pthread_mutex_lock(&client->lock);
    if (server->status == MCP_STATUS_CONNECTED) {
        needs_sign_in_reason(client, more_scope, server->connect_error, sizeof(server->connect_error));
        if (server->transport) {
            snprintf(server->auth_scope, sizeof(server->auth_scope), "%s", server->transport->auth_scope);
        }
        server->status = MCP_STATUS_NEEDS_AUTH;
    }
    pthread_mutex_unlock(&client->lock);
}

int mcp_client_execute_tool(MCPClient* client, const ToolCall* tool_call, ToolResult* result) {
    if (!client || !tool_call || !result) {
        LOG_ERROR("Invalid parameters for MCP tool execution");
        return -1;
    }

    if (strncmp(tool_call->name, "mcp_", 4) != 0) {
        LOG_ERROR("Not an MCP tool call: %s", tool_call->name);
        return -1;
    }

    /* Format: mcp_<servername>_<toolname>. Server names may contain underscores,
     * so the longest configured name that prefixes the call wins. */
    const char* server_name = NULL;
    const char* tool_name = NULL;
    MCPServerState* server = NULL;
    pthread_mutex_lock(&client->lock);
    for (size_t i = 0; i < client->servers.count; i++) {
        if (client->servers.data[i].status != MCP_STATUS_CONNECTED) {
            continue;
        }
        const char* name = client->servers.data[i].config->name;
        size_t name_len = strlen(name);
        if (strncmp(tool_call->name + 4, name, name_len) == 0 &&
            tool_call->name[4 + name_len] == '_' &&
            (!server || name_len > strlen(server_name))) {
            server = &client->servers.data[i];
            server_name = name;
            tool_name = tool_call->name + 4 + name_len + 1;
        }
    }
    pthread_mutex_unlock(&client->lock);

    if (!server) {
        LOG_ERROR("No MCP server matches tool %s", tool_call->name);
        return -1;
    }

    LOG_DEBUG("Executing MCP tool %s on server %s", tool_name, server_name);

    cJSON* params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "name", tool_name);

    if (tool_call->arguments) {
        cJSON* arguments = cJSON_Parse(tool_call->arguments);
        if (arguments) {
            cJSON_AddItemToObject(params, "arguments", arguments);
        }
    }

    char* params_str = cJSON_Print(params);
    cJSON_Delete(params);

    if (!params_str) {
        LOG_ERROR("Failed to serialize MCP tool call parameters");
        return -1;
    }

    pthread_mutex_lock(&server->request_mutex);
    char* response = NULL;
    int send_result = mcp_send_request(server, "tools/call", params_str, &response);
    pthread_mutex_unlock(&server->request_mutex);
    free(params_str);

    if (send_result != 0 || !response) {
        LOG_ERROR("Failed to execute MCP tool %s on server %s", tool_name, server_name);
        fill_error_result(result, tool_call, "MCP request to server failed");
        return 0;
    }

    cJSON* response_json = cJSON_Parse(response);
    free(response);

    if (!response_json) {
        LOG_ERROR("Failed to parse MCP tool call response");
        return -1;
    }

    cJSON* error_obj = cJSON_GetObjectItem(response_json, "error");
    if (error_obj) {
        cJSON* message_obj = cJSON_GetObjectItem(error_obj, "message");
        const char* error_msg = message_obj && cJSON_IsString(message_obj) ?
                               cJSON_GetStringValue(message_obj) : "Unknown MCP error";
        cJSON* code_obj = cJSON_GetObjectItem(error_obj, "code");
        if (cJSON_IsNumber(code_obj) && code_obj->valueint == MCP_RPC_AUTH_REQUIRED) {
            note_auth_required(client, server, strstr(error_msg, "insufficient_scope") != NULL);
        }

        fill_error_result(result, tool_call, error_msg);
        cJSON_Delete(response_json);
        return 0;
    }

    cJSON* result_obj = cJSON_GetObjectItem(response_json, "result");
    if (!result_obj) {
        LOG_ERROR("No result in MCP tool call response");
        cJSON_Delete(response_json);
        return -1;
    }

    cJSON* content_array = cJSON_GetObjectItem(result_obj, "content");
    if (content_array && cJSON_IsArray(content_array)) {
        cJSON* content_item = cJSON_GetArrayItem(content_array, 0);
        if (content_item) {
            cJSON* text_obj = cJSON_GetObjectItem(content_item, "text");
            if (text_obj && cJSON_IsString(text_obj)) {
                result->tool_call_id = strdup(tool_call->id);
                result->result = strdup(cJSON_GetStringValue(text_obj));
                result->success = 1;
            }
        }
    }

    if (!result->result) {
        char* result_str = cJSON_Print(result_obj);
        result->tool_call_id = strdup(tool_call->id);
        result->result = result_str ? result_str : strdup("Empty MCP result");
        result->success = 1;
    }

    cJSON_Delete(response_json);

    LOG_DEBUG("Successfully executed MCP tool %s", tool_call->name);
    return 0;
}

void mcp_cleanup_server_config(MCPServerConfig* config) {
    if (!config) {
        return;
    }

    free(config->name);
    free(config->command);
    free(config->url);
    free(config->source);
    free(config->skip_reason);
    free(config->oauth_client_id);
    free(config->oauth_client_secret);
    free(config->oauth_scope);

    StringArray_destroy(&config->args);
    keyvalue_array_cleanup(&config->env_vars);
    keyvalue_array_cleanup(&config->headers);

    memset(config, 0, sizeof(MCPServerConfig));
}

void mcp_cleanup_server_state(MCPServerState* server) {
    if (!server) {
        return;
    }

    if (server->transport) {
        server->transport->ops->destroy(server->transport);
        server->transport = NULL;
    }

    if (server->initialized) {
        pthread_mutex_destroy(&server->request_mutex);
    }

    server->initialized = 0;

    for (size_t i = 0; i < server->tools.count; i++) {
        free_tool_function(&server->tools.data[i]);
    }
    ToolFunctionArray_destroy(&server->tools);

    memset(server, 0, sizeof(MCPServerState));
}

void mcp_client_cleanup(MCPClient* client) {
    if (!client) {
        return;
    }

    LOG_DEBUG("Cleaning up MCP client");

    /* Abort connects first so a reconnect running as an action ends quickly. */
    __atomic_store_n(&client->cancel, 1, __ATOMIC_RELEASE);
    if (client->action_started) {
        pthread_join(client->action_thread, NULL);
        client->action_started = 0;
    }
    mcp_signin_free(client->signin);
    client->signin = NULL;
    mcp_client_disconnect_servers(client);
    pthread_mutex_destroy(&client->lock);

    for (size_t i = 0; i < client->config.servers.count; i++) {
        mcp_cleanup_server_config(&client->config.servers.data[i]);
    }
    MCPServerConfigArray_destroy(&client->config.servers);

    free(client->config.config_path);

    memset(client, 0, sizeof(MCPClient));

    LOG_DEBUG("MCP client cleanup complete");
}
