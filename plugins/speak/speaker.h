#ifndef SPEAKER_H
#define SPEAKER_H

#include "speak.h"
#include <stddef.h>
#include <sys/types.h>

/* One speaker child. Idle: pid == 0, death_fd == -1. */
typedef struct {
    pid_t pid;
    int death_fd;
} Speaker;

void speaker_init(Speaker *s);

/* Stops any current child, then forks one that synthesizes and plays each chunk
 * in order, in its own process group. Files go in dir; a failure is appended to
 * log_path and written to <dir>/error. 0 when the fork succeeded, else -1 with errno set. */
int speaker_start(Speaker *s, const SpeakConfig *c, char *const *chunks, int count, const char *dir,
                  const char *log_path);

/* Kills the child's group, reaps the child and removes dir. No-op when idle. */
void speaker_stop(Speaker *s, const char *dir);

/* Non-blocking: once the child has exited, removes dir and marks s idle. err
 * receives the failure the child recorded, or "" when it recorded none. */
void speaker_reap(Speaker *s, const char *dir, char *err, size_t err_len);

/* Speaks text and waits for it. 0 when it played, -1 with err on failure (the
 * child's error, the setup errno, or how the child exited), -2
 * ("speech abandoned") when stdin_fd or wake_fd (-1 for none) turned readable
 * or hung up first; neither is read. Removes dir. */
int speaker_say(const SpeakConfig *c, const char *text, int stdin_fd, int wake_fd, const char *dir,
                const char *log_path, char *err, size_t err_len);

/* 0 when the endpoint accepts a connection within 2 s (no request is sent), else -1 with err. */
int speaker_reachable(const SpeakConfig *c, char *err, size_t err_len);

/* Appends "YYYY-MM-DD HH:MM:SS msg" (local time) to log_path, creating its directory. */
void speaker_log(const char *log_path, const char *msg);

/* Removes <tmpdir>/scaffold-speak-<pid> directories whose pid no longer exists. */
void speaker_sweep_stale(const char *tmpdir);

#endif
