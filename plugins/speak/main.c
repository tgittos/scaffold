/*
 * speak plugin
 *
 * /speak toggles reading final answers aloud; /speak stop silences the
 * current one. The speak_mode tool toggles it for the model, and the
 * context_enhance hook tells the model whether it is on. A final answer is
 * a post_llm_response round with visible text and no tool calls. Synthesis
 * and playback run in a speaker child (speaker.c) started after the hook has
 * answered. Configuration is ~/.local/scaffold/speak.conf (speak.c); failures
 * go to ~/.local/scaffold/logs/speak.log.
 */

#include "speak.h"
#include "speaker.h"
#include <cJSON.h>
#include <cosmo.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static Speaker speaker;
static SpeakConfig config;
static int enabled;
/* The most recent unreported failure of an answer, or "". */
static char last_failure[1024];
static char dir[PATH_MAX];
static char log_path[PATH_MAX];
static volatile sig_atomic_t terminated;
/* The SIGTERM handler writes a byte here, so a poll that starts after the flag check still wakes. */
static int wake_fds[2] = {-1, -1};

static char *in_buf;
static size_t in_cap, in_len, in_used;

static void on_sigterm(int sig) {
    (void)sig;
    int saved = errno;
    terminated = 1;
    (void)!write(wake_fds[1], "", 1);
    errno = saved;
}

/* The next request line without its newline, or NULL on EOF, a read error or SIGTERM. */
static char *next_line(void) {
    if (in_used) memmove(in_buf, in_buf + in_used, in_len - in_used);
    in_len -= in_used;
    in_used = 0;
    for (;;) {
        if (terminated) return NULL;
        char *nl = in_len ? memchr(in_buf, '\n', in_len) : NULL;
        if (nl) {
            *nl = '\0';
            in_used = (size_t)(nl - in_buf) + 1;
            return in_buf;
        }
        if (in_len == in_cap) {
            size_t cap = in_cap ? in_cap * 2 : 65536;
            char *grown = realloc(in_buf, cap);
            if (!grown) return NULL;
            in_buf = grown;
            in_cap = cap;
        }
        struct pollfd p[2] = {{.fd = STDIN_FILENO, .events = POLLIN}, {.fd = wake_fds[0], .events = POLLIN}};
        if (poll(p, 2, -1) < 0 && errno != EINTR) return NULL;
        if (!(p[0].revents & (POLLIN | POLLHUP | POLLERR))) continue;
        ssize_t n = read(STDIN_FILENO, in_buf + in_len, in_cap - in_len);
        if (n > 0) in_len += (size_t)n;
        else if (n < 0 && errno == EINTR) continue;
        else return NULL;
    }
}

static void send_json(cJSON *root) {
    char *str = cJSON_PrintUnformatted(root);
    if (str) {
        fprintf(stdout, "%s\n", str);
        fflush(stdout);
        free(str);
    }
    cJSON_Delete(root);
}

static void respond(int id, cJSON *result) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(root, "id", id);
    cJSON_AddItemToObject(root, "result", result);
    send_json(root);
}

__attribute__((format(__printf__, 1, 2))) static void log_line(const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    speaker_log(log_path, msg);
}

/* A line that is not JSON: a parse error for the id it seems to carry, else a log line. */
static void handle_unparseable(const char *line) {
    const char *key = strstr(line, "\"id\"");
    const char *p = key ? key + 4 : NULL;
    while (p && isspace((unsigned char)*p)) p++;
    if (p && *p == ':') {
        char *end;
        long id = strtol(p + 1, &end, 10);
        if (end != p + 1) {
            cJSON *root = cJSON_CreateObject();
            cJSON_AddStringToObject(root, "jsonrpc", "2.0");
            cJSON_AddNumberToObject(root, "id", (double)id);
            cJSON *error = cJSON_AddObjectToObject(root, "error");
            cJSON_AddNumberToObject(error, "code", -32700);
            cJSON_AddStringToObject(error, "message", "Parse error");
            send_json(root);
            return;
        }
    }
    log_line("unparseable request: %.200s", line);
}

static void respond_string(int id, const char *key, const char *value) {
    cJSON *result = cJSON_CreateObject();
    cJSON_AddStringToObject(result, key, value);
    respond(id, result);
}

/* A hook reply that continues, carrying the unreported failure once. */
static void hook_continue(int id) {
    cJSON *result = cJSON_CreateObject();
    cJSON_AddStringToObject(result, "action", "continue");
    if (last_failure[0]) {
        char notice[1100];
        snprintf(notice, sizeof(notice), "last answer wasn't spoken: %s", last_failure);
        cJSON_AddStringToObject(result, "notice", notice);
        last_failure[0] = '\0';
    }
    respond(id, result);
}

