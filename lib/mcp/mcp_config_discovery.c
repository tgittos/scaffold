#define LOG_MODULE     LOG_MOD_MCP
#define LOG_MODULE_STR "mcp"
#include "../util/log.h"
#include "mcp_config_discovery.h"
#include "../util/app_home.h"
#include "../util/project_scope.h"
#include <cJSON.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TRUST_FILE "mcp_trust.json"

static void add_servers_from(MCPClient* client, const cJSON* servers, const char* source) {
    if (cJSON_IsObject(servers)) {
        mcp_client_add_servers_json(client, servers, source);
    }
}

/* Loads the mcpServers object of the JSON file at `path`, if any. */
static void load_file(MCPClient* client, const char* path) {
    cJSON* root = mcp_client_read_json_file(path);
    if (root) {
        add_servers_from(client, cJSON_GetObjectItem(root, "mcpServers"), path);
        cJSON_Delete(root);
    }
}

/* Removes the servers named in a disabledMcpServers array. */
static void drop_disabled(MCPClient* layer, const cJSON* disabled) {
    const cJSON* name = NULL;
    cJSON_ArrayForEach(name, disabled) {
        if (!cJSON_IsString(name)) {
            continue;
        }
        for (size_t i = 0; i < layer->config.servers.count; i++) {
            MCPServerConfig* config = &layer->config.servers.data[i];
            if (config->name && strcmp(config->name, name->valuestring) == 0) {
                mcp_cleanup_server_config(config);
            }
        }
    }
}

/* Loads one mcpServers object from ~/.claude.json into `client`, honoring the
 * sibling disabledMcpServers list. */
static void load_claude_scope(MCPClient* client, const cJSON* scope, const char* source) {
    const cJSON* servers = cJSON_GetObjectItem(scope, "mcpServers");
    MCPClient layer;
    if (!cJSON_IsObject(servers) || mcp_client_init(&layer) != 0) {
        return;
    }
    mcp_client_add_servers_json(&layer, servers, source);
    drop_disabled(&layer, cJSON_GetObjectItem(scope, "disabledMcpServers"));
    for (size_t i = 0; i < layer.config.servers.count; i++) {
        MCPServerConfig* config = &layer.config.servers.data[i];
        if (config->name && mcp_client_upsert_server_config(client, *config) == 0) {
            memset(config, 0, sizeof(*config));
        }
    }
    mcp_client_cleanup(&layer);
}

static void load_claude_json(MCPClient* client, const char* path, const char* root, const char* cwd) {
    cJSON* json = mcp_client_read_json_file(path);
    if (!json) {
        return;
    }

    load_claude_scope(client, json, path);

    const cJSON* projects = cJSON_GetObjectItem(json, "projects");
    const char* keys[2] = { root, strcmp(root, cwd) != 0 ? cwd : NULL };
    for (int i = 0; i < 2; i++) {
        load_claude_scope(client, keys[i] ? cJSON_GetObjectItemCaseSensitive(projects, keys[i]) : NULL, path);
    }
    cJSON_Delete(json);
}

/* Writes the nearest `name` between cwd and root (inclusive) into `out`; 0 if found. */
static int find_up(const char* cwd, const char* root, const char* name, char* out, size_t out_size) {
    char dir[PATH_MAX];
    if (snprintf(dir, sizeof(dir), "%s", cwd) >= (int)sizeof(dir)) {
        return -1;
    }

    for (;;) {
        if (snprintf(out, out_size, "%s/%s", dir, name) < (int)out_size && access(out, R_OK) == 0) {
            return 0;
        }
        if (strcmp(dir, root) == 0) {
            return -1;
        }
        char* slash = strrchr(dir, '/');
        if (!slash || slash == dir) {
            return -1;
        }
        *slash = '\0';
    }
}

/* FNV-1a over a string, continuing from `h`; a 0 byte separates fields. */
static uint64_t fnv(uint64_t h, const char* s) {
    for (; s && *s; s++) {
        h = (h ^ (unsigned char)*s) * 1099511628211ULL;
    }
    return (h ^ 0xff) * 1099511628211ULL;
}

