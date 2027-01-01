#include "process_spawn.h"
#include "interrupt.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Close every descriptor above stderr so the child does not inherit SQLite
 * connections, pipes or sockets from its parent. */
static void close_inherited_fds(void) {
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 0) max_fd = 1024;
    for (int fd = STDERR_FILENO + 1; fd < (int)max_fd; fd++) {
        close(fd);
    }
}

int process_spawn_devnull(char *args[], pid_t *out_pid) {
    if (args == NULL || args[0] == NULL || out_pid == NULL) return -1;

    pid_t pid = fork();
    if (pid < 0) return -1;

    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }

        close_inherited_fds();

        execv(args[0], args);
        _exit(127);
    }

    *out_pid = pid;
    return 0;
}

int process_spawn_capture(char *args[], char *buf, size_t buf_size) {
    if (args == NULL || args[0] == NULL || buf == NULL || buf_size == 0) return -1;
    buf[0] = '\0';

    int pipefd[2];
    if (pipe(pipefd) < 0) return -1;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }

    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);

        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }

        /* Close inherited FDs above stderr. */
        long max_fd = sysconf(_SC_OPEN_MAX);
        if (max_fd < 0) max_fd = 1024;
        for (int fd = STDERR_FILENO + 1; fd < (int)max_fd; fd++) {
            close(fd);
        }

        execvp(args[0], args);
        _exit(127);
    }

    close(pipefd[1]);

    size_t pos = 0;
    char tmp[1024];
    ssize_t n;
    while ((n = read(pipefd[0], tmp, sizeof(tmp))) > 0) {
        size_t copy = (size_t)n;
        if (pos + copy >= buf_size - 1) copy = buf_size - 1 - pos;
        if (copy == 0) break;
        memcpy(buf + pos, tmp, copy);
        pos += copy;
    }
    buf[pos] = '\0';
    close(pipefd[0]);

    int status;
    waitpid(pid, &status, 0);

    return (int)pos;
}

pid_t process_spawn_logged(char *const argv[], const char *log_path) {
    if (argv == NULL || argv[0] == NULL || log_path == NULL) return -1;

    /* Fail before forking if the log cannot be written, so the caller sees it. */
    int probe = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (probe < 0) return -1;
    close(probe);

    pid_t pid = fork();
    if (pid < 0) return -1;

    if (pid == 0) {
        /* Detach from the parent's session so the child survives it. */
        setsid();

        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }

        int log_fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (log_fd >= 0) {
            dup2(log_fd, STDOUT_FILENO);
            dup2(log_fd, STDERR_FILENO);
            close(log_fd);
        }

        close_inherited_fds();

        execv(argv[0], argv);
        _exit(127);
    }

    return pid;
}

static double monotonic_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* Keep the last cap bytes seen across calls in buf, whose length is *len. */
static void tail_append(char *buf, size_t cap, size_t *len, const char *data, size_t n) {
    if (cap == 0) return;
    if (n >= cap) {
        memcpy(buf, data + (n - cap), cap);
        *len = cap;
        return;
    }
    if (*len + n > cap) {
        size_t drop = *len + n - cap;
        memmove(buf, buf + drop, *len - drop);
        *len -= drop;
    }
    memcpy(buf + *len, data, n);
    *len += n;
}

/* Returns 0 once the write end is closed, 1 while it may still produce
 * output. Keeps the last cap bytes across calls in buf, whose length is
 * *len. */
static int drain_output(int fd, char *buf, size_t cap, size_t *len) {
    char chunk[4096];
    ssize_t n;
    while ((n = read(fd, chunk, sizeof(chunk))) > 0) {
        tail_append(buf, cap, len, chunk, (size_t)n);
    }
    return n == 0 ? 0 : 1;
}

extern char **environ;

/* The parent's environment without the embedded Python's variables, which
 * break any system Python a check runs. The strings stay owned by environ. */
static char **check_environment(void) {
    size_t n = 0;
    while (environ != NULL && environ[n] != NULL) n++;
    char **envp = calloc(n + 1, sizeof(char *));
    if (envp == NULL) return NULL;
    size_t kept = 0;
    for (size_t i = 0; i < n; i++) {
        if (strncmp(environ[i], "PYTHONHOME=", 11) == 0) continue;
        if (strncmp(environ[i], "PYTHONDONTWRITEBYTECODE=", 24) == 0) continue;
        envp[kept++] = environ[i];
    }
    return envp;
}