#define MIN_PROTOCOL_VERSION 2

static void handle_initialize(int id, const cJSON *params) {
    /* NaN when the host sent none, which fails the comparison. */
    double host = cJSON_GetNumberValue(cJSON_GetObjectItem(params, "protocol_version"));
    if (!(host >= MIN_PROTOCOL_VERSION)) {
        cJSON *root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "jsonrpc", "2.0");
        cJSON_AddNumberToObject(root, "id", id);
        cJSON *error = cJSON_AddObjectToObject(root, "error");
        cJSON_AddNumberToObject(error, "code", -32602);
        cJSON_AddStringToObject(error, "message", "needs a newer scaffold (plugin protocol 2); run scaffold --update");
        send_json(root);
        return;
    }
    cJSON *result = cJSON_CreateObject();
    cJSON_AddStringToObject(result, "name", "speak");
    cJSON_AddNumberToObject(result, "protocol_version", MIN_PROTOCOL_VERSION);
#ifdef PLUGIN_VERSION
    cJSON_AddStringToObject(result, "version", PLUGIN_VERSION);
#else
    cJSON_AddStringToObject(result, "version", "0.0.0");
#endif
    cJSON_AddStringToObject(result, "description", "Reads final answers aloud; voice, model and endpoint in ~/.local/scaffold/speak.conf");
    cJSON *hooks = cJSON_AddArrayToObject(result, "hooks");
    cJSON_AddItemToArray(hooks, cJSON_CreateString("post_llm_response"));
    cJSON_AddItemToArray(hooks, cJSON_CreateString("post_user_input"));
    cJSON_AddItemToArray(hooks, cJSON_CreateString("turn_end"));
    cJSON_AddItemToArray(hooks, cJSON_CreateString("context_enhance"));
    cJSON *tool = cJSON_CreateObject();
    cJSON_AddStringToObject(tool, "name", "speak_mode");
    cJSON_AddStringToObject(tool, "description", "Turn speak mode on or off. When on, your final answers are read aloud.");
    cJSON *param = cJSON_CreateObject();
    cJSON_AddStringToObject(param, "name", "on");
    cJSON_AddStringToObject(param, "type", "boolean");
    cJSON_AddStringToObject(param, "description", "true to turn speak mode on, false to turn it off");
    cJSON_AddBoolToObject(param, "required", 1);
    cJSON_AddItemToArray(cJSON_AddArrayToObject(tool, "parameters"), param);
    cJSON_AddItemToArray(cJSON_AddArrayToObject(result, "tools"), tool);
    cJSON *cmd = cJSON_CreateObject();
    cJSON_AddStringToObject(cmd, "name", "speak");
    cJSON_AddStringToObject(cmd, "description", "Read answers aloud (stop: silence the current one)");
    cJSON_AddBoolToObject(cmd, "turn", 1);
    cJSON_AddNumberToObject(cmd, "timeout_ms", 30000);
    cJSON_AddItemToArray(cJSON_AddArrayToObject(result, "commands"), cmd);
    respond(id, result);
}

/* 1: a line is in buf, without its newline. 0: end of file. -1: the line was dropped, why says why. */
static int read_conf_line(FILE *f, char *buf, size_t cap, const char **why) {
    size_t n = 0;
    int ch, any = 0, over = 0, nul = 0;
    while ((ch = getc(f)) != EOF && ch != '\n') {
        any = 1;
        if (ch == '\0') nul = 1;
        if (n + 1 < cap) buf[n++] = (char)ch;
        else over = 1;
    }
    if (ch == EOF && !any) return 0;
    buf[n] = '\0';
    if (over) *why = "too long";
    else if (nul) *why = "has a NUL byte";
    return over || nul ? -1 : 1;
}

static void load_config(void) {
    speak_config_defaults(&config);
    const char *home = getenv("HOME");
    if (!home) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/.local/scaffold/speak.conf", home);
    FILE *f = fopen(path, "re");
    if (!f) return;
    char line[SPEAK_CONF_LINE_MAX + 1];
    const char *why;
    int r;
    while ((r = read_conf_line(f, line, sizeof(line), &why)) != 0) {
        if (r < 0) speak_config_skip_line(&config, why);
        else speak_config_parse_line(&config, line);
    }
    fclose(f);
}

/* The notes of the config just loaded as one line, "a; b", or "" when it was clean. */
static void joined_notes(char *out, size_t cap) {
    size_t n = (size_t)snprintf(out, cap, "speak.conf: ");
    for (const char *p = config.notes; *p && n + 3 < cap; p++) {
        if (*p != '\n') out[n++] = *p;
        else if (p[1]) n += (size_t)snprintf(out + n, cap - n, "; ");
    }
    out[n] = '\0';
    if (!config.notes[0]) out[0] = '\0';
}

