#define _GNU_SOURCE 1
#include "pty.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <termios.h>
#include <unistd.h>

static void set_err(char *err, size_t errlen, const char *what) {
    if (err != NULL && errlen > 0) snprintf(err, errlen, "%s: %s", what, strerror(errno));
}

int pty_set_winsize(int slave_fd, int cols, int rows, int cw, int ch) {
    if (slave_fd < 0) return -1;
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
    if (cw < 0) cw = 0;
    if (ch < 0) ch = 0;
    const long xpix = (long)cols * cw;
    const long ypix = (long)rows * ch;
    struct winsize ws;
    memset(&ws, 0, sizeof(ws));
    ws.ws_col = (unsigned short)(cols > 65535 ? 65535 : cols);
    ws.ws_row = (unsigned short)(rows > 65535 ? 65535 : rows);
    ws.ws_xpixel = (unsigned short)(xpix > 65535 ? 65535 : xpix);
    ws.ws_ypixel = (unsigned short)(ypix > 65535 ? 65535 : ypix);
    return ioctl(slave_fd, TIOCSWINSZ, &ws) == 0 ? 0 : -1;
}

int pty_spawn(PtyProcess *out, const char *path, char *const argv[], int cols, int rows, int cw, int ch,
              const char *log_path, char *err, size_t errlen) {
    if (out == NULL || path == NULL || argv == NULL) return -1;
    out->pid = -1;
    out->master = out->slave = out->req_fd = out->evt_fd = -1;
    int req[2] = {-1, -1};
    int evt[2] = {-1, -1};
    if (pipe(req) != 0) {
        set_err(err, errlen, "pipe");
        return -1;
    }
    if (pipe(evt) != 0) {
        set_err(err, errlen, "pipe");
        close(req[0]);
        close(req[1]);
        return -1;
    }
    const int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0) {
        set_err(err, errlen, "posix_openpt");
        goto fail;
    }
    if (grantpt(master) != 0 || unlockpt(master) != 0) {
        set_err(err, errlen, "grantpt/unlockpt");
        close(master);
        goto fail;
    }
    /* ptsname() points into a static buffer: copy it before anything else. */
    char slave_path[256];
    const char *name = ptsname(master);
    if (name == NULL) {
        set_err(err, errlen, "ptsname");
        close(master);
        goto fail;
    }
    snprintf(slave_path, sizeof(slave_path), "%s", name);
    const int slave = open(slave_path, O_RDWR | O_NOCTTY);
    if (slave < 0) {
        set_err(err, errlen, "open pty slave");
        close(master);
        goto fail;
    }
    if (pty_set_winsize(slave, cols, rows, cw, ch) != 0) {
        set_err(err, errlen, "TIOCSWINSZ");
        close(slave);
        close(master);
        goto fail;
    }
    const pid_t pid = fork();
    if (pid < 0) {
        set_err(err, errlen, "fork");
        close(slave);
        close(master);
        goto fail;
    }
    if (pid == 0) {
        close(req[1]);
        close(evt[0]);
        close(master);
        /* setsid() returns the new session's pid in cosmopolitan, not 0. */
        if (setsid() < 0) _exit(120);
        if (ioctl(slave, TIOCSCTTY, 0) < 0) _exit(121);
        const int log_fd = log_path != NULL && log_path[0] != '\0'
                               ? open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644)
                               : -1;
        const int devnull = log_fd < 0 ? open("/dev/null", O_WRONLY) : -1;
        const int err_fd = log_fd >= 0 ? log_fd : devnull;
        if (err_fd >= 0) dup2(err_fd, 2);
        if (err_fd > 2) close(err_fd);
        if (devnull > 2) close(devnull);
        dup2(req[0], 0);
        dup2(evt[1], 1);
        if (req[0] > 2) close(req[0]);
        if (evt[1] > 2) close(evt[1]);
        /* Keep the slave open: tg serve opens /dev/tty for its cell geometry. */
        execv(path, argv);
        _exit(127);
    }
    close(req[0]);
    close(evt[1]);
    out->pid = pid;
    out->master = master;
    out->slave = slave;
    out->req_fd = req[1];
    out->evt_fd = evt[0];
    return 0;

fail:
    close(req[0]);
    close(req[1]);
    close(evt[0]);
    close(evt[1]);
    return -1;
}

void pty_terminate(PtyProcess *p) {
    if (p == NULL) return;
    if (p->req_fd >= 0) {
        close(p->req_fd); /* tg serve exits 0 when its stdin reaches EOF */
        p->req_fd = -1;
    }
    if (p->pid > 0) {
        int status = 0;
        int reaped = 0;
        for (int waited = 0; waited < 500; waited += 10) {
            if (waitpid(p->pid, &status, WNOHANG) == p->pid) {
                reaped = 1;
                break;
            }
            struct timespec ts = {.tv_sec = 0, .tv_nsec = 10 * 1000 * 1000};
            nanosleep(&ts, NULL);
        }
        if (!reaped) {
            /* The child called setsid(), so it leads its own process group:
             * the negative pid reaches any children tg serve spawned too. */
            if (kill(-p->pid, SIGKILL) != 0) kill(p->pid, SIGKILL);
            waitpid(p->pid, &status, 0);
        }
        p->pid = -1;
    }
    if (p->evt_fd >= 0) {
        close(p->evt_fd);
        p->evt_fd = -1;
    }
    if (p->master >= 0) {
        close(p->master);
        p->master = -1;
    }
    if (p->slave >= 0) {
        close(p->slave);
        p->slave = -1;
    }
}