static uint64_t fnv_pairs(uint64_t h, const KeyValueArray* items) {
    for (size_t i = 0; i < items->count; i++) {
        h = fnv(fnv(h, items->data[i].key), items->data[i].value);
    }
    return h;
}

/* Fingerprint of the effective server set (name, type, command, args, url, env and
 * header keys and values). Combined with XOR so file order does not matter. */
static void servers_fingerprint(const MCPServerConfigArray* servers, char* out, size_t out_size) {
    uint64_t all = 0;
    for (size_t i = 0; i < servers->count; i++) {
        const MCPServerConfig* c = &servers->data[i];
        uint64_t h = 14695981039346656037ULL;
        h = fnv(h, c->name);
        h = fnv(h, c->type == MCP_SERVER_STDIO ? "stdio" : c->type == MCP_SERVER_SSE ? "sse" : "http");
        h = fnv(h, c->command);
        for (size_t a = 0; a < c->args.count; a++) {
            h = fnv(h, c->args.data[a]);
        }
        h = fnv(h, c->url);
        h = fnv_pairs(h, &c->env_vars);
        h = fnv_pairs(h, &c->headers);
        all ^= h;
    }
    snprintf(out, out_size, "%016llx", (unsigned long long)all);
}

/* Stored answer for `root`: 1 trusted, 0 refused, -1 never asked. An answer given
 * for a different server set (or in the old bare-boolean form) counts as never
 * asked; `*changed` is set when one existed. */
static int trust_lookup(const char* root, const char* fingerprint, int* changed) {
    *changed = 0;
    char* path = app_home_path(TRUST_FILE);
    cJSON* json = path ? mcp_client_read_json_file(path) : NULL;
    free(path);

    int answer = -1;
    const cJSON* entry = json ? cJSON_GetObjectItemCaseSensitive(json, root) : NULL;
    const cJSON* trusted = cJSON_GetObjectItemCaseSensitive(entry, "trusted");
    const cJSON* hash = cJSON_GetObjectItemCaseSensitive(entry, "hash");
    if (cJSON_IsBool(trusted) && cJSON_IsString(hash) && strcmp(hash->valuestring, fingerprint) == 0) {
        answer = cJSON_IsTrue(trusted) ? 1 : 0;
    } else if (entry) {
        *changed = 1;
    }
    cJSON_Delete(json);
    return answer;
}

static void trust_store(const char* root, int trusted, const char* fingerprint) {
    char* path = app_home_path(TRUST_FILE);
    if (!path || app_home_ensure_exists() != 0) {
        free(path);
        return;
    }

    cJSON* json = mcp_client_read_json_file(path);
    if (!cJSON_IsObject(json)) {
        cJSON_Delete(json);
        json = cJSON_CreateObject();
    }
    if (json) {
        cJSON_DeleteItemFromObjectCaseSensitive(json, root);
        cJSON* entry = cJSON_AddObjectToObject(json, root);
        if (entry) {
            cJSON_AddBoolToObject(entry, "trusted", trusted);
            cJSON_AddStringToObject(entry, "hash", fingerprint);
        }
        char* text = cJSON_Print(json);
        char tmp[PATH_MAX];
        snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
        FILE* file = text ? fopen(tmp, "w") : NULL;
        int written = file && fputs(text, file) >= 0;
        if (file && fclose(file) != 0) {
            written = 0;
        }
        if (!written || rename(tmp, path) != 0) {
            unlink(tmp);
            LOG_WARN("Could not save MCP trust answer to %s", path);
        }
        free(text);
        cJSON_Delete(json);
    }
    free(path);
}

/* Moves every server of `src` into `dst`; src keeps no ownership of them. */
static void move_servers(MCPClient* dst, MCPClient* src) {
    for (size_t i = 0; i < src->config.servers.count; i++) {
        MCPServerConfig* config = &src->config.servers.data[i];
        if (mcp_client_upsert_server_config(dst, *config) == 0) {
            memset(config, 0, sizeof(*config));
        }
    }
}

