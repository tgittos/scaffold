#include "plugin_protocol.h"
#include "../ui/tui/app/ui.h"
#include "../ui/tui/text/text_c.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* --------------------------------------------------------------------------
 * Message builders
 * -------------------------------------------------------------------------- */

char *plugin_protocol_build_initialize(int protocol_version, const char *mode,
                                       const char *session_id) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;

    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", "initialize");

    cJSON *params = cJSON_CreateObject();
    cJSON_AddNumberToObject(params, "protocol_version", protocol_version);
    if (mode) cJSON_AddStringToObject(params, "mode", mode);
    if (session_id) cJSON_AddStringToObject(params, "session_id", session_id);
    cJSON_AddItemToObject(root, "params", params);

    cJSON_AddNumberToObject(root, "id", 1);

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

char *plugin_protocol_build_hook_event(const char *hook_name, cJSON *params) {
    if (!hook_name) return NULL;

    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;

    cJSON_AddStringToObject(root, "jsonrpc", "2.0");

    char method[128];
    snprintf(method, sizeof(method), "hook/%s", hook_name);
    cJSON_AddStringToObject(root, "method", method);

    if (params) {
        cJSON_AddItemToObject(root, "params", cJSON_Duplicate(params, 1));
    } else {
        cJSON_AddItemToObject(root, "params", cJSON_CreateObject());
    }

    /* id=0 is a placeholder; callers should replace with actual request id */
    cJSON_AddNumberToObject(root, "id", 0);

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

char *plugin_protocol_build_tool_execute(const char *name, const char *arguments) {
    if (!name) return NULL;

    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;

    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", "tool/execute");

    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "name", name);

    if (arguments) {
        cJSON *args = cJSON_Parse(arguments);
        if (args) {
            cJSON_AddItemToObject(params, "arguments", args);
        } else {
            cJSON_AddStringToObject(params, "arguments", arguments);
        }
    } else {
        cJSON_AddItemToObject(params, "arguments", cJSON_CreateObject());
    }

    cJSON_AddItemToObject(root, "params", params);
    cJSON_AddNumberToObject(root, "id", 0);

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

char *plugin_protocol_build_command_execute(const char *name, const char *args) {
    if (!name) return NULL;

    cJSON *root = cJSON_CreateObject();
    cJSON *params = cJSON_CreateObject();
    if (!root || !params) {
        cJSON_Delete(root);
        cJSON_Delete(params);
        return NULL;
    }

    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", "command/execute");
    cJSON_AddStringToObject(params, "name", name);
    cJSON_AddStringToObject(params, "args", args ? args : "");
    cJSON_AddItemToObject(root, "params", params);
    cJSON_AddNumberToObject(root, "id", 0);

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

char *plugin_protocol_build_shutdown(void) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;

    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", "shutdown");
    cJSON_AddItemToObject(root, "params", cJSON_CreateObject());
    cJSON_AddNumberToObject(root, "id", 0);

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}

/* --------------------------------------------------------------------------
 * Response parsers
 * -------------------------------------------------------------------------- */

static ToolParameter *parse_plugin_tool_params(cJSON *params_array, int *count) {
    *count = 0;
    if (!params_array || !cJSON_IsArray(params_array)) return NULL;

    int n = cJSON_GetArraySize(params_array);
    if (n == 0) return NULL;

    ToolParameter *params = calloc(n, sizeof(ToolParameter));
    if (!params) return NULL;

    int parsed = 0;
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, params_array) {
        if (!cJSON_IsObject(item)) continue;

        cJSON *name = cJSON_GetObjectItem(item, "name");
        if (!name || !cJSON_IsString(name)) continue;

        params[parsed].name = strdup(cJSON_GetStringValue(name));

        cJSON *type = cJSON_GetObjectItem(item, "type");
        params[parsed].type = (type && cJSON_IsString(type))
                                  ? strdup(cJSON_GetStringValue(type))
                                  : strdup("string");

        cJSON *desc = cJSON_GetObjectItem(item, "description");
        params[parsed].description = (desc && cJSON_IsString(desc))
                                         ? strdup(cJSON_GetStringValue(desc))
                                         : NULL;

        cJSON *req = cJSON_GetObjectItem(item, "required");
        params[parsed].required = (req && cJSON_IsTrue(req)) ? 1 : 0;

        params[parsed].enum_values = NULL;
        params[parsed].enum_count = 0;
        params[parsed].items_schema = NULL;
        parsed++;
    }

    *count = parsed;
    return params;
}

