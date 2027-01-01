/*
 * pty — allocate a pty for a child, size it before it starts, resize it later.
 *
 * `tg serve` reads its cell geometry from its controlling terminal (/dev/tty),
 * so the plugin gives it a pty whose winsize carries the terminal's real pixel
 * size. The winsize is always set on the *slave* fd (macOS rejects it on the
 * master with ENOTTY); setsid()+TIOCSCTTY run only in the forked child, so the
 * plugin keeps its own controlling terminal.
 */
#ifndef PTY_H
#define PTY_H

#include <stddef.h>
#include <sys/types.h>

typedef struct {
    pid_t pid;
    int master; /* the pty master: kept open by the parent */
    int slave;  /* the pty slave: parent's handle for TIOCSWINSZ */
    int req_fd; /* write end of the child's stdin */
    int evt_fd; /* read end of the child's stdout */
} PtyProcess;

/* Set the pty's window size. Pixels may be 0 (unreported). 0 on success. */
int pty_set_winsize(int slave_fd, int cols, int rows, int cw, int ch);

/* Start `path` with `argv`, its stdin/stdout on pipes and the pty slave as its
 * controlling terminal, sized to cols/rows cells of cw×ch pixels. stderr goes
 * to `log_path` (appended), or /dev/null when that is NULL or unopenable.
 * Returns 0 on success and fills `out`; -1 on failure with `err` set. */
int pty_spawn(PtyProcess *out, const char *path, char *const argv[], int cols, int rows, int cw, int ch,
              const char *log_path, char *err, size_t errlen);

/* Close the child's stdin (tg serve exits 0 on EOF), wait briefly, then SIGKILL
 * and reap. Closes every fd in `p`; safe to call twice. */
void pty_terminate(PtyProcess *p);

#endif
