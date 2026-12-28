/*
 * voice-capture plugin
 *
 * Hands-free voice conversation. While listening, a capture thread records one
 * clip at a time from the default mic in a forked child until the speaker
 * pauses, transcribes it through an OpenAI-compatible /v1/audio/transcriptions
 * endpoint and sends the transcript as `input/submit`. `/listen` and the
 * `listen_mode` tool toggle it; `notifications/interrupt` turns it off. Footer
 * and errors go out as `status/set` and `notice`. Configuration:
 * $HOME/.local/scaffold/voice.conf.
 */

#include "capture.h"
#include "transcribe.h"
#include "voice.h"

#include <cJSON.h>
#include <cosmo.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define LINE_BUF_SIZE (1024 * 1024)
#define UNSUPPORTED "voice capture isn't supported on this platform"
#define MIC_PROMPT "Allow microphone access in the macOS prompt, then try again."
#define MIC_DENIED "Microphone access is off for your terminal: System Settings › Privacy & Security › Microphone"
#define STATUS_LISTENING "🎤 listening"
#define LISTENING_NOTICE "Listening: speak, then pause. Say or type /listen to stop."
#define LISTEN_ON_LINE "Listen mode is on: the user is speaking, and their messages are speech transcripts that may contain recognition errors. Keep answers conversational."
#define LISTEN_OFF_LINE "Listen mode is off. The listen_mode tool turns it on."

static char wav_path[4096], err_path[4096];

/* argv[1] of the recording process, which records one clip for the plugin whose pid is argv[2]. */
#define RECORD_ARG "--record-clip"


/* Held by the request loop while it handles a request and by the capture thread while it forks:
 * a fork taken mid-allocation leaves the child with a locked allocator. */
static pthread_mutex_t fork_lock;

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static const char *tmp_dir(void) {
    const char *t = getenv("TMPDIR");
    return t && *t ? t : "/tmp";
}

static void remove_clip_files(void) {
    unlink(wav_path);
    unlink(err_path);
}

/* Deletes scaffold-voice-<pid>.wav/.err left behind by plugin processes that are gone. */
static void sweep_stale(void) {
    DIR *d = opendir(tmp_dir());
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "scaffold-voice-", 15) != 0) continue;
        char *ext;
        long pid = strtol(e->d_name + 15, &ext, 10);
        if (ext == e->d_name + 15 || pid <= 0 || (strcmp(ext, ".wav") && strcmp(ext, ".err")))
            continue;
        if (kill((pid_t)pid, 0) == 0 || errno != ESRCH) continue;
        char path[4096];
        snprintf(path, sizeof(path), "%s/%s", tmp_dir(), e->d_name);
        unlink(path);
    }
    closedir(d);
}

/* Plugin stderr is discarded, so rejected settings go to the plugin's log. */
static void log_config_notes(const char *home, const VoiceConfig *c) {
    char dir[4096], path[4200];
    snprintf(dir, sizeof(dir), "%s/.local/scaffold/logs", home);
    mkdir(dir, 0755);
    snprintf(path, sizeof(path), "%s/voice-capture.log", dir);
    FILE *f = fopen(path, "a");
    if (!f) return;
    fprintf(f, "voice.conf:\n%s", c->notes);
    fclose(f);
}

static void load_config(VoiceConfig *c) {
    voice_config_defaults(c);
    const char *home = getenv("HOME");
    if (!home) return;
    char path[4096];
    snprintf(path, sizeof(path), "%s/.local/scaffold/voice.conf", home);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[1024];
    while (fgets(line, sizeof(line), f)) voice_config_parse_line(c, line);
    fclose(f);
    voice_config_validate(c);
}

static int voice_missing_tool(char *err, size_t err_len) {
    char path[4096];
    if (!IsLinux() || capture_linux_recorder(path, sizeof(path))) return 0;
    snprintf(err, err_len, "%s", CAPTURE_MISSING_RECORDER);
    return 1;
}

static void record_child(const VoiceConfig *c, pid_t parent) {
    signal(SIGPIPE, SIG_DFL);
    setpgid(0, 0);
    int null = open("/dev/null", O_RDWR);
    dup2(null, STDIN_FILENO);
    dup2(null, STDOUT_FILENO);
    if (null > STDOUT_FILENO) close(null);

    int16_t *samples;
    size_t n;
    char err[512];
    CaptureStatus s = capture_record(c, parent, &samples, &n, err, sizeof(err));
    if (s == CAPTURE_OK && wav_write(wav_path, samples, n, VOICE_SAMPLE_RATE) != 0) {
        snprintf(err, sizeof(err), "could not write the WAV: %s", strerror(errno));
        s = CAPTURE_ERROR;
    }
    if (err[0]) {
        FILE *f = fopen(err_path, "w");
        if (f) {
            fputs(err, f);
            fclose(f);
        }
    }
    _exit(s);
}