/* Runs in the forked child, which may share the parent's locks with other
 * threads, so it makes only async-signal-safe calls. Reports a chdir or exec
 * failure by writing errno to status_fd, which is close-on-exec and so
 * closes silently on success. */
static void exec_shell_child(const char *command, const char *cwd, char **envp,
                             int out_fd, int status_fd, long max_fd) {
    setpgid(0, 0);

    int devnull = open("/dev/null", O_RDONLY);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        close(devnull);
    }
    dup2(out_fd, STDOUT_FILENO);
    dup2(out_fd, STDERR_FILENO);
    for (int fd = STDERR_FILENO + 1; fd < (int)max_fd; fd++) {
        if (fd != status_fd) close(fd);
    }

    signal(SIGINT, SIG_DFL);
    signal(SIGPIPE, SIG_DFL);

    if (chdir(cwd) == 0) {
        char *argv[] = { "sh", "-c", (char *)command, NULL };
        execve("/bin/sh", argv, envp);
    }
    int err = errno;
    ssize_t ignored = write(status_fd, &err, sizeof(err));
    (void)ignored;
    _exit(127);
}

static int exit_code_from(int wstatus) {
    if (WIFEXITED(wstatus)) return WEXITSTATUS(wstatus);
    if (WIFSIGNALED(wstatus)) return 128 + WTERMSIG(wstatus);
    return PROCESS_CHECK_FAILED_TO_START;
}

/* Forks `/bin/sh -c command` in cwd through exec_shell_child() with
 * check_environment() and returns the read ends of the merged-output pipe
 * (*out_fd) and of the exec-handshake pipe (*status_fd). The child's process
 * group is set from both parent and child (setpgid(pid, pid) here, as well as
 * the child's own setpgid), so kill(-pid) never races the child and the group
 * id is the shell's pid. The handshake write end is close-on-exec and closed
 * in the parent; it is still open in the child until exec or its failure
 * write. Both read ends are returned blocking. Returns 0, or -1 on pipe or
 * fork failure (every fd closed, nothing forked, nothing to reap). */
static int spawn_shell(const char *command, const char *cwd, pid_t *pid,
                       int *out_fd, int *status_fd) {
    int out_pipe[2];
    int handshake_pipe[2];
    if (pipe(out_pipe) < 0) return -1;
    if (pipe(handshake_pipe) < 0) {
        close(out_pipe[0]);
        close(out_pipe[1]);
        return -1;
    }
    fcntl(handshake_pipe[1], F_SETFD, FD_CLOEXEC);

    char **envp = check_environment();
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 0) max_fd = 1024;

    pid_t child = envp ? fork() : -1;
    if (child < 0) {
        free(envp);
        close(out_pipe[0]);
        close(out_pipe[1]);
        close(handshake_pipe[0]);
        close(handshake_pipe[1]);
        return -1;
    }
    if (child == 0) {
        close(out_pipe[0]);
        close(handshake_pipe[0]);
        exec_shell_child(command, cwd, envp, out_pipe[1], handshake_pipe[1], max_fd);
    }
    free(envp);

    /* Set the group from both sides so a kill never races the child's setpgid. */
    setpgid(child, child);
    close(out_pipe[1]);
    close(handshake_pipe[1]);

    *pid = child;
    *out_fd = out_pipe[0];
    *status_fd = handshake_pipe[0];
    return 0;
}

