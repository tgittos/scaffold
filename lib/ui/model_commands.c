#include "model_commands.h"
#include "../agent/session.h"
#include "../util/config.h"
#include "../util/ansi_codes.h"
#include "../llm/model_capabilities.h"
#include "../agent/session_configurator.h"
#include "status_line.h"
#include "tui/app/ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Host part of a URL: after "://" (or the start) up to the next '/'. */
static void url_host_into(const char *url, char *buf, size_t size) {
    if (size == 0) return;
    if (!url) { buf[0] = '\0'; return; }
    const char *host = strstr(url, "://");
    host = host ? host + 3 : url;
    const char *end = strchr(host, '/');
    size_t len = end ? (size_t)(end - host) : strlen(host);
    if (len >= size) len = size - 1;
    memcpy(buf, host, len);
    buf[len] = '\0';
}

static void print_current_model(AgentSession *session) {
    ui_printf(UI_OUT, "Current model: %s\nAPI URL: %s\n",
              session->session_data.config.model ? session->session_data.config.model : "(unset)",
              session->session_data.config.api_url ? session->session_data.config.api_url : "(unset)");
    size_t count = config_model_config_count();
    if (count == 0) {
        ui_printf(UI_OUT, "Define model_configs in your config file to pick from a list.\n");
        return;
    }
    for (size_t i = 0; i < count; i++) {
        const model_config_t *entry = config_model_config_at(i);
        if (!entry || !entry->name || !entry->model) continue;
        ui_printf(UI_OUT, "  %s: %s (%s)\n", entry->name, entry->model,
                  entry->api_url ? entry->api_url : "current URL");
    }
}

static void show_model_list(AgentSession *session) {
    size_t count = config_model_config_count();
    if (count == 0) {
        ui_printf(UI_OUT, "No model configs defined.\n");
        ui_printf(UI_OUT, "Define model_configs in your config file to pick from a list.\n");
        return;
    }
    const char *current = session->session_data.config.model;
    const char *current_url = session->session_data.config.api_url;
    for (size_t i = 0; i < count; i++) {
        const model_config_t *entry = config_model_config_at(i);
        if (!entry || !entry->name || !entry->model) continue;
        int active = current && strcmp(current, entry->model) == 0 &&
                     (!entry->api_url || (current_url && strcmp(current_url, entry->api_url) == 0));
        ui_printf(UI_OUT, "  %s : %s", entry->name, entry->model);
        if (entry->api_url)
            ui_printf(UI_OUT, " (%s)", entry->api_url);
        if (entry->context_window > 0)
            ui_printf(UI_OUT, " (%d)", entry->context_window);
        if (active)
            ui_printf(UI_OUT, " (active)");
        ui_printf(UI_OUT, "\n");
    }
}

static void apply_model_pick(const char *name, AgentSession *session) {
    const model_config_t *entry = config_find_model_config(name);
    const char *model_id = entry ? entry->model : name;
    const char *entry_api_url = entry ? entry->api_url : NULL;
    int explicit_window = entry ? entry->context_window : 0;

    if (!model_id || !*model_id) {
        ui_printf(UI_OUT, "Error: no model given\n");
        return;
    }

    const char *prev_url = session->session_data.config.api_url;
    int url_changed = entry_api_url && (!prev_url || strcmp(prev_url, entry_api_url) != 0);
    const char *eff_url = entry_api_url ? entry_api_url : prev_url;
    APIType eff_type = session_configurator_detect_api_type(eff_url);

    int eff_window = session->session_data.config.context_window;
    if (explicit_window > 0) {
        eff_window = explicit_window;
    } else if (session->model_registry) {
        ModelCapabilities *caps = detect_model_capabilities(session->model_registry, model_id);
        if (caps && caps->max_context_length > 0)
            eff_window = caps->max_context_length;
    }

    int is_claude = strstr(model_id, "claude") != NULL;
    if (eff_type == API_TYPE_ANTHROPIC && !is_claude) {
        ui_printf(UI_OUT, "Cannot switch to '%s': the effective API URL points to Anthropic.\n"
                      "Only Claude models are compatible with the Anthropic API.\n", model_id);
        return;
    }
    if (eff_type != API_TYPE_ANTHROPIC && is_claude) {
        ui_printf(UI_OUT, "Cannot switch to '%s': the effective API URL does not point to Anthropic.\n"
                      "Update api_url in your config file to use Anthropic models.\n", model_id);
        return;
    }

    char *new_model = strdup(model_id);
    if (!new_model) {
        ui_printf(UI_OUT, "Error: out of memory switching model\n");
        return;
    }
    char *new_url = NULL;
    if (entry_api_url) {
        new_url = strdup(entry_api_url);
        if (!new_url) {
            free(new_model);
            ui_printf(UI_OUT, "Error: out of memory switching model\n");
            return;
        }
    }

    free(session->session_data.config.model);
    session->session_data.config.model = new_model;
    if (new_url) {
        free(session->session_data.config.api_url);
        session->session_data.config.api_url = new_url;
    }
    session->session_data.config.context_window = eff_window;
    session->session_data.config.api_type = eff_type;
    session->session_data.config.max_tokens_param =
        (eff_type == API_TYPE_OPENAI) ? "max_completion_tokens" : "max_tokens";

    config_set("model", model_id);
    if (url_changed)
        config_set("api_url", entry_api_url);
    if (explicit_window > 0 && explicit_window != config_get_int("context_window", -1)) {
        char buf[32];
        snprintf(buf, sizeof(buf), "%d", explicit_window);
        config_set("context_window", buf);
    }

    const char *k = config_get_string("api_key");
    if (k) {
        char *new_key = strdup(k);
        if (new_key) {
            free(session->session_data.config.api_key);
            session->session_data.config.api_key = new_key;
        }
    }
    if (eff_type != API_TYPE_LOCAL &&
        (!session->session_data.config.api_key || !*session->session_data.config.api_key))
        ui_printf(UI_OUT, "Warning: no API key selected for the effective API URL.\n");

    agent_config_t *cfg = config_get();
    if (cfg && cfg->config_loaded && cfg->config_file_path &&
        config_save_to_file(cfg->config_file_path) != 0)
        ui_printf(UI_OUT, "Warning: model switched but not saved to %s\n", cfg->config_file_path);

    status_line_set_model(session->session_data.config.model,
                          session->session_data.config.context_window);

    ui_printf(UI_OUT, "Switched to " TERM_BOLD "%s" TERM_RESET,
              entry ? entry->name : model_id);
    if (url_changed) {
        char host_buf[256];
        url_host_into(entry_api_url, host_buf, sizeof(host_buf));
        ui_printf(UI_OUT, " (URL: %s)", host_buf);
    }
    ui_printf(UI_OUT, "\n");
}