static void read_reason(char *out, size_t len) {
    out[0] = '\0';
    FILE *f = fopen(err_path, "r");
    if (!f) return;
    if (!fgets(out, (int)len, f)) out[0] = '\0';
    fclose(f);
}

/* One clip's outcome. */
typedef enum { CLIP_TEXT, CLIP_NOTHING, CLIP_ERROR, CLIP_CANCELLED } ClipResult;

/* Records one clip, transcribes it and returns the outcome. CLIP_TEXT leaves the
 * transcript in *text (caller frees); CLIP_ERROR leaves the reason in err. A byte
 * on cancel_fd abandons the clip: the recorder is killed and nothing is uploaded. */
static ClipResult record_clip(const VoiceConfig *c, int cancel_fd, char **text, char *err, size_t err_len) {
    long started_ms = now_ms();
    *text = NULL;
    if (voice_missing_tool(err, err_len)) return CLIP_ERROR;
    remove_clip_files();

    pid_t self = getpid();
    char parent_arg[24];
    snprintf(parent_arg, sizeof(parent_arg), "%d", (int)self);
    const char *exe = GetProgramExecutableName();
    while (pthread_mutex_trylock(&fork_lock) != 0) {
        if (poll(&(struct pollfd){ .fd = cancel_fd, .events = POLLIN }, 1, 1) > 0) return CLIP_CANCELLED;
    }
    pid_t pid = fork();
    pthread_mutex_unlock(&fork_lock);
    if (pid < 0) {
        snprintf(err, err_len, "transcription failed: fork: %s", strerror(errno));
        return CLIP_ERROR;
    }
    /* The child execs a fresh copy of the plugin: macOS audio frameworks abort in a
     * process forked from a multithreaded one. */
    if (pid == 0) {
        execl(exe, exe, RECORD_ARG, parent_arg, (char *)NULL);
        _exit(CAPTURE_ERROR);
    }
    setpgid(pid, pid);

    int status = 0;
    if (voice_wait_child(pid, cancel_fd, &status) == WAIT_ABANDONED) return CLIP_CANCELLED;
    char reason[512];
    read_reason(reason, sizeof(reason));
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : CAPTURE_ERROR;
    if (!WIFEXITED(status)) snprintf(reason, sizeof(reason), "recording stopped by signal %d", WTERMSIG(status));

    if (code == CAPTURE_SILENT) return CLIP_NOTHING;
    if (code == CAPTURE_UNSUPPORTED) {
        snprintf(err, err_len, "%s", UNSUPPORTED);
    } else if (code == CAPTURE_PROMPT_PENDING) {
        snprintf(err, err_len, "%s", MIC_PROMPT);
    } else if (code == CAPTURE_DEAD) {
        snprintf(err, err_len, "%s", IsLinux() ? CAPTURE_DEAD_MIC_LINUX : CAPTURE_DEAD_MIC_MACOS);
    } else if (code == CAPTURE_DENIED) {
        snprintf(err, err_len, "%s", MIC_DENIED);
    } else if (code != CAPTURE_OK) {
        snprintf(err, err_len, "transcription failed: %s", reason[0] ? reason : "recording failed");
    } else {
        char *json = NULL, terr[512];
        long left = VOICE_BUDGET_MS - (now_ms() - started_ms);
        if (left < 2000) left = 2000;
        int rc = voice_transcribe(c, wav_path, cancel_fd, left, &json, terr, sizeof(terr));
        *text = rc == 0 ? voice_parse_transcription(json) : NULL;
        free(json);
        if (rc == -2) return CLIP_CANCELLED;
        if (rc != 0) {
            snprintf(err, err_len, "transcription failed: %s", terr);
            return CLIP_ERROR;
        }
        return *text ? CLIP_TEXT : CLIP_NOTHING;
    }
    return CLIP_ERROR;
}

/* --- Output: replies and notifications share stdout --- */

static pthread_mutex_t out_lock;

static void send_json(cJSON *root) {
    char *s = cJSON_PrintUnformatted(root);
    if (s) {
        pthread_mutex_lock(&out_lock);
        fprintf(stdout, "%s\n", s);
        fflush(stdout);
        pthread_mutex_unlock(&out_lock);
        free(s);
    }
    cJSON_Delete(root);
}

