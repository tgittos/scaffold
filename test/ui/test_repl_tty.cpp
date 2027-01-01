/* The interactive REPL on a real pty: a child process runs repl_run_session()
 * with the pty slave as its terminal; the test types into the master and
 * reads the screen back through VtScreen. */
#include "unity.h"
#include "ui/tui/vt_screen.hpp"

extern "C" {
#include "mock_api_server.h"
int repl_tty_child_main(void);
}

#include <atomic>
#include <chrono>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <algorithm>
#include <cstdlib>
#include <ftw.h>
#include <fcntl.h>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <vector>
#include <poll.h>
#include <pty.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using tui::test::VtScreen;


namespace {

std::string sse_text(const std::string& text) {
    return "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":"
           "{\"role\":\"assistant\",\"content\":\"" + text + "\"},\"finish_reason\":null}]}\n\n"
           "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{},"
           "\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5}}\n\n"
           "data: [DONE]\n\n";
}

const char* kToolCall =
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":"
    "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"index\":0,\"id\":\"call_1\",\"type\":\"function\","
    "\"function\":{\"name\":\"vector_db\",\"arguments\":\"{\\\"operation\\\":\\\"list_indices\\\"}\"}}]},"
    "\"finish_reason\":null}]}\n\n"
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{},"
    "\"finish_reason\":\"tool_calls\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5}}\n\n"
    "data: [DONE]\n\n";

const char* kBackgroundCall =
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":"
    "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"index\":0,\"id\":\"call_1\",\"type\":\"function\","
    "\"function\":{\"name\":\"shell\",\"arguments\":\"{\\\"command\\\":\\\"echo bg-done-42\\\",\\\"run_in_background\\\":true}\"}}]},"
    "\"finish_reason\":null}]}\n\n"
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{},"
    "\"finish_reason\":\"tool_calls\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5}}\n\n"
    "data: [DONE]\n\n";

const char* kSpinCall =
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":"
    "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"index\":0,\"id\":\"call_1\",\"type\":\"function\","
    "\"function\":{\"name\":\"spin_forever\",\"arguments\":\"{}\"}}]},"
    "\"finish_reason\":null}]}\n\n"
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{},"
    "\"finish_reason\":\"tool_calls\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5}}\n\n"
    "data: [DONE]\n\n";

/* A background shell task that outlives the delayed reply of the round that
 * spawned it, so the agents row has something to show while the turn runs. */
const char* kBackgroundSleepCall =
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":"
    "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"index\":0,\"id\":\"call_1\",\"type\":\"function\","
    "\"function\":{\"name\":\"shell\",\"arguments\":\"{\\\"command\\\":\\\"sleep 10\\\",\\\"run_in_background\\\":true}\"}}]},"
    "\"finish_reason\":null}]}\n\n"
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{},"
    "\"finish_reason\":\"tool_calls\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5}}\n\n"
    "data: [DONE]\n\n";

/* The same, with a short sleep so a cancelled task's would-be completion
 * falls inside the test's wait. */
const char* kBackgroundSleep3Call =
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":"
    "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"index\":0,\"id\":\"call_1\",\"type\":\"function\","
    "\"function\":{\"name\":\"shell\",\"arguments\":\"{\\\"command\\\":\\\"sleep 3\\\",\\\"run_in_background\\\":true}\"}}]},"
    "\"finish_reason\":null}]}\n\n"
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{},"
    "\"finish_reason\":\"tool_calls\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5}}\n\n"
    "data: [DONE]\n\n";

const char* kPluginWaitCall =
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":"
    "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"index\":0,\"id\":\"call_1\",\"type\":\"function\","
    "\"function\":{\"name\":\"plugin_notifier_wait\",\"arguments\":\"{}\"}}]},"
    "\"finish_reason\":null}]}\n\n"
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{},"
    "\"finish_reason\":\"tool_calls\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5}}\n\n"
    "data: [DONE]\n\n";

/* Replies with `reply` after `delay_ms`; with `tool_first`, the first request
 * gets `first_call` (a vector_db tool call by default) and only the later
 * rounds are delayed. `third_body` records the third request. */
struct Script {
    std::string reply = "Hello there";
    int delay_ms = 0;
    bool tool_first = false;
    const char* first_call = kToolCall;
    std::atomic<int> calls{0};
    std::atomic<bool> third_has_result{false};
    std::mutex bodies_mu;
    std::vector<std::string> bodies;

    std::string body(size_t i) {
        std::lock_guard<std::mutex> lock(bodies_mu);
        return i < bodies.size() ? bodies[i] : std::string();
    }
    std::atomic<int> uploads{0};
};

/* The transcription endpoint the voice-capture plugin uploads to. */
char* stt_respond(const char*, void* data) {
    static_cast<Script*>(data)->uploads++;
    return strdup("{\"text\":\"spoken words 42\"}");
}

char* respond(const char* body, void* data) {
    Script* s = static_cast<Script*>(data);
    {
        std::lock_guard<std::mutex> lock(s->bodies_mu);
        s->bodies.push_back(body != nullptr ? body : "");
    }
    const int n = s->calls++;
    if (s->tool_first && n == 0) return strdup(s->first_call);
    if (n == 2 && body != nullptr && strstr(body, "bg-done-42") && strstr(body, "Background task")) {
        s->third_has_result = true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(s->delay_ms));
    return strdup(sse_text(s->reply).c_str());
}

struct Tty {
    pid_t pid = -1;
    int master = -1;
    VtScreen vt{80, 24};
    std::string raw;
    MockAPIServer server{};
    MockAPIResponse responses[2]{};

    explicit Tty(Script& script, const char* child_env = nullptr) {
        responses[0].endpoint = "/v1/chat/completions";
        responses[0].method = "POST";
        responses[0].response_code = 200;
        responses[0].callback = respond;
        responses[0].callback_data = &script;
        responses[1] = {"/v1/audio/transcriptions", "POST", nullptr, 200, 0, 0, stt_respond, &script};
        server.port = MOCK_SERVER_DEFAULT_PORT;
        server.responses = responses;
        server.response_count = 2;
        TEST_ASSERT_EQUAL(0, mock_api_server_start(&server));
        TEST_ASSERT_EQUAL(0, mock_api_server_wait_ready(&server, 1000));

        winsize ws{24, 80, 0, 0};
        int slave = -1;
        TEST_ASSERT_EQUAL(0, openpty(&master, &slave, nullptr, nullptr, &ws));
        pid = fork();
        if (pid == 0) {
            close(master);
            setsid();
            ioctl(slave, TIOCSCTTY, 0);
            dup2(slave, STDIN_FILENO);
            dup2(slave, STDOUT_FILENO);
            dup2(slave, STDERR_FILENO);
            close(slave);
            setenv("TERM", "xterm-256color", 1);
            if (child_env) setenv(child_env, "1", 1);
            setenv("API_URL", "http://127.0.0.1:8888/v1/chat/completions", 1);
            setenv("MODEL", "test-model", 1);
            _exit(repl_tty_child_main());
        }
        close(slave);
    }

    ~Tty() {
        if (pid > 0) {
            kill(-pid, SIGKILL);  /* the child is a session leader: take its children too */
            waitpid(pid, nullptr, 0);
        }
        if (master >= 0) close(master);
        mock_api_server_stop(&server);
    }

    void pump(int ms) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        char buf[4096];
        while (std::chrono::steady_clock::now() < end) {
            pollfd p{master, POLLIN, 0};
            if (poll(&p, 1, 20) > 0) {
                const ssize_t n = read(master, buf, sizeof(buf));
                if (n > 0) {
                    raw.append(buf, static_cast<size_t>(n));
                    vt.feed(std::string_view(buf, static_cast<size_t>(n)));
                }
            }
        }
    }

    std::string screen() const {
        std::string out;
        for (int y = 0; y < 24; y++) out += vt.row(y) + "\n";
        return out;
    }

    bool wait_for(const std::string& needle, int timeout_ms = 5000) {
        for (int waited = 0; waited < timeout_ms; waited += 50) {
            pump(50);
            if (screen().find(needle) != std::string::npos) return true;
        }
        return false;
    }

    void type(const std::string& s) { TEST_ASSERT_EQUAL((ssize_t)s.size(), write(master, s.data(), s.size())); }

    std::string prompt_row() const {
        for (int y = 23; y >= 0; y--) {
            if (vt.row(y).rfind(">", 0) == 0) return vt.row(y);
        }
        return "";
    }