static int run_shell(const char *command, const char *cwd, int timeout_sec,
                     int *exit_status, char *buf, size_t buf_size) {
    if (command == NULL || cwd == NULL || timeout_sec <= 0 ||
        exit_status == NULL || buf == NULL || buf_size == 0) {
        return -1;
    }
    buf[0] = '\0';
    *exit_status = PROCESS_CHECK_FAILED_TO_START;

    pid_t pid;
    int out_fd;
    int status_fd;
    if (spawn_shell(command, cwd, &pid, &out_fd, &status_fd) != 0) return 0;

    int child_errno = 0;
    ssize_t got = read(status_fd, &child_errno, sizeof(child_errno));
    close(status_fd);
    int failed_to_start = (got == (ssize_t)sizeof(child_errno));

    fcntl(out_fd, F_SETFL, fcntl(out_fd, F_GETFL) | O_NONBLOCK);

    size_t cap = buf_size - 1;
    size_t len = 0;
    double deadline = monotonic_seconds() + timeout_sec;
    int wstatus = 0;
    int outcome = 0;
    int exited = 0;
    int output_open = 1;

    while (!exited) {
        if (interrupt_pending()) { outcome = PROCESS_CHECK_INTERRUPTED; break; }
        if (monotonic_seconds() >= deadline) { outcome = PROCESS_CHECK_TIMED_OUT; break; }

        /* Once output is closed the shell is exiting: a negative fd makes
         * poll() a short sleep while waiting for it. */
        struct pollfd pfd = { .fd = output_open ? out_fd : -1, .events = POLLIN };
        if (poll(&pfd, 1, output_open ? 100 : 10) > 0) {
            output_open = drain_output(out_fd, buf, cap, &len);
        }
        int w = waitpid(pid, &wstatus, WNOHANG);
        if (w == pid) {
            exited = 1;
        } else if (w < 0 && errno != EINTR) {
            /* The exit status cannot be observed, so the check must not pass. */
            outcome = PROCESS_CHECK_FAILED_TO_START;
            break;
        }
    }

    /* The group outlives the reaped shell while any child it left is alive,
     * so the kill still reaches those children. */
    kill(-pid, SIGKILL);
    if (!exited && waitpid(pid, &wstatus, 0) != pid && outcome == 0) {
        outcome = PROCESS_CHECK_FAILED_TO_START;
    }
    drain_output(out_fd, buf, cap, &len);
    close(out_fd);
    buf[len] = '\0';

    if (failed_to_start) *exit_status = PROCESS_CHECK_FAILED_TO_START;
    else if (outcome != 0) *exit_status = outcome;
    else *exit_status = exit_code_from(wstatus);
    return 0;
}

int process_spawn_check(const char *command, const char *cwd, int timeout_sec,
                        int *exit_status, char *tail, size_t tail_size) {
    return run_shell(command, cwd, timeout_sec, exit_status, tail, tail_size);
}

/* Non-blocking shell job: process_shell_start() forks and returns, the
 * owner's loop reads out_fd and calls process_shell_poll(), which advances
 * the exec handshake, reaps the child and enforces the timeout. */
struct process_shell_job {
    pid_t pid;
    int out_fd;      /* -1 once closed */
    int status_fd;   /* -1 once the exec handshake resolved */
    double deadline; /* monotonic_seconds() value the job times out at */
    int started;     /* 0 undecided, 1 exec ok, 2 failed */
    int reaped;
    int wstatus;
    int finished;
    int exit_status;
};

int process_shell_start(process_shell_job_t **out, const char *command,
                        const char *cwd, int timeout_sec) {
    if (out == NULL) return -1;
    *out = NULL;
    if (command == NULL || cwd == NULL || timeout_sec <= 0) return -1;

    process_shell_job_t *job = calloc(1, sizeof(*job));
    if (job == NULL) return -1;
    if (spawn_shell(command, cwd, &job->pid, &job->out_fd, &job->status_fd) != 0) {
        free(job);
        return -1;
    }
    fcntl(job->out_fd, F_SETFL, fcntl(job->out_fd, F_GETFL) | O_NONBLOCK);
    fcntl(job->status_fd, F_SETFL, fcntl(job->status_fd, F_GETFL) | O_NONBLOCK);
    job->deadline = monotonic_seconds() + timeout_sec;
    *out = job;
    return 0;
}

int process_shell_out_fd(const process_shell_job_t *job) {
    return job != NULL ? job->out_fd : -1;
}

int process_shell_status_fd(const process_shell_job_t *job) {
    return job != NULL ? job->status_fd : -1;
}

pid_t process_shell_pid(const process_shell_job_t *job) {
    return job != NULL ? job->pid : -1;
}

void process_shell_out_eof(process_shell_job_t *job) {
    if (job == NULL || job->out_fd < 0) return;
    close(job->out_fd);
    job->out_fd = -1;
}

/* Closes the handshake pipe and marks the job settled with status st. */
static void shell_job_finish(process_shell_job_t *job, int st) {
    job->finished = 1;
    job->exit_status = st;
    if (job->status_fd >= 0) {
        close(job->status_fd);
        job->status_fd = -1;
    }
}

/* Reaps the child with a blocking waitpid(), retrying while a signal
 * interrupts the wait: an EINTR must not lose the status and leave the killed
 * child a zombie, because a finished job is never reaped again. */