static void send_notification(const char *method, const char *text) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddStringToObject(root, "method", method);
    cJSON_AddStringToObject(cJSON_AddObjectToObject(root, "params"), "text", text);
    send_json(root);
}

/* Reports config notes when they differ from the last ones reported; a clean config resets
 * that. They ride in one `notice`, joined onto one line, and go to the plugin's log too. */
static void report_config_notes(const VoiceConfig *c) {
    static pthread_mutex_t lock;
    static char last[sizeof(c->notes)];
    pthread_mutex_lock(&lock);
    int changed = strcmp(c->notes, last) != 0;
    snprintf(last, sizeof(last), "%s", c->notes);
    pthread_mutex_unlock(&lock);
    if (!changed || !c->notes[0]) return;
    const char *home = getenv("HOME");
    if (home) log_config_notes(home, c);
    char notice[sizeof(c->notes) + 16] = "voice.conf: ";
    size_t n = strlen(notice);
    for (const char *p = c->notes; *p && n + 3 < sizeof(notice); p++) {
        if (*p != '\n') notice[n++] = *p;
        else if (p[1]) n += (size_t)snprintf(notice + n, sizeof(notice) - n, "; ");
    }
    notice[n] = '\0';
    send_notification("notice", notice);
}

/* --- Listening: a capture thread records, transcribes and submits until stopped --- */

static pthread_mutex_t state_lock;
static int listening;            /* guarded by state_lock */
static int thread_running;       /* a capture thread exists and is not yet joined */
static pthread_t capture_thread;
static int cancel_pipe[2] = { -1, -1 };
static VoiceConfig session_config;  /* read once per listen start, constant while the thread runs */

static int cancelled(int cancel_fd) {
    struct pollfd p = { .fd = cancel_fd, .events = POLLIN };
    return poll(&p, 1, 0) > 0;
}

/* Turns listening off; 1 when it was on, whose caller then clears the footer. */
static int clear_listening(void) {
    pthread_mutex_lock(&state_lock);
    int was = listening;
    listening = 0;
    pthread_mutex_unlock(&state_lock);
    return was;
}

static void join_capture_thread(void) {
    if (!thread_running) return;
    pthread_join(capture_thread, NULL);
    thread_running = 0;
    close(cancel_pipe[0]);
    close(cancel_pipe[1]);
    cancel_pipe[0] = cancel_pipe[1] = -1;
}

/* Sends the transcript unless listening was turned off meanwhile. */
static void submit_if_listening(const char *text) {
    pthread_mutex_lock(&state_lock);
    if (listening) send_notification("input/submit", text);
    pthread_mutex_unlock(&state_lock);
}

static void *capture_loop(void *arg) {
    int cancel_fd = (int)(intptr_t)arg;
    char err[600];
    while (!cancelled(cancel_fd)) {
        char *text;
        ClipResult r = record_clip(&session_config, cancel_fd, &text, err, sizeof(err));
        if (r == CLIP_TEXT) submit_if_listening(text);
        free(text);
        remove_clip_files();
        if (r == CLIP_ERROR) {
            if (clear_listening()) {
                send_notification("notice", err);
                send_notification("status/set", "");
            }
            return NULL;
        }
        if (r == CLIP_CANCELLED) return NULL;
    }
    return NULL;
}

/* Starts the capture thread. 0 when listening is on, else the reason in err. */
static int listen_start(char *err, size_t err_len) {
    pthread_mutex_lock(&state_lock);
    int already = listening;
    pthread_mutex_unlock(&state_lock);
    if (already) return 0;
    if (voice_missing_tool(err, err_len)) return -1;
    join_capture_thread();
    load_config(&session_config);
    report_config_notes(&session_config);
    if (pipe(cancel_pipe) != 0) {
        snprintf(err, err_len, "could not start listening: %s", strerror(errno));
        return -1;
    }
    pthread_mutex_lock(&state_lock);
    listening = 1;
    pthread_mutex_unlock(&state_lock);
    if (pthread_create(&capture_thread, NULL, capture_loop, (void *)(intptr_t)cancel_pipe[0]) != 0) {
        clear_listening();
        join_capture_thread();
        snprintf(err, err_len, "could not start listening");
        return -1;
    }
    thread_running = 1;
    send_notification("status/set", STATUS_LISTENING);
    return 0;
}

