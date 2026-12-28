/*
 * mcp_discover.c - MCP protocol era negotiation
 */

#define LOG_MODULE     LOG_MOD_MCP
#define LOG_MODULE_STR "mcp"
#include "../util/log.h"
#include "mcp_discover.h"
#include "mcp_transport.h"
#include "build/version.h"
#include <cJSON.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MCP_RPC_UNSUPPORTED_VERSION (-32022)

typedef enum {
    REPLY_NONE,        /* no reply: transport failure or timeout */
    REPLY_RESULT,
    REPLY_AUTH,
    REPLY_UNSUPPORTED, /* UnsupportedProtocolVersionError */
    REPLY_ERROR
} ReplyKind;

typedef struct {
    ReplyKind kind;
    cJSON *json;       /* whole reply; owned */
} Reply;

static void set_error(MCPServerState *server, const char *fmt, ...) __attribute__((format(__printf__, 2, 3)));

static void set_error(MCPServerState *server, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(server->connect_error, sizeof(server->connect_error), fmt, ap);
    va_end(ap);
}

static Reply exchange(MCPServerState *server, const char *method, const char *params) {
    Reply reply = { REPLY_NONE, NULL };
    char *response = NULL;

    if (mcp_send_request(server, method, params, &response) != 0 || !response) {
        free(response);
        return reply;
    }

    reply.json = cJSON_Parse(response);
    free(response);
    if (!reply.json) {
        return reply;
    }

    cJSON *error = cJSON_GetObjectItem(reply.json, "error");
    if (cJSON_IsObject(error)) {
        cJSON *code = cJSON_GetObjectItem(error, "code");
        int value = cJSON_IsNumber(code) ? code->valueint : 0;
        reply.kind = value == MCP_RPC_AUTH_REQUIRED ? REPLY_AUTH :
                     value == MCP_RPC_UNSUPPORTED_VERSION ? REPLY_UNSUPPORTED : REPLY_ERROR;
    } else if (cJSON_IsObject(cJSON_GetObjectItem(reply.json, "result"))) {
        reply.kind = REPLY_RESULT;
    }
    return reply;
}

static const char *error_message(const Reply *reply) {
    cJSON *error = reply->json ? cJSON_GetObjectItem(reply->json, "error") : NULL;
    cJSON *message = error ? cJSON_GetObjectItem(error, "message") : NULL;
    return cJSON_IsString(message) ? message->valuestring : "no response";
}

static int list_has_version(const cJSON *list, const char *version) {
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, list) {
        if (cJSON_IsString(item) && strcmp(item->valuestring, version) == 0) {
            return 1;
        }
    }
    return 0;
}

/* The version list a discover result or UnsupportedProtocolVersion error carries,
 * or NULL when it names none. */
static const cJSON *version_list(const Reply *reply) {
    const cJSON *holder = cJSON_GetObjectItem(reply->json, "result");
    if (reply->kind == REPLY_UNSUPPORTED) {
        holder = cJSON_GetObjectItem(cJSON_GetObjectItem(reply->json, "error"), "data");
    }
    const cJSON *list = cJSON_GetObjectItem(holder, "supportedVersions");
    if (!cJSON_IsArray(list)) {
        list = cJSON_GetObjectItem(holder, "supported");
    }
    return cJSON_IsArray(list) ? list : NULL;
}

static void adopt(MCPServerState *server, MCPProtocolEra era, const char *version) {
    server->era = era;
    snprintf(server->protocol_version, sizeof(server->protocol_version), "%s", version);
    snprintf(server->transport->protocol_version, sizeof(server->transport->protocol_version),
             "%s", version);
}

/* Returns 1 if the server speaks the modern era, 0 for legacy, -1 on a failure
 * that makes a legacy attempt pointless (connection refused, 401/403). */
static int probe_modern(MCPServerState *server) {
    server->era = MCP_ERA_UNKNOWN;
    snprintf(server->protocol_version, sizeof(server->protocol_version), "%s",
             MCP_PROTOCOL_VERSION_MODERN);
    snprintf(server->transport->protocol_version, sizeof(server->transport->protocol_version),
             "%s", MCP_PROTOCOL_VERSION_MODERN);

    Reply reply = exchange(server, "server/discover", "{}");
    int verdict = 0;

    switch (reply.kind) {
        case REPLY_AUTH:
            set_error(server, "%s", error_message(&reply));
            verdict = -1;
            break;
        case REPLY_RESULT:
        case REPLY_UNSUPPORTED: {
            const cJSON *list = version_list(&reply);
            verdict = (!list && reply.kind == REPLY_RESULT) ||
                      (list && list_has_version(list, MCP_PROTOCOL_VERSION_MODERN));
            break;
        }
        case REPLY_NONE:
            /* A stdio server that ignores unknown methods is a legacy server;
             * an HTTP server that cannot be reached is simply down. */
            verdict = server->config->type == MCP_SERVER_STDIO ? 0 : -1;
            if (verdict < 0) {
                set_error(server, "no response from %s", server->config->url);
            }
            break;
        case REPLY_ERROR:
            verdict = 0;
            break;
    }

    cJSON_Delete(reply.json);
    return verdict;
}