/* Adds the config notes to a turn-on reply when they differ from the last ones shown; a clean config
 * resets that. An abandoned reply never reaches the user, so it shows nothing and the notes show next time. */
static void report_config_notes(cJSON *result) {
    static char last[sizeof(config.notes) + 16];
    const char *error = cJSON_GetStringValue(cJSON_GetObjectItem(result, "error"));
    if (error && strcmp(error, "speech abandoned") == 0) return;
    char line[sizeof(last)];
    joined_notes(line, sizeof(line));
    if (strcmp(line, last) == 0) return;
    snprintf(last, sizeof(last), "%s", line);
    if (!line[0]) return;
    log_line("%s", line);
    cJSON_AddStringToObject(result, "notice", line);
}

static int has_player(void) {
    char buf[PATH_MAX];
    return IsXnu() || commandv("paplay", buf, sizeof(buf)) || commandv("pw-play", buf, sizeof(buf));
}

static void respond_turn_on(int id, const char *key, const char *value) {
    cJSON *result = cJSON_CreateObject();
    cJSON_AddStringToObject(result, key, value);
    report_config_notes(result);
    respond(id, result);
}

/* Checks the player and endpoint, enabling speech when they work. With announce set the
 * confirmation is spoken; otherwise the endpoint is only checked for a connection (the tool has 5 s). 0 on success; else -1 with msg the reason to show, or -2 with
 * msg "speech abandoned" when the harness moved on. */
static int enable(int announce, char *msg, size_t cap) {
    if (!has_player()) {
        snprintf(msg, cap, "speech needs paplay (pulseaudio-utils) or pw-play (pipewire-bin)");
        return -1;
    }
    load_config();
    char err[1024] = "";
    /* A buffered line means the harness already moved on. */
    int rc = in_len > in_used ? -2
             : announce       ? speaker_say(&config, "Speech on.", STDIN_FILENO, wake_fds[0], dir, log_path, err,
                                            sizeof(err))
                              : speaker_reachable(&config, err, sizeof(err));
    if (rc == 0) {
        enabled = 1;
        return 0;
    }
    if (rc == -2) snprintf(msg, cap, "speech abandoned");
    else snprintf(msg, cap, "speech failed: %s", err);
    return rc == -2 ? -2 : -1;
}

static void turn_on(int id) {
    char msg[1100];
    int rc = enable(1, msg, sizeof(msg));
    if (rc == 0) respond_turn_on(id, "output", "Speech on. Answers will be read aloud.");
    else respond_turn_on(id, "error", msg);
}

static void disable(void) {
    speaker_stop(&speaker, dir);
    enabled = 0;
    last_failure[0] = '\0';
}

static void handle_tool(int id, const cJSON *params) {
    const cJSON *name = cJSON_GetObjectItem(params, "name");
    const cJSON *on = cJSON_GetObjectItem(cJSON_GetObjectItem(params, "arguments"), "on");
    cJSON *result = cJSON_CreateObject();
    char msg[1100] = "";
    int ok = cJSON_IsString(name) && strcmp(name->valuestring, "speak_mode") == 0 && cJSON_IsBool(on);
    if (!ok) snprintf(msg, sizeof(msg), "speak_mode needs {\"on\": boolean}");
    else if (cJSON_IsTrue(on)) ok = enabled || enable(0, msg, sizeof(msg)) == 0;
    else disable();
    if (ok) snprintf(msg, sizeof(msg), "{\"speak_mode\":\"%s\"}", enabled ? "on" : "off");
    cJSON_AddBoolToObject(result, "success", ok);
    cJSON_AddStringToObject(result, "result", msg);
    respond(id, result);
}

/* Adds one line saying whether speak mode is on to the dynamic context. */
static void handle_context_enhance(int id, const cJSON *params) {
    const cJSON *ctx = cJSON_GetObjectItem(params, "dynamic_context");
    const char *old = cJSON_IsString(ctx) ? ctx->valuestring : "";
    const char *line = enabled ? "Speak mode is on: your final answer is read aloud, so keep it short and avoid tables, code blocks and long lists."
                               : "Speak mode is off. The speak_mode tool turns it on.";
    size_t cap = strlen(old) + strlen(line) + 2;
    char *merged = malloc(cap);
    if (!merged) {
        hook_continue(id);
        return;
    }
    snprintf(merged, cap, "%s%s%s", old, old[0] ? "\n" : "", line);
    cJSON *result = cJSON_CreateObject();
    cJSON_AddStringToObject(result, "action", "continue");
    cJSON_AddStringToObject(result, "dynamic_context", merged);
    free(merged);
    respond(id, result);
}