/* Abandons any clip in flight and waits for the capture thread. */
static void listen_stop(void) {
    int was = clear_listening();
    if (thread_running) {
        (void)!write(cancel_pipe[1], "x", 1);
        join_capture_thread();
    }
    remove_clip_files();
    if (was) send_notification("status/set", "");
}

static int is_listening(void) {
    pthread_mutex_lock(&state_lock);
    int on = listening;
    pthread_mutex_unlock(&state_lock);
    return on;
}

/* --- Requests --- */

static cJSON *response(cJSON *id) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddItemToObject(root, "id", id ? cJSON_Duplicate(id, 1) : cJSON_CreateNull());
    return root;
}

#define MIN_PROTOCOL_VERSION 2

static cJSON *manifest(void) {
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "name", "voice-capture");
    cJSON_AddNumberToObject(r, "protocol_version", MIN_PROTOCOL_VERSION);
    cJSON_AddStringToObject(r, "version", PLUGIN_VERSION);
    cJSON_AddStringToObject(r, "description", "Hands-free voice conversation: speaks to the agent through the microphone");
    cJSON *hooks = cJSON_AddArrayToObject(r, "hooks");
    cJSON_AddItemToArray(hooks, cJSON_CreateString("context_enhance"));
    cJSON *tools = cJSON_AddArrayToObject(r, "tools");
    cJSON *tool = cJSON_CreateObject();
    cJSON_AddStringToObject(tool, "name", "listen_mode");
    cJSON_AddStringToObject(tool, "description", "Turn hands-free listening on or off. When on, the user talks instead of typing; each pause sends what they said.");
    cJSON *param = cJSON_CreateObject();
    cJSON_AddStringToObject(param, "name", "on");
    cJSON_AddStringToObject(param, "type", "boolean");
    cJSON_AddStringToObject(param, "description", "true to listen, false to stop");
    cJSON_AddBoolToObject(param, "required", 1);
    cJSON_AddItemToArray(cJSON_AddArrayToObject(tool, "parameters"), param);
    cJSON_AddItemToArray(tools, tool);
    cJSON *cmds = cJSON_AddArrayToObject(r, "commands");
    cJSON *cmd = cJSON_CreateObject();
    cJSON_AddStringToObject(cmd, "name", "listen");
    cJSON_AddStringToObject(cmd, "description", "Toggle hands-free voice conversation");
    cJSON_AddItemToArray(cmds, cmd);
    return r;
}

static void handle_command(cJSON *result) {
    char err[600];
    if (is_listening()) {
        listen_stop();
        cJSON_AddStringToObject(result, "output", "");
        cJSON_AddStringToObject(result, "notice", "Listening off.");
    } else if (listen_start(err, sizeof(err)) != 0) {
        cJSON_AddStringToObject(result, "error", err);
    } else {
        cJSON_AddStringToObject(result, "output", "");
        cJSON_AddStringToObject(result, "notice", LISTENING_NOTICE);
    }
}

static void handle_tool(cJSON *params, cJSON *result) {
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(params, "name"));
    cJSON *on = cJSON_GetObjectItem(cJSON_GetObjectItem(params, "arguments"), "on");
    char text[600] = "";
    int ok = 0;
    if (!name || strcmp(name, "listen_mode") != 0) {
        snprintf(text, sizeof(text), "unknown tool");
    } else if (!cJSON_IsBool(on)) {
        snprintf(text, sizeof(text), "on must be true or false");
    } else {
        if (cJSON_IsTrue(on)) ok = listen_start(text, sizeof(text)) == 0;
        else listen_stop(), ok = 1;
        if (ok) snprintf(text, sizeof(text), "{\"listen_mode\":\"%s\"}", cJSON_IsTrue(on) ? "on" : "off");
    }
    cJSON_AddBoolToObject(result, "success", ok);
    cJSON_AddStringToObject(result, "result", text);
}

static void handle_context_enhance(cJSON *params, cJSON *result) {
    const char *base = cJSON_GetStringValue(cJSON_GetObjectItem(params, "dynamic_context"));
    if (!base) base = "";
    const char *line = is_listening() ? LISTEN_ON_LINE : LISTEN_OFF_LINE;
    size_t len = strlen(base) + strlen(line) + 2;
    char *out = malloc(len);
    if (out) snprintf(out, len, "%s%s%s", base, *base ? "\n" : "", line);
    cJSON_AddStringToObject(result, "action", "continue");
    if (out) cJSON_AddStringToObject(result, "dynamic_context", out);
    free(out);
}