    int last_row() const {
        for (int y = 23; y >= 0; y--) {
            if (!vt.row(y).empty()) return y;
        }
        return -1;
    }

    /* The status row is the last row, directly under the prompt. */
    void assert_prompt_and_footer_at_bottom(const std::string& model = "test-model") {
        const int y = last_row();
        TEST_ASSERT_TRUE_MESSAGE(y >= 1, screen().c_str());
        TEST_ASSERT_TRUE_MESSAGE(vt.row(y).find(model) != std::string::npos, screen().c_str());
        TEST_ASSERT_EQUAL_STRING_MESSAGE(">", vt.row(y - 1).c_str(), screen().c_str());
    }

    int count(const std::string& needle) const {
        int n = 0;
        std::string all;
        for (const std::string& l : vt.scrollback()) all += l + "\n";
        all += screen();
        for (size_t at = all.find(needle); at != std::string::npos; at = all.find(needle, at + 1)) n++;
        return n;
    }
};

/* Polls until cond() holds, pumping the terminal meanwhile. */
template <typename F>
static bool wait_until(Tty& t, F cond, int timeout_ms = 5000) {
    for (int waited = 0; waited < timeout_ms; waited += 50) {
        if (cond()) return true;
        t.pump(50);
    }
    return cond();
}

/* True once pid is gone, tolerating a zombie an init that never reads
 * /proc has not reaped yet. */
static bool pid_gone(pid_t pid) {
    if (kill(pid, 0) == -1 && errno == ESRCH) return true;
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    FILE* f = fopen(path, "r");
    if (f == NULL) return false;
    char state = 0;
    const int matched = fscanf(f, "%*d %*s %c", &state);
    fclose(f);
    return matched == 1 && state == 'Z';
}

/* True when some transcript row is exactly `line` (a command output row,
 * not a wrapped or prefixed one). */
static bool has_row(const Tty& t, const std::string& line) {
    const auto matches = [&](std::string row) {
        while (!row.empty() && row.back() == ' ') row.pop_back();
        return row == line;
    };
    for (const std::string& row : t.vt.scrollback()) {
        if (matches(row)) return true;
    }
    for (int y = 0; y < 24; y++) {
        if (matches(t.vt.row(y))) return true;
    }
    return false;
}

/* Unity fails by longjmp, past destructors, so the child, the mock server
 * and the script they share are owned here and torn down in tearDown(). */
Tty* g_tty = nullptr;
Script* g_script = nullptr;

Tty& open_tty(int delay_ms = 0, bool tool_first = false, const char* reply = "Hello there",
              const char* child_env = nullptr) {
    g_script = new Script;
    g_script->delay_ms = delay_ms;
    g_script->tool_first = tool_first;
    g_script->reply = reply;
    g_tty = new Tty(*g_script, child_env);
    return *g_tty;
}

/* Files shared with the child's notifier plugin (see repl_tty_child.c). */
std::string notifier_path(const char* ext) {
    return "/tmp/repl_tty_plugin_" + std::to_string(getpid()) + ext;
}

void notifier_cleanup() {
    for (const char* ext : {".fifo", ".log", ".gate", ".pid"}) unlink(notifier_path(ext).c_str());
}

Tty& open_notifier_tty(int delay_ms = 0, bool tool_first = false) {
    notifier_cleanup();
    Tty& t = open_tty(delay_ms, tool_first, "Hello there", "REPL_TTY_NOTIFIER");
    g_script->first_call = kPluginWaitCall;
    return t;
}

/* The plugin writes `json` on its stdout. */
void notifier_send(const std::string& json) {
    const int fd = open(notifier_path(".fifo").c_str(), O_WRONLY | O_NONBLOCK);
    TEST_ASSERT_TRUE(fd >= 0);
    const std::string line = json + "\n";
    TEST_ASSERT_EQUAL((ssize_t)line.size(), write(fd, line.data(), line.size()));
    close(fd);
}

int notifier_log_count(const std::string& needle) {
    std::ifstream in(notifier_path(".log"));
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string log = ss.str();
    int n = 0;
    for (size_t at = log.find(needle); at != std::string::npos; at = log.find(needle, at + 1)) n++;
    return n;
}

bool wait_log_count(Tty& t, const std::string& needle, int want) {
    for (int i = 0; i < 100; i++) {
        if (notifier_log_count(needle) >= want) return true;
        t.pump(50);
    }
    return false;
}

std::string notification(const char* method, const char* text) {
    return std::string("{\"jsonrpc\":\"2.0\",\"method\":\"") + method + "\",\"params\":{\"text\":\"" + text + "\"}}";
}

}  // namespace

extern "C" void setUp(void) {}
static char g_voice_dir[64] = "";

static int remove_entry(const char* path, const struct stat*, int, struct FTW*) { return remove(path); }

/* The fake recorder loops until killed, so a failed assertion must not leave it behind. */
static void kill_recorders() {
    if (FILE* f = fopen((std::string(g_voice_dir) + "/recorders").c_str(), "r")) {
        int pid;
        while (fscanf(f, "%d", &pid) == 1) kill(pid, SIGKILL);
        fclose(f);
    }
}

extern "C" void tearDown(void) {
    delete g_tty;
    g_tty = nullptr;
    delete g_script;
    g_script = nullptr;
    notifier_cleanup();
    if (g_voice_dir[0]) kill_recorders();
    if (g_voice_dir[0]) nftw(g_voice_dir, remove_entry, 8, FTW_DEPTH | FTW_PHYS);
    g_voice_dir[0] = '\0';
    unsetenv("REPL_TTY_VOICE_DIR");
    unsetenv("REPL_TTY_VOICE_BIN");
}

static void test_typing_during_reply_survives(void) {
    Tty& t = open_tty(800);
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("hi\r");
    t.pump(200);
    t.type("hel");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    t.pump(200);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("> hel", t.prompt_row().c_str(), t.screen().c_str());
}

static void test_footer_after_recap(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("hi\r");
    TEST_ASSERT_TRUE(t.wait_for("Hello there"));
    t.type("/recap\r");
    for (int i = 0; i < 60 && t.count("Hello there") < 2; i++) t.pump(50);
    TEST_ASSERT_EQUAL_MESSAGE(2, t.count("Hello there"), t.screen().c_str());
    t.pump(200);
    t.assert_prompt_and_footer_at_bottom();
}

static void test_cancel_mid_follow_up_round(void) {
    Tty& t = open_tty(2000, true);
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("go\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("vector_db"), t.screen().c_str());
    t.type("\x03");
    t.pump(1500);
    TEST_ASSERT_EQUAL_MESSAGE(1, t.count("Cancelled"), t.screen().c_str());
}

/* A Python tool that never polls for cancellation still ends the turn on
 * Ctrl+C, and the next turn runs. The bounds are far above the expected
 * time: a cut-short tool returns in milliseconds. */
static void test_ctrl_c_stops_running_python_tool(void) {
    Tty& t = open_tty(0, true, "Hello there", "REPL_TTY_PYTHON");
    g_script->first_call = kSpinCall;
    TEST_ASSERT_TRUE(t.wait_for(">", 15000));
    t.type("go\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("spin_forever", 15000), t.screen().c_str());
    t.type("\x03");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Cancelled", 20000), t.screen().c_str());
    t.type("hi\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there", 20000), t.screen().c_str());
    TEST_ASSERT_EQUAL_INT(2, g_script->calls.load());
}

static void test_tool_then_reply(void) {
    Tty& t = open_tty(500, true);
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("go\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there", 6000), t.screen().c_str());
}

/* The task exits while the round after its tool call is still in flight, so
 * its completion arrives mid-turn and must start a turn once this one ends. */
