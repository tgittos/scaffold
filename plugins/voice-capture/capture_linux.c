#include "capture.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

static const char *const PARECORD[] = {
    "parecord", "--raw", "--format=s16le", "--rate=16000", "--channels=1", NULL
};
static const char *const PW_RECORD[] = {
    "pw-record", "--format=s16", "--rate=16000", "--channels=1", "-", NULL
};

static int find_on_path(const char *prog, char *out, size_t out_len) {
    const char *path = getenv("PATH");
    while (path && *path) {
        const char *end = strchr(path, ':');
        size_t len = end ? (size_t)(end - path) : strlen(path);
        if (len > 0 && (size_t)snprintf(out, out_len, "%.*s/%s", (int)len, path, prog) < out_len &&
            access(out, X_OK) == 0)
            return 1;
        path = end ? end + 1 : NULL;
    }
    return 0;
}

const char *const *capture_linux_recorder(char *path, size_t path_len) {
    if (find_on_path(PARECORD[0], path, path_len)) return PARECORD;
    if (find_on_path(PW_RECORD[0], path, path_len)) return PW_RECORD;
    return NULL;
}

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static pid_t spawn_recorder(const char *path, const char *const *argv, int out_fd) {
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, out_fd, STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    pid_t pid;
    int rc = posix_spawn(&pid, path, &fa, NULL, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    return rc == 0 ? pid : -1;
}

/* Reads raw s16le PCM from fd into the clip until the pause rule fires. */
static CaptureStatus read_pcm(Clip *clip, int fd, const char *name, char *err, size_t err_len) {
    unsigned char bytes[640 + 1];
    size_t have = 0;
    long start = now_ms();
    long deadline = start + clip->deadline_ms;
    for (;;) {
        if (clip_orphaned(clip)) return CAPTURE_ERROR;
        if (clip_no_speech_expired(clip, now_ms() - start)) return CAPTURE_SILENT;
        long left = deadline - now_ms();
        if (left <= 0) return clip_deadline_status(clip);
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int pr = poll(&p, 1, left < 100 ? (int)left : 100);
        if (pr < 0 && errno == EINTR) continue;
        if (pr < 0) return clip_deadline_status(clip);
        if (pr == 0) continue;
        ssize_t got = read(fd, bytes + have, 640 - have);
        if (got < 0 && errno == EINTR) continue;
        if (got <= 0) {
            snprintf(err, err_len, "%s stopped recording", name);
            return CAPTURE_ERROR;
        }
        have += (size_t)got;
        int16_t samples[320];
        size_t n = have / 2;
        memcpy(samples, bytes, n * 2);
        if (have % 2) bytes[0] = bytes[have - 1];
        have %= 2;
        VadStatus s = clip_feed(clip, samples, n);
        if (s == VAD_DONE) return CAPTURE_OK;
        if (s == VAD_SILENT) return CAPTURE_SILENT;
    }
}

CaptureStatus capture_linux_record(Clip *clip, char *err, size_t err_len) {
    char path[4096];
    const char *const *argv = capture_linux_recorder(path, sizeof(path));
    if (!argv) {
        snprintf(err, err_len, "%s", CAPTURE_MISSING_RECORDER);
        return CAPTURE_ERROR;
    }
    int p[2];
    if (pipe2(p, O_CLOEXEC) != 0) {
        snprintf(err, err_len, "pipe: %s", strerror(errno));
        return CAPTURE_ERROR;
    }
    pid_t pid = spawn_recorder(path, argv, p[1]);
    close(p[1]);
    if (pid < 0) {
        close(p[0]);
        snprintf(err, err_len, "could not start %s", argv[0]);
        return CAPTURE_ERROR;
    }
    CaptureStatus s = read_pcm(clip, p[0], argv[0], err, err_len);
    kill(pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    close(p[0]);
    return s;
}
