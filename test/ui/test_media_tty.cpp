/* The media route on a real terminal: a child process runs the interactive
 * REPL with a bash-script media plugin; the test types into the pty, plays
 * the terminal's part in the capability probe, and reads the screen and the
 * APC graphics commands back through VtScreen. A second child runs the same
 * plugin with a plain sink (stdout is a pipe) and a third in --json mode. */
#include "unity.h"
#include "ui/tui/vt_screen.hpp"

extern "C" int media_tty_child_main(void);

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <ftw.h>
#include <mutex>
#include <poll.h>
#include <pty.h>
#include <sstream>
#include <string>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

using tui::test::ApcGraphics;
using tui::test::VtScreen;

extern "C" {
#include "mock_api_server.h"
}

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

namespace {

/* The kitty support probe, byte-exact, and the terminal's OK reply. */
const char* kProbeQuery = "\x1b_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\\x1b[c";
const char* kProbeReply = "\x1b_Gi=31;OK\x1b\\";
/* The PNG payload the harness plugin sends (12 base64 characters). */
const char* kFramePayload = "iVBORw0KGgo=";

std::string log_path() { return "/tmp/media_tty_log_" + std::to_string(getpid()) + ".log"; }

/* A fresh $SCAFFOLD_HOME for a child. The test makes it and removes it, so a
 * child killed with SIGKILL leaves nothing behind. */
std::string make_home() {
    char tmpl[] = "/tmp/media_tty_home_XXXXXX";
    const char* made = mkdtemp(tmpl);
    TEST_ASSERT_NOT_NULL(made);
    return made;
}

int remove_entry(const char* path, const struct stat*, int, struct FTW*) { return remove(path); }

void remove_home(const std::string& home) {
    if (!home.empty()) nftw(home.c_str(), remove_entry, 8, FTW_DEPTH | FTW_PHYS);
}

std::string read_log(const std::string& path) {
    std::ifstream in(path);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

/* One streamed reply ("late answer") after `delay_ms`, so a turn stays in
 * flight while the test types at the focused view. */
std::string sse_text(const std::string& text) {
    return "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":"
           "{\"role\":\"assistant\",\"content\":\"" +
           text +
           "\"},\"finish_reason\":null}]}\n\n"
           "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{},"
           "\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5}}\n\n"
           "data: [DONE]\n\n";
}

char* slow_respond(const char* request_body, void* user_data) {
    (void)request_body;
    const int delay_ms = static_cast<int>(reinterpret_cast<intptr_t>(user_data));
    std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
    return strdup(sse_text("late answer").c_str());
}

/* A tool call for the harness plugin's `await` tool, which opens a view and
 * then blocks on its stdin until the host's media/ready arrives. */
const char* kAwaitCall =
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":"
    "{\"role\":\"assistant\",\"content\":null,\"tool_calls\":[{\"index\":0,\"id\":\"call_1\",\"type\":\"function\","
    "\"function\":{\"name\":\"plugin_mediaharness_await\",\"arguments\":\"{}\"}}]},"
    "\"finish_reason\":null}]}\n\n"
    "data: {\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{},"
    "\"finish_reason\":\"tool_calls\"}],\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5}}\n\n"
    "data: [DONE]\n\n";

struct AwaitScript {
    std::atomic<int> calls{0};
    std::mutex mu;
    std::string second_body;
};

char* await_respond(const char* request_body, void* user_data) {
    AwaitScript* s = static_cast<AwaitScript*>(user_data);
    const int n = s->calls++;
    if (n == 0) return strdup(kAwaitCall);
    {
        std::lock_guard<std::mutex> lock(s->mu);
        s->second_body = request_body != nullptr ? request_body : "";
    }
    return strdup(sse_text("done").c_str());
}

/* A mock OpenAI server whose one reply arrives after delay_ms. */
struct SlowServer {
    MockAPIServer server{};
    MockAPIResponse responses[1]{};

    explicit SlowServer(int delay_ms) {
        responses[0].endpoint = "/v1/chat/completions";
        responses[0].method = "POST";
        responses[0].response_code = 200;
        responses[0].callback = slow_respond;
        responses[0].callback_data = reinterpret_cast<void*>(static_cast<intptr_t>(delay_ms));
        server.port = MOCK_SERVER_DEFAULT_PORT;
        server.responses = responses;
        server.response_count = 1;
        TEST_ASSERT_EQUAL(0, mock_api_server_start(&server));
        TEST_ASSERT_EQUAL(0, mock_api_server_wait_ready(&server, 1000));
    }
    ~SlowServer() { mock_api_server_stop(&server); }
    std::string url() const { return "http://127.0.0.1:" + std::to_string(server.port) + "/v1/chat/completions"; }
};

int count_substr(const std::string& hay, const std::string& needle) {
    int n = 0;
    for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) n++;
    return n;
}

/* A child running media_tty_child_main on a pty of 80x24 cells with 10x20 px
 * cells. It answers the probe query as a kitty terminal would. The child is a
 * session leader with the pty as its controlling terminal and the app runs as
 * a fork below it in its own, non-orphaned process group that owns the pty's
 * foreground: a session leader's group is orphaned, so a job-control stop
 * (Ctrl+Z) would be discarded instead of stopping the app. */
struct Pty {
    pid_t pid = -1;  // session leader: stays alive so the app's group is not orphaned
    pid_t app = -1;  // the process running media_tty_child_main
    int master = -1;
    VtScreen vt{80, 24};
    std::string raw;
    bool replied = false;
    std::string log;
    std::string home;

