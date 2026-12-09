#define LOG_MODULE     LOG_MOD_MCP
#define LOG_MODULE_STR "mcp"
#include "../util/log.h"
#include "mcp_client.h"
#include "mcp_discover.h"
#include "mcp_transport.h"
#include "build/version.h"
#include <cJSON.h>
#include "../util/app_home.h"
#include "../ui/tui/app/ui.h"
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

int mcp_client_connect_servers(MCPClient* client) {
    if (!client || !client->initialized) {
        LOG_ERROR("MCP client not initialized");
        return -1;
    }

    if (client->config.servers.count == 0) {
        LOG_DEBUG("No MCP servers to connect");
        return 0;
    }

    for (size_t i = 0; i < client->config.servers.count; i++) {
        MCPServerState server;
        memset(&server, 0, sizeof(MCPServerState));

        if (ToolFunctionArray_init(&server.tools) != 0) {
            LOG_ERROR("Failed to initialize tools array");
            continue;
        }

        server.config = &client->config.servers.data[i];

        if (mcp_connect_server(&server) == 0) {
            if (MCPServerStateArray_push(&client->servers, server) != 0) {
                LOG_ERROR("Failed to add server state to array");
                mcp_cleanup_server_state(&server);
            } else {
                LOG_INFO("Successfully connected to MCP server: %s", server.config->name);
            }
        } else {
            LOG_ERROR("Failed to connect to MCP server: %s", server.config->name);
            ui_printf(UI_ERR, "Warning: MCP server '%s' unavailable: %s\n", server.config->name,
                      server.connect_error[0] ? server.connect_error : "connection failed");
            mcp_cleanup_server_state(&server);
        }
    }

    LOG_INFO("Connected to %zu/%zu MCP servers", client->servers.count, client->config.servers.count);
    return 0;
}

int mcp_client_disconnect_servers(MCPClient* client) {
    if (!client) {
        return 0;
    }

    LOG_INFO("Disconnecting from %zu MCP servers", client->servers.count);

    for (size_t i = 0; i < client->servers.count; i++) {
        mcp_cleanup_server_state(&client->servers.data[i]);
    }

    MCPServerStateArray_destroy(&client->servers);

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

int mcp_client_register_tools(MCPClient* client, ToolRegistry* registry) {
    if (!client || !registry) {
        LOG_ERROR("Invalid parameters for MCP tool registration");
        return -1;
    }

    if (client->servers.count == 0) {
        LOG_DEBUG("No active MCP servers to register tools from");
        return 0;
    }

    for (size_t i = 0; i < client->servers.count; i++) {
        MCPServerState* server = &client->servers.data[i];

        char* response = NULL;
        if (mcp_send_request(server, "tools/list", NULL, &response) == 0 && response) {
            ToolFunction* tools = NULL;
            int tool_count = 0;

            if (mcp_parse_tools(response, &tools, &tool_count) == 0 && tool_count > 0) {
                for (int j = 0; j < tool_count; j++) {
                    if (ToolFunctionArray_push(&server->tools, tools[j]) != 0) {
                        LOG_ERROR("Failed to add tool to array");
                        free_tool_function(&tools[j]);
                    }
                }
                free(tools);

                LOG_INFO("Server %s provides %zu tools", server->config->name, server->tools.count);

                for (size_t j = 0; j < server->tools.count; j++) {
                    ToolFunction* tool = &server->tools.data[j];

                    char prefixed_name[256];
                    snprintf(prefixed_name, sizeof(prefixed_name), "mcp_%s_%s", server->config->name, tool->name);

                    ToolFunction reg_tool = {0};
                    reg_tool.name = strdup(prefixed_name);
                    if (!reg_tool.name) {
                        LOG_ERROR("Failed to allocate memory for tool name: %s", prefixed_name);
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
                        break;
                    }

                    LOG_INFO("Registered MCP tool: %s", prefixed_name);
                }
            }

            free(response);
        } else {
            LOG_ERROR("Failed to get tools from MCP server: %s", server->config->name);
        }
    }

    return 0;
}

static void fill_error_result(ToolResult* result, const ToolCall* tool_call, const char* message) {
    result->tool_call_id = strdup(tool_call->id);
    result->result = strdup(message);
    result->success = 0;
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
    for (size_t i = 0; i < client->servers.count; i++) {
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

    mcp_client_disconnect_servers(client);

    for (size_t i = 0; i < client->config.servers.count; i++) {
        mcp_cleanup_server_config(&client->config.servers.data[i]);
    }
    MCPServerConfigArray_destroy(&client->config.servers);

    free(client->config.config_path);

    memset(client, 0, sizeof(MCPClient));

    LOG_DEBUG("MCP client cleanup complete");
}