static void shell_job_reap_blocking(process_shell_job_t *job) {
    if (job->reaped) return;
    int wstatus = 0;
    pid_t w;
    while ((w = waitpid(job->pid, &wstatus, 0)) < 0 && errno == EINTR) {}
    if (w == job->pid) {
        job->reaped = 1;
        job->wstatus = wstatus;
    }
}

/* The steps poll and cancel share: resolve the exec handshake, reap with
 * waitpid(WNOHANG), and once the child has settled kill the group and reap
 * a still-unreaped child. Returns 1 with *st set when the job finished. */
static int shell_job_settle(process_shell_job_t *job, int *st) {
    if (job->finished) {
        *st = job->exit_status;
        return 1;
    }

    if (job->started == 0) {
        int child_errno = 0;
        const ssize_t n = read(job->status_fd, &child_errno, sizeof(child_errno));
        if (n == (ssize_t)sizeof(child_errno)) {
            job->started = 2;
            close(job->status_fd);
            job->status_fd = -1;
        } else if (n == 0) {
            job->started = 1;
            close(job->status_fd);
            job->status_fd = -1;
        }
        /* EAGAIN: exec has not finished and the child is still alive. */
    }

    if (!job->reaped) {
        int wstatus = 0;
        const pid_t w = waitpid(job->pid, &wstatus, WNOHANG);
        if (w == job->pid) {
            job->reaped = 1;
            job->wstatus = wstatus;
        } else if (w < 0 && errno != EINTR) {
            /* The exit status cannot be observed: it never started right. */
            job->started = 2;
            job->reaped = 1;
        }
    }

    /* The handshake write end is closed once the child is gone, so a child
     * seen reaped while the handshake is still undecided has its verdict
     * waiting in the pipe: 0 bytes means the exec succeeded, 4 bytes the
     * child's errno. Reading it once more, never EAGAIN now, keeps a fast
     * successful command from being reported as a failed start. */
    if (job->reaped && job->started == 0 && job->status_fd >= 0) {
        int child_errno = 0;
        ssize_t n;
        do {
            n = read(job->status_fd, &child_errno, sizeof(child_errno));
        } while (n < 0 && errno == EINTR);
        job->started = (n == 0) ? 1 : 2;
        close(job->status_fd);
        job->status_fd = -1;
    }

    if (job->started != 2 && !job->reaped) return 0;

    /* The group outlives the reaped shell while any child it left is alive,
     * so the kill still reaches those children. */
    kill(-job->pid, SIGKILL);
    shell_job_reap_blocking(job);
    if (job->started == 2) {
        shell_job_finish(job, PROCESS_CHECK_FAILED_TO_START);
    } else {
        shell_job_finish(job, exit_code_from(job->wstatus));
    }
    *st = job->exit_status;
    return 1;
}

int process_shell_poll(process_shell_job_t *job, int *exit_status) {
    int local_status = 0;
    int *st = exit_status != NULL ? exit_status : &local_status;
    if (job == NULL) {
        *st = PROCESS_CHECK_FAILED_TO_START;
        return 1;
    }
    if (shell_job_settle(job, st)) return 1;

    if (monotonic_seconds() >= job->deadline) {
        kill(-job->pid, SIGKILL);
        shell_job_reap_blocking(job);
        shell_job_finish(job, PROCESS_CHECK_TIMED_OUT);
        *st = job->exit_status;
        return 1;
    }
    return 0;
}

int process_shell_cancel(process_shell_job_t *job, int *exit_status) {
    int local_status = 0;
    int *st = exit_status != NULL ? exit_status : &local_status;
    if (job == NULL) {
        *st = PROCESS_CHECK_FAILED_TO_START;
        return 1;
    }
    /* A child that already exited reports its real result instead. */
    if (shell_job_settle(job, st)) return 1;

    kill(-job->pid, SIGKILL);
    shell_job_reap_blocking(job);
    shell_job_finish(job, PROCESS_CHECK_INTERRUPTED);
    *st = job->exit_status;
    return 1;
}

void process_shell_destroy(process_shell_job_t *job) {
    if (job == NULL) return;
    if (!job->finished) {
        kill(-job->pid, SIGKILL);
        shell_job_reap_blocking(job);
    }
    if (job->out_fd >= 0) close(job->out_fd);
    if (job->status_fd >= 0) close(job->status_fd);
    free(job);
}