    explicit Pty(bool json_mode = false, bool debug_log = false, const std::string& api_url = {}) {
        log = log_path();
        remove(log.c_str());
        home = make_home();
        winsize ws{24, 80, 800, 480};
        int slave = -1;
        int pids[2] = {-1, -1};
        int sync[2] = {-1, -1};
        TEST_ASSERT_EQUAL(0, openpty(&master, &slave, nullptr, nullptr, &ws));
        TEST_ASSERT_EQUAL(0, pipe(pids));
        TEST_ASSERT_EQUAL(0, pipe(sync));
        pid = fork();
        if (pid == 0) {
            close(master);
            close(pids[0]);
            close(sync[1]);
            setsid();
            ioctl(slave, TIOCSCTTY, 0);
            const pid_t child = fork();
            if (child == 0) {
                close(pids[1]);
                setpgid(0, 0);
                /* Wait until the session leader made this group the pty's
                 * foreground one: a background job's tcsetattr (raw mode)
                 * would raise SIGTTOU. */
                char go;
                (void)!read(sync[0], &go, 1);
                close(sync[0]);
                dup2(slave, STDIN_FILENO);
                dup2(slave, STDOUT_FILENO);
                dup2(slave, STDERR_FILENO);
                close(slave);
                setenv("TERM", "xterm-256color", 1);
                setenv("MEDIA_TTY_LOG", log.c_str(), 1);
                setenv("SCAFFOLD_HOME", home.c_str(), 1);
                if (json_mode) setenv("MEDIA_TTY_JSON", "1", 1);
                if (debug_log) setenv("MEDIA_TTY_DEBUG", "1", 1);
                if (!api_url.empty()) setenv("MEDIA_TTY_API_URL", api_url.c_str(), 1);
                _exit(media_tty_child_main());
            }
            if (child < 0) _exit(1);
            /* Both sides set the group so there is no race with the exec-less
             * child, then this leader hands the pty to it as the foreground
             * group and tells the test its pid. */
            setpgid(child, child);
            tcsetpgrp(slave, child);
            (void)!write(pids[1], &child, sizeof(child));
            close(pids[1]);
            const char go = 'g';
            (void)!write(sync[1], &go, 1);
            close(sync[1]);
            close(sync[0]);
            close(slave);
            int status = 0;
            while (waitpid(child, &status, 0) == child) {
            }
            _exit(0);
        }
        close(slave);
        close(pids[1]);
        close(sync[0]);
        close(sync[1]);
        if (read(pids[0], &app, sizeof(app)) != (ssize_t)sizeof(app)) app = -1;
        close(pids[0]);
    }

    ~Pty() {
        if (app > 0) kill(-app, SIGKILL);
        if (pid > 0) {
            kill(-pid, SIGKILL);
            waitpid(pid, nullptr, 0);
        }
        if (master >= 0) close(master);
        remove(log.c_str());
        remove_home(home);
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
            /* Answer the capability probe once, like a kitty-capable terminal. */
            if (!replied && raw.find(kProbeQuery) != std::string::npos) {
                replied = true;
                const ssize_t w = write(master, kProbeReply, strlen(kProbeReply));
                (void)w;
            }
        }
    }

    void type(const std::string& s) { TEST_ASSERT_EQUAL((ssize_t)s.size(), write(master, s.data(), s.size())); }

    bool wait_for_screen(const std::string& needle, int timeout_ms = 8000) {
        for (int waited = 0; waited < timeout_ms; waited += 50) {
            pump(50);
            for (int y = 0; y < 24; y++) {
                if (vt.row(y).find(needle) != std::string::npos) return true;
            }
        }
        return false;
    }