int plugin_validate_name(const char *name) {
    if (!name || name[0] == '\0') return -1;
    size_t len = strlen(name);
    if (len > 64) return -1;
    /* Must start with a letter */
    if (!((name[0] >= 'a' && name[0] <= 'z') || (name[0] >= 'A' && name[0] <= 'Z'))) return -1;
    /* Allowlist: [a-zA-Z0-9-] */
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-') continue;
        return -1;
    }
    return 0;
}

char *plugin_protocol_parse_error(const char *json) {
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    const char *msg = cJSON_GetStringValue(
        cJSON_GetObjectItem(cJSON_GetObjectItem(root, "error"), "message"));
    char *out = msg ? strdup(msg) : NULL;
    cJSON_Delete(root);
    return out;
}

static int capability_status_valid(const char *status) {
    return strcmp(status, "ready") == 0 || strcmp(status, "partial") == 0 ||
           strcmp(status, "missing") == 0 || strcmp(status, "disabled") == 0;
}

/* Parses the optional result.capabilities object into out->capabilities:
 * each key is a capability name (<= 32 bytes) and its value an object with an
 * optional status (default "missing") and hint (one line, <= 200 bytes).
 * Invalid entries are ignored. */
static void parse_capabilities(cJSON *result, PluginManifest *out) {
    cJSON *caps = cJSON_GetObjectItem(result, "capabilities");
    if (!caps || !cJSON_IsObject(caps)) return;
    int n = cJSON_GetArraySize(caps);
    if (n > PLUGIN_MAX_CAPABILITIES) n = PLUGIN_MAX_CAPABILITIES;
    if (n <= 0) return;

    out->capabilities = calloc((size_t)n, sizeof(PluginCapability));
    if (!out->capabilities) return;

    int count = 0;
    cJSON *cap = NULL;
    cJSON_ArrayForEach(cap, caps) {
        if (count >= n) break;
        const char *name = cap->string;
        if (!name || !name[0] || strlen(name) > PLUGIN_CAPABILITY_NAME_MAX) continue;
        if (!cJSON_IsObject(cap)) continue;

        cJSON *status_item = cJSON_GetObjectItem(cap, "status");
        const char *status = cJSON_IsString(status_item) ? status_item->valuestring : "missing";
        if (!capability_status_valid(status)) {
            ui_printf(UI_ERR, "Warning: plugin '%s': capability '%s' has unknown status '%s'\n",
                      out->name ? out->name : "?", name, status);
            continue;
        }

        char hint[PLUGIN_CAPABILITY_HINT_MAX + 1];
        cJSON *hint_item = cJSON_GetObjectItem(cap, "hint");
        if (cJSON_IsString(hint_item)) {
            plugin_protocol_sanitize_text(hint, sizeof(hint), hint_item->valuestring,
                                          PLUGIN_CAPABILITY_HINT_MAX);
        } else {
            hint[0] = '\0';
        }

        PluginCapability *entry = &out->capabilities[count];
        entry->name = strdup(name);
        entry->status = strdup(status);
        entry->hint = strdup(hint);
        if (!entry->name || !entry->status || !entry->hint) {
            free(entry->name);
            free(entry->status);
            free(entry->hint);
            memset(entry, 0, sizeof(*entry));
            continue;
        }
        count++;
    }

    out->capability_count = count;
    if (count == 0) {
        free(out->capabilities);
        out->capabilities = NULL;
    }
}