static void test_background_task_completion_after_turn(void) {
    Tty& t = open_tty(1500, true, "Started");
    g_script->first_call = kBackgroundCall;
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("go\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Started", 6000), t.screen().c_str());
    for (int i = 0; i < 100 && g_script->calls.load() < 3; i++) t.pump(50);
    TEST_ASSERT_EQUAL_INT_MESSAGE(3, g_script->calls.load(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(g_script->third_has_result.load(), "third request lacks the task result");
}

/* A background task spawned during a turn shows on the agents row while that
 * turn is still running, below the activity row, with its elapsed time
 * ticking; it stays visible once the reply lands and the prompt returns. */
static void test_agents_row_while_turn_busy(void) {
    Tty& t = open_tty(3000, true, "Started");
    g_script->first_call = kBackgroundSleepCall;
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("go\r");
    /* The background shell call returns at once, then the reply is held back
     * for 3s: the turn is busy while the 10s task runs, and the task's elapsed
     * second reaches the screen well before the reply does. */
    const std::string task_prefix = "1 task: sleep 10 (";
    const bool seen = wait_until(t, [&] {
        const std::string screen = t.screen();
        if (screen.find("Working...") == std::string::npos) return false;
        const size_t at = screen.find(task_prefix);
        if (at == std::string::npos) return false;
        const size_t digit = at + task_prefix.size();
        return digit < screen.size() && screen[digit] >= '1' && screen[digit] <= '9';
    }, 8000);
    TEST_ASSERT_TRUE_MESSAGE(seen, t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Started", 6000), t.screen().c_str());
    /* The task outlives the turn (~7s left), so the line stays and rests on
     * the prompt. Teardown kills the child's process group, sleep included. */
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("1 task: sleep 10", 2000), t.screen().c_str());
    t.assert_prompt_and_footer_at_bottom();
}

static void test_slash_command_output_above_prompt(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("/help\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Available Commands"), t.screen().c_str());
    t.pump(300);
    t.assert_prompt_and_footer_at_bottom();
}

/* The picker lists commands registered at runtime, not only built-ins. */
static void test_slash_picker_lists_registered_command(void) {
    Tty& t = open_tty(0, false, "Hello there", "REPL_TTY_PROBE_CMD");
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("/zz");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("zzprobe"), t.screen().c_str());
}

/* A bare /mode opens a list in place of the prompt; picking switches mode
 * and brings the prompt back. */
static void test_mode_choice(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("/mode\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("(active)"), t.screen().c_str());
    t.type("\x1b[B\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Switched to plan"), t.screen().c_str());
    t.pump(300);
    t.assert_prompt_and_footer_at_bottom();
}

/* Bare /model opens the model_configs picker seeded in the child's config
 * file; moving to the second entry and confirming switches the session (and
 * the status line) to its model, so the next request carries it. The child's
 * mkdtemp home is not visible to this process, so persistence of the pick
 * to config.json is pinned by Task 2's unit tests, not here. */
static void test_repl_tty_model_picker(void) {
    Tty& t = open_tty(0, false, "Hello there", "REPL_TTY_MODEL_PICKER");
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("/model\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("mock-first"), t.screen().c_str());
    t.type("\x1b[B\r");
    /* "picked-model" also appears as a hint in the open picker, so wait for
     * the post-apply notice first; with the picker closed, the string can
     * only come from the status line. */
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Switched to mock-second"), t.screen().c_str());
    t.pump(300);
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("picked-model") != std::string::npos, t.screen().c_str());
    t.assert_prompt_and_footer_at_bottom("picked-model");
    t.type("Hello there\r");
    bool sent = false;
    for (int waited = 0; waited < 5000; waited += 50) {
        t.pump(50);
        if (strstr(mock_api_server_last_body(), "\"picked-model\"") != nullptr) {
            sent = true;
            break;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(sent, mock_api_server_last_body());
    /* g_last_body is set before respond() increments calls, so poll. */
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return g_script->calls.load() >= 1; }), t.screen().c_str());
}

/* The list opens on the active mode, and Esc or Ctrl-C closes it and gives
 * the prompt back. */
static void test_mode_choice_keeps_and_closes(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("/mode\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("(active)"), t.screen().c_str());
    t.type("\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Switched to default"), t.screen().c_str());
    t.type("/mode\r");
    TEST_ASSERT_TRUE(t.wait_for("(active)"));
    t.type("\x1b");
    t.pump(600);
    t.type("hello");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("> hello"), t.screen().c_str());
    t.type("\x15/mode\r");
    t.pump(300);
    t.type("\x03");
    t.pump(300);
    t.type("again");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("> again"), t.screen().c_str());
}

static void test_cancel_recap(void) {
    Tty& t = open_tty(800);
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("hi\r");
    TEST_ASSERT_TRUE(t.wait_for("Hello there"));
    t.pump(200);
    t.type("/recap\r");
    t.pump(400);
    t.type("\x03");
    t.pump(1500);
    TEST_ASSERT_EQUAL_MESSAGE(1, t.count("Cancelled"), t.screen().c_str());
    t.assert_prompt_and_footer_at_bottom();
}

static void test_recap_queued_during_turn(void) {
    Tty& t = open_tty(800);
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("hi\r");
    t.pump(200);
    t.type("/recap\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("> /recap  · queued"), t.screen().c_str());
}

/* A plugin command typed during a turn waits for it, so a turn holding the
 * plugin can never block the REPL thread. */
static void test_plugin_command_queued_during_turn(void) {
    Tty& t = open_tty(800, false, "Hello there", "REPL_TTY_PLUGIN_CMD");
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("hi\r");
    t.pump(200);
    t.type("/zzplug\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("> /zzplug  · queued"), t.screen().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(0, t.count("plugin-ran"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("plugin-ran"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    TEST_ASSERT_EQUAL_INT(1, g_script->calls.load());
}

/* Ctrl+C with a line queued behind a running plugin turn command puts the
 * line back in the prompt and cancels the command: the line survives, the
 * plugin's late answer is dropped and no error is shown. */
static void test_ctrl_c_returns_line_queued_behind_plugin_command(void) {
    char gate[64];
    snprintf(gate, sizeof(gate), "/tmp/repl_tty_gate_%d", (int)getpid());
    unlink(gate);
    Tty& t = open_tty(0, false, "Hello there", "REPL_TTY_PLUGIN_CMD");
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("/zzlisten\r");
    t.pump(200);
    t.type("later\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("> later  · steering"), t.screen().c_str());
    t.type("\x03");
    for (int i = 0; i < 40 && t.prompt_row() != "> later"; i++) t.pump(50);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("> later", t.prompt_row().c_str(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Cancelled"), t.screen().c_str());

    TEST_ASSERT_EQUAL_MESSAGE(0, t.count("listened"), t.screen().c_str());

    const int fd = open(gate, O_WRONLY | O_CREAT, 0600);
    TEST_ASSERT_TRUE(fd >= 0);
    close(fd);
    t.pump(600);
    unlink(gate);
    TEST_ASSERT_EQUAL_MESSAGE(0, t.count("listened"), t.screen().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(0, t.count("Error"), t.screen().c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE("> later", t.prompt_row().c_str(), t.screen().c_str());
    TEST_ASSERT_EQUAL_INT(0, g_script->calls.load());
}

static std::string voice_path(const char* name) { return std::string(g_voice_dir) + "/" + name; }

static std::string read_file(const std::string& path) {
    std::string out;
    if (FILE* f = fopen(path.c_str(), "r")) {
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
        fclose(f);
    }
    return out;
}

static void write_file(const std::string& path, const std::string& body, mode_t mode) {
    FILE* f = fopen(path.c_str(), "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(body.c_str(), f);
    fclose(f);
    chmod(path.c_str(), mode);
}

static bool process_gone(int pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    std::string stat = read_file(path);
    const size_t paren = stat.rfind(')');
    return stat.empty() || (paren != std::string::npos && paren + 2 < stat.size() && stat[paren + 2] == 'Z');
}

/* A 1 s utterance (0x0C0C samples, RMS ~0.09) then silence at the real-time rate until killed. */
static const char* kUtterance =
    "head -c 32000 /dev/zero | tr '\\0' '\\014'\nwhile :; do head -c 3200 /dev/zero | tr '\\0' '\\001'; sleep 0.1; done\n";
/* Never speech: a quiet room at the real-time rate. */
static const char* kQuietRoom = "while :; do head -c 3200 /dev/zero | tr '\\0' '\\001'; sleep 0.1; done\n";

/* Fake parecord on PATH (logging each start's pid as a line of "recorders"), the voice.conf extra
 * lines and the real out/plugins/voice-capture behind the logging wrapper. */
static void voice_fixture(const char* recorder_body, const char* extra_conf = "") {
    snprintf(g_voice_dir, sizeof(g_voice_dir), "/tmp/repl-tty-voice-XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_voice_dir));
    for (const char* sub : {"bin", "home", "home/.local", "home/.local/scaffold", "tmp", "scaffold-home"}) {
        TEST_ASSERT_EQUAL(0, mkdir(voice_path(sub).c_str(), 0755));
    }
    write_file(voice_path("bin/parecord"),
               "#!/bin/bash\nexport PATH=/usr/bin:/bin\necho $$ >> " + voice_path("recorders") + "\n" + recorder_body,
               0755);
    write_file(voice_path("home/.local/scaffold/voice.conf"),
               std::string("endpoint=http://127.0.0.1:8888/v1/audio/transcriptions\nmodel=test-stt-model\n") + extra_conf,
               0644);
    char cwd[512];
    TEST_ASSERT_NOT_NULL(getcwd(cwd, sizeof(cwd)));
    setenv("REPL_TTY_VOICE_DIR", g_voice_dir, 1);
    setenv("REPL_TTY_VOICE_BIN", (std::string(cwd) + "/out/plugins/voice-capture").c_str(), 1);
}

/* Recorder starts so far: the fake logs one pid per line. */
static int recorder_starts() {
    const std::string log = read_file(voice_path("recorders"));
    return static_cast<int>(std::count(log.begin(), log.end(), '\n'));
}

/* Every row but the footer (the last one). */
static std::string above_footer(const Tty& t) {
    std::string out;
    for (int y = 0; y < t.last_row(); y++) out += t.vt.row(y) + "\n";
    return out;
}

/* /listen once: each utterance is submitted and answered, and the next one is captured with no
 * keypress; the footer shows while the mode is on. */
static void test_listen_hands_free(void) {
    voice_fixture(kUtterance);
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("/listen\r");
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return recorder_starts() >= 1; }), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("🎤 listening") != std::string::npos, t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there", 15000), t.screen().c_str());
    TEST_ASSERT_EQUAL_INT(1, g_script->uploads.load());
    TEST_ASSERT_EQUAL_INT(1, g_script->calls.load());

    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return g_script->calls.load() >= 2; }, 15000), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return t.count("Hello there") >= 2; }), t.screen().c_str());
    TEST_ASSERT_EQUAL_INT(2, g_script->uploads.load());
    TEST_ASSERT_EQUAL_INT(2, g_script->calls.load());
    TEST_ASSERT_EQUAL_INT(2, t.count("spoken words 42"));
}

/* Ctrl+C reaches the real voice-capture plugin as notifications/interrupt: it stops the recorder,
 * uploads nothing, clears the footer and records no more; /listen turns it on again. */
static void test_ctrl_c_stops_listen(void) {
    voice_fixture(kUtterance);
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("/listen\r");
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return recorder_starts() >= 1; }), t.screen().c_str());
    const int recorder = atoi(read_file(voice_path("recorders")).c_str());
    TEST_ASSERT_TRUE(recorder > 0);

    t.type("\x03");
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] {
        return read_file(voice_path("plugin-stdin.log")).find("\"method\":\"notifications/interrupt\"") !=
               std::string::npos;
    }), (read_file(voice_path("plugin-stdin.log")) + t.screen()).c_str());
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return process_gone(recorder); }), "recorder still running");
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return t.screen().find("🎤") == std::string::npos; }),
                             t.screen().c_str());
    TEST_ASSERT_EQUAL_INT(1, recorder_starts());
    TEST_ASSERT_EQUAL_INT(0, g_script->uploads.load());
    TEST_ASSERT_EQUAL_MESSAGE(0, t.count("spoken words"), t.screen().c_str());

    t.type("/listen\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there", 15000), t.screen().c_str());
    TEST_ASSERT_EQUAL_INT(2, t.count("Listening: speak"));
    TEST_ASSERT_EQUAL_INT(1, g_script->uploads.load());
    TEST_ASSERT_EQUAL_INT(1, g_script->calls.load());
}

