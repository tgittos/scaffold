/* The child side of test_media_tty: a configured session running the REPL on
 * whatever terminal stdin/stdout are, with one bash-script plugin that
 * declares the media capability and opens media views on /testmedia.
 * $MEDIA_TTY_DEBUG turns on debug logging the way `--log debug` does. */
#include "agent/agent.h"
#include "agent/repl.h"
#include "agent/session.h"
#include "services/services.h"
#include "ui/slash_commands.h"
#include "ui/status_line.h"
#include "ui/tui/app/ui.h"
#include "util/app_home.h"
#include "util/config.h"
#include "util/log.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ftw.h>
#include <sys/stat.h>

/* The harness plugin: answers initialize with protocol 3 and a ready media
 * capability, and on /testmedia opens one view v1 (title "Chart") or, with the
 * argument "two", two views (v1 "One", v2 "Two"); "pad" prints a screenful of
 * padding lines, and "shm" makes the frames use a transport that is not "png"
 * (rejected by core) whatever `graphics` the terminal carries, so a plain sink
 * (graphics:"none") exercises the rejection ack too. A view is shown only
 * where the reply embeds it (`![Chart](media:v1)`), so /testmedia opens it
 * outside any turn and a test then sends a user message whose mock reply
 * embeds it; `testmediaturn` is declared `turn: true` and opens the same view
 * inside an unsaved turn that ends at once, which is where a view no reply
 * embeds is closed. Every line it receives is appended to the log named by
 * $MEDIA_TTY_LOG.
 *
 * Frames: frame_for VIEW publishes the one frame this mode uses: a 200x120 px
 * PNG frame (20x6 cells of a 10x20 px cell) when the terminal reported kitty
 * graphics, or the rejected shm transport. It is sent on media/ready (no block
 * exists yet, so core drops it and withholds credit) and again on media/credit,
 * which core sends when the reply's block for the view appears, so the block
 * gets its frame. A media/refresh is not answered: core replays a placed frame
 * it already holds, and publishing the same frame twice transmits it twice. A
 * media/open is sent before the command's reply: the host handles the open
 * before it sees the reply, so a turn command's view exists before its turn
 * ends. */
static void write_media_plugin(const char* home) {
    const char* log = getenv("MEDIA_TTY_LOG");
    char path[PATH_MAX + 32];
    snprintf(path, sizeof(path), "%s/plugins", home);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/plugins/mediaharness", home);
    FILE* f = fopen(path, "w");
    if (f == NULL) return;
    fprintf(f,
            "#!/bin/bash\n"
            "log='%s'\n"
            "mode=png\n"
            "kitty=no\n"
            "reply() { echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":'\"$1\"'}'; }\n"
            "send() { printf '%%s\\n' \"$1\"; }\n"
            "frame_for() {\n"
            "  if [ \"$mode\" = shm ]; then\n"
            "    send \"{\\\"jsonrpc\\\":\\\"2.0\\\",\\\"method\\\":\\\"media/frame\\\",\\\"params\\\":{\\\"view\\\":\\\"$1\\\",\\\"frame\\\":2,\\\"transport\\\":\\\"shm\\\",\\\"name\\\":\\\"abcdefghijklmnopq\\\",\\\"format\\\":\\\"rgb\\\",\\\"width\\\":200,\\\"height\\\":120,\\\"cols\\\":20,\\\"rows\\\":6}}\"\n"
            "  elif [ \"$kitty\" = yes ]; then\n"
            "    send \"{\\\"jsonrpc\\\":\\\"2.0\\\",\\\"method\\\":\\\"media/frame\\\",\\\"params\\\":{\\\"view\\\":\\\"$1\\\",\\\"frame\\\":1,\\\"transport\\\":\\\"png\\\",\\\"png\\\":\\\"iVBORw0KGgo=\\\",\\\"width\\\":200,\\\"height\\\":120,\\\"cols\\\":20,\\\"rows\\\":6}}\"\n"
            "  fi\n"
            "}\n"
            "while IFS= read -r line; do\n"
            "  if [ -n \"$log\" ]; then printf '%%s\\n' \"$line\" >> \"$log\"; fi\n"
            "  id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
            "  case \"$line\" in\n"
            "    *'\"method\":\"initialize\"'*) reply '{\"name\":\"mediaharness\",\"version\":\"1.0.0\",\"hooks\":[],\"protocol_version\":3,\"tools\":[{\"name\":\"await\",\"description\":\"d\",\"parameters\":[]}],\"commands\":[{\"name\":\"testmedia\"},{\"name\":\"testmediaturn\",\"turn\":true}],\"capabilities\":{\"media\":{\"status\":\"ready\"}}}' ;;\n"
            "    *'\"method\":\"command/execute\"'*)\n"
            "      if printf '%%s' \"$line\" | grep -q '\"args\":\"two\"'; then\n"
            "        mode=png\n"
            "        send '{\"jsonrpc\":\"2.0\",\"method\":\"media/open\",\"params\":{\"view\":\"v1\",\"cols\":20,\"rows\":6,\"title\":\"One\",\"kind\":\"image\"}}'\n"
            "        send '{\"jsonrpc\":\"2.0\",\"method\":\"media/open\",\"params\":{\"view\":\"v2\",\"cols\":20,\"rows\":6,\"title\":\"Two\",\"kind\":\"image\"}}'\n"
            "        reply '{\"output\":\"opening two\"}'\n"
            "      elif printf '%%s' \"$line\" | grep -q '\"args\":\"shm\"'; then\n"
            "        mode=shm\n"
            "        send '{\"jsonrpc\":\"2.0\",\"method\":\"media/open\",\"params\":{\"view\":\"v1\",\"cols\":20,\"rows\":6,\"title\":\"Chart\",\"kind\":\"image\"}}'\n"
            "        reply '{\"output\":\"opening shm\"}'\n"
            "      elif printf '%%s' \"$line\" | grep -q '\"args\":\"pad\"'; then\n"
            "        reply '{\"output\":\"pad0\\np1\\np2\\np3\\np4\\np5\\np6\\np7\\np8\\np9\\np10\\np11\\np12\\np13\\np14\"}'\n"
            "      else\n"
            "        mode=png\n"
            "        send '{\"jsonrpc\":\"2.0\",\"method\":\"media/open\",\"params\":{\"view\":\"v1\",\"cols\":20,\"rows\":6,\"title\":\"Chart\",\"kind\":\"image\"}}'\n"
            "        reply '{\"output\":\"opening one\"}'\n"
            "      fi ;;\n"
            "    *'\"method\":\"media/ready\"'*)\n"
            "      view=$(printf '%%s' \"$line\" | sed -n 's/.*\"view\":\"\\([^\"]*\\)\".*/\\1/p')\n"
            "      if printf '%%s' \"$line\" | grep -q '\"graphics\":\"kitty\"'; then kitty=yes; fi\n"
            "      frame_for \"$view\" ;;\n"
            "    *'\"method\":\"media/credit\"'*)\n"
            "      view=$(printf '%%s' \"$line\" | sed -n 's/.*\"view\":\"\\([^\"]*\\)\".*/\\1/p')\n"
            "      frame_for \"$view\" ;;\n"
            "    *'\"name\":\"await\"'*)\n"
            "      send '{\"jsonrpc\":\"2.0\",\"method\":\"media/open\",\"params\":{\"view\":\"v1\",\"cols\":20,\"rows\":6,\"title\":\"Await\",\"kind\":\"image\"}}'\n"
            "      ok=no\n"
            "      while read -r nextline; do\n"
            "        if [ -n \"$log\" ]; then printf '%%s\\n' \"$nextline\" >> \"$log\"; fi\n"
            "        case \"$nextline\" in *'\"method\":\"media/ready\"'*) ok=yes; break ;; esac\n"
            "      done\n"
            "      if [ \"$ok\" = yes ]; then reply '{\"success\":true,\"result\":\"saw-media-ready\"}';\n"
            "      else reply '{\"success\":false,\"result\":\"no-media-ready\"}'; fi ;;\n"
            "    *'\"method\":\"shutdown\"'*) reply '{}'; exit 0 ;;\n"
            "  esac\n"
            "done\n",
            log != NULL ? log : "");
    fclose(f);
    chmod(path, 0755);
}