/* Adds `src`'s servers to `dst` as never-started entries so they show up with the
 * reason. A name already defined by a trusted source keeps that definition. */
static void add_skipped_servers(MCPClient* dst, MCPClient* src, const char* reason) {
    for (size_t i = 0; i < src->config.servers.count; i++) {
        MCPServerConfig* config = &src->config.servers.data[i];
        int exists = 0;
        for (size_t j = 0; j < dst->config.servers.count; j++) {
            exists |= config->name && dst->config.servers.data[j].name &&
                      strcmp(config->name, dst->config.servers.data[j].name) == 0;
        }
        char* why = strdup(reason);
        if (exists || !why) {
            free(why);
            continue;
        }
        config->enabled = 0;
        config->skip_reason = why;
        if (mcp_client_upsert_server_config(dst, *config) == 0) {
            memset(config, 0, sizeof(*config));
        } else {
            config->skip_reason = NULL;
            free(why);
        }
    }
}

/* Adds the project's servers to `client` if the project is trusted. */
static void merge_project_servers(MCPClient* client, MCPClient* project, const char* root,
                                  const MCPDiscoveryOptions* options) {
    if (project->config.servers.count == 0) {
        return;
    }

    char fingerprint[32];
    servers_fingerprint(&project->config.servers, fingerprint, sizeof(fingerprint));
    int changed = 0;
    int trusted = trust_lookup(root, fingerprint, &changed);
    if (trusted < 0 && options->trust_prompt) {
        trusted = options->trust_prompt(root, &project->config.servers, options->trust_ctx) ? 1 : 0;
        trust_store(root, trusted, fingerprint);
    }

    if (trusted != 1) {
        LOG_WARN("Skipping %zu MCP server(s) from project files in %s: %s", project->config.servers.count,
                 root, trusted == 0 ? "project not trusted" :
                 changed ? "server config changed since it was trusted" : "no stored trust answer and no prompt available");
        add_skipped_servers(client, project,
                            trusted == 0 ? "project not trusted" :
                            changed ? "project servers changed since trusted" : "project not trusted yet");
        return;
    }

    move_servers(client, project);
}

int mcp_client_discover_config(MCPClient* client, const MCPDiscoveryOptions* options) {
    if (!client || !client->initialized || !options) {
        return -1;
    }

    char cwd[PATH_MAX];
    if (options->cwd) {
        snprintf(cwd, sizeof(cwd), "%s", options->cwd);
    } else if (!getcwd(cwd, sizeof(cwd))) {
        return -1;
    }

    /* Resolve symlinks so the walk up to the git root cannot step outside it. */
    char resolved[PATH_MAX];
    if (realpath(cwd, resolved)) {
        snprintf(cwd, sizeof(cwd), "%s", resolved);
    }

    char root[PATH_MAX];
    if (project_scope_git_root(cwd, root, sizeof(root)) != 0) {
        snprintf(root, sizeof(root), "%s", cwd);
    }

    char* user_config = app_home_path("config.json");
    if (user_config) {
        load_file(client, user_config);
        free(user_config);
    }

    char claude_path[PATH_MAX];
    const char* claude_json = options->claude_json_path;
    const char* home = getenv("HOME");
    if (!claude_json && home && snprintf(claude_path, sizeof(claude_path), "%s/.claude.json", home) < (int)sizeof(claude_path)) {
        claude_json = claude_path;
    }
    if (claude_json) {
        load_claude_json(client, claude_json, root, cwd);
    }

    MCPClient project;
    if (mcp_client_init(&project) != 0) {
        return 0;
    }

    char path[PATH_MAX];
    if (find_up(cwd, root, "scaffold.config.json", path, sizeof(path)) == 0) {
        load_file(&project, path);
    }
    if (find_up(cwd, root, ".mcp.json", path, sizeof(path)) == 0) {
        load_file(&project, path);
    }

    merge_project_servers(client, &project, root, options);
    mcp_client_cleanup(&project);
    return 0;
}