/* A room that never speaks: clips end as silence and nothing on screen changes but the footer. */
static void test_silence_changes_nothing(void) {
    voice_fixture(kQuietRoom, "no_speech_ms=1000\n");
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("/listen\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Listening: speak"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return recorder_starts() >= 2; }, 15000), t.screen().c_str());
    const std::string before = above_footer(t);
    const int starts = recorder_starts();
    const size_t raw_from = t.raw.size();
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return recorder_starts() >= starts + 2; }, 15000), t.screen().c_str());
    TEST_ASSERT_EQUAL_STRING(before.c_str(), above_footer(t).c_str());
    for (const char* absent : {"Nothing heard", "Error", "Cancelled", "Listening off"}) {
        TEST_ASSERT_EQUAL_MESSAGE(0, t.count(absent), t.screen().c_str());
    }
    /* No turn opened meanwhile: the busy activity row never drew. */
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find("Working", raw_from) == std::string::npos, t.screen().c_str());
    TEST_ASSERT_TRUE(t.screen().find("🎤 listening") != std::string::npos);
    TEST_ASSERT_EQUAL_INT(0, g_script->uploads.load());
    TEST_ASSERT_EQUAL_INT(0, g_script->calls.load());
}

/* A turn with no tool rounds never takes the steering line, so it runs as
 * the next turn. */
static void test_steering_runs_next_when_turn_ends_first(void) {
    Tty& t = open_tty(800);
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("hi\r");
    t.pump(200);
    t.type("more\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("> more  · steering"), t.screen().c_str());
    for (int i = 0; i < 100 && t.count("Hello there") < 2; i++) t.pump(50);
    TEST_ASSERT_EQUAL_MESSAGE(2, t.count("Hello there"), t.screen().c_str());
    TEST_ASSERT_EQUAL_INT(2, g_script->calls.load());
    TEST_ASSERT_EQUAL_MESSAGE(0, t.count("· steering"), t.screen().c_str());
}

/* Ctrl+C cancels the running turn and puts undelivered steering back into
 * the prompt in one press: the typed line is kept and the turn stops. */
static void test_ctrl_c_returns_steering_and_cancels(void) {
    Tty& t = open_tty(2000, true);
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("go\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("vector_db"), t.screen().c_str());
    t.pump(300);
    t.type("fix it\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("> fix it  · steering"), t.screen().c_str());
    t.type("\x03");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Cancelled"), t.screen().c_str());
    for (int i = 0; i < 40 && t.prompt_row() != "> fix it"; i++) t.pump(50);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("> fix it", t.prompt_row().c_str(), t.screen().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(0, t.count("· steering"), t.screen().c_str());
    TEST_ASSERT_EQUAL_INT(2, g_script->calls.load());
}

/* Ctrl+C cancels the turn and the background task it started: the task
 * leaves the agents row at once and its completion never wakes the agent.
 * The prompt stays live for the next message. */
static void test_ctrl_c_cancels_background_task(void) {
    Tty& t = open_tty(4000, true, "Started");
    g_script->first_call = kBackgroundSleep3Call;
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("go\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("1 task: sleep 3"), t.screen().c_str());
    t.type("\x03");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Cancelled 1 background task"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Cancelled - nothing saved", 20000), t.screen().c_str());
    for (int i = 0; i < 40 && t.screen().find("1 task") != std::string::npos; i++) t.pump(50);
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("1 task") == std::string::npos, t.screen().c_str());
    /* Past the sleep's 3s: a live task would have finished and started a
     * new turn, bumping the call count. */
    t.pump(3500);
    TEST_ASSERT_EQUAL_INT_MESSAGE(2, g_script->calls.load(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("1 task") == std::string::npos, t.screen().c_str());
    t.type("hi\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Started", 10000), t.screen().c_str());
    TEST_ASSERT_EQUAL_INT(3, g_script->calls.load());
}

/* At an idle prompt Ctrl+C also stops subagents and background tasks still
 * running from an earlier turn. */
static void test_idle_ctrl_c_cancels_background_task(void) {
    Tty& t = open_tty(0, true, "Started");
    g_script->first_call = kBackgroundSleep3Call;
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("go\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Started"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("1 task: sleep 3"), t.screen().c_str());
    t.type("\x03");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Cancelled 1 background task"), t.screen().c_str());
    for (int i = 0; i < 40 && t.screen().find("1 task") != std::string::npos; i++) t.pump(50);
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("1 task") == std::string::npos, t.screen().c_str());
    t.pump(3500);
    TEST_ASSERT_EQUAL_INT_MESSAGE(2, g_script->calls.load(), t.screen().c_str());
}

/* A plugin's input/submit at an idle prompt is a user turn. */
static void test_plugin_input_starts_turn(void) {
    Tty& t = open_notifier_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    notifier_send(notification("input/submit", "words from a plugin"));
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    TEST_ASSERT_EQUAL_INT(1, g_script->calls.load());
    TEST_ASSERT_TRUE_MESSAGE(g_script->body(0).find("words from a plugin") != std::string::npos,
                             g_script->body(0).c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.count("words from a plugin") >= 1, t.screen().c_str());
}

/* Sent while the plugin's own tool runs, the line is read by that request and
 * steers the turn into its next round. */
static void test_plugin_input_steers_running_turn(void) {
    Tty& t = open_notifier_tty(0, true);
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("go\r");
    TEST_ASSERT_TRUE_MESSAGE(wait_log_count(t, "\"name\":\"wait\"", 1), t.screen().c_str());
    notifier_send(notification("input/submit", "steer this"));
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("steer this  · steering"), t.screen().c_str());
    const int fd = open(notifier_path(".gate").c_str(), O_WRONLY | O_CREAT, 0600);
    TEST_ASSERT_TRUE(fd >= 0);
    close(fd);
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    t.pump(200);
    TEST_ASSERT_EQUAL_INT(2, g_script->calls.load());
    TEST_ASSERT_TRUE_MESSAGE(g_script->body(1).find("steer this") != std::string::npos, g_script->body(1).c_str());
}

