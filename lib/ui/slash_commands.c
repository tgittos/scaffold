#include "slash_commands.h"
#include "memory_commands.h"
#include "mode_commands.h"
#include "model_commands.h"
#include "recap_command.h"
#include "task_commands.h"
#include "agent_commands.h"
#include "mcp_commands.h"
#include "goal_commands.h"
#include "terminal.h"
#include "status_line.h"
#include "../agent/session.h"
#include "../session/conversation_tracker.h"
#include "../session/rolling_summary.h"
#include "../session/conversation_compactor.h"
#include "../session/token_manager.h"
#include "../util/uuid_utils.h"
#include "tui/app/ui.h"
#include "../agent/async_executor.h"
#include "../plugin/plugin_protocol.h"
#include "../util/interrupt.h"
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <assert.h>

typedef struct {
    const char *name;
    const char *description;
    SlashCommandHandler handler;
    bool turn;
    PluginProcess *plugin;  /* NULL for built-ins */
    PluginCommand *command;
} SlashCommand;

static SlashCommand g_commands[MAX_SLASH_COMMANDS];
static int g_command_count = 0;

/* Written by a turn command on the executor thread before its completion
 * event; taken on the REPL thread after it. */
static char *g_pending_submit = NULL;

/*
 * Public compile-time table of built-in slash commands (name + description).
 * print_help iterates this to show the Interactive Mode Commands section.
 * slash_commands_init pairs each entry with the corresponding handler below.
 */
const SlashCommandInfo SLASH_COMMAND_TABLE[] = {
    {"help",    "Show available commands", false},
    {"memory",  "Manage semantic memories", false},
    {"model",   "Switch AI models", false},
    {"recap",   "Show a recap of recent conversation", true},
    {"tasks",   "View and manage tasks", false},
    {"mode",    "Switch behavioral mode", false},
    {"agents",  "View subagent status", false},
    {"goals",   "View GOAP goals and actions", false},
    {"plugins", "Show loaded plugins", false},
    {"mcp",     "Show MCP server status", false},
    {"clear",   "Start a new session", true},
    {"new",     "Start a new session (alias for /clear)", true},
    {"compact", "Summarize older messages and drop them", true},
};
const size_t SLASH_COMMAND_COUNT =
    sizeof(SLASH_COMMAND_TABLE) / sizeof(SLASH_COMMAND_TABLE[0]);

int slash_command_register(const char *name, const char *description,
                           SlashCommandHandler handler) {
    if (g_command_count >= MAX_SLASH_COMMANDS) {
        ui_printf(UI_ERR, "Warning: slash command '%s' refused (command table full)\n", name);
        return -1;
    }
    for (int i = 0; i < g_command_count; i++) {
        if (strcmp(g_commands[i].name, name) == 0) {
            ui_printf(UI_ERR, "Warning: slash command '%s' refused (name already registered)\n", name);
            return -1;
        }
    }
    g_commands[g_command_count].name = name;
    g_commands[g_command_count].description = description;
    g_commands[g_command_count].handler = handler;
    g_commands[g_command_count].turn = false;
    g_commands[g_command_count].plugin = NULL;
    g_commands[g_command_count].command = NULL;
    g_command_count++;
    return 0;
}

static int handle_plugin_command(PluginProcess *plugin, PluginCommand *cmd,
                                 const char *args, AgentSession *session);

int slash_command_dispatch(const char *line, AgentSession *session) {
    if (line == NULL || line[0] != '/') {
        return -1;
    }

    const char *cmd_start = line + 1;
    for (int i = 0; i < g_command_count; i++) {
        size_t name_len = strlen(g_commands[i].name);
        if (strncmp(cmd_start, g_commands[i].name, name_len) == 0 &&
            (cmd_start[name_len] == '\0' || cmd_start[name_len] == ' ')) {
            const char *args = cmd_start + name_len;
            while (*args == ' ') {
                args++;
            }
            if (g_commands[i].plugin) {
                return handle_plugin_command(g_commands[i].plugin, g_commands[i].command, args, session);
            }
            return g_commands[i].handler(args, session);
        }
    }
    /* Print only the command token (stop at the first space) */
    char cmd_token[64];
    size_t tok_len = 0;
    while (line[tok_len] && line[tok_len] != ' ' && tok_len < sizeof(cmd_token) - 1) {
        cmd_token[tok_len] = line[tok_len];
        tok_len++;
    }
    cmd_token[tok_len] = '\0';
    ui_printf(UI_ERR, "Unknown command '%s'. Type /help for commands.\n", cmd_token);
    return SLASH_NOT_FOUND;
}

