/* The child side of test_repl_tty: a configured session running the REPL on
 * whatever terminal stdin/stdout are. */
#include "agent/repl.h"
#include "agent/session.h"
#include "tools/background_task.h"
#include "tools/tool_param_dsl.h"
#include "tools/tool_result_builder.h"
#include "services/services.h"
#include "ui/slash_commands.h"
#include "ui/status_line.h"
#include "ui/tui/app/ui.h"
#include "util/app_home.h"
#include "util/common_utils.h"
#include "util/config.h"

#include <limits.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

/* Session configured against the mock server: never a real endpoint, never a
 * real key. */
static void setup_session(AgentSession* session) {
    char home[] = "/tmp/repl_tty_home_XXXXXX";
    app_home_init(mkdtemp(home));
    session->services = services_create_default();
    session_init(session);
    session_load_config(session);
    session_wire_services(session);
    free(session->session_data.config.api_url);
    session->session_data.config.api_url = strdup("http://127.0.0.1:8888/v1/chat/completions");
    free(session->session_data.config.api_key);
    session->session_data.config.api_key = strdup("test-key");
    free(session->session_data.config.model);
    session->session_data.config.model = strdup("test-model");
    config_set("api_max_retries", "0");
}

/* The Python shell tool is not linked here; this stands in for its
 * run_in_background path and ignores the flag. */
static int fake_shell(const ToolCall* tool_call, ToolResult* result) {
    tool_result_builder_t* builder = tool_result_builder_create(tool_call->id);
    char* command = extract_string_param(tool_call->arguments, "command");
    char id[BACKGROUND_TASK_ID_MAX];
    char path[PATH_MAX];
    const char* error = NULL;
    if (command != NULL && background_task_start(command, NULL, id, path, &error) == 0) {
        tool_result_builder_set_success(builder, "{\"task_id\": \"%s\"}", id);
    } else {
        tool_result_builder_set_error(builder, "%s", error ? error : "missing command");
    }
    free(command);
    ToolResult* tmp = tool_result_builder_finalize(builder);
    *result = *tmp;
    free(tmp);
    return 0;
}

static const ParamDef FAKE_SHELL_PARAMS[] = {
    {.name = "command", .type = "string", .description = "Command", .required = 1},
};

static const ToolDef FAKE_SHELL = {
    .name = "shell", .description = "Run a command", .params = FAKE_SHELL_PARAMS, .param_count = 1,
    .execute = fake_shell,
};

/* One-shot runs never read the terminal, so it must stay cooked. */
static int cooked(void) {
    struct termios t;
    return tcgetattr(STDIN_FILENO, &t) == 0 && (t.c_lflag & ICANON);
}

int repl_tty_child_main(void) {
    if (getenv("REPL_TTY_ONESHOT")) {
        /* The one-shot path: a non-interactive terminal sink pumped by a
         * thread, a turn, then a shutdown. */
        AgentSession session = {0};
        setup_session(&session);
        session.polling_config.auto_poll_enabled = 0;
        ui_set_interactive(0);
        ui_init(UI_SINK_AUTO, 0, 0);
        if (ui_sink() == UI_SINK_TTY) ui_start_thread();
        status_line_init();
        status_line_set_model(session.session_data.config.model, session.session_data.config.context_window);
        ui_turn_start(UI_TURN_USER, NULL);
        const int ss_result = session_process_message(&session, "Hello there");
        ui_turn_end(ss_result == 0, ss_result == -2, ss_result == SESSION_CONTEXT_FULL, NULL);
        status_line_cleanup();
        ui_stop_thread();
        ui_shutdown();
        return cooked() ? 0 : 3;
    }
    if (getenv("REPL_TTY_IGNORE_HUP")) signal(SIGHUP, SIG_IGN);
    AgentSession session = {0};
    setup_session(&session);
    register_tool_from_def(&session.tools, &FAKE_SHELL);
    slash_commands_init(&session);
    ui_init(UI_SINK_AUTO, 0, 0);
    status_line_init();
    status_line_set_model(session.session_data.config.model, session.session_data.config.context_window);
    session_start_message_polling(&session);
    repl_run_session(&session, false);
    session_stop_message_polling(&session);
    ui_shutdown();
    return 0;
}
