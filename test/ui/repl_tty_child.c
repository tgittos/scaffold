/* The child side of test_repl_tty: a configured session running the REPL on
 * whatever terminal stdin/stdout are. */
#include "agent/agent.h"
#include "agent/repl.h"
#include "agent/session.h"
#include "tools/background_task.h"
#include "tools/python_tool.h"
#include "tools/python_tool_files.h"
#include "tools/tool_param_dsl.h"
#include "tools/tool_result_builder.h"
#include "services/services.h"
#include "ui/slash_commands.h"
#include "ui/status_line.h"
#include "ui/tui/app/ui.h"
#include "util/app_home.h"
#include "util/common_utils.h"
#include "util/config.h"

#include <assert.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

/* A plugin declaring the non-turn command /zzplug, which prints plugin-ran,
 * and the turn command /zzlisten, which prints listened once the file
 * /tmp/repl_tty_gate_<test pid> exists. */
static void write_command_plugin(const char* home) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/plugins", home);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/plugins/cmds", home);
    FILE* f = fopen(path, "w");
    if (f == NULL) return;
    fprintf(f,
            "#!/bin/bash\n"
            "reply() { echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":'\"$1\"'}'; }\n"
            "while IFS= read -r line; do\n"
            "  id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
            "  case \"$line\" in\n"
            "    *'\"method\":\"initialize\"'*) reply '{\"name\":\"cmds\",\"version\":\"1.0.0\",\"hooks\":[],"
            "\"tools\":[],\"commands\":[{\"name\":\"zzplug\"},{\"name\":\"zzlisten\",\"turn\":true}]}' ;;\n"
            "    *'\"name\":\"zzlisten\"'*) until [ -e /tmp/repl_tty_gate_%d ]; do sleep 0.05; done; reply '{\"output\":\"listened\"}' ;;\n"
            "    *'\"method\":\"command/execute\"'*) reply '{\"output\":\"plugin-ran\"}' ;;\n"
            "    *'\"method\":\"shutdown\"'*) reply '{}'; exit 0 ;;\n"
            "  esac\n"
            "done\n", (int)getppid());
    fclose(f);
    chmod(path, 0755);
}

/* A plugin named notifier that makes the FIFO
 * /tmp/repl_tty_plugin_<test pid>.fifo and forwards each line written to it
 * to its stdout, writes its pid to <same>.pid, appends each line it
 * receives to <same>.log, and offers the tool `wait`, which replies once the
 * file <same>.gate exists. */
static void write_notifier_plugin(const char* home) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/plugins", home);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/plugins/notifier", home);
    FILE* f = fopen(path, "w");
    if (f == NULL) return;
    fprintf(f,
            "#!/bin/bash\n"
            "base=/tmp/repl_tty_plugin_%d\n"
            "echo $$ > \"$base.pid\"\n"
            "mkfifo \"$base.fifo\"\n"
            "exec 3<>\"$base.fifo\"\n"
            "cat <&3 &\n"
            "feeder=$!\n"
            "reply() { echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":'\"$1\"'}'; }\n"
            "while IFS= read -r line; do\n"
            "  printf '%%s\\n' \"$line\" >> \"$base.log\"\n"
            "  id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
            "  case \"$line\" in\n"
            "    *'\"method\":\"initialize\"'*) reply '{\"name\":\"notifier\",\"version\":\"1.0.0\",\"hooks\":[],"
            "\"tools\":[{\"name\":\"wait\",\"description\":\"Wait for the gate\",\"parameters\":[]}]}' ;;\n"
            "    *'\"name\":\"wait\"'*) until [ -e \"$base.gate\" ]; do sleep 0.05; done;"
            " reply '{\"success\":true,\"result\":\"waited\"}' ;;\n"
            "    *'\"method\":\"shutdown\"'*) reply '{}'; break ;;\n"
            "  esac\n"
            "done\n"
            "kill $feeder\n", (int)getppid());
    fclose(f);
    chmod(path, 0755);
}

/* The real voice-capture binary at $REPL_TTY_VOICE_BIN behind a wrapper that
 * logs everything core writes to its stdin (plugin-stdin.log) and the plugin
 * writes to its stdout (plugin-stdout.log), and pins PATH (fake recorders),
 * HOME (voice.conf) and TMPDIR under $REPL_TTY_VOICE_DIR. */
