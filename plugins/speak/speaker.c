#include "speaker.h"
#include "../../lib/network/embedded_cacert.h"
#include <cosmo.h>
#include <curl/curl.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define POLL_MS 50
#define DIR_PREFIX "scaffold-speak-"

extern char **environ;

void speaker_init(Speaker *s) {
    s->pid = 0;
    s->death_fd = -1;
}

static int remove_cb(const char *path, const struct stat *st, int flag, struct FTW *ftw) {
    (void)st; (void)flag; (void)ftw;
    remove(path);
    return 0;
}

static void remove_tree(const char *path) {
    nftw(path, remove_cb, 8, FTW_DEPTH | FTW_PHYS);
}

static void finish(Speaker *s, const char *dir) {
    if (s->death_fd >= 0) close(s->death_fd);
    remove_tree(dir);
    speaker_init(s);
}

/* ---- child ---- */

typedef struct {
    int death_fd;
    pid_t player;
    const char *player_name;
    const char *dir;
    const char *log_path;
} Child;

/* Nothing is ever written to the death pipe, so readable means EOF. */
static int death_eof(int fd, int timeout_ms) {
    struct pollfd p = {.fd = fd, .events = POLLIN};
    char ch;
    return poll(&p, 1, timeout_ms) > 0 && read(fd, &ch, 1) <= 0;
}

static void die_with_group(void) {
    signal(SIGTERM, SIG_IGN);
    kill(0, SIGTERM);
    _exit(1);
}

static void mkdir_parents(const char *path) {
    char buf[PATH_MAX];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *p = buf + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        mkdir(buf, 0755);
        *p = '/';
    }
}

static void write_text(const char *path, int flags, const char *text) {
    int fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC | flags, 0600);
    if (fd < 0) return;
    (void)!write(fd, text, strlen(text));
    close(fd);
}

/* Waits for the current player, watching the death pipe. Its exit code (128 + signal when killed), 0 when none. */
static int wait_player(Child *ch) {
    int status = 0;
    while (ch->player > 0) {
        if (death_eof(ch->death_fd, POLL_MS)) die_with_group();
        pid_t r = waitpid(ch->player, &status, WNOHANG);
        if (r == ch->player) {
            ch->player = 0;
            return WIFEXITED(status) ? WEXITSTATUS(status) : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 0;
        }
        if (r < 0 && errno != EINTR) ch->player = 0;
    }
    return 0;
}

void speaker_log(const char *log_path, const char *msg) {
    char line[1100], stamp[32] = "";
    time_t now = time(NULL);
    struct tm tm;
    if (localtime_r(&now, &tm)) strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm);
    snprintf(line, sizeof(line), "%s %s\n", stamp, msg);
    mkdir_parents(log_path);
    write_text(log_path, O_APPEND, line);
}

static void fail(Child *ch, const char *reason) {
    wait_player(ch);
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/error", ch->dir);
    write_text(path, O_TRUNC, reason);
    speaker_log(ch->log_path, reason);
    _exit(1);
}

static void player_err_path(const Child *ch, char *path, size_t len) {
    snprintf(path, len, "%s/player.err", ch->dir);
}

/* Fails with the player's name, its exit code and the first line of its stderr. */
static void check_player_exit(Child *ch, int code) {
    if (code == 0) return;
    char path[PATH_MAX], first[256] = "";
    player_err_path(ch, path, sizeof(path));
    FILE *f = fopen(path, "re");
    if (f) {
        if (fgets(first, sizeof(first), f)) first[strcspn(first, "\r\n")] = '\0';
        fclose(f);
    }
    char reason[512];
    snprintf(reason, sizeof(reason), "%s failed: exit %d%s%s", ch->player_name, code, first[0] ? ": " : "", first);
    fail(ch, reason);
}

static const char *find_player(void) {
    if (IsXnu()) return "afplay";
    char buf[PATH_MAX];
    if (commandv("paplay", buf, sizeof(buf))) return "paplay";
    if (commandv("pw-play", buf, sizeof(buf))) return "pw-play";
    return NULL;
}

