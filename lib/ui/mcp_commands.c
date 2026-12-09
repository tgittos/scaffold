#include "mcp_commands.h"
#include "terminal.h"
#include "../agent/session.h"
#include "../mcp/mcp_oauth.h"
#include "../mcp/mcp_signin.h"
#include "tui/app/ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Pure helpers ---- */

int mcp_panel_actions(const MCPServerInfo *info, int signed_in, const char *out[4]) {
    int n = 0;
    switch (info->status) {
        case MCP_STATUS_NEEDS_AUTH:
            out[n++] = "signin";
            if (signed_in) out[n++] = "signout";
            out[n++] = "reconnect";
            break;
        case MCP_STATUS_CONNECTED:
            if (signed_in) out[n++] = "signout";
            out[n++] = "reconnect";
            break;
        case MCP_STATUS_FAILED:
            out[n++] = "reconnect";
            break;
        case MCP_STATUS_CONNECTING:
        case MCP_STATUS_SKIPPED:
            break;
    }
    out[n++] = "back";
    return n;
}

void mcp_panel_row(const MCPServerInfo *info, char *label, size_t label_size, char *hint, size_t hint_size) {
    if (info->status == MCP_STATUS_CONNECTED) {
        snprintf(label, label_size, "%s  %s (%zu tools)", info->name, mcp_status_label(info->status), info->tool_count);
    } else {
        snprintf(label, label_size, "%s  %s", info->name, mcp_status_label(info->status));
    }
    snprintf(hint, hint_size, "%s%s%s", info->reason, info->reason[0] && info->source[0] ? " \xc2\xb7 " : "", info->source);
}

static const char *action_label(const char *value) {
    if (strcmp(value, "signin") == 0) return "Sign in";
    if (strcmp(value, "signout") == 0) return "Sign out";
    if (strcmp(value, "reconnect") == 0) return "Reconnect";
    return "Back";
}

/* ---- Panel ---- */

/* One panel is open at a time: it replaces the prompt. */
static struct {
    AgentSession *session;
    char name[128];
} g_panel;

static const MCPServerInfo *find_info(const MCPServerInfo *infos, size_t n, const char *name) {
    for (size_t i = 0; i < n; i++) {
        if (strcmp(infos[i].name, name) == 0) return &infos[i];
    }
    return NULL;
}

static const MCPServerConfig *find_config(MCPClient *client, const char *name) {
    for (size_t i = 0; i < client->config.servers.count; i++) {
        const MCPServerConfig *c = &client->config.servers.data[i];
        if (c->name && strcmp(c->name, name) == 0) return c;
    }
    return NULL;
}

static int show_servers(AgentSession *session);
static void on_action(const char *value, void *ctx);

static void on_server(const char *name, void *ctx) {
    AgentSession *session = ctx;
    size_t n = 0;
    MCPServerInfo *infos = mcp_client_snapshot(&session->mcp_client, &n);
    const MCPServerInfo *info = find_info(infos, n, name);
    const MCPServerConfig *config = find_config(&session->mcp_client, name);
    if (!info || !config) {
        free(infos);
        show_servers(session);
        return;
    }
    snprintf(g_panel.name, sizeof(g_panel.name), "%s", name);
    int signed_in = config->type != MCP_SERVER_STDIO && config->url && mcp_oauth_has_tokens(config);
    const char *values[4];
    int count = mcp_panel_actions(info, signed_in, values);
    UiChoice choices[4];
    for (int i = 0; i < count; i++) {
        choices[i] = (UiChoice){ action_label(values[i]), values[i], NULL };
    }
    char title[640];
    snprintf(title, sizeof(title), "%s\n%s%s%s", info->name, mcp_status_label(info->status),
             info->reason[0] ? ": " : "", info->reason);
    ui_choose_ex(title, choices, count, values[0], on_action, NULL, session);
    free(infos);
}

static int show_servers(AgentSession *session) {
    size_t n = 0;
    MCPServerInfo *infos = mcp_client_snapshot(&session->mcp_client, &n);
    if (!infos || n == 0) {
        free(infos);
        return -1;
    }
    char (*labels)[300] = calloc(n, sizeof(*labels));
    char (*hints)[600] = calloc(n, sizeof(*hints));
    UiChoice *choices = calloc(n, sizeof(*choices));
    int rc = -1;
    if (labels && hints && choices) {
        for (size_t i = 0; i < n; i++) {
            mcp_panel_row(&infos[i], labels[i], sizeof(labels[i]), hints[i], sizeof(hints[i]));
            choices[i] = (UiChoice){ labels[i], infos[i].name, hints[i][0] ? hints[i] : NULL };
        }
        rc = ui_choose_ex("MCP servers\nEnter manages a server, Esc closes", choices, (int)n, NULL,
                          on_server, NULL, session);
    }
    free(labels);
    free(hints);
    free(choices);
    free(infos);
    return rc;
}

/* ---- Sign in ---- */

/* Read by the sign-in worker thread; written only on the UI thread after the previous
 * worker has been joined, so it never changes under a running worker. */
typedef struct {
    AgentSession *session;
    char name[128];
} SignInCtx;

static SignInCtx g_signin;

static void signin_cancelled(void *ctx) {
    SignInCtx *sc = ctx;
    mcp_signin_cancel(sc->session->mcp_client.signin);
    ui_notice(UI_INFO, "Sign-in to %s cancelled", sc->name);
}

static void pending_chosen(const char *value, void *ctx) {
    (void)value;
    signin_cancelled(ctx);
}