static void test_plugin_status_in_footer(void) {
    Tty& t = open_notifier_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    notifier_send(notification("status/set", "seg-on"));
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("seg-on"), t.screen().c_str());
    const std::string footer = t.vt.row(t.last_row());
    TEST_ASSERT_TRUE_MESSAGE(footer.find("seg-on") != std::string::npos, t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(footer.find("test-model") != std::string::npos, t.screen().c_str());
    notifier_send(notification("status/set", ""));
    for (int i = 0; i < 100 && t.count("seg-on") > 0; i++) t.pump(50);
    TEST_ASSERT_EQUAL_MESSAGE(0, t.count("seg-on"), t.screen().c_str());
}

/* A plugin that dies at an idle prompt loses its footer segment. */
static void test_plugin_status_cleared_on_exit(void) {
    Tty& t = open_notifier_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    notifier_send(notification("status/set", "seg-on"));
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("seg-on"), t.screen().c_str());
    std::ifstream in(notifier_path(".pid"));
    int pid = 0;
    in >> pid;
    TEST_ASSERT_TRUE(pid > 0);
    /* The plugin leads its own process group, its forwarder included. */
    TEST_ASSERT_EQUAL(0, kill(-pid, SIGKILL));
    for (int i = 0; i < 100 && t.count("seg-on") > 0; i++) t.pump(50);
    TEST_ASSERT_EQUAL_MESSAGE(0, t.count("seg-on"), t.screen().c_str());
}

static void test_ctrl_c_reaches_plugins(void) {
    Tty& t = open_notifier_tty(800);
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("\x03");
    TEST_ASSERT_TRUE_MESSAGE(wait_log_count(t, "notifications/interrupt", 1), t.screen().c_str());
    t.type("hi\r");
    t.pump(200);
    t.type("\x03");
    TEST_ASSERT_TRUE_MESSAGE(wait_log_count(t, "notifications/interrupt", 2), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Cancelled"), t.screen().c_str());
}

/* Submitted text is never a slash command. */
static void test_plugin_input_slash_reaches_model(void) {
    Tty& t = open_notifier_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    notifier_send(notification("input/submit", "/help"));
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    TEST_ASSERT_EQUAL_INT(1, g_script->calls.load());
    TEST_ASSERT_TRUE_MESSAGE(g_script->body(0).find("/help") != std::string::npos, g_script->body(0).c_str());
    TEST_ASSERT_EQUAL_MESSAGE(0, t.count("Available Commands"), t.screen().c_str());
}

static void test_plugin_notice_printed(void) {
    Tty& t = open_notifier_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    notifier_send(notification("notice", "hello-notice"));
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("notifier: hello-notice"), t.screen().c_str());
}

static void test_one_shot_leaves_terminal_cooked(void) {
    Tty& t = open_tty(0, false, "Hello there", "REPL_TTY_ONESHOT");
    int status = -1;
    for (int i = 0; i < 100 && waitpid(t.pid, &status, WNOHANG) == 0; i++) t.pump(30);
    t.pid = -1;
    TEST_ASSERT_TRUE(WIFEXITED(status));
    TEST_ASSERT_EQUAL_MESSAGE(0, WEXITSTATUS(status), "stdin left in raw mode");
}

/* One-shot mode never reads the terminal, so it must not render the prompt,
 * its cursor or an empty prompt left behind at the end. */
static void test_one_shot_renders_no_prompt_or_cursor(void) {
    Tty& t = open_tty(1000, false, "Hello there", "REPL_TTY_ONESHOT");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Working"), t.screen().c_str());
    TEST_ASSERT_FALSE_MESSAGE(t.vt.alt_screen(), "one-shot entered the alternate screen");
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", t.prompt_row().c_str(), t.screen().c_str());
    TEST_ASSERT_FALSE_MESSAGE(t.vt.cursor_visible(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE("", t.prompt_row().c_str(), t.screen().c_str());
    int status = -1;
    for (int i = 0; i < 100 && waitpid(t.pid, &status, WNOHANG) == 0; i++) t.pump(30);
    t.pid = -1;
    TEST_ASSERT_TRUE_MESSAGE(WIFEXITED(status), "one-shot child did not exit");
    TEST_ASSERT_EQUAL_MESSAGE(0, WEXITSTATUS(status), "one-shot child failed (stdin left raw?)");
}

/* The terminal stays cooked, so Ctrl+C arrives as SIGINT rather than a key. */
static void test_one_shot_ctrl_c_cancels(void) {
    Tty& t = open_tty(5000, false, "Hello there", "REPL_TTY_ONESHOT");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Working"), t.screen().c_str());
    t.type("\x03");
    int status = -1;
    pid_t done = 0;
    for (int i = 0; i < 60 && (done = waitpid(t.pid, &status, WNOHANG)) == 0; i++) t.pump(50);
    TEST_ASSERT_EQUAL_MESSAGE(t.pid, done, "one-shot run ignored Ctrl+C");
    t.pid = -1;
    TEST_ASSERT_TRUE(WIFEXITED(status));
    TEST_ASSERT_EQUAL_INT(130, WEXITSTATUS(status));
}

static void test_hangup_ends_repl(void) {
    Tty& t = open_tty(0, false, "Hello there", "REPL_TTY_IGNORE_HUP");
    TEST_ASSERT_TRUE(t.wait_for(">"));
    close(t.master);
    t.master = -1;
    int status = -1;
    pid_t done = 0;
    for (int i = 0; i < 60 && (done = waitpid(t.pid, &status, WNOHANG)) == 0; i++) usleep(50000);
    TEST_ASSERT_EQUAL_MESSAGE(t.pid, done, "REPL kept running after its terminal hung up");
    t.pid = -1;
}

/* Kitty-protocol terminals keep a keyboard mode stack per screen. Anything
 * left on the main stack makes the shell receive CSI u keys; anything left
 * on the alternate stack is inherited by the next full-screen program. */
static void assert_kitty_stacks_empty(const Tty& t) {
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find("\x1b[>1u") != std::string::npos, "kitty keyboard protocol not requested");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, t.vt.kitty_depth(false), "kitty mode left on the main screen");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, t.vt.kitty_depth(true), "kitty mode left on the alternate screen");
}

/* SIGTERM must hand the terminal back before dying: mouse reporting,
 * bracketed paste, kitty and modifyOtherKeys off, main screen restored.
 * Without this the shell inherits the modes and prints SGR mouse
 * sequences as text. */
static void test_sigterm_restores_terminal(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find("\x1b[?1002;1006h") != std::string::npos, "mouse reporting not enabled");
    kill(t.pid, SIGTERM);
    int status = -1;
    pid_t done = 0;
    /* Drain while waiting: the pty drops unread output when the slave
     * closes on death, so the off-sequences must be read before then. */
    for (int i = 0; i < 60 && (done = waitpid(t.pid, &status, WNOHANG)) == 0; i++) {
        t.pump(50);
        usleep(10000);
    }
    TEST_ASSERT_EQUAL_MESSAGE(t.pid, done, "REPL kept running after SIGTERM");
    TEST_ASSERT_TRUE_MESSAGE(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM, "REPL did not die by SIGTERM");
    t.pid = -1;
    t.pump(100);
    for (const char* off : {"\x1b[?1002;1006l", "\x1b[?1049l", "\x1b[?2004l", "\x1b[<u", "\x1b[>4;0m"}) {
        TEST_ASSERT_TRUE_MESSAGE(t.raw.find(off) != std::string::npos, off);
    }
    assert_kitty_stacks_empty(t);
}

/* Without bracketed paste mode the terminal sends each pasted line break as
 * Enter, and every line would go out as its own message. */