    template <typename F>
    bool wait_until(F cond, int timeout_ms = 8000) {
        for (int waited = 0; waited < timeout_ms; waited += 50) {
            if (cond()) return true;
            pump(50);
        }
        return cond();
    }

    std::string screen() const {
        std::string out;
        for (int y = 0; y < 24; y++) out += vt.row(y) + "\n";
        return out;
    }

    bool wait_log(const std::string& needle, int timeout_ms = 8000) {
        return wait_until([&] { return read_log(log).find(needle) != std::string::npos; }, timeout_ms);
    }

    std::vector<ApcGraphics> placements_for(const std::string& image_id, size_t from = 0) const {
        std::vector<ApcGraphics> out;
        for (size_t i = from; i < vt.apc_graphics().size(); i++) {
            const ApcGraphics& g = vt.apc_graphics()[i];
            if (g.action == "p" && g.param("i") == image_id) out.push_back(g);
        }
        return out;
    }

    const ApcGraphics* last_transmit(const std::string& image_id) const {
        const ApcGraphics* found = nullptr;
        for (const ApcGraphics& g : vt.apc_graphics()) {
            if (g.action == "t" && g.param("i") == image_id) found = &g;
        }
        return found;
    }
};

/* A child with pipes for stdin and stdout: the plain sink (interactive, no
 * terminal). */
struct Plain {
    pid_t pid = -1;
    int in_fd = -1;
    int out_fd = -1;
    std::string output;
    std::string log;
    std::string home;

    Plain() {
        log = log_path();
        remove(log.c_str());
        home = make_home();
        int in_pipe[2], out_pipe[2];
        TEST_ASSERT_EQUAL(0, pipe(in_pipe));
        TEST_ASSERT_EQUAL(0, pipe(out_pipe));
        pid = fork();
        if (pid == 0) {
            close(in_pipe[1]);
            close(out_pipe[0]);
            setsid();  // own process group, so the destructor's kill(-pid) reaches it
            dup2(in_pipe[0], STDIN_FILENO);
            dup2(out_pipe[1], STDOUT_FILENO);
            dup2(out_pipe[1], STDERR_FILENO);
            close(in_pipe[0]);
            close(out_pipe[1]);
            setenv("MEDIA_TTY_LOG", log.c_str(), 1);
            setenv("SCAFFOLD_HOME", home.c_str(), 1);
            unsetenv("TERM");
            _exit(media_tty_child_main());
        }
        close(in_pipe[0]);
        close(out_pipe[1]);
        in_fd = in_pipe[1];
        out_fd = out_pipe[0];
    }

    ~Plain() {
        if (in_fd >= 0) close(in_fd);
        if (out_fd >= 0) close(out_fd);
        if (pid > 0) {
            kill(-pid, SIGKILL);
            waitpid(pid, nullptr, 0);
        }
        remove(log.c_str());
        remove_home(home);
    }

    void pump(int ms) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        char buf[4096];
        while (std::chrono::steady_clock::now() < end) {
            pollfd p{out_fd, POLLIN, 0};
            if (poll(&p, 1, 20) > 0) {
                const ssize_t n = read(out_fd, buf, sizeof(buf));
                if (n > 0) output.append(buf, static_cast<size_t>(n));
            }
        }
    }

    bool wait_for_output(const std::string& needle, int timeout_ms = 8000) {
        for (int waited = 0; waited < timeout_ms; waited += 50) {
            if (output.find(needle) != std::string::npos) return true;
            pump(50);
        }
        return output.find(needle) != std::string::npos;
    }
};

/* One media block: the probe query, a PNG frame placed with p=1 inside the
 * sync block, its text never in the grid, and the host's notifications. */
