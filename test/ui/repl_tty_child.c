/* The child side of test_repl_tty: a configured session running the REPL on
 * whatever terminal stdin/stdout are. */
#include "agent/agent.h"
#include "agent/repl.h"
#include "agent/session.h"
#include "services/services.h"
#include "ui/slash_commands.h"
#include "ui/status_line.h"
#include "ui/tui/app/ui.h"
#include "util/app_home.h"
#include "util/config.h"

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

static void swallow_sigint(int sig) { (void)sig; }

/* One-shot runs never read the terminal, so it must stay cooked. */
static int cooked(void) {
    struct termios t;
    return tcgetattr(STDIN_FILENO, &t) == 0 && (t.c_lflag & ICANON);
}

int repl_tty_child_main(void) {
    if (getenv("REPL_TTY_ONESHOT")) {
        AgentSession session = {0};
        setup_session(&session);
        /* The embedded Python's handler takes SIGINT and only sets a flag
         * that nothing outside Python reads. */
        signal(SIGINT, swallow_sigint);
        const int rc = agent_oneshot_turn(&session, "Hello there", false);
        if (rc != 0) return rc;
        return cooked() ? 0 : 3;
    }
    if (getenv("REPL_TTY_IGNORE_HUP")) signal(SIGHUP, SIG_IGN);
    AgentSession session = {0};
    setup_session(&session);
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