static void test_multiline_paste_is_one_message(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find("\x1b[?2004h") != std::string::npos, "bracketed paste not enabled");
    t.type("\x1b[200~one\rtwo\x1b[201~\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    t.pump(300);
    TEST_ASSERT_EQUAL_INT(1, g_script->calls.load());
}

static void test_shift_enter_inserts_newline(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find("\x1b[>1u") != std::string::npos, "kitty keyboard protocol not requested");
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find("\x1b[>4;2m") != std::string::npos, "modifyOtherKeys not requested");
    t.type("one\x1b[13;2utwo");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("  two"), t.screen().c_str());
    /* The modifyOtherKeys form inserts a newline too. */
    t.type("\x1b[13;2~three");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("  three"), t.screen().c_str());
    TEST_ASSERT_EQUAL(0, g_script->calls.load());
}

/* modifyOtherKeys level 2 sends Shift+a as CSI 97;2~ (or CSI 65;2~);
 * both must insert a capital, not vanish. */
static void test_shift_letter_inserts_capital(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("\x1b[97;2~");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("> A"), t.screen().c_str());
    t.type("\x1b[65;2~");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("> AA"), t.screen().c_str());
    TEST_ASSERT_EQUAL(0, g_script->calls.load());
}

/* A terminal speaking the kitty protocol sends Ctrl+C as CSI 99;5u, which
 * the terminal driver does not turn into SIGINT. */
static void test_csi_u_ctrl_c_clears_input(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("abc");
    TEST_ASSERT_TRUE(t.wait_for("> abc"));
    t.type("\x1b[99;5u");
    t.pump(300);
    TEST_ASSERT_EQUAL_STRING_MESSAGE(">", t.prompt_row().c_str(), t.screen().c_str());
}

static void test_idle_ctrl_c_clears_input(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    for (int i = 0; i < 2; i++) {
        t.type("abc");
        TEST_ASSERT_TRUE(t.wait_for("> abc"));
        t.type("\x03");
        t.pump(300);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(">", t.prompt_row().c_str(), t.screen().c_str());
    }
    TEST_ASSERT_EQUAL(0, g_script->calls.load());
}

/* The REPL owns the alternate screen with mouse reporting, and gives both
 * back on exit. */
static void test_alternate_screen_until_exit(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    TEST_ASSERT_TRUE(t.vt.alt_screen());
    TEST_ASSERT_TRUE(t.vt.mouse());
    t.type("exit\r");
    int status = -1;
    for (int i = 0; i < 100 && waitpid(t.pid, &status, WNOHANG) == 0; i++) t.pump(30);
    t.pid = -1;
    t.pump(100);
    TEST_ASSERT_TRUE_MESSAGE(WIFEXITED(status), "REPL did not exit");
    TEST_ASSERT_FALSE(t.vt.alt_screen());
    TEST_ASSERT_FALSE(t.vt.mouse());
    TEST_ASSERT_TRUE(t.vt.cursor_visible());
    assert_kitty_stacks_empty(t);
}

/* Ctrl+Z hands the main screen back before stopping and re-enters on resume.
 * The test child's process group is orphaned, so the stop itself is
 * discarded and the REPL resumes at once. */
static void test_ctrl_z_leaves_and_reenters_screen(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    const size_t before = t.raw.size();
    t.type("\x1b[122;5u");
    t.pump(500);
    const size_t off = t.raw.find("\x1b[<u\x1b[?1002;1006l\x1b[?1049l", before);
    TEST_ASSERT_TRUE_MESSAGE(off != std::string::npos, "screen not handed back");
    const size_t back = t.raw.find("\x1b[?1049h\x1b[?1002;1006h\x1b[>1u", off);
    TEST_ASSERT_TRUE_MESSAGE(back != std::string::npos, "screen not re-entered");
    /* modifyOtherKeys and bracketed paste are terminal-global: the shell on
     * the main screen must not inherit them, and resume must re-request them. */
    for (const char* seq : {"\x1b[>4;0m", "\x1b[?2004l"}) {
        const size_t at = t.raw.find(seq, off);
        TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos && at < back, seq);
    }
    for (const char* seq : {"\x1b[>4;2m", "\x1b[?2004h"}) {
        TEST_ASSERT_TRUE_MESSAGE(t.raw.find(seq, back) != std::string::npos, seq);
    }
    TEST_ASSERT_TRUE(t.vt.alt_screen());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("test-model"), t.screen().c_str());
    t.assert_prompt_and_footer_at_bottom();
}

/* Resizes and a suspend/resume repaint the alternate screen without pushing
 * the kitty mode again, so the one pop on exit empties both stacks. */
static void test_kitty_mode_balanced_across_resize_and_suspend(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    TEST_ASSERT_EQUAL_INT(1, t.vt.kitty_depth(true));
    for (unsigned short cols : {70, 60}) {
        winsize ws{24, cols, 0, 0};
        ioctl(t.master, TIOCSWINSZ, &ws);
        t.vt.resize(cols, 24);
        t.pump(500);
    }
    t.type("\x1b[122;5u");
    t.pump(500);
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("test-model"), t.screen().c_str());
    TEST_ASSERT_EQUAL_INT(1, t.vt.kitty_depth(true));
    TEST_ASSERT_EQUAL_INT(0, t.vt.kitty_depth(false));
    t.type("exit\r");
    int status = -1;
    for (int i = 0; i < 100 && waitpid(t.pid, &status, WNOHANG) == 0; i++) t.pump(30);
    t.pid = -1;
    t.pump(100);
    TEST_ASSERT_TRUE_MESSAGE(WIFEXITED(status), "REPL did not exit");
    assert_kitty_stacks_empty(t);
}

/* Scrolled up, a pill offers the way back; Ctrl+End takes it. */
static void test_page_up_shows_jump_pill(void) {
    std::string reply;
    for (int i = 1; i <= 30; i++) reply += "line " + std::to_string(i) + "\\n\\n";
    Tty& t = open_tty(0, false, reply.c_str());
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("first\r");
    TEST_ASSERT_TRUE(t.wait_for("line 30"));
    t.type("\x1b[5~");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Jump to latest message"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("line 30") == std::string::npos, t.screen().c_str());
    t.type("\x1b[1;5F");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("line 30"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("Jump to latest message") == std::string::npos, t.screen().c_str());
    t.assert_prompt_and_footer_at_bottom();
}

static void test_resize_mid_stream(void) {
    std::string reply;
    for (int i = 1; i <= 30; i++) reply += "line " + std::to_string(i) + "\\n\\n";
    Tty& t = open_tty(600, false, reply.c_str());
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("first\r");
    TEST_ASSERT_TRUE(t.wait_for("line 30"));
    t.pump(200);
    TEST_ASSERT_TRUE_MESSAGE(t.vt.alt_screen(), t.screen().c_str());
    t.type("second\r");
    t.pump(200);
    winsize ws{24, 60, 0, 0};
    ioctl(t.master, TIOCSWINSZ, &ws);
    t.vt.resize(60, 24);
    t.pump(1500);
    for (int y = 0; y < 24; y++) TEST_ASSERT_TRUE_MESSAGE(t.vt.row(y).size() <= 60 * 4, t.vt.row(y).c_str());
    for (int y = 0; y < 24; y++) {
        int cells = 0;
        for (unsigned char c : t.vt.row(y)) cells += (c & 0xC0) != 0x80;
        TEST_ASSERT_TRUE_MESSAGE(cells <= 60, t.vt.row(y).c_str());
    }
    TEST_ASSERT_TRUE_MESSAGE(t.vt.scrollback().empty(), t.screen().c_str());
    /* The footer is repainted at the new width: its right side ends at 60. */
    const int y = t.last_row();
    const std::string footer = t.vt.row(y);
    int cells = 0;
    for (unsigned char c : footer) cells += (c & 0xC0) != 0x80;
    TEST_ASSERT_TRUE_MESSAGE(footer.find("test-model") != std::string::npos, t.screen().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(60, cells, footer.c_str());
}

/* `!!` runs locally: output is shown, no request reaches the model. */
static void test_bang_bang_runs_locally_only(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!!echo bang-local-42\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("bang-local-42"), t.screen().c_str());
    t.pump(300);
    TEST_ASSERT_EQUAL_MESSAGE(0, g_script->calls.load(), t.screen().c_str());
}