int plugin_protocol_parse_manifest(const char *json, PluginManifest *out) {
    if (!json || !out) return -1;
    memset(out, 0, sizeof(PluginManifest));

    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;

    cJSON *result = cJSON_GetObjectItem(root, "result");
    if (!result || !cJSON_IsObject(result)) {
        cJSON_Delete(root);
        return -1;
    }

    cJSON *name = cJSON_GetObjectItem(result, "name");
    if (!name || !cJSON_IsString(name)) {
        cJSON_Delete(root);
        return -1;
    }
    out->name = strdup(cJSON_GetStringValue(name));

    cJSON *version = cJSON_GetObjectItem(result, "version");
    out->version = (version && cJSON_IsString(version))
                       ? strdup(cJSON_GetStringValue(version))
                       : strdup("0.0.0");

    cJSON *desc = cJSON_GetObjectItem(result, "description");
    out->description = (desc && cJSON_IsString(desc))
                           ? strdup(cJSON_GetStringValue(desc))
                           : strdup("");

    cJSON *priority = cJSON_GetObjectItem(result, "priority");
    out->priority = (priority && cJSON_IsNumber(priority))
                        ? (int)cJSON_GetNumberValue(priority)
                        : 500;

    /* Parse hooks array */
    cJSON *hooks = cJSON_GetObjectItem(result, "hooks");
    if (hooks && cJSON_IsArray(hooks)) {
        int n = cJSON_GetArraySize(hooks);
        if (n > 0) {
            out->hooks = calloc(n, sizeof(char *));
            if (out->hooks) {
                int count = 0;
                cJSON *h = NULL;
                cJSON_ArrayForEach(h, hooks) {
                    if (cJSON_IsString(h)) {
                        out->hooks[count++] = strdup(cJSON_GetStringValue(h));
                    }
                }
                out->hook_count = count;
            }
        }
    }

    /* Parse tools array */
    cJSON *tools = cJSON_GetObjectItem(result, "tools");
    if (tools && cJSON_IsArray(tools)) {
        int n = cJSON_GetArraySize(tools);
        if (n > 0) {
            out->tools = calloc(n, sizeof(ToolFunction));
            if (out->tools) {
                int count = 0;
                cJSON *t = NULL;
                cJSON_ArrayForEach(t, tools) {
                    if (!cJSON_IsObject(t)) continue;

                    cJSON *tname = cJSON_GetObjectItem(t, "name");
                    if (!tname || !cJSON_IsString(tname)) continue;

                    out->tools[count].name = strdup(cJSON_GetStringValue(tname));

                    cJSON *tdesc = cJSON_GetObjectItem(t, "description");
                    out->tools[count].description = (tdesc && cJSON_IsString(tdesc))
                                                        ? strdup(cJSON_GetStringValue(tdesc))
                                                        : NULL;

                    cJSON *tparams = cJSON_GetObjectItem(t, "parameters");
                    out->tools[count].parameters = parse_plugin_tool_params(
                        tparams, &out->tools[count].parameter_count);

                    out->tools[count].execute_func = NULL;
                    out->tools[count].cacheable = 0;
                    out->tools[count].thread_safe = 1;
                    count++;
                }
                out->tool_count = count;
            }
        }
    }

    cJSON *commands = cJSON_GetObjectItem(result, "commands");
    if (commands && cJSON_IsArray(commands)) {
        int n = cJSON_GetArraySize(commands);
        if (n > 0) {
            out->commands = calloc(n, sizeof(PluginCommand));
            if (out->commands) {
                int count = 0;
                cJSON *c = NULL;
                cJSON_ArrayForEach(c, commands) {
                    if (!cJSON_IsObject(c)) continue;

                    cJSON *cname = cJSON_GetObjectItem(c, "name");
                    if (!cname || !cJSON_IsString(cname)) continue;
                    if (plugin_validate_name(cJSON_GetStringValue(cname)) != 0) {
                        ui_printf(UI_ERR, "Warning: plugin '%s': command '%s' refused (invalid name)\n",
                                  out->name ? out->name : "?", cJSON_GetStringValue(cname));
                        continue;
                    }

                    cJSON *cdesc = cJSON_GetObjectItem(c, "description");
                    cJSON *cturn = cJSON_GetObjectItem(c, "turn");
                    cJSON *ctimeout = cJSON_GetObjectItem(c, "timeout_ms");

                    char *nm = strdup(cJSON_GetStringValue(cname));
                    char *ds = strdup((cdesc && cJSON_IsString(cdesc))
                                          ? cJSON_GetStringValue(cdesc) : "");
                    if (!nm || !ds) {
                        free(nm);
                        free(ds);
                        continue;
                    }
                    PluginCommand *cmd = &out->commands[count++];
                    cmd->name = nm;
                    cmd->description = ds;
                    cmd->turn = cJSON_IsTrue(cturn) ? 1 : 0;

                    int cap = cmd->turn ? 120000 : 5000;
                    double t = (ctimeout && cJSON_IsNumber(ctimeout))
                                   ? cJSON_GetNumberValue(ctimeout) : 0;
                    cmd->timeout_ms = t < 1 ? 5000 : (t > cap ? cap : (int)t);
                }
                out->command_count = count;
            }
        }
    }

    parse_capabilities(result, out);

    cJSON_Delete(root);
    return 0;
}

const PluginCapability *plugin_manifest_capability(const PluginManifest *manifest, const char *name) {
    if (!manifest || !name) return NULL;
    for (int i = 0; i < manifest->capability_count; i++) {
        if (manifest->capabilities[i].name && strcmp(manifest->capabilities[i].name, name) == 0)
            return &manifest->capabilities[i];
    }
    return NULL;
}

int plugin_capability_is_ready(const PluginCapability *capability) {
    return capability && capability->status && strcmp(capability->status, "ready") == 0;
}