static void show_pending(SignInCtx *sc, const char *detail) {
    char title[2400];
    snprintf(title, sizeof(title), "Signing in to %s\n%s", sc->name, detail);
    UiChoice cancel[] = {{ "Cancel sign-in", "cancel", NULL }};
    ui_choose_ex(title, cancel, 1, "cancel", pending_chosen, signin_cancelled, sc);
}

static void signin_on_url(const char *url, void *ctx) {
    char detail[2200];
    snprintf(detail, sizeof(detail), "Finish in your browser. If it did not open, visit:\n%s", url);
    show_pending(ctx, detail);
}

static void signin_on_done(int ok, int cancelled, const char *message, void *ctx) {
    SignInCtx *sc = ctx;
    if (cancelled) {
        return;
    }
    if (ok) {
        mcp_client_reconnect_server(&sc->session->mcp_client, sc->name);
        ui_notice(UI_INFO, "Signed in to %s", sc->name);
    } else {
        ui_notice(UI_ERROR, "Sign-in to %s failed: %s", sc->name, message);
    }
    show_servers(sc->session);
}

static void start_signin(AgentSession *session) {
    MCPClient *client = &session->mcp_client;
    const MCPServerConfig *config = find_config(client, g_panel.name);
    if (!config) {
        return;
    }
    size_t n = 0;
    MCPServerInfo *infos = mcp_client_snapshot(client, &n);
    const MCPServerInfo *info = find_info(infos, n, g_panel.name);
    mcp_signin_free(client->signin);
    client->signin = NULL;
    g_signin.session = session;
    snprintf(g_signin.name, sizeof(g_signin.name), "%s", g_panel.name);
    McpSignInHooks hooks = {
        .on_url = signin_on_url,
        .open_browser = mcp_signin_open_browser,
        .on_done = signin_on_done,
        .ctx = &g_signin,
        .extra_scope = info ? info->auth_scope : NULL,
    };
    /* The pending panel goes up first so the URL panel the worker posts replaces it. */
    show_pending(&g_signin, "Contacting the server...");
    client->signin = mcp_signin_start(config, &hooks);
    if (!client->signin) {
        ui_notice(UI_ERROR, "Cannot start sign-in to %s", g_signin.name);
        show_servers(session);
    }
    free(infos);
}

/* ---- Reconnect and sign out ---- */

typedef struct {
    AgentSession *session;
    char name[128];
    int sign_out;
} ReconnectJob;

static void reconnect_job(void *arg) {
    ReconnectJob *job = arg;
    MCPClient *client = &job->session->mcp_client;
    if (job->sign_out) {
        mcp_client_sign_out(client, job->name);
    } else {
        mcp_client_reconnect_server(client, job->name);
    }
    size_t n = 0;
    MCPServerInfo *infos = mcp_client_snapshot(client, &n);
    const MCPServerInfo *info = find_info(infos, n, job->name);
    if (info) {
        ui_notice(UI_INFO, "%s: %s%s%s", info->name, mcp_status_label(info->status),
                  info->reason[0] ? " - " : "", info->reason);
    }
    free(infos);
    show_servers(job->session);
    free(job);
}

static void start_reconnect(AgentSession *session, int sign_out) {
    ReconnectJob *job = calloc(1, sizeof(*job));
    if (!job) {
        return;
    }
    job->session = session;
    job->sign_out = sign_out;
    snprintf(job->name, sizeof(job->name), "%s", g_panel.name);
    ui_notice(UI_INFO, "%s %s...", sign_out ? "Signing out of" : "Reconnecting", job->name);
    if (mcp_client_start_action(&session->mcp_client, reconnect_job, job) != 0) {
        free(job);
        show_servers(session);
    }
}

static void on_action(const char *value, void *ctx) {
    AgentSession *session = ctx;
    if (strcmp(value, "signin") == 0) {
        start_signin(session);
    } else if (strcmp(value, "signout") == 0) {
        start_reconnect(session, 1);
    } else if (strcmp(value, "reconnect") == 0) {
        start_reconnect(session, 0);
    } else {
        show_servers(session);
    }
}

/* ---- Command ---- */

int process_mcp_command(const char *args, AgentSession *session) {
    (void)args;
    if (session == NULL || !session->mcp_client.initialized) {
        ui_printf(UI_OUT, "  No session available\n");
        return 0;
    }

    if (show_servers(session) == 0) {
        return 0;
    }

    size_t count = 0;
    MCPServerInfo *infos = mcp_client_snapshot(&session->mcp_client, &count);

    ui_printf(UI_OUT, "\n" TERM_BOLD "MCP servers" TERM_RESET "\n");
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    if (count == 0) {
        ui_printf(UI_OUT, "  No MCP servers configured\n\n");
        free(infos);
        return 0;
    }

    for (size_t i = 0; i < count; i++) {
        const MCPServerInfo *s = &infos[i];
        ui_printf(UI_OUT, "  " TERM_BOLD "%s" TERM_RESET "  %s", s->name, mcp_status_label(s->status));
        if (s->status == MCP_STATUS_CONNECTED) {
            ui_printf(UI_OUT, " (%zu tools)", s->tool_count);
        }
        ui_printf(UI_OUT, "\n");
        if (s->source[0]) {
            ui_printf(UI_OUT, "    Source: %s\n", s->source);
        }
        if (s->reason[0]) {
            ui_printf(UI_OUT, "    Reason: %s\n", s->reason);
        }
        if (s->log_path[0]) {
            ui_printf(UI_OUT, "    Log: %s\n", s->log_path);
        }
    }
    ui_printf(UI_OUT, "\n");
    free(infos);
    return 0;
}