/* curl_easy_perform that ends the group as soon as the death pipe closes; a
 * progress callback only runs about once a second while the server is silent. */
static CURLcode perform(CURL *h, int death_fd) {
    CURLM *m = curl_multi_init();
    if (!m) return CURLE_OUT_OF_MEMORY;
    curl_multi_add_handle(m, h);
    int running = 1;
    while (running) {
        curl_multi_perform(m, &running);
        if (!running) break;
        struct curl_waitfd wfd = {.fd = death_fd, .events = CURL_WAIT_POLLIN};
        curl_multi_poll(m, &wfd, 1, 1000, NULL);
        if (death_eof(death_fd, 0)) die_with_group();
    }
    int left;
    CURLMsg *msg = curl_multi_info_read(m, &left);
    CURLcode rc = msg ? msg->data.result : CURLE_RECV_ERROR;
    curl_multi_remove_handle(m, h);
    curl_multi_cleanup(m);
    return rc;
}

/* POSTs text to the endpoint into out. Fills reason on failure. */
static void post(Child *ch, const SpeakConfig *c, const char *body, FILE *out, char *reason, size_t len) {
    CURL *h = curl_easy_init();
    if (!h) {
        snprintf(reason, len, "%s", curl_easy_strerror(CURLE_FAILED_INIT));
        return;
    }
    struct curl_slist *headers = curl_slist_append(NULL, "Content-Type: application/json");
    char auth[sizeof(c->api_key) + 32];
    if (c->api_key[0]) {
        snprintf(auth, sizeof(auth), "Authorization: Bearer %s", c->api_key);
        headers = curl_slist_append(headers, auth);
    }
    struct curl_blob ca = {
        .data = (void *)embedded_cacert_data, .len = embedded_cacert_size, .flags = CURL_BLOB_NOCOPY};
    curl_easy_setopt(h, CURLOPT_URL, c->endpoint);
    curl_easy_setopt(h, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(h, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(h, CURLOPT_WRITEDATA, out);
    curl_easy_setopt(h, CURLOPT_TIMEOUT, (long)c->max_time);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(h, CURLOPT_CAINFO_BLOB, &ca);
    CURLcode rc = perform(h, ch->death_fd);
    long status = 0;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(h);
    if (rc != CURLE_OK) {
        char shown[sizeof(c->endpoint)];
        speak_redact_endpoint(c->endpoint, shown, sizeof(shown));
        snprintf(reason, len, "%s (%s)", curl_easy_strerror(rc), shown);
    } else if (status < 200 || status > 299) {
        char head[201] = "";
        fflush(out);
        rewind(out);
        head[fread(head, 1, sizeof(head) - 1, out)] = '\0';
        for (char *p = head; *p; p++)
            if (*p == '\n' || *p == '\r') *p = ' ';
        snprintf(reason, len, "HTTP %ld: %s", status, head);
    }
}

static void synthesize(Child *ch, const SpeakConfig *c, const char *text, const char *wav) {
    char reason[1024] = "";
    char *body = speak_request_body(c, text);
    FILE *out = fopen(wav, "w+be");
    if (!out) snprintf(reason, sizeof(reason), "%s", strerror(errno));
    else if (!body) snprintf(reason, sizeof(reason), "out of memory");
    else post(ch, c, body, out, reason, sizeof(reason));
    if (out) fclose(out);
    free(body);
    if (reason[0]) fail(ch, reason);
}

static void play(Child *ch, const char *wav) {
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    sigset_t defaults;
    int null = open("/dev/null", O_RDWR | O_CLOEXEC);
    char *argv[] = {(char *)ch->player_name, (char *)wav, NULL};
    char err_path[PATH_MAX];
    player_err_path(ch, err_path, sizeof(err_path));
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGTERM);
    sigaddset(&defaults, SIGPIPE);
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, null, 0);
    posix_spawn_file_actions_adddup2(&fa, null, 1);
    posix_spawn_file_actions_addopen(&fa, 2, err_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    int rc = posix_spawnp(&ch->player, ch->player_name, &fa, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    if (null >= 0) close(null);
    if (rc != 0) {
        ch->player = 0;
        char reason[256];
        snprintf(reason, sizeof(reason), "%s failed: %s", ch->player_name, strerror(rc));
        fail(ch, reason);
    }
}

/* Moves the death pipe to fd 3 and closes every fd above it, so the player inherits only 0-2. */
static int close_inherited_fds(int death_fd) {
    if (death_fd != 3) {
        if (dup2(death_fd, 3) != 3) _exit(1);
        fcntl(3, F_SETFD, FD_CLOEXEC);
    }
    if (close_range(4, ~0U, 0) != 0) {
        long max = sysconf(_SC_OPEN_MAX);
        for (long fd = 4; fd < max; fd++) close((int)fd);
    }
    return 3;
}

_Noreturn static void child_main(const SpeakConfig *c, char *const *chunks, int count, const char *dir,
                                 const char *log_path, int death_fd) {
    signal(SIGTERM, SIG_DFL);
    signal(SIGPIPE, SIG_DFL);
    int null = open("/dev/null", O_RDWR);
    if (null >= 0) {
        dup2(null, 0);
        dup2(null, 1);
        if (null > 1) close(null);
    }
    death_fd = close_inherited_fds(death_fd);
    setpgid(0, 0);
    sigset_t term;
    sigemptyset(&term);
    sigaddset(&term, SIGTERM);
    sigprocmask(SIG_UNBLOCK, &term, NULL);

    Child ch = {.death_fd = death_fd, .player = 0, .player_name = find_player(), .dir = dir, .log_path = log_path};
    if (!ch.player_name) fail(&ch, "no audio player found");
    for (int i = 0; i < count; i++) {
        char file[PATH_MAX];
        snprintf(file, sizeof(file), "%s/chunk-%d.%s", dir, i, speak_chunk_ext(c));
        synthesize(&ch, c, chunks[i], file);
        check_player_exit(&ch, wait_player(&ch));
        play(&ch, file);
    }
    check_player_exit(&ch, wait_player(&ch));
    _exit(0);
}

/* ---- parent ---- */

int speaker_start(Speaker *s, const SpeakConfig *c, char *const *chunks, int count, const char *dir,
                  const char *log_path) {
    speaker_stop(s, dir);
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) return -1;
    int death[2];
    if (pipe2(death, O_CLOEXEC) != 0) {
        int saved = errno;
        remove_tree(dir);
        errno = saved;
        return -1;
    }
    /* SIGTERM stays blocked until the child has reset it, so a stop right
     * after the fork never lands in a handler inherited from the caller. */
    sigset_t term, old;
    sigemptyset(&term);
    sigaddset(&term, SIGTERM);
    sigprocmask(SIG_BLOCK, &term, &old);
    pid_t pid = fork();
    if (pid == 0) {
        close(death[1]);
        child_main(c, chunks, count, dir, log_path, death[0]);
    }
    sigprocmask(SIG_SETMASK, &old, NULL);
    close(death[0]);
    if (pid < 0) {
        int saved = errno;
        close(death[1]);
        remove_tree(dir);
        errno = saved;
        return -1;
    }
    setpgid(pid, pid);
    s->pid = pid;
    s->death_fd = death[1];
    return 0;
}

void speaker_stop(Speaker *s, const char *dir) {
    if (s->pid <= 0) return;
    if (killpg(s->pid, SIGTERM) != 0) kill(s->pid, SIGKILL);
    while (waitpid(s->pid, NULL, 0) < 0 && errno == EINTR) {}
    finish(s, dir);
}

void speaker_reap(Speaker *s, const char *dir, char *err, size_t err_len) {
    if (err_len > 0) err[0] = '\0';
    if (s->pid <= 0) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/error", dir);
    FILE *f = fopen(path, "re");
    /* The error file is written just before the child exits, so waiting for it is bounded. */
    pid_t r;
    while ((r = waitpid(s->pid, NULL, f ? 0 : WNOHANG)) < 0 && errno == EINTR) {}
    if (r != s->pid && !(r < 0 && errno == ECHILD)) {
        if (f) fclose(f);
        return;
    }
    if (f) {
        size_t n = err_len > 0 ? fread(err, 1, err_len - 1, f) : 0;
        if (err_len > 0) err[n] = '\0';
        fclose(f);
    }
    finish(s, dir);
}

int speaker_say(const SpeakConfig *c, const char *text, int stdin_fd, int wake_fd, const char *dir,
                const char *log_path, char *err, size_t err_len) {
    char *chunks[] = {(char *)text};
    Speaker s;
    speaker_init(&s);
    if (speaker_start(&s, c, chunks, 1, dir, log_path) != 0) {
        snprintf(err, err_len, "%s", strerror(errno));
        return -1;
    }
    for (;;) {
        struct pollfd p[2] = {{.fd = stdin_fd, .events = POLLIN}, {.fd = wake_fd, .events = POLLIN}};
        if (poll(p, 2, POLL_MS) > 0) {
            speaker_stop(&s, dir);
            snprintf(err, err_len, "speech abandoned");
            return -2;
        }
        int status;
        pid_t r = waitpid(s.pid, &status, WNOHANG);
        if (r == 0 || (r < 0 && errno == EINTR)) continue;
        int ok = r == s.pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        if (!ok) {
            char path[PATH_MAX];
            snprintf(path, sizeof(path), "%s/error", dir);
            FILE *f = fopen(path, "re");
            size_t n = f && err_len > 0 ? fread(err, 1, err_len - 1, f) : 0;
            if (f) fclose(f);
            if (n > 0) err[n] = '\0';
            else if (r != s.pid) snprintf(err, err_len, "%s", strerror(errno));
            else if (WIFSIGNALED(status)) snprintf(err, err_len, "speaker exited: signal %d", WTERMSIG(status));
            else snprintf(err, err_len, "speaker exited: exit %d", WEXITSTATUS(status));
        }
        finish(&s, dir);
        return ok ? 0 : -1;
    }
}

int speaker_reachable(const SpeakConfig *c, char *err, size_t err_len) {
    CURL *h = curl_easy_init();
    if (!h) {
        snprintf(err, err_len, "%s", curl_easy_strerror(CURLE_FAILED_INIT));
        return -1;
    }
    struct curl_blob ca = {
        .data = (void *)embedded_cacert_data, .len = embedded_cacert_size, .flags = CURL_BLOB_NOCOPY};
    curl_easy_setopt(h, CURLOPT_URL, c->endpoint);
    curl_easy_setopt(h, CURLOPT_CONNECT_ONLY, 1L);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 2L);
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(h, CURLOPT_CAINFO_BLOB, &ca);
    CURLcode rc = curl_easy_perform(h);
    curl_easy_cleanup(h);
    if (rc == CURLE_OK) return 0;
    char shown[sizeof(c->endpoint)];
    speak_redact_endpoint(c->endpoint, shown, sizeof(shown));
    snprintf(err, err_len, "%s (%s)", curl_easy_strerror(rc), shown);
    return -1;
}

void speaker_sweep_stale(const char *tmpdir) {
    DIR *d = opendir(tmpdir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strncmp(e->d_name, DIR_PREFIX, strlen(DIR_PREFIX)) != 0) continue;
        char *end;
        long pid = strtol(e->d_name + strlen(DIR_PREFIX), &end, 10);
        if (*end != '\0' || pid <= 0) continue;
        if (kill((pid_t)pid, 0) == 0 || errno != ESRCH) continue;
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s", tmpdir, e->d_name);
        remove_tree(path);
    }
    closedir(d);
}