/* The temp home this child made for itself when $SCAFFOLD_HOME was not set,
 * removed when the session ends; empty otherwise. */
static char g_own_home[PATH_MAX];

static int remove_entry(const char* path, const struct stat* st, int flag, struct FTW* ftw) {
    (void)st;
    (void)flag;
    (void)ftw;
    return remove(path);
}

/* The session home: $SCAFFOLD_HOME (the test's temp directory, which the test
 * removes), else a temp directory of our own. */
static const char* session_home(void) {
    const char* given = getenv("SCAFFOLD_HOME");
    if (given != NULL && given[0] != '\0') return given;
    snprintf(g_own_home, sizeof(g_own_home), "/tmp/media_tty_home_XXXXXX");
    if (mkdtemp(g_own_home) == NULL) {
        fprintf(stderr, "media_tty_child: cannot create a home directory\n");
        exit(1);
    }
    return g_own_home;
}

static void setup_session(AgentSession* session) {
    const char* home = session_home();
    app_home_init(home);
    write_media_plugin(home);
    session->services = services_create_default();
    session_init(session);
    session_load_config(session);
    session_wire_services(session);
    free(session->session_data.config.api_url);
    /* $MEDIA_TTY_API_URL points a test at a mock server; without it the URL
     * refuses connections so a turn fails at once. */
    const char* api_url = getenv("MEDIA_TTY_API_URL");
    if (api_url == NULL || api_url[0] == '\0') api_url = "http://127.0.0.1:1/v1/chat/completions";
    session->session_data.config.api_url = strdup(api_url);
    free(session->session_data.config.api_key);
    session->session_data.config.api_key = strdup("test-key");
    free(session->session_data.config.model);
    session->session_data.config.model = strdup("test-model");
    config_set("api_max_retries", "0");
}

int media_tty_child_main(void) {
    const int json_mode = getenv("MEDIA_TTY_JSON") != NULL;
    AgentSession session = {0};
    setup_session(&session);
    /* After setup_session(): session_init() ran agent_init(), which calls
     * log_init(). `--log debug` sets LOG_DEBUG on every module the same way. */
    if (getenv("MEDIA_TTY_DEBUG") != NULL) log_init(LOG_DEBUG, LOG_MOD_ALL);
    slash_commands_init(&session);
    ui_set_plugin_manager(&session.plugin_manager);
    ui_init(UI_SINK_AUTO, json_mode, 0);
    status_line_init();
    status_line_set_model(session.session_data.config.model, session.session_data.config.context_window);
    session_start_message_polling(&session);
    repl_run_session(&session, json_mode);
    session_stop_message_polling(&session);
    ui_shutdown();
    if (g_own_home[0] != '\0') nftw(g_own_home, remove_entry, 8, FTW_DEPTH | FTW_PHYS);
    return 0;
}