static void choose_model(const char *value, void *ctx) { apply_model_pick(value, ctx); }

static int open_model_choice(AgentSession *session) {
    size_t count = config_model_config_count();
    if (count == 0) {
        print_current_model(session);
        return -1;
    }

    UiChoice *choices = calloc(count, sizeof(*choices));
    char (*labels)[64] = calloc(count, sizeof(*labels));
    char (*hints)[512] = calloc(count, sizeof(*hints));
    if (!choices || !labels || !hints) {
        free(choices);
        free(labels);
        free(hints);
        print_current_model(session);
        return -1;
    }

    const char *initial = NULL;
    for (size_t i = 0; i < count; i++) {
        const model_config_t *entry = config_model_config_at(i);
        if (!entry || !entry->name || !entry->model) {
            choices[i].label = "(invalid)";
            choices[i].value = entry && entry->name ? entry->name : "";
            choices[i].hint = NULL;
            continue;
        }
        snprintf(labels[i], sizeof(labels[i]), "%s", entry->name);
        char *hint = hints[i];
        size_t used = 0;
        used += (size_t)snprintf(hint + used, sizeof(hints[i]) - used, "%s", entry->model);
        if (used > sizeof(hints[i]) - 1) used = sizeof(hints[i]) - 1;
        if (entry->api_url) {
            char host_buf[256];
            url_host_into(entry->api_url, host_buf, sizeof(host_buf));
            used += (size_t)snprintf(hint + used, sizeof(hints[i]) - used, " · %s", host_buf);
            if (used > sizeof(hints[i]) - 1) used = sizeof(hints[i]) - 1;
        }
        if (entry->context_window > 0) {
            if (entry->context_window % 1024 == 0) {
                used += (size_t)snprintf(hint + used, sizeof(hints[i]) - used, " · %dk",
                                         entry->context_window / 1024);
                if (used > sizeof(hints[i]) - 1) used = sizeof(hints[i]) - 1;
            } else {
                used += (size_t)snprintf(hint + used, sizeof(hints[i]) - used, " · %d",
                                         entry->context_window);
                if (used > sizeof(hints[i]) - 1) used = sizeof(hints[i]) - 1;
            }
        }
        choices[i].label = labels[i];
        choices[i].value = entry->name;
        choices[i].hint = hints[i];

        if (!initial && session->session_data.config.model &&
            strcmp(session->session_data.config.model, entry->model) == 0 &&
            (!entry->api_url || (session->session_data.config.api_url &&
                                 strcmp(session->session_data.config.api_url, entry->api_url) == 0)))
            initial = entry->name;
    }

    int result = ui_choose("Model", choices, (int)count, initial, choose_model, session);
    free(choices);
    free(labels);
    free(hints);
    return result;
}

int process_model_command(const char *args, AgentSession *session) {
    if (!args || !session) return -1;

    if (*args == '\0') {
        if (open_model_choice(session) == 0) return 0;
        /* open_model_choice() already printed the fallback when there are
           no configs; print it here only for the no-terminal-sink path. */
        if (config_model_config_count() > 0)
            print_current_model(session);
        return 0;
    }

    if (strcmp(args, "list") == 0) {
        show_model_list(session);
        return 0;
    }

    apply_model_pick(args, session);
    return 0;
}