bool repl_should_forward_to_llm(const char *line) {
    return line != NULL && line[0] != '/';
}

static int handle_help(const char *args, AgentSession *session) {
    (void)args;
    (void)session;
    ui_printf(UI_OUT, "\n" TERM_BOLD "Available Commands" TERM_RESET "\n");
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    for (int i = 0; i < g_command_count; i++) {
        ui_printf(UI_OUT, "  " TERM_BOLD "/%-10s" TERM_RESET "  %s\n",
               g_commands[i].name, g_commands[i].description);
    }
    ui_printf(UI_OUT, "\n");
    ui_printf(UI_OUT, "  %-12s Run a shell command and share its output with the model\n", "!command");
    ui_printf(UI_OUT, "  %-12s Run a shell command without sharing its output\n", "!!command");
    ui_printf(UI_OUT, "\n");
    return 0;
}

static int handle_plugins(const char *args, AgentSession *session) {
    (void)args;
    if (!session) {
        ui_printf(UI_OUT, "  No session available\n");
        return 0;
    }

    PluginManager *mgr = &session->plugin_manager;
    ui_printf(UI_OUT, "\n" TERM_BOLD "Plugins" TERM_RESET "\n");
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");

    if (mgr->count == 0) {
        ui_printf(UI_OUT, "  No plugins loaded\n");
        char *dir = plugin_manager_get_plugins_dir();
        if (dir) {
            ui_printf(UI_OUT, "  Directory: %s\n", dir);
            free(dir);
        }
        ui_printf(UI_OUT, "\n");
        return 0;
    }

    for (int i = 0; i < mgr->count; i++) {
        PluginProcess *p = &mgr->plugins[i];
        if (!p->initialized) continue;

        ui_printf(UI_OUT, "  " TERM_BOLD "%s" TERM_RESET " v%s",
               p->manifest.name, p->manifest.version);
        if (p->manifest.description && p->manifest.description[0]) {
            ui_printf(UI_OUT, " - %s", p->manifest.description);
        }
        ui_printf(UI_OUT, "\n");
        ui_printf(UI_OUT, "    PID: %d  Priority: %d\n", p->pid, p->manifest.priority);

        if (p->manifest.hook_count > 0) {
            ui_printf(UI_OUT, "    Hooks: ");
            for (int j = 0; j < p->manifest.hook_count; j++) {
                ui_printf(UI_OUT, "%s%s", j > 0 ? ", " : "", p->manifest.hooks[j]);
            }
            ui_printf(UI_OUT, "\n");
        }

        if (p->manifest.tool_count > 0) {
            ui_printf(UI_OUT, "    Tools: ");
            for (int j = 0; j < p->manifest.tool_count; j++) {
                ui_printf(UI_OUT, "%s%s", j > 0 ? ", " : "", p->manifest.tools[j].name);
            }
            ui_printf(UI_OUT, "\n");
        }
    }
    ui_printf(UI_OUT, "\n");
    return 0;
}

static int handle_clear(const char *args, AgentSession *session) {
    (void)args;
    if (!session) {
        return -1;
    }
    SessionData *data = &session->session_data;
    const size_t dropped = data->conversation.count;

    char id[40];
    if (uuid_generate_v4(id) != 0) {
        snprintf(id, sizeof(id), "fallback-%ld", (long)time(NULL));
    }
    conversation_tracker_set_session_id(id);
    cleanup_conversation_history(&data->conversation);
    init_conversation_history(&data->conversation);
    rolling_summary_cleanup(&data->rolling_summary);
    rolling_summary_init(&data->rolling_summary);
    session->first_turn_context_injected = 0;
    status_line_invalidate_context();
    /* A new session starts with no media views: every plugin is told to close
     * its view (their images are deleted) and the blocks leave the screen. */
    ui_media_close_all("session cleared");

    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    ui_printf(UI_OUT, "Started a new session (%s); dropped %zu messages.\n", id, dropped);
    return 0;
}