static void write_voice_plugin(const char* home, const char* dir, const char* bin) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/plugins", home);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/plugins/voice-capture", home);
    FILE* f = fopen(path, "w");
    if (f == NULL) return;
    fprintf(f,
            "#!/bin/bash\n"
            "export PATH='%s/bin:/usr/bin:/bin' HOME='%s/home' TMPDIR='%s/tmp' SCAFFOLD_HOME='%s/scaffold-home'\n"
            "tee '%s/plugin-stdin.log' | '%s' | tee '%s/plugin-stdout.log'\n",
            dir, dir, dir, dir, dir, bin, dir);
    fclose(f);
    chmod(path, 0755);
}

/* Session configured against the mock server: never a real endpoint, never a
 * real key. */
/* A config file with two model_configs, written before config_init() loads
 * it, so the picker test exercises the file path rather than post-load
 * overrides. */
static int write_model_picker_config(const char *home) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/config.json", home);
    FILE *f = fopen(path, "w");
    if (f == NULL) return -1;
    fprintf(f,
            "{ \"api_url\": \"http://127.0.0.1:8888/v1/chat/completions\", "
            "\"model\": \"test-model\", \"openai_api_key\": \"test-key\", "
            "\"context_window\": 8192,\n"
            "  \"model_configs\": {\n"
            "    \"mock-first\": { \"model\": \"test-model\", "
            "\"api_url\": \"http://127.0.0.1:8888/v1/chat/completions\", "
            "\"context_window\": 8192 },\n"
            "    \"mock-second\": { \"model\": \"picked-model\", "
            "\"api_url\": \"http://127.0.0.1:8888/v1/chat/completions\", "
            "\"context_window\": 131072 } } }\n");
    return fclose(f) == 0 ? 0 : -1;
}

static void setup_session(AgentSession* session) {
    char home[] = "/tmp/repl_tty_home_XXXXXX";
    app_home_init(mkdtemp(home));
    const int model_picker = getenv("REPL_TTY_MODEL_PICKER") != NULL;
    if (model_picker) assert(write_model_picker_config(home) == 0);
    if (getenv("REPL_TTY_PLUGIN_CMD")) write_command_plugin(home);
    if (getenv("REPL_TTY_NOTIFIER")) write_notifier_plugin(home);
    if (getenv("REPL_TTY_VOICE_DIR") && getenv("REPL_TTY_VOICE_BIN")) {
        write_voice_plugin(home, getenv("REPL_TTY_VOICE_DIR"), getenv("REPL_TTY_VOICE_BIN"));
    }
    if (getenv("REPL_TTY_VOICE_DIR") && getenv("REPL_TTY_VOICE_BIN")) {
        write_voice_plugin(home, getenv("REPL_TTY_VOICE_DIR"), getenv("REPL_TTY_VOICE_BIN"));
    }
    session->services = services_create_default();
    session_init(session);
    session_load_config(session);
    session_wire_services(session);
    if (!model_picker) {
        free(session->session_data.config.api_url);
        session->session_data.config.api_url = strdup("http://127.0.0.1:8888/v1/chat/completions");
        free(session->session_data.config.api_key);
        session->session_data.config.api_key = strdup("test-key");
        free(session->session_data.config.model);
        session->session_data.config.model = strdup("test-model");
    }
    config_set("api_max_retries", "0");
    if (getenv("REPL_TTY_BANG_CAP")) config_set("tool_result_max_bytes", "1024");
    if (getenv("REPL_TTY_BANG_TIMEOUT")) config_set("shell_max_timeout", getenv("REPL_TTY_BANG_TIMEOUT"));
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

/* The Python file tool spin_forever loops in pure Python until it is
 * interrupted. */
static void register_spin_tool(AgentSession* session) {
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/tools", app_home_get());
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/tools/spin_forever.py", app_home_get());
    FILE* f = fopen(path, "w");
    if (f == NULL) return;
    fprintf(f,
            "def spin_forever():\n"
            "    \"\"\"Loop until interrupted.\"\"\"\n"
            "    while True:\n"
            "        pass\n");
    fclose(f);
    if (python_interpreter_init() == 0) python_register_tool_schemas(&session->tools);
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
    if (getenv("REPL_TTY_PYTHON")) {
        register_spin_tool(&session);
    } else {
        register_tool_from_def(&session.tools, &FAKE_SHELL);
    }
    slash_commands_init(&session);
    if (getenv("REPL_TTY_PROBE_CMD")) slash_command_register("zzprobe", "probe command", NULL);
    ui_init(UI_SINK_AUTO, 0, 0);
    status_line_init();
    status_line_set_model(session.session_data.config.model, session.session_data.config.context_window);
    session_start_message_polling(&session);
    repl_run_session(&session, false);
    session_stop_message_polling(&session);
    ui_shutdown();
    return 0;
}