/* `!` shares its output: the model gets a turn whose request carries it. */
static void test_bang_shares_output_and_starts_turn(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!echo bang-shared-42\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, g_script->calls.load(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(g_script->body(0).find("bang-shared-42") != std::string::npos,
                             g_script->body(0).c_str());
}

static void test_bang_without_command_shows_usage(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Usage: !command"), t.screen().c_str());
    t.pump(200);
    TEST_ASSERT_EQUAL_MESSAGE(0, g_script->calls.load(), t.screen().c_str());
}

static void test_bang_nonzero_exit_shows_code(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!!exit 7\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("[exit 7]"), t.screen().c_str());
    t.pump(200);
    TEST_ASSERT_EQUAL_MESSAGE(0, g_script->calls.load(), t.screen().c_str());
}

/* A `!!` typed while a turn runs waits for the turn to end, then runs. */
static void test_bang_queued_during_turn_runs_after(void) {
    Tty& t = open_tty(1500);
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("first\r");
    t.pump(200);
    t.type("!!echo bang-after-42\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("bang-after-42"), t.screen().c_str());
    t.pump(200);
    TEST_ASSERT_EQUAL_MESSAGE(1, g_script->calls.load(), t.screen().c_str());
}

/* A shared `!` command whose output is cut at tool_result_max_bytes says so
 * in the conversation too, not only in the transcript. */
static void test_bang_truncated_output_tells_model(void) {
    Tty& t = open_tty(0, false, "Hello there", "REPL_TTY_BANG_CAP");
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!yes abcdef | head -c 2000\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, g_script->calls.load(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(g_script->body(0).find("[... output truncated at 1024 bytes]") != std::string::npos,
                             g_script->body(0).c_str());
}

/* A `!` queued during a turn that is then interrupted still gets its turn. */
static void test_bang_queued_during_interrupted_turn_starts_turn(void) {
    Tty& t = open_tty(2000, true);
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("go\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("vector_db"), t.screen().c_str());
    t.type("!echo bang-int-42\r");
    t.pump(200);
    t.type("\x03");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("bang-int-42"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(g_script->calls.load() >= 3, t.screen().c_str());
}

/* A `!!` command streams its output while it runs instead of blocking the
 * REPL until it exits. The command's second marker is built by the shell so
 * the "$ cmd" echo does not already contain it. */
static void test_bang_prints_command_and_streams_while_running(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!!echo bang-first-1; sleep 1; echo \"bang-\"\"second-2\"\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("$ echo bang-first-1"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("bang-first-1"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("bang-second-2") == std::string::npos, t.screen().c_str());
    t.assert_prompt_and_footer_at_bottom();
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("bang-second-2"), t.screen().c_str());
    t.pump(100);
    TEST_ASSERT_EQUAL_MESSAGE(0, g_script->calls.load(), t.screen().c_str());
}

/* A running `!` job shows on the agents row, with its elapsed time ticking;
 * the row goes away when the command exits. */
static void test_bang_indicator_shows_running_job(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!!sleep 3 # bang-ind\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("1 task: sleep 3 # bang-"), t.screen().c_str());
    const std::string prefix = "1 task: sleep 3 # bang-";
    const bool ticked = wait_until(t, [&] {
        const std::string screen = t.screen();
        const size_t at = screen.find(prefix);
        if (at == std::string::npos) return false;
        const size_t open = screen.find("(", at + prefix.size());
        return open != std::string::npos && open + 1 < screen.size() &&
               screen[open + 1] >= '1' && screen[open + 1] <= '9';
    }, 8000);
    TEST_ASSERT_TRUE_MESSAGE(ticked, t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return t.screen().find("1 task") == std::string::npos; }, 8000),
                             t.screen().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(0, g_script->calls.load(), t.screen().c_str());
}

/* Progress-bar CRs become line breaks on the transcript instead of
 * overwriting the line. */
static void test_bang_cr_normalised_to_lines(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!!printf 'prog-1\\rprog-2\\r\\nprog-3\\n'\r");
    /* The command echo already mentions all three markers, so wait for each
     * to appear as its own output row. */
    const bool printed = wait_until(t, [&] {
        return has_row(t, "prog-1") && has_row(t, "prog-2") && has_row(t, "prog-3");
    });
    TEST_ASSERT_TRUE_MESSAGE(printed, t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("prog-2prog-3") == std::string::npos, t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("prog-1prog-2") == std::string::npos, t.screen().c_str());
}

/* A long single line is printed without inserted newlines: the shared
 * message the model gets carries the 3000-byte run intact. */
static void test_bang_long_line_is_not_split(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!printf 'x%.0s' $(seq 1 3000); echo; echo bang-end\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("bang-end") != std::string::npos, t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("[... truncated") == std::string::npos, t.screen().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, g_script->calls.load(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(g_script->body(0).find(std::string(3000, 'x')) != std::string::npos,
                             "newline inserted into the long line");
}

/* Overflowing the cap prints the truncation notice once while streaming and
 * stops printing more output. */
static void test_bang_cap_stops_streaming_and_marks_truncation(void) {
    Tty& t = open_tty(0, false, "Hello there", "REPL_TTY_BANG_CAP");
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!yes abcdef | head -c 5000\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("[... output truncated at 1024 bytes]"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    t.pump(200);
    TEST_ASSERT_EQUAL_MESSAGE(1, t.count("[... output truncated at 1024 bytes]"), t.screen().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, g_script->calls.load(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(g_script->body(0).find("[... output truncated at 1024 bytes]") != std::string::npos,
                             g_script->body(0).c_str());
}

/* Ctrl+C with a job cancels only the job: the typed draft survives and the
 * prompt stays usable. */
static void test_bang_ctrl_c_cancels_job_keeps_typed_text(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!!sleep 30 # bang-cancel\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("$ sleep 30"), t.screen().c_str());
    t.type("keep-me");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("> keep-me"), t.screen().c_str());
    t.type("\x03");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("[interrupted]"), t.screen().c_str());
    t.pump(100);
    TEST_ASSERT_TRUE_MESSAGE(t.prompt_row().find("keep-me") != std::string::npos, t.screen().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(0, g_script->calls.load(), t.screen().c_str());
    t.type("hi\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
}

/* After a job has finished, Ctrl+C at the idle prompt clears the draft as
 * before: the job's press state is clean. */
static void test_bang_ctrl_c_without_job_clears_input(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    /* The non-zero exit makes the REPL print `[exit 3]` as the job finishes,
     * so waiting for it waits for the job itself, not for its echo. */
    t.type("!!echo bang-cleared-42; exit 3\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("bang-cleared-42"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("[exit 3]"), t.screen().c_str());
    t.type("abc");
    TEST_ASSERT_TRUE(t.wait_for("> abc"));
    t.type("\x03");
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return t.prompt_row() == ">"; }), t.screen().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(0, g_script->calls.load(), t.screen().c_str());
}

/* shell_max_timeout bounds a `!` command too: it is killed and reported. */
static void test_bang_timeout_prints_marker(void) {
    Tty& t = open_tty(0, false, "Hello there", "REPL_TTY_BANG_TIMEOUT");
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!!sleep 30 # bang-timeout\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("[timed out after 1s]"), t.screen().c_str());
    t.pump(200);
    TEST_ASSERT_EQUAL_MESSAGE(0, g_script->calls.load(), t.screen().c_str());
}

/* Enter during a job queues the message: the model is not called until the
 * job finishes, and then the queued text is the request. */
static void test_bang_enter_during_job_queues_message(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!!sleep 2 # bang-queue\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("$ sleep 2"), t.screen().c_str());
    t.type("queued-msg\r");
    t.pump(200);
    TEST_ASSERT_EQUAL_MESSAGE(0, g_script->calls.load(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, g_script->calls.load(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(g_script->body(0).find("queued-msg") != std::string::npos, g_script->body(0).c_str());
}

/* A slash command typed during a job is queued and dispatched when the job
 * ends; it is never sent to the model. */
static void test_bang_slash_command_queued_during_job_is_dispatched(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!!sleep 2 # bang-slash\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("$ sleep 2"), t.screen().c_str());
    t.type("/memory\r");
    t.pump(200);
    TEST_ASSERT_EQUAL_MESSAGE(0, g_script->calls.load(), t.screen().c_str());
    TEST_ASSERT_FALSE_MESSAGE(t.screen().find("Memory Management Commands") != std::string::npos,
                              t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Memory Management Commands"), t.screen().c_str());
    t.pump(200);
    TEST_ASSERT_EQUAL_MESSAGE(0, g_script->calls.load(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("Hello there") == std::string::npos, t.screen().c_str());
}

/* A `!` typed during a running `!` waits on the shell queue and runs after
 * it, in order; a shared one then starts the continue turn. */
static void test_bang_queued_during_job_runs_after(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!!sleep 1; echo bang-one-42\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("$ sleep 1; echo bang-one-42"), t.screen().c_str());
    t.type("!echo bang-two-42\r");
    t.pump(200);
    TEST_ASSERT_EQUAL_MESSAGE(0, g_script->calls.load(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("bang-two-42"), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    const std::string screen = t.screen();
    TEST_ASSERT_TRUE(screen.find("bang-one-42") != std::string::npos);
    TEST_ASSERT_TRUE(screen.find("bang-one-42") < screen.find("bang-two-42"));
    TEST_ASSERT_EQUAL_MESSAGE(1, g_script->calls.load(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(g_script->body(0).find("bang-two-42") != std::string::npos, g_script->body(0).c_str());
}

/* A shared job's result reaches the model and starts the continue turn. */
static void test_bang_shared_after_job_starts_continue_turn(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    t.type("!echo bang-share-job-42\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for("Hello there"), t.screen().c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, g_script->calls.load(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(g_script->body(0).find("Ran `echo bang-share-job-42`") != std::string::npos,
                             g_script->body(0).c_str());
}

/* `quit` while a job runs kills the job's process group: the job sits in
 * its own group, so the REPL exiting alone would leave it running. */
static void test_bang_quit_kills_running_job(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    const std::string path = "/tmp/bang-quit-" + std::to_string(getpid());
    remove(path.c_str());
    t.type("!!echo $$ > " + path + "; sleep 30 # bang-quit\r");
    pid_t job_pid = 0;
    const bool recorded = wait_until(t, [&] {
        FILE* f = fopen(path.c_str(), "r");
        if (f == NULL) return false;
        int pid = 0;
        const int n = fscanf(f, "%d", &pid);
        fclose(f);
        job_pid = static_cast<pid_t>(pid);
        return n == 1 && pid > 0;
    }, 5000);
    TEST_ASSERT_TRUE_MESSAGE(recorded, t.screen().c_str());
    t.type("quit\r");
    int status = -1;
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return waitpid(t.pid, &status, WNOHANG) == t.pid; }, 5000),
                             "REPL kept running after quit");
    t.pid = -1;
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return pid_gone(job_pid); }, 5000), "job survived quit");
    remove(path.c_str());
}

/* SIGTERM kills the job's group as well as ending the REPL. */
static void test_bang_sigterm_kills_job(void) {
    Tty& t = open_tty();
    TEST_ASSERT_TRUE(t.wait_for(">"));
    const std::string path = "/tmp/bang-term-" + std::to_string(getpid());
    remove(path.c_str());
    t.type("!!echo $$ > " + path + "; sleep 30 # bang-term\r");
    pid_t job_pid = 0;
    const bool recorded = wait_until(t, [&] {
        FILE* f = fopen(path.c_str(), "r");
        if (f == NULL) return false;
        int pid = 0;
        const int n = fscanf(f, "%d", &pid);
        fclose(f);
        job_pid = static_cast<pid_t>(pid);
        return n == 1 && pid > 0;
    }, 5000);
    TEST_ASSERT_TRUE_MESSAGE(recorded, t.screen().c_str());
    kill(t.pid, SIGTERM);
    int status = -1;
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return waitpid(t.pid, &status, WNOHANG) == t.pid; }, 5000),
                             "REPL kept running after SIGTERM");
    t.pid = -1;
    TEST_ASSERT_TRUE_MESSAGE(WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM, "REPL did not die by SIGTERM");
    TEST_ASSERT_TRUE_MESSAGE(wait_until(t, [&] { return pid_gone(job_pid); }, 5000), "job survived SIGTERM");
    remove(path.c_str());
}

int main(void) {
    /* The mock server writes replies to clients the tests kill. */
    signal(SIGPIPE, SIG_IGN);
    /* Handing the pty to the child as its controlling terminal can hang up
     * this process. */
    signal(SIGHUP, SIG_IGN);
    UNITY_BEGIN();
    RUN_TEST(test_typing_during_reply_survives);
    RUN_TEST(test_footer_after_recap);
    RUN_TEST(test_tool_then_reply);
    RUN_TEST(test_background_task_completion_after_turn);
    RUN_TEST(test_agents_row_while_turn_busy);
    RUN_TEST(test_cancel_mid_follow_up_round);
    RUN_TEST(test_ctrl_c_stops_running_python_tool);
    RUN_TEST(test_slash_command_output_above_prompt);
    RUN_TEST(test_slash_picker_lists_registered_command);
    RUN_TEST(test_mode_choice);
    RUN_TEST(test_repl_tty_model_picker);
    RUN_TEST(test_mode_choice_keeps_and_closes);
    RUN_TEST(test_cancel_recap);
    RUN_TEST(test_recap_queued_during_turn);
    RUN_TEST(test_plugin_command_queued_during_turn);
    RUN_TEST(test_ctrl_c_returns_line_queued_behind_plugin_command);
    RUN_TEST(test_listen_hands_free);
    RUN_TEST(test_ctrl_c_stops_listen);
    RUN_TEST(test_silence_changes_nothing);
    RUN_TEST(test_steering_runs_next_when_turn_ends_first);
    RUN_TEST(test_ctrl_c_returns_steering_and_cancels);
    RUN_TEST(test_ctrl_c_cancels_background_task);
    RUN_TEST(test_idle_ctrl_c_cancels_background_task);
    RUN_TEST(test_plugin_input_starts_turn);
    RUN_TEST(test_plugin_input_steers_running_turn);
    RUN_TEST(test_plugin_status_in_footer);
    RUN_TEST(test_plugin_status_cleared_on_exit);
    RUN_TEST(test_ctrl_c_reaches_plugins);
    RUN_TEST(test_plugin_input_slash_reaches_model);
    RUN_TEST(test_plugin_notice_printed);
    RUN_TEST(test_one_shot_leaves_terminal_cooked);
    RUN_TEST(test_one_shot_renders_no_prompt_or_cursor);
    RUN_TEST(test_one_shot_ctrl_c_cancels);
    RUN_TEST(test_hangup_ends_repl);
    RUN_TEST(test_sigterm_restores_terminal);
    RUN_TEST(test_multiline_paste_is_one_message);
    RUN_TEST(test_shift_enter_inserts_newline);
    RUN_TEST(test_shift_letter_inserts_capital);
    RUN_TEST(test_csi_u_ctrl_c_clears_input);
    RUN_TEST(test_idle_ctrl_c_clears_input);
    RUN_TEST(test_resize_mid_stream);
    RUN_TEST(test_alternate_screen_until_exit);
    RUN_TEST(test_ctrl_z_leaves_and_reenters_screen);
    RUN_TEST(test_kitty_mode_balanced_across_resize_and_suspend);
    RUN_TEST(test_page_up_shows_jump_pill);
    RUN_TEST(test_bang_bang_runs_locally_only);
    RUN_TEST(test_bang_shares_output_and_starts_turn);
    RUN_TEST(test_bang_truncated_output_tells_model);
    RUN_TEST(test_bang_without_command_shows_usage);
    RUN_TEST(test_bang_nonzero_exit_shows_code);
    RUN_TEST(test_bang_queued_during_turn_runs_after);
    RUN_TEST(test_bang_queued_during_interrupted_turn_starts_turn);
    RUN_TEST(test_bang_prints_command_and_streams_while_running);
    RUN_TEST(test_bang_indicator_shows_running_job);
    RUN_TEST(test_bang_cr_normalised_to_lines);
    RUN_TEST(test_bang_long_line_is_not_split);
    RUN_TEST(test_bang_cap_stops_streaming_and_marks_truncation);
    RUN_TEST(test_bang_ctrl_c_cancels_job_keeps_typed_text);
    RUN_TEST(test_bang_ctrl_c_without_job_clears_input);
    RUN_TEST(test_bang_timeout_prints_marker);
    RUN_TEST(test_bang_enter_during_job_queues_message);
    RUN_TEST(test_bang_slash_command_queued_during_job_is_dispatched);
    RUN_TEST(test_bang_queued_during_job_runs_after);
    RUN_TEST(test_bang_shared_after_job_starts_continue_turn);
    RUN_TEST(test_bang_quit_kills_running_job);
    RUN_TEST(test_bang_sigterm_kills_job);
    return UNITY_END();
}