static void test_media_pty_places_png_frame(void) {
    Pty t;
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for_screen(">"), t.screen().c_str());
    t.type("/testmedia\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_until([&] { return !t.placements_for("1000").empty(); }), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find(kProbeQuery) != std::string::npos, "the capability probe was not sent");
    TEST_ASSERT_TRUE_MESSAGE(t.replied, "the probe query never reached the terminal");

    const ApcGraphics* transmit = t.last_transmit("1000");
    TEST_ASSERT_NOT_NULL(transmit);
    TEST_ASSERT_EQUAL_STRING("100", transmit->param("f").c_str());
    TEST_ASSERT_EQUAL_INT((int)strlen(kFramePayload), (int)transmit->payload_len);

    const auto places = t.placements_for("1000");
    const ApcGraphics& place = places.back();
    TEST_ASSERT_EQUAL_STRING("1", place.param("p").c_str());
    TEST_ASSERT_EQUAL_STRING("20", place.param("c").c_str());
    TEST_ASSERT_EQUAL_STRING("6", place.param("r").c_str());
    /* The PNG payload is a graphics command, never text in the grid. */
    TEST_ASSERT_NULL_MESSAGE(strstr(t.screen().c_str(), kFramePayload), t.screen().c_str());
    TEST_ASSERT_NULL_MESSAGE(strstr(t.screen().c_str(), "a=p,q=2"), t.screen().c_str());
    /* The block's title is the block; the fallback went away with the frame. */
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("Chart") != std::string::npos, t.screen().c_str());
    TEST_ASSERT_NULL_MESSAGE(strstr(t.screen().c_str(), "[media: Chart]"), t.screen().c_str());

    /* The plugin saw theme, then the gated ready with kitty caps, then the
     * ack only after the placement reached the terminal. */
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("\"method\":\"media/theme\""), read_log(t.log).c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("\"method\":\"media/ready\""), read_log(t.log).c_str());
    const std::string log = read_log(t.log);
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"method\":\"media/ready\",\"params\":{\"view\":\"v1\",\"cols\":20,\"rows\":6") != std::string::npos,
                             log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"graphics\":\"kitty\"") != std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"shm\":false,\"raw\":false,\"png\":true") != std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"pixels\":{\"cw\":10,\"ch\":20}") != std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"terminal\":{\"cols\":80,\"rows\":24}") != std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("\"method\":\"media/ack\""), log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(read_log(t.log).find("\"frame\":1,\"shown\":true,\"credit\":true") != std::string::npos,
                             read_log(t.log).c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"method\":\"media/theme\"") < log.find("\"method\":\"media/ready\""),
                             "media/theme must precede media/ready");
    /* PNG passthrough is the only transport: no raw f=24/f=32 transmit. */
    TEST_ASSERT_TRUE(t.raw.find("a=t,f=24") == std::string::npos);
    TEST_ASSERT_TRUE(t.raw.find("a=t,f=32") == std::string::npos);
    TEST_ASSERT_TRUE_MESSAGE(t.vt.errors().empty(), t.vt.errors().empty() ? "" : t.vt.errors()[0].c_str());
}

/* A media/frame whose transport is not "png": acknowledged shown:false,
 * credit:true, no escape written, and the block stays open. */
static void test_media_pty_rejects_non_png_transport(void) {
    Pty t;
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for_screen(">"), t.screen().c_str());
    t.type("/testmedia shm\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("\"method\":\"media/ready\""), read_log(t.log).c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("\"method\":\"media/ack\""), read_log(t.log).c_str());
    const std::string log = read_log(t.log);
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"frame\":2,\"shown\":false,\"credit\":true") != std::string::npos, log.c_str());
    t.pump(200);
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find("a=t,f=24") == std::string::npos, "a raw transmit escape was written");
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find("a=t,f=32") == std::string::npos, "a raw transmit escape was written");
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("Chart") != std::string::npos, t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("a=t") == std::string::npos, t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"method\":\"media/close\"") == std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.vt.errors().empty(), t.vt.errors().empty() ? "" : t.vt.errors()[0].c_str());
}

/* Scrolling the transcript moves a placed block: the overlay re-places it at
 * its new cells (one placement, p=1, so nothing stacks), and once clipped at
 * the viewport's edge the placement's c/r shrink with a pixel source rect. */