const char *plugin_manifest_unready_hint(const PluginManifest *manifest) {
    if (!manifest) return NULL;
    for (int i = 0; i < manifest->capability_count; i++) {
        const PluginCapability *cap = &manifest->capabilities[i];
        if (!plugin_capability_is_ready(cap) && cap->hint && cap->hint[0]) return cap->hint;
    }
    return NULL;
}

int plugin_protocol_parse_hook_response(const char *json, HookResponse *out) {
    if (!json || !out) return -1;
    out->action = HOOK_CONTINUE;
    out->data = NULL;

    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;

    cJSON *error = cJSON_GetObjectItem(root, "error");
    if (error) {
        cJSON_Delete(root);
        return -1;
    }

    cJSON *result = cJSON_GetObjectItem(root, "result");
    if (!result || !cJSON_IsObject(result)) {
        cJSON_Delete(root);
        return -1;
    }

    cJSON *action = cJSON_GetObjectItem(result, "action");
    if (action && cJSON_IsString(action)) {
        const char *action_str = cJSON_GetStringValue(action);
        if (strcmp(action_str, "stop") == 0) {
            out->action = HOOK_STOP;
        } else if (strcmp(action_str, "skip") == 0) {
            out->action = HOOK_SKIP;
        }
    }

    /* Detach result so caller owns it */
    out->data = cJSON_DetachItemFromObject(root, "result");
    cJSON_Delete(root);
    return 0;
}

int plugin_protocol_parse_tool_result(const char *json, PluginToolResult *out) {
    if (!json || !out) return -1;
    out->success = 0;
    out->result = NULL;

    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;

    cJSON *error = cJSON_GetObjectItem(root, "error");
    if (error) {
        cJSON *msg = cJSON_GetObjectItem(error, "message");
        out->result = (msg && cJSON_IsString(msg))
                          ? strdup(cJSON_GetStringValue(msg))
                          : strdup("Plugin error");
        out->success = 0;
        cJSON_Delete(root);
        return 0;
    }

    cJSON *result = cJSON_GetObjectItem(root, "result");
    if (!result || !cJSON_IsObject(result)) {
        cJSON_Delete(root);
        return -1;
    }

    cJSON *success = cJSON_GetObjectItem(result, "success");
    out->success = (success && cJSON_IsTrue(success)) ? 1 : 0;

    cJSON *res_val = cJSON_GetObjectItem(result, "result");
    if (res_val && cJSON_IsString(res_val)) {
        out->result = strdup(cJSON_GetStringValue(res_val));
    } else if (res_val) {
        out->result = cJSON_PrintUnformatted(res_val);
    } else {
        out->result = strdup("");
    }

    cJSON_Delete(root);
    return 0;
}

int plugin_protocol_parse_command_result(const char *json, PluginCommandResult *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!json) return -1;

    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;

    cJSON *rpc_error = cJSON_GetObjectItem(root, "error");
    if (rpc_error) {
        cJSON *msg = cJSON_GetObjectItem(rpc_error, "message");
        out->error = strdup(cJSON_IsString(msg) ? msg->valuestring : "Plugin error");
        cJSON_Delete(root);
        return out->error ? 0 : -1;
    }

    cJSON *result = cJSON_GetObjectItem(root, "result");
    if (!cJSON_IsObject(result)) {
        cJSON_Delete(root);
        return -1;
    }

    int ok = 1;
    cJSON *err = cJSON_GetObjectItem(result, "error");
    if (cJSON_IsString(err) && err->valuestring[0]) {
        out->error = strdup(err->valuestring);
        ok = out->error != NULL;
    } else {
        cJSON *o = cJSON_GetObjectItem(result, "output");
        cJSON *sub = cJSON_GetObjectItem(result, "submit");
        int has_output = cJSON_IsString(o);
        int has_submit = cJSON_IsString(sub) && sub->valuestring[0];
        if (has_output) out->output = strdup(o->valuestring);
        if (has_submit) out->submit = strdup(sub->valuestring);
        if ((has_output && !out->output) || (has_submit && !out->submit)) {
            ok = 0;
        } else if (!has_output && !has_submit) {
            out->error = strdup("plugin returned no output");
            ok = out->error != NULL;
        }
    }
    cJSON_Delete(root);
    if (!ok) {
        plugin_command_result_cleanup(out);
        return -1;
    }
    return 0;
}

