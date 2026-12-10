/*
 * mcp_transport.c - MCP Transport Factory
 *
 * Creates transports for the appropriate server type.
 */

#include "mcp_transport.h"
#include <cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Factory function to create a transport for the given server type.
 */
MCPTransport *mcp_transport_create(MCPServerType type) {
    MCPTransport *transport = calloc(1, sizeof(MCPTransport));
    if (!transport) {
        return NULL;
    }

    switch (type) {
        case MCP_SERVER_STDIO: {
            transport->data = calloc(1, sizeof(StdioTransportData));
            if (!transport->data) {
                free(transport);
                return NULL;
            }
            transport->ops = &mcp_transport_stdio_ops;
            break;
        }

        case MCP_SERVER_HTTP:
        case MCP_SERVER_SSE: {
            transport->data = calloc(1, sizeof(HttpTransportData));
            if (!transport->data) {
                free(transport);
                return NULL;
            }
            transport->ops = &mcp_transport_http_ops;
            break;
        }

        default:
            free(transport);
            return NULL;
    }

    return transport;
}

int mcp_request_info_parse(const char *request, McpRequestInfo *info) {
    if (!request || !info) {
        return -1;
    }
    memset(info, 0, sizeof(*info));

    cJSON *json = cJSON_Parse(request);
    if (!cJSON_IsObject(json)) {
        cJSON_Delete(json);
        return -1;
    }

    cJSON *id = cJSON_GetObjectItem(json, "id");
    if (cJSON_IsNumber(id)) {
        info->has_id = 1;
        info->id = id->valuedouble;
    }

    cJSON *method = cJSON_GetObjectItem(json, "method");
    if (cJSON_IsString(method)) {
        snprintf(info->method, sizeof(info->method), "%s", method->valuestring);
    }

    cJSON *params = cJSON_GetObjectItem(json, "params");
    if (cJSON_IsObject(params)) {
        const char *key = strcmp(info->method, "resources/read") == 0 ? "uri" : "name";
        cJSON *value = cJSON_GetObjectItem(params, key);
        if (cJSON_IsString(value)) {
            snprintf(info->name, sizeof(info->name), "%s", value->valuestring);
        }
    }

    cJSON_Delete(json);
    return 0;
}

char *mcp_make_error_response(int code, const char *message, long http_status) {
    cJSON *root = cJSON_CreateObject();
    cJSON *error = cJSON_CreateObject();
    cJSON *data = cJSON_CreateObject();
    if (!root || !error || !data) {
        cJSON_Delete(root);
        cJSON_Delete(error);
        cJSON_Delete(data);
        return NULL;
    }

    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddNullToObject(root, "id");
    cJSON_AddNumberToObject(error, "code", code);
    cJSON_AddStringToObject(error, "message", message ? message : "");
    cJSON_AddNumberToObject(data, "httpStatus", (double)http_status);
    cJSON_AddItemToObject(error, "data", data);
    cJSON_AddItemToObject(root, "error", error);

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}