static void handle_command(int id, const cJSON *params) {
    const cJSON *name = cJSON_GetObjectItem(params, "name");
    const cJSON *args_j = cJSON_GetObjectItem(params, "args");
    if (!cJSON_IsString(name) || strcmp(name->valuestring, "speak") != 0) {
        respond_string(id, "error", "unknown command");
        return;
    }
    char args[64] = "";
    if (cJSON_IsString(args_j)) {
        const char *a = args_j->valuestring;
        while (isspace((unsigned char)*a)) a++;
        size_t n = strlen(a);
        while (n > 0 && isspace((unsigned char)a[n - 1])) n--;
        if (n >= sizeof(args)) n = sizeof(args) - 1;
        memcpy(args, a, n);
        args[n] = '\0';
    }
    if (strcmp(args, "stop") == 0) {
        speaker_stop(&speaker, dir);
        respond_string(id, "output", "Stopped.");
    } else if (args[0]) {
        respond_string(id, "error", "usage: /speak [stop]");
    } else if (enabled) {
        disable();
        respond_string(id, "output", "Speech off.");
    } else {
        turn_on(id);
    }
}

static void handle_post_llm_response(int id, const cJSON *params) {
    hook_continue(id);
    if (!enabled || cJSON_GetArraySize(cJSON_GetObjectItem(params, "tool_calls")) > 0) return;
    const cJSON *text = cJSON_GetObjectItem(params, "text");
    char *clean = cJSON_IsString(text) ? speak_clean_text(text->valuestring) : NULL;
    if (!clean) return;
    int count = 0;
    char **chunks = speak_chunks(clean, &count);
    if (count > 0 && speaker_start(&speaker, &config, chunks, count, dir, log_path) != 0) {
        log_line("speech failed: %s", strerror(errno));
        snprintf(last_failure, sizeof(last_failure), "%s", strerror(errno));
    }
    speak_chunks_free(chunks, count);
    free(clean);
}

static void handle_turn_end(int id, const cJSON *params) {
    hook_continue(id);
    const cJSON *status = cJSON_GetObjectItem(params, "status");
    if (cJSON_IsString(status) && strcmp(status->valuestring, "interrupted") == 0) speaker_stop(&speaker, dir);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    if (pipe2(wake_fds, O_CLOEXEC | O_NONBLOCK) != 0) wake_fds[0] = wake_fds[1] = -1;
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigterm;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);

    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || !*tmpdir) tmpdir = "/tmp";
    snprintf(dir, sizeof(dir), "%s/scaffold-speak-%d", tmpdir, (int)getpid());
    const char *home = getenv("HOME");
    snprintf(log_path, sizeof(log_path), "%s/.local/scaffold/logs/speak.log", home ? home : tmpdir);
    speaker_init(&speaker);
    speaker_sweep_stale(tmpdir);

    char *line;
    while ((line = next_line()) != NULL) {
        char failure[sizeof(last_failure)];
        speaker_reap(&speaker, dir, failure, sizeof(failure));
        if (failure[0] && enabled) memcpy(last_failure, failure, sizeof(failure));
        cJSON *request = cJSON_Parse(line);
        if (!request) {
            handle_unparseable(line);
            continue;
        }
        const cJSON *method_j = cJSON_GetObjectItem(request, "method");
        const cJSON *id_j = cJSON_GetObjectItem(request, "id");
        /* A line without an id is a notification (notifications/cancelled): it gets no reply. */
        if (!id_j) {
            cJSON_Delete(request);
            continue;
        }
        const cJSON *params = cJSON_GetObjectItem(request, "params");
        const char *method = cJSON_IsString(method_j) ? method_j->valuestring : "";
        int id = cJSON_IsNumber(id_j) ? id_j->valueint : 0;
        int done = 0;

        if (strcmp(method, "initialize") == 0) {
            handle_initialize(id, params);
        } else if (strcmp(method, "command/execute") == 0) {
            handle_command(id, params);
        } else if (strcmp(method, "tool/execute") == 0) {
            handle_tool(id, params);
        } else if (strcmp(method, "hook/context_enhance") == 0) {
            handle_context_enhance(id, params);
        } else if (strcmp(method, "hook/post_llm_response") == 0) {
            handle_post_llm_response(id, params);
        } else if (strcmp(method, "hook/post_user_input") == 0) {
            hook_continue(id);
            speaker_stop(&speaker, dir);
        } else if (strcmp(method, "hook/turn_end") == 0) {
            handle_turn_end(id, params);
        } else if (strcmp(method, "shutdown") == 0) {
            cJSON *result = cJSON_CreateObject();
            cJSON_AddBoolToObject(result, "ok", 1);
            respond(id, result);
            done = 1;
        } else {
            hook_continue(id);
        }
        cJSON_Delete(request);
        if (done) break;
    }

    speaker_stop(&speaker, dir);
    free(in_buf);
    return 0;
}