static int conversation_tokens(const SessionData *data) {
    TokenConfig config;
    token_config_init(&config, data->config.context_window);
    int tokens = data->rolling_summary.estimated_tokens;
    for (size_t i = 0; i < data->conversation.count; i++) {
        tokens += estimate_token_count(data->conversation.data[i].content, &config);
    }
    return tokens;
}

static int handle_compact(const char *args, AgentSession *session) {
    (void)args;
    if (!session) {
        return -1;
    }
    SessionData *data = &session->session_data;
    const int before = conversation_tokens(data);

    CompactionConfig config;
    compaction_config_init(&config);
    CompactionResult result;
    const int rc = compact_conversation_to_recent(data, &config, &result);
    if (rc == COMPACT_ERROR) {
        ui_printf(UI_OUT, "Summary failed; nothing was compacted (all %zu messages kept).\n",
                  data->conversation.count);
        return 0;
    }
    if (rc != COMPACT_SUCCESS_TRIMMED) {
        ui_printf(UI_OUT, "Nothing to compact: all %zu messages are recent.\n", data->conversation.count);
        return 0;
    }
    status_line_invalidate_context();
    ui_printf(UI_OUT, "Compacted %d messages into the summary: ~%d -> ~%d tokens.\n",
              result.messages_trimmed, before, conversation_tokens(data));
    return 0;
}

/*
 * Handlers paired with SLASH_COMMAND_TABLE by index.
 * Must stay in sync with SLASH_COMMAND_TABLE order.
 */
static const SlashCommandHandler g_builtin_handlers[] = {
    handle_help,
    process_memory_command,
    process_model_command,
    process_recap_command,
    process_task_command,
    process_mode_command,
    process_agent_command,
    process_goals_command,
    handle_plugins,
    process_mcp_command,
    handle_clear,
    handle_clear,
    handle_compact,
};

_Static_assert(
    sizeof(g_builtin_handlers) / sizeof(g_builtin_handlers[0]) ==
    sizeof(SLASH_COMMAND_TABLE) / sizeof(SLASH_COMMAND_TABLE[0]),
    "g_builtin_handlers must have the same number of entries as SLASH_COMMAND_TABLE");

int slash_command_plugin_shadowed(const PluginManager *mgr, int plugin, int command) {
    const char *name = mgr->plugins[plugin].manifest.commands[command].name;
    for (size_t i = 0; i < SLASH_COMMAND_COUNT; i++) {
        if (strcmp(SLASH_COMMAND_TABLE[i].name, name) == 0) return 1;
    }
    for (int p = 0; p <= plugin; p++) {
        const PluginProcess *proc = &mgr->plugins[p];
        if (!proc->initialized) continue;
        int end = p == plugin ? command : proc->manifest.command_count;
        for (int c = 0; c < end; c++) {
            if (strcmp(proc->manifest.commands[c].name, name) == 0) return 1;
        }
    }
    return 0;
}

void slash_commands_init(AgentSession *session) {
    g_command_count = 0;
    int rc = 0;
    for (size_t i = 0; i < SLASH_COMMAND_COUNT; i++) {
        rc |= SLASH_COMMAND_TABLE[i].turn
                  ? slash_command_register_turn(SLASH_COMMAND_TABLE[i].name, SLASH_COMMAND_TABLE[i].description,
                                                g_builtin_handlers[i])
                  : slash_command_register(SLASH_COMMAND_TABLE[i].name, SLASH_COMMAND_TABLE[i].description,
                                           g_builtin_handlers[i]);
    }
    assert(rc == 0 && "Failed to register built-in slash commands");
    (void)rc;

    if (!session) return;
    PluginManager *mgr = &session->plugin_manager;
    for (int i = 0; i < mgr->count; i++) {
        PluginProcess *p = &mgr->plugins[i];
        if (!p->initialized) continue;
        for (int j = 0; j < p->manifest.command_count; j++) {
            PluginCommand *cmd = &p->manifest.commands[j];
            if (slash_command_plugin_shadowed(mgr, i, j)) {
                ui_printf(UI_ERR, "Warning: slash command '%s' refused (name already registered)\n", cmd->name);
                continue;
            }
            int reg = cmd->turn
                ? slash_command_register_turn(cmd->name, cmd->description, NULL)
                : slash_command_register(cmd->name, cmd->description, NULL);
            if (reg != 0) continue;
            g_commands[g_command_count - 1].plugin = p;
            g_commands[g_command_count - 1].command = cmd;
        }
    }
}