static void test_media_pty_scroll_replaces_placement(void) {
    Pty t;
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for_screen(">"), t.screen().c_str());
    /* A screenful of text first, so the transcript scrolls; it lands above
     * the two blocks, which are the last things opened. */
    t.type("/testmedia pad\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for_screen("p14"), t.screen().c_str());
    t.type("/testmedia two\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_until([&] {
                                 return !t.placements_for("1000").empty() && !t.placements_for("1001").empty();
                             }),
                             t.screen().c_str());
    t.pump(200);
    int y = t.placements_for("1000").back().cursor.y;
    const int bottom_y = y;

    /* Wheel up three rows a notch: each notch re-places the block at its new
     * cells, once, until its bottom rows fall past the viewport edge. */
    bool clipped = false;
    for (int notch = 0; notch < 6 && !clipped; notch++) {
        const size_t before = t.vt.apc_graphics().size();
        t.type("\x1b[<64;5;3M");
        TEST_ASSERT_TRUE_MESSAGE(t.wait_until([&] { return !t.placements_for("1000", before).empty(); }, 3000),
                                 t.screen().c_str());
        const std::vector<ApcGraphics> moved = t.placements_for("1000", before);
        TEST_ASSERT_EQUAL_MESSAGE(1, (int)moved.size(), "a scroll re-places once; placements must not stack");
        const ApcGraphics& place = moved.back();
        TEST_ASSERT_EQUAL_STRING("1", place.param("p").c_str());
        TEST_ASSERT_EQUAL_STRING("20", place.param("c").c_str());
        TEST_ASSERT_TRUE_MESSAGE(place.cursor.y >= y, "scrolling back moved the block up");
        y = place.cursor.y;
        const int rows = atoi(place.param("r").c_str());
        if (rows < 6) {
            /* Clipped: only the visible rows are placed, with the pixel
             * source rect sized to them. */
            TEST_ASSERT_TRUE_MESSAGE(rows > 0, t.screen().c_str());
            TEST_ASSERT_EQUAL_STRING("0", place.param("x").c_str());
            TEST_ASSERT_EQUAL_STRING("0", place.param("y").c_str());
            TEST_ASSERT_EQUAL_STRING("200", place.param("w").c_str());
            TEST_ASSERT_EQUAL_STRING(std::to_string(rows * 20).c_str(), place.param("h").c_str());
            clipped = true;
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(y > bottom_y, "scrolling never moved the block");
    TEST_ASSERT_TRUE_MESSAGE(clipped, "scrolling to the top never clipped the block");
    TEST_ASSERT_TRUE_MESSAGE(t.vt.errors().empty(), "the terminal model recorded an escape error");
}

/* The frame host's fps line reaches the terminal only through debug logging:
 * ui.cpp's sink is gated on log_enabled(LOG_DEBUG, LOG_MOD_PLUGIN), so a view
 * transmitting frames prints nothing while the default LOG_ERROR is in force. */
static void test_media_fps_log_is_silent_without_debug(void) {
    Pty t;
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for_screen(">"), t.screen().c_str());
    t.type("/testmedia\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_until([&] { return !t.placements_for("1000").empty(); }), t.screen().c_str());
    /* An idle REPL draws no frame, and the host is only pumped from one, so a
     * typed character forces the repaint that closes each one-second window. */
    for (int i = 0; i < 3; i++) {
        t.pump(1100);
        t.type("x");
        t.pump(250);
    }
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("media view v1") == std::string::npos, t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find("[DBG") == std::string::npos, "a debug log line was printed with debug logging off");
    TEST_ASSERT_TRUE_MESSAGE(t.vt.errors().empty(), t.vt.errors().empty() ? "" : t.vt.errors()[0].c_str());
}

/* The same view with debug logging on (`--log debug`'s LOG_DEBUG on every
 * module): the fps line is printed once a second with a transmitted frame in
 * it. */
static void test_media_fps_log_prints_with_debug_logging(void) {
    Pty t(false, true);
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for_screen(">"), t.screen().c_str());
    t.type("/testmedia\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_until([&] { return !t.placements_for("1000").empty(); }), t.screen().c_str());
    const std::string needle = "media view v1: 1 frames in";
    const std::string line = "[DBG][plugin ] media: " + needle;
    for (int i = 0; i < 6 && t.raw.find(line) == std::string::npos; i++) {
        t.pump(1100);
        t.type("x");
        t.pump(250);
    }
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find(line) != std::string::npos, t.raw.c_str());
    /* The line wraps at 80 columns, so only the part before the break is here. */
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find(", activity", t.raw.find(line)) != std::string::npos, t.raw.c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.vt.errors().empty(), t.vt.errors().empty() ? "" : t.vt.errors()[0].c_str());
}

/* Interactive plain sink: the block falls back to text and the plugin is
 * told graphics:"none", so it never sends a frame. */
static void test_media_plain_sink_falls_back_to_text(void) {
    Plain p;
    const std::string line = "/testmedia\n";
    TEST_ASSERT_EQUAL((ssize_t)line.size(), write(p.in_fd, line.data(), line.size()));
    TEST_ASSERT_TRUE_MESSAGE(p.wait_for_output("[media: Chart]"), p.output.c_str());
    TEST_ASSERT_TRUE_MESSAGE(p.wait_for_output("graphics not supported in this terminal"), p.output.c_str());
    TEST_ASSERT_TRUE_MESSAGE(p.output.find('\x1b') == std::string::npos, "the plain sink wrote an escape");
    for (int waited = 0; waited < 8000 && read_log(p.log).find("\"method\":\"media/ready\"") == std::string::npos;
         waited += 50) {
        p.pump(50);
    }
    const std::string log = read_log(p.log);
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"method\":\"media/ready\"") != std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"graphics\":\"none\"") != std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"shm\":false,\"raw\":false,\"png\":false") != std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"method\":\"media/theme\"") < log.find("\"method\":\"media/ready\""),
                             log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"method\":\"media/frame\"") == std::string::npos,
                             "a graphics:none plugin must not send frames");
}