/* Reads one line from stdin with read(2); 0 at EOF. stdin is never read through stdio:
 * fork() takes the stdio locks, and fgets() holds stdin's while it blocks, so the capture
 * thread could not fork while the request loop waits for a line. */
static int read_request(char *buf, size_t cap) {
    static char pending[LINE_BUF_SIZE];
    static size_t have;
    for (;;) {
        char *nl = memchr(pending, '\n', have);
        if (nl || have == sizeof(pending)) {
            size_t n = nl ? (size_t)(nl - pending) + 1 : have;
            size_t copy = n < cap ? n : cap - 1;
            memcpy(buf, pending, copy);
            buf[copy] = '\0';
            memmove(pending, pending + n, have - n);
            have -= n;
            return 1;
        }
        ssize_t r = read(STDIN_FILENO, pending + have, sizeof(pending) - have);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        have += (size_t)r;
    }
}

int main(int argc, char **argv) {
    int recorder = argc == 3 && strcmp(argv[1], RECORD_ARG) == 0;
    pid_t owner = recorder ? (pid_t)atoi(argv[2]) : getpid();
    snprintf(wav_path, sizeof(wav_path), "%s/scaffold-voice-%d.wav", tmp_dir(), (int)owner);
    snprintf(err_path, sizeof(err_path), "%s/scaffold-voice-%d.err", tmp_dir(), (int)owner);
    if (recorder) {
        VoiceConfig c;
        load_config(&c);
        record_child(&c, owner);
    }
    signal(SIGPIPE, SIG_IGN);
    sweep_stale();

    char *line = malloc(LINE_BUF_SIZE);
    if (!line) return 1;
    int done = 0;
    while (!done && read_request(line, LINE_BUF_SIZE)) {
        pthread_mutex_lock(&fork_lock);
        cJSON *req = cJSON_Parse(line);
        if (!req) {
            pthread_mutex_unlock(&fork_lock);
            continue;
        }
        const char *method = cJSON_GetStringValue(cJSON_GetObjectItem(req, "method"));
        cJSON *id = cJSON_GetObjectItem(req, "id");
        if (!id) {
            if (method && strcmp(method, "notifications/interrupt") == 0) listen_stop();
            cJSON_Delete(req);
            pthread_mutex_unlock(&fork_lock);
            continue;
        }
        cJSON *params = cJSON_GetObjectItem(req, "params");
        cJSON *root = response(id);
        int autostart = 0;

        if (method && strcmp(method, "initialize") == 0 &&
            !(cJSON_GetNumberValue(cJSON_GetObjectItem(params, "protocol_version")) >= MIN_PROTOCOL_VERSION)) {
            cJSON *error = cJSON_AddObjectToObject(root, "error");
            cJSON_AddNumberToObject(error, "code", -32602);
            cJSON_AddStringToObject(error, "message", "needs a newer scaffold (plugin protocol 2); run scaffold --update");
        } else if (method && strcmp(method, "initialize") == 0) {
            const char *mode = cJSON_GetStringValue(cJSON_GetObjectItem(params, "mode"));
            VoiceConfig c;
            load_config(&c);
            autostart = c.listen && mode && strcmp(mode, "repl") == 0;
            cJSON_AddItemToObject(root, "result", manifest());
        } else if (method && strcmp(method, "command/execute") == 0) {
            const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(params, "name"));
            cJSON *result = cJSON_AddObjectToObject(root, "result");
            if (name && strcmp(name, "listen") == 0) {
                handle_command(result);
            } else {
                cJSON_AddStringToObject(result, "error", "unknown command");
            }
        } else if (method && strcmp(method, "tool/execute") == 0) {
            handle_tool(params, cJSON_AddObjectToObject(root, "result"));
        } else if (method && strcmp(method, "hook/context_enhance") == 0) {
            handle_context_enhance(params, cJSON_AddObjectToObject(root, "result"));
        } else if (method && strcmp(method, "shutdown") == 0) {
            listen_stop();
            cJSON_AddBoolToObject(cJSON_AddObjectToObject(root, "result"), "ok", 1);
            done = 1;
        } else {
            cJSON *e = cJSON_AddObjectToObject(root, "error");
            cJSON_AddNumberToObject(e, "code", -32601);
            cJSON_AddStringToObject(e, "message", "Unknown method");
        }
        send_json(root);
        if (autostart) {
            char err[600];
            if (listen_start(err, sizeof(err)) != 0) send_notification("notice", err);
        }
        cJSON_Delete(req);
        pthread_mutex_unlock(&fork_lock);
    }
    listen_stop();
    free(line);
    return 0;
}