PluginNotifyKind plugin_protocol_parse_notification(const char *json, char **text) {
    *text = NULL;
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    if (!root || cJSON_GetObjectItem(root, "id")) {
        cJSON_Delete(root);
        return PLUGIN_NOTIFY_NONE;
    }
    static const struct { const char *method; PluginNotifyKind kind; } methods[] = {
        {"input/submit", PLUGIN_NOTIFY_INPUT_SUBMIT},
        {"status/set", PLUGIN_NOTIFY_STATUS_SET},
        {"notice", PLUGIN_NOTIFY_NOTICE},
    };
    const char *method = cJSON_GetStringValue(cJSON_GetObjectItem(root, "method"));
    const char *value = cJSON_GetStringValue(
        cJSON_GetObjectItem(cJSON_GetObjectItem(root, "params"), "text"));
    PluginNotifyKind kind = PLUGIN_NOTIFY_NONE;
    for (size_t i = 0; method && value && i < sizeof(methods) / sizeof(methods[0]); i++) {
        if (strcmp(method, methods[i].method) == 0) kind = methods[i].kind;
    }
    if (kind != PLUGIN_NOTIFY_NONE) {
        *text = strdup(value);
        if (!*text) kind = PLUGIN_NOTIFY_NONE;
    }
    cJSON_Delete(root);
    return kind;
}

void plugin_protocol_sanitize_text(char *dst, size_t dst_size, const char *src, size_t max_cells) {
    if (!dst || dst_size == 0) return;
    dst[0] = '\0';
    char *first = src ? strndup(src, strcspn(src, "\r\n")) : NULL;
    if (!first) return;
    /* Truncation leaves valid UTF-8, so a C1 control is exactly C2 80..9F. */
    ui_text_truncate(dst, dst_size, first, max_cells, "");
    free(first);

    size_t n = 0;
    for (const unsigned char *c = (const unsigned char *)dst; *c; c++) {
        if (c[0] == 0xC2 && c[1] >= 0x80 && c[1] <= 0x9F) {
            c++;
        } else if (*c == '\t') {
            dst[n++] = ' ';
        } else if (*c >= 0x20 && *c != 0x7f) {
            dst[n++] = (char)*c;
        }
    }
    dst[n] = '\0';
}

#define NOTICE_MAX_BYTES 512

void plugin_protocol_show_notice_text(const char *plugin_name, const char *text) {
    char line[NOTICE_MAX_BYTES + 1];
    plugin_protocol_sanitize_text(line, sizeof(line), text, NOTICE_MAX_BYTES);
    if (line[0]) ui_notice(UI_WARN, "%s: %s", plugin_name ? plugin_name : "?", line);
}

void plugin_protocol_show_notice(const char *plugin_name, const char *json) {
    cJSON *root = json ? cJSON_Parse(json) : NULL;
    const char *notice = cJSON_GetStringValue(
        cJSON_GetObjectItem(cJSON_GetObjectItem(root, "result"), "notice"));
    if (notice) plugin_protocol_show_notice_text(plugin_name, notice);
    cJSON_Delete(root);
}

/* --------------------------------------------------------------------------
 * Cleanup
 * -------------------------------------------------------------------------- */

void plugin_manifest_cleanup(PluginManifest *manifest) {
    if (!manifest) return;

    free(manifest->name);
    free(manifest->version);
    free(manifest->description);

    for (int i = 0; i < manifest->hook_count; i++) {
        free(manifest->hooks[i]);
    }
    free(manifest->hooks);

    for (int i = 0; i < manifest->tool_count; i++) {
        free(manifest->tools[i].name);
        free(manifest->tools[i].description);
        for (int j = 0; j < manifest->tools[i].parameter_count; j++) {
            free(manifest->tools[i].parameters[j].name);
            free(manifest->tools[i].parameters[j].type);
            free(manifest->tools[i].parameters[j].description);
        }
        free(manifest->tools[i].parameters);
    }
    free(manifest->tools);

    for (int i = 0; i < manifest->command_count; i++) {
        free(manifest->commands[i].name);
        free(manifest->commands[i].description);
    }
    free(manifest->commands);

    for (int i = 0; i < manifest->capability_count; i++) {
        free(manifest->capabilities[i].name);
        free(manifest->capabilities[i].status);
        free(manifest->capabilities[i].hint);
    }
    free(manifest->capabilities);

    memset(manifest, 0, sizeof(PluginManifest));
}

void plugin_tool_result_cleanup(PluginToolResult *result) {
    if (!result) return;
    free(result->result);
    memset(result, 0, sizeof(PluginToolResult));
}

void plugin_command_result_cleanup(PluginCommandResult *result) {
    if (!result) return;
    free(result->output);
    free(result->submit);
    free(result->error);
    memset(result, 0, sizeof(*result));
}