/* Interactive plain sink: a plugin that sends a media/frame anyway, with a
 * transport other than "png", is acked shown:false, credit:true. The plain
 * sink's host is pumped only after a media event, so a rejection that skipped
 * the pump would leave that ack queued and never delivered. */
static void test_media_plain_sink_flushes_rejection_ack(void) {
    Plain p;
    const std::string line = "/testmedia shm\n";
    TEST_ASSERT_EQUAL((ssize_t)line.size(), write(p.in_fd, line.data(), line.size()));
    TEST_ASSERT_TRUE_MESSAGE(p.wait_for_output("[media: Chart]"), p.output.c_str());
    for (int waited = 0; waited < 8000 && read_log(p.log).find("\"method\":\"media/ack\"") == std::string::npos;
         waited += 50) {
        p.pump(50);
    }
    const std::string log = read_log(p.log);
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"method\":\"media/ready\"") != std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"graphics\":\"none\"") != std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"method\":\"media/ack\"") != std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"frame\":2,\"shown\":false,\"credit\":true") != std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"method\":\"media/close\"") == std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(p.output.find('\x1b') == std::string::npos, "the plain sink wrote an escape");
}

/* --json: no block at all. The plugin's media/open is answered with a close,
 * nothing is printed for it, and no escape reaches stdout. */
static void test_media_json_run_drops_the_block(void) {
    Pty t(true);
    /* --json has no prompt: give the REPL a moment to start, then type. */
    t.pump(500);
    t.type("/testmedia\n");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("\"method\":\"media/close\""), read_log(t.log).c_str());
    t.pump(300);
    const std::string log = read_log(t.log);
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"reason\":\"no terminal graphics\"") != std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"method\":\"media/ready\"") == std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(log.find("\"method\":\"media/frame\"") == std::string::npos, log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find("\x1b_G") == std::string::npos, "a --json run wrote an APC escape");
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find("[media:") == std::string::npos, "a --json run printed a media fallback line");
}

/* Focused view: typed keys and a bracketed paste reach the plugin as
 * media/input key/text notifications (not the prompt), and Ctrl+C cancels the
 * running turn instead of reaching the plugin. */
static void test_media_pty_focused_input_routes_to_plugin(void) {
    SlowServer server(4000);
    Pty t(false, false, server.url());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for_screen(">"), t.screen().c_str());
    t.type("/testmedia\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_until([&] { return !t.placements_for("1000").empty(); }), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("\"method\":\"media/ready\""), read_log(t.log).c_str());
    /* Start a turn that waits on the slow server, so Ctrl+C has a turn to
     * cancel; the user line re-places the block below it. */
    t.type("go\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for_screen("Working"), t.screen().c_str());
    t.pump(300);
    const ApcGraphics place = t.placements_for("1000").back();

    /* Click the block to focus it: a left press on a cell inside it. */
    const std::string click = "\x1b[<0;" + std::to_string(place.cursor.x + 3) + ";" +
                              std::to_string(place.cursor.y + 3) + "M";
    t.type(click);
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\","
                                        "\"kind\":\"focus\",\"focused\":true}}"),
                             read_log(t.log).c_str());

    t.type("ab");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\","
                                        "\"kind\":\"key\",\"key\":\"a\",\"shift\":false,\"alt\":false,\"ctrl\":false,"
                                        "\"meta\":false}}"),
                             read_log(t.log).c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("\"kind\":\"key\",\"key\":\"b\""), read_log(t.log).c_str());
    /* The keys never reached the prompt. */
    t.pump(200);
    TEST_ASSERT_NULL_MESSAGE(strstr(t.screen().c_str(), "> ab"), t.screen().c_str());

    t.type("\x1b[200~pasted text\x1b[201~");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("{\"jsonrpc\":\"2.0\",\"method\":\"media/input\",\"params\":{\"view\":\"v1\","
                                        "\"kind\":\"text\",\"text\":\"pasted text\"}}"),
                             read_log(t.log).c_str());

    /* Ctrl+C cancels the turn: the plugin never sees it as a key. */
    t.type("\x03");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for_screen("Cancelled", 8000), t.screen().c_str());
    t.pump(200);
    const std::string log = read_log(t.log);
    TEST_ASSERT_NULL_MESSAGE(strstr(log.c_str(), "\"kind\":\"key\",\"key\":\"c\""), log.c_str());
    TEST_ASSERT_NULL_MESSAGE(strstr(log.c_str(), "\"ctrl\":true"), log.c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.vt.errors().empty(), t.vt.errors().empty() ? "" : t.vt.errors()[0].c_str());
}

