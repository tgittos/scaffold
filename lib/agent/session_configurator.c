#define LOG_MODULE     LOG_MOD_AGENT
#define LOG_MODULE_STR "agent"
#include "../util/log.h"
#include "session_configurator.h"
#include "../util/config.h"
#include "../util/prompt_loader.h"
#include "../util/app_home.h"
#include "../llm/model_capabilities.h"
#include "../llm/llm_provider.h"
#include "../llm/providers/codex_provider.h"
#include "../llm/embeddings_service.h"
#include "../auth/openai_login.h"
#include "../llm/llm_client.h"
#include <mbedtls/platform_util.h>
#include "../db/oauth2_store.h"
#include "../ui/tui/app/ui.h"
#include "../ui/slash_commands.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CODEX_DEFAULT_MODEL "gpt-5.3-codex"

/* Persistent db_path for the credential provider callback */
static char *s_codex_db_path = NULL;

static int is_codex_url(const char *url) {
    return url && strstr(url, CODEX_URL_PATTERN) != NULL;
}

typedef struct {
    char *data;
    size_t len;
    int failed;
} TextOut;

__attribute__((format(__printf__, 2, 3)))
static void out_printf(TextOut *out, const char *fmt, ...) {
    if (out->failed) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *grown = n < 0 ? NULL : realloc(out->data, out->len + (size_t)n + 1);
    if (grown == NULL) {
        out->failed = 1;
        return;
    }
    out->data = grown;
    va_start(ap, fmt);
    vsnprintf(out->data + out->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    out->len += (size_t)n;
}

#define SELF_FIELD_MAX 200

/* Length of the valid UTF-8 sequence at s, or 0 when it is invalid. */
static size_t utf8_seq_len(const unsigned char *s) {
    unsigned char lo = 0x80, hi = 0xBF;
    size_t n;
    if (s[0] < 0x80) return 1;
    if (s[0] >= 0xC2 && s[0] <= 0xDF) {
        n = 2;
    } else if (s[0] >= 0xE0 && s[0] <= 0xEF) {
        n = 3;
        if (s[0] == 0xE0) lo = 0xA0;
        if (s[0] == 0xED) hi = 0x9F;
    } else if (s[0] >= 0xF0 && s[0] <= 0xF4) {
        n = 4;
        if (s[0] == 0xF0) lo = 0x90;
        if (s[0] == 0xF4) hi = 0x8F;
    } else {
        return 0;
    }
    if (s[1] < lo || s[1] > hi) return 0;
    for (size_t i = 2; i < n; i++) {
        if (s[i] < 0x80 || s[i] > 0xBF) return 0;
    }
    return n;
}

/* Plugin-supplied text lands in the system prompt: one line, valid UTF-8,
 * whitespace and control runs collapsed to one space, at most SELF_FIELD_MAX
 * bytes. Returns the length written to dst. */
static size_t sanitize_field(char dst[SELF_FIELD_MAX + 1], const char *src) {
    size_t len = 0;
    int space = 0;
    const unsigned char *p = (const unsigned char *)(src ? src : "");
    while (*p) {
        size_t n = utf8_seq_len(p);
        if (n == 0) {
            p++;
            continue;
        }
        int blank = n == 1 ? (*p <= ' ' || *p == 0x7F) : (n == 2 && p[0] == 0xC2 && p[1] < 0xA0);
        if (blank) {
            space = len > 0;
        } else {
            if (len + n + (size_t)space > SELF_FIELD_MAX) break;
            if (space) dst[len++] = ' ';
            memcpy(dst + len, p, n);
            len += n;
            space = 0;
        }
        p += n;
    }
    dst[len] = '\0';
    return len;
}

static void write_plugin_line(TextOut *out, const PluginManager *mgr, int index, int repl) {
    const PluginManifest *m = &mgr->plugins[index].manifest;
    char name[SELF_FIELD_MAX + 1], field[SELF_FIELD_MAX + 1];
    sanitize_field(name, m->name);
    out_printf(out, "- %s", name);
    if (sanitize_field(field, m->version) > 0) out_printf(out, " %s", field);
    out_printf(out, ":");
    size_t dlen = sanitize_field(field, m->description);
    if (dlen > 0) out_printf(out, " %s%s", field, field[dlen - 1] == '.' ? "" : ".");

    const char *sep = " Commands: ";
    for (int c = 0; repl && c < m->command_count; c++) {
        if (slash_command_plugin_shadowed(mgr, index, c)) continue;
        char cmd[SELF_FIELD_MAX + 1];
        sanitize_field(cmd, m->commands[c].name);
        out_printf(out, "%s/%s", sep, cmd);
        if (sanitize_field(field, m->commands[c].description) > 0) out_printf(out, " (%s)", field);
        sep = ", ";
    }
    if (sep[0] == ',') out_printf(out, ".");

    sep = " Tools: ";
    for (int t = 0; t < m->tool_count; t++) {
        sanitize_field(field, m->tools[t].name);
        out_printf(out, "%s" PLUGIN_TOOL_PREFIX "%s_%s", sep, name, field);
        sep = ", ";
    }
    if (sep[0] == ',') out_printf(out, ".");
    out_printf(out, "\n");
}

char *session_configurator_self_section(const PluginManager *mgr, int repl) {
    TextOut text = {0};
    TextOut *out = &text;

    if (repl) {
        out_printf(out, "- REPL commands:");
        for (size_t i = 0; i < SLASH_COMMAND_COUNT; i++) {
            const char *desc = SLASH_COMMAND_TABLE[i].description;
            const char *alias = strstr(desc, "(alias for ");
            out_printf(out, alias ? "%s /%s %s" : "%s /%s (%s)", i ? "," : "",
                       SLASH_COMMAND_TABLE[i].name, alias ? alias : desc);
        }
        out_printf(out, ".\n");
    }

    int header = 0;
    for (int i = 0; mgr && i < mgr->count; i++) {
        if (!mgr->plugins[i].initialized) continue;
        if (!header) {
            out_printf(out, "- Loaded plugins (plugin system and bundled plugins: /zip/docs/plugins.md):\n");
            header = 1;
        }
        write_plugin_line(out, mgr, i, repl);
    }

    if (text.failed || text.len == 0) {
        free(text.data);
        return NULL;
    }
    return text.data;
}

APIType session_configurator_detect_api_type(const char* api_url) {
    if (api_url == NULL) return API_TYPE_LOCAL;

    if (is_codex_url(api_url))
        return API_TYPE_OPENAI;
    if (strstr(api_url, "api.openai.com") != NULL)
        return API_TYPE_OPENAI;
    if (strstr(api_url, "api.anthropic.com") != NULL)
        return API_TYPE_ANTHROPIC;
    return API_TYPE_LOCAL;
}

int session_configurator_load(AgentSession* session) {
    if (session == NULL) return -1;

    if (config_init() != 0) {
        ui_printf(UI_ERR, "Error: Failed to initialize configuration system\n");
        return -1;
    }

    agent_config_t *config = config_get();
    if (!config) {
        ui_printf(UI_ERR, "Error: Failed to get configuration instance\n");
        return -1;
    }

    session->model_registry = get_model_registry();

    embeddings_service_t* embeddings = services_get_embeddings(session->services);
    if (embeddings) {
        embeddings_service_reinitialize(embeddings);
    }

    if (session->system_prompt_override) {
        session->session_data.config.system_prompt = strdup(session->system_prompt_override);
        LOG_DEBUG("Using system prompt override from -p flag (%zu chars)",
                    strlen(session->system_prompt_override));
    } else {
        char *live = session_configurator_self_section(&session->plugin_manager,
                                                       session->slash_commands_enabled);
        load_system_prompt(&session->session_data.config.system_prompt, live);
        free(live);
    }

    if (config->api_url) {
        session->session_data.config.api_url = strdup(config->api_url);
        if (session->session_data.config.api_url == NULL) return -1;
    }

    if (config->model) {
        session->session_data.config.model = strdup(config->model);
        if (session->session_data.config.model == NULL) return -1;
    }

    if (session->model_override) {
        const char *resolved = config_resolve_model(session->model_override);
        if (resolved) {
            char *dup = strdup(resolved);
            if (dup) {
                free(session->session_data.config.model);
                session->session_data.config.model = dup;
                config_set("model", resolved);
            }
        }
    }

    if (config->api_key) {
        session->session_data.config.api_key = strdup(config->api_key);
        if (session->session_data.config.api_key == NULL) return -1;
    }

    if (is_codex_url(session->session_data.config.api_url)) {
        char *db = app_home_path("oauth2.db");
        if (db) {
            if (!openai_is_logged_in(db)) {
                ui_printf(UI_ERR, "Error: Codex URL requires OpenAI authentication.\n");
                ui_printf(UI_ERR, "   Run: scaffold --login\n");
                free(db);
                return -1;
            }
            char oauth_token[OAUTH2_MAX_TOKEN_LEN] = {0};
            char account_id[OAUTH2_MAX_ACCOUNT_ID_LEN] = {0};
            if (openai_get_codex_credentials(db, oauth_token, sizeof(oauth_token),
                                              account_id, sizeof(account_id)) == 0) {
                free(session->session_data.config.api_key);
                session->session_data.config.api_key = strdup(oauth_token);
                codex_set_account_id(account_id);
                free(s_codex_db_path);
                s_codex_db_path = strdup(db);
                llm_client_set_credential_provider(openai_refresh_credential, s_codex_db_path);
                LOG_DEBUG("Using OAuth credentials for Codex API (account: %s)", account_id);
                mbedtls_platform_zeroize(oauth_token, sizeof(oauth_token));
            } else {
                ui_printf(UI_ERR, "Error: OAuth tokens found but credential retrieval failed.\n");
                ui_printf(UI_ERR, "   Try: scaffold --logout && scaffold --login\n");
                free(db);
                return -1;
            }
            free(db);
        }
    }

    session->session_data.config.context_window = config->context_window;
    session->session_data.config.max_tokens = config->max_tokens;
    session->session_data.config.enable_streaming = config->enable_streaming;

    /* Codex Responses API only works with streaming; the buffered code path
       sends OpenAI Chat Completions format which Codex rejects. */
    if (is_codex_url(session->session_data.config.api_url)) {
        if (!session->session_data.config.enable_streaming) {
            LOG_DEBUG("Forcing streaming=true for Codex API (non-streaming not supported)");
            session->session_data.config.enable_streaming = 1;
        }
        /* Codex subscription API only accepts the default Codex model */
        free(session->session_data.config.model);
        session->session_data.config.model = strdup(CODEX_DEFAULT_MODEL);
        LOG_DEBUG("Forcing model to %s for Codex API", CODEX_DEFAULT_MODEL);
    }

    session->session_data.config.api_type = session_configurator_detect_api_type(
        session->session_data.config.api_url);

    switch (session->session_data.config.api_type) {
    case API_TYPE_OPENAI:
        session->session_data.config.max_tokens_param = "max_completion_tokens";
        break;
    case API_TYPE_ANTHROPIC:
    case API_TYPE_LOCAL:
        session->session_data.config.max_tokens_param = "max_tokens";
        break;
    }

    /* CLI --context-window always wins */
    if (session->context_window_override > 0) {
        session->session_data.config.context_window = session->context_window_override;
        LOG_DEBUG("Context window overridden by --context-window flag: %d tokens",
                    session->context_window_override);
    /* 8192 is the "not configured" sentinel; replace with model-specific window when available */
    } else if (session->session_data.config.context_window == 8192) {
        ModelRegistry* registry = session->model_registry;
        if (registry && session->session_data.config.model) {
            ModelCapabilities* model = detect_model_capabilities(registry, session->session_data.config.model);
            if (model && model->max_context_length > 0) {
                session->session_data.config.context_window = model->max_context_length;
                LOG_DEBUG("Auto-configured context window from model capabilities: %d tokens for model %s",
                            model->max_context_length, session->session_data.config.model);
            } else {
                LOG_DEBUG("Using default context window (%d tokens) - no model capabilities found for model %s",
                            session->session_data.config.context_window,
                            session->session_data.config.model ? session->session_data.config.model : "unknown");
            }
        }
    }

    return 0;
}

void session_configurator_cleanup(void) {
    free(s_codex_db_path);
    s_codex_db_path = NULL;
}