static int legacy_initialize(MCPServerState *server) {
    cJSON *params = cJSON_CreateObject();
    cJSON *info = cJSON_CreateObject();
    if (!params || !info) {
        cJSON_Delete(params);
        cJSON_Delete(info);
        return -1;
    }
    cJSON_AddStringToObject(params, "protocolVersion", MCP_PROTOCOL_VERSION_LEGACY);
    cJSON_AddItemToObject(params, "capabilities", cJSON_CreateObject());
    cJSON_AddStringToObject(info, "name", "scaffold");
    cJSON_AddStringToObject(info, "version", SCAFFOLD_VERSION);
    cJSON_AddItemToObject(params, "clientInfo", info);
    char *params_str = cJSON_PrintUnformatted(params);
    cJSON_Delete(params);
    if (!params_str) {
        return -1;
    }

    adopt(server, MCP_ERA_LEGACY, MCP_PROTOCOL_VERSION_LEGACY);
    Reply reply = exchange(server, "initialize", params_str);
    free(params_str);

    int rc = -1;
    if (reply.kind == REPLY_RESULT) {
        cJSON *version = cJSON_GetObjectItem(cJSON_GetObjectItem(reply.json, "result"),
                                             "protocolVersion");
        adopt(server, MCP_ERA_LEGACY,
              cJSON_IsString(version) ? version->valuestring : MCP_PROTOCOL_VERSION_LEGACY);

        /* A notification gets no reply; any reply is an HTTP-level error. */
        char *reply = NULL;
        rc = mcp_send_request(server, "notifications/initialized", NULL, &reply);
        if (rc == 0 && reply) {
            set_error(server, "notifications/initialized rejected: %s", reply);
            rc = -1;
        }
        free(reply);
    } else if (reply.kind == REPLY_AUTH) {
        set_error(server, "%s", error_message(&reply));
    } else {
        set_error(server, "initialize failed: %s", error_message(&reply));
    }

    cJSON_Delete(reply.json);
    return rc;
}

int mcp_negotiate_protocol(MCPServerState *server) {
    if (!server || !server->config || !server->transport) {
        return -1;
    }

    server->connect_error[0] = '\0';
    MCPTransport *transport = server->transport;
    int legacy_sse_only = server->config->type == MCP_SERVER_SSE;

    if (!legacy_sse_only) {
        int modern = probe_modern(server);
        if (modern < 0) {
            return -1;
        }
        if (modern) {
            adopt(server, MCP_ERA_MODERN, MCP_PROTOCOL_VERSION_MODERN);
            LOG_INFO("MCP server %s speaks protocol %s", server->config->name,
                     server->protocol_version);
            return 0;
        }
        server->connect_error[0] = '\0';
        /* Some stdio servers exit on the unknown probe; a live one is never restarted. */
        if (transport->ops->is_alive && !transport->ops->is_alive(transport)) {
            LOG_INFO("MCP server %s exited on server/discover, restarting", server->config->name);
            transport->ops->disconnect(transport);
            if (transport->ops->connect(transport, server->config) != 0) {
                set_error(server, "failed to restart %s", server->config->name);
                return -1;
            }
        }
        if (legacy_initialize(server) == 0) {
            LOG_INFO("MCP server %s speaks legacy protocol %s", server->config->name,
                     server->protocol_version);
            return 0;
        }
        if (server->config->type == MCP_SERVER_STDIO || !transport->ops->open_legacy_sse ||
            strstr(server->connect_error, "needs authorization")) {
            return -1;
        }
        LOG_INFO("MCP server %s refused POST initialize, trying HTTP+SSE", server->config->name);
    }

    if (!transport->ops->open_legacy_sse || transport->ops->open_legacy_sse(transport) != 0) {
        set_error(server, "no HTTP+SSE endpoint at %s", server->config->url);
        return -1;
    }
    server->connect_error[0] = '\0';
    if (legacy_initialize(server) != 0) {
        return -1;
    }
    LOG_INFO("MCP server %s speaks HTTP+SSE protocol %s", server->config->name,
             server->protocol_version);
    return 0;
}