/* /clear (a new session) closes every live view: the plugin gets media/close,
 * the image is deleted and the block leaves the transcript. */
static void test_media_pty_clear_closes_views(void) {
    Pty t;
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for_screen(">"), t.screen().c_str());
    t.type("/testmedia\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_until([&] { return !t.placements_for("1000").empty(); }), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("\"method\":\"media/ready\""), read_log(t.log).c_str());
    t.pump(200);

    t.type("/clear\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("{\"jsonrpc\":\"2.0\",\"method\":\"media/close\",\"params\":{\"view\":\"v1\","
                                        "\"reason\":\"session cleared\"}}"),
                             read_log(t.log).c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_until([&] { return t.screen().find("Chart") == std::string::npos; }),
                             t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find("a=d,q=2,d=I,i=1000") != std::string::npos,
                             "the closed view's image was not deleted");
    TEST_ASSERT_TRUE_MESSAGE(t.vt.errors().empty(), t.vt.errors().empty() ? "" : t.vt.errors()[0].c_str());
}

/* Suspend/resume: Ctrl+Z (SIGTSTP) writes the kitty delete-all and hands the
 * main screen back, and really stops the child until the test (as the shell)
 * sends SIGCONT; the resume re-enters the alt screen, deletes again,
 * retransmits and re-places the view from core's `placed` buffer without
 * waiting for the plugin, and tells the plugin media/resize + media/refresh
 * (never a second media/ready). */
static void test_media_pty_suspend_resume_replays_view(void) {
    Pty t;
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for_screen(">"), t.screen().c_str());
    t.type("/testmedia\r");
    TEST_ASSERT_TRUE_MESSAGE(t.wait_until([&] { return !t.placements_for("1000").empty(); }), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("\"method\":\"media/ready\""), read_log(t.log).c_str());
    t.pump(200);
    const size_t mark = t.raw.size();

    t.type("\x1b[122;5u");  // Ctrl+Z as CSI u
    const char* kScreenOff = "\x1b[<u\x1b[?1002;1006l\x1b[?1049l";
    TEST_ASSERT_TRUE_MESSAGE(t.wait_until([&] { return t.raw.find(kScreenOff, mark) != std::string::npos; }),
                             t.raw.substr(mark).c_str());
    /* Stopped: the screen stays with the shell until SIGCONT. */
    t.pump(300);
    TEST_ASSERT_TRUE_MESSAGE(t.raw.find("\x1b[?1049h", mark) == std::string::npos,
                             "the child did not stop on SIGTSTP");
    TEST_ASSERT_TRUE_MESSAGE(t.app > 0, "no app pid from the pty child");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, kill(t.app, SIGCONT), "SIGCONT failed");

    const auto resumed = [&] {
        const size_t back = t.raw.find("\x1b[?1049h", mark);
        return back != std::string::npos && t.raw.find("a=p", back) != std::string::npos;
    };
    TEST_ASSERT_TRUE_MESSAGE(t.wait_until(resumed), t.raw.substr(mark).c_str());

    const std::string after = t.raw.substr(mark);
    /* Leaving: the delete-all precedes handing the main screen back. */
    const size_t erase = after.find("a=d,q=2,d=A");
    const size_t off = after.find(kScreenOff);
    TEST_ASSERT_TRUE_MESSAGE(erase != std::string::npos, after.c_str());
    TEST_ASSERT_TRUE_MESSAGE(off != std::string::npos, after.c_str());
    TEST_ASSERT_TRUE_MESSAGE(erase < off, "the delete-all did not precede leaving the screen");
    /* Resuming: a fresh alt screen, delete-all again, then the replay: a
     * retransmit and a placement of the same image from core's placed buffer. */
    const size_t back = after.find("\x1b[?1049h", off);
    TEST_ASSERT_TRUE_MESSAGE(back != std::string::npos, after.c_str());
    const size_t erase2 = after.find("a=d,q=2,d=A", back);
    TEST_ASSERT_TRUE_MESSAGE(erase2 != std::string::npos, after.c_str());
    const size_t tx = after.find("a=t,f=100,t=d,i=1000", back);
    const size_t place = after.find("a=p,q=2,i=1000", back);
    TEST_ASSERT_TRUE_MESSAGE(tx != std::string::npos, after.c_str());
    TEST_ASSERT_TRUE_MESSAGE(place != std::string::npos, after.c_str());
    TEST_ASSERT_TRUE_MESSAGE(erase2 < tx && tx < place, "the replay must delete, retransmit, then place");

    /* The plugin was asked to republish and got no second media/ready (D7). */
    TEST_ASSERT_TRUE_MESSAGE(t.wait_log("\"method\":\"media/refresh\""), read_log(t.log).c_str());
    const std::string log = read_log(t.log);
    TEST_ASSERT_MESSAGE(log.find("\"method\":\"media/resize\"") != std::string::npos, log.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, count_substr(log, "\"method\":\"media/ready\""), log.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(1, count_substr(log, "\"method\":\"media/theme\""), log.c_str());
    t.pump(200);
    TEST_ASSERT_TRUE_MESSAGE(t.vt.alt_screen(), t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.screen().find("Chart") != std::string::npos, t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.vt.errors().empty(), t.vt.errors().empty() ? "" : t.vt.errors()[0].c_str());
}