void slash_commands_cleanup(void) {
    g_command_count = 0;
    free(g_pending_submit);
    g_pending_submit = NULL;
}

int slash_commands_get_infos(SlashCommandInfo *out, int max) {
    for (int i = 0; out && i < g_command_count && i < max; i++) {
        out[i] = (SlashCommandInfo){g_commands[i].name, g_commands[i].description, g_commands[i].turn};
    }
    return g_command_count;
}

char *slash_command_take_submit(int event) {
    char *submit = g_pending_submit;
    g_pending_submit = NULL;
    if (event != ASYNC_EVENT_COMPLETE) {
        free(submit);
        return NULL;
    }
    return submit;
}

static int plugin_command_fail(const PluginCommand *cmd, const PluginProcess *plugin, const char *reason) {
    ui_printf(UI_ERR, "Error: /%s: plugin '%s': %s\n", cmd->name,
              plugin->manifest.name ? plugin->manifest.name : "?", reason);
    return -1;
}

static int handle_plugin_command(PluginProcess *plugin, PluginCommand *cmd,
                                 const char *args, AgentSession *session) {
    (void)session;
    char *req = plugin_protocol_build_command_execute(cmd->name, args);
    if (!req) return plugin_command_fail(cmd, plugin, "failed to build request");

    char *response = NULL;
    int rc = plugin_send_stamped_request(plugin, req, cmd->timeout_ms, 1, &response);
    free(req);
    if (rc != 0) {
        free(response);
        if (interrupt_pending()) return -2;
        return plugin_command_fail(cmd, plugin, "communication failed");
    }

    plugin_protocol_show_notice(plugin->manifest.name, response);
    PluginCommandResult result;
    rc = plugin_protocol_parse_command_result(response, &result);
    free(response);
    if (rc != 0) return plugin_command_fail(cmd, plugin, "failed to parse response");

    if (result.error) {
        plugin_command_fail(cmd, plugin, result.error);
        plugin_command_result_cleanup(&result);
        return -1;
    }

    if (result.output && result.output[0]) {
        size_t len = strlen(result.output);
        ui_printf(UI_OUT, "%s%s", result.output, result.output[len - 1] == '\n' ? "" : "\n");
    }
    if (result.submit && cmd->turn) {
        free(g_pending_submit);
        g_pending_submit = result.submit;
        result.submit = NULL;
    } else if (result.submit) {
        ui_printf(UI_ERR, "Warning: /%s: plugin '%s': submit ignored (not a turn command)\n",
                  cmd->name, plugin->manifest.name ? plugin->manifest.name : "?");
    }
    plugin_command_result_cleanup(&result);
    return 0;
}

int slash_command_register_turn(const char *name, const char *description,
                                SlashCommandHandler handler) {
    if (slash_command_register(name, description, handler) != 0) {
        return -1;
    }
    g_commands[g_command_count - 1].turn = true;
    return 0;
}

static const SlashCommand *find_command(const char *line) {
    if (line == NULL || line[0] != '/') {
        return NULL;
    }
    const char *cmd = line + 1;
    for (int i = 0; i < g_command_count; i++) {
        size_t len = strlen(g_commands[i].name);
        if (strncmp(cmd, g_commands[i].name, len) == 0 && (cmd[len] == '\0' || cmd[len] == ' ')) {
            return &g_commands[i];
        }
    }
    return NULL;
}

int slash_command_is_turn(const char *line) {
    const SlashCommand *c = find_command(line);
    return c != NULL && c->turn;
}

int slash_command_is_plugin(const char *line) {
    const SlashCommand *c = find_command(line);
    return c != NULL && c->plugin != NULL;
}

int slash_command_run_turn(AgentSession *session, void *line) {
    ui_turn_start(UI_TURN_UNSAVED, NULL);
    const int rc = slash_command_dispatch((const char *)line, session);
    ui_turn_end(rc == 0, rc == -2, 0, NULL);
    return rc;
}