/* A plugin tool that blocks on its stdin mid-request gets the host's
 * media/ready while the request is still in flight. The frame host's answer
 * to media/open is queued for the plugin, and the request waiting on that
 * plugin is the only thread that can write it: it must be flushed from the
 * wait, not after the reply, or a snapshot-taking plugin (the media plugin
 * waits for media/ready to open its view) always times out. */
static void test_media_tool_notification_flushed_mid_request(void) {
    AwaitScript script;
    MockAPIServer server{};
    MockAPIResponse responses[1]{};
    responses[0].endpoint = "/v1/chat/completions";
    responses[0].method = "POST";
    responses[0].response_code = 200;
    responses[0].callback = await_respond;
    responses[0].callback_data = &script;
    server.port = MOCK_SERVER_DEFAULT_PORT;
    server.responses = responses;
    server.response_count = 1;
    TEST_ASSERT_EQUAL(0, mock_api_server_start(&server));
    TEST_ASSERT_EQUAL(0, mock_api_server_wait_ready(&server, 1000));
    const std::string url = "http://127.0.0.1:" + std::to_string(server.port) + "/v1/chat/completions";

    Pty t(false, false, url);
    TEST_ASSERT_TRUE_MESSAGE(t.wait_for_screen(">"), t.screen().c_str());
    t.type("go\r");
    /* Inside the plugin's 5 s tool timeout: a result that arrives only when
     * the request is given up on fails here. */
    const bool replied = t.wait_until([&] { return script.calls.load() >= 2; }, 4000);
    std::string body;
    {
        std::lock_guard<std::mutex> lock(script.mu);
        body = script.second_body;
    }
    mock_api_server_stop(&server);
    TEST_ASSERT_TRUE_MESSAGE(replied, t.screen().c_str());
    TEST_ASSERT_TRUE_MESSAGE(body.find("saw-media-ready") != std::string::npos, body.c_str());
    TEST_ASSERT_TRUE_MESSAGE(t.vt.errors().empty(), t.vt.errors().empty() ? "" : t.vt.errors()[0].c_str());
}

}  // namespace

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    /* Handing the pty to the child as its controlling terminal can hang up
     * this process. */
    signal(SIGHUP, SIG_IGN);
    UNITY_BEGIN();
    RUN_TEST(test_media_pty_places_png_frame);
    RUN_TEST(test_media_pty_rejects_non_png_transport);
    RUN_TEST(test_media_pty_scroll_replaces_placement);
    RUN_TEST(test_media_fps_log_is_silent_without_debug);
    RUN_TEST(test_media_fps_log_prints_with_debug_logging);
    RUN_TEST(test_media_plain_sink_falls_back_to_text);
    RUN_TEST(test_media_plain_sink_flushes_rejection_ack);
    RUN_TEST(test_media_json_run_drops_the_block);
    RUN_TEST(test_media_pty_focused_input_routes_to_plugin);
    RUN_TEST(test_media_pty_clear_closes_views);
    RUN_TEST(test_media_pty_suspend_resume_replays_view);
    RUN_TEST(test_media_tool_notification_flushed_mid_request);
    return UNITY_END();
}
