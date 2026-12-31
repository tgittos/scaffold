#ifndef PROCESS_SPAWN_H
#define PROCESS_SPAWN_H

#include <sys/types.h>

/**
 * Spawn a child process by fork/exec with stdout/stderr to /dev/null.
 *
 * @param args  NULL-terminated argument array (args[0] is the executable path)
 * @param out_pid  Output: child PID on success
 * @return 0 on success, -1 on failure
 */
int process_spawn_devnull(char *args[], pid_t *out_pid);

/**
 * Spawn a child process, capture its stdout into buf (NUL-terminated).
 * stderr is discarded. Waits for the child to exit.
 *
 * @param args      NULL-terminated argument array (args[0] is the executable:
 *                  an absolute path, or a bare command name resolved via PATH)
 * @param buf       Buffer to receive stdout
 * @param buf_size  Size of buf (including space for NUL terminator)
 * @return Bytes written to buf (>=0), or -1 on fork/exec failure.
 */
int process_spawn_capture(char *args[], char *buf, size_t buf_size);

/**
 * Spawn a detached child process with its output captured in a log file.
 *
 * The child gets its own session (setsid), reads stdin from /dev/null and has
 * stdout and stderr appended to log_path (created with mode 0600 if missing).
 *
 * @param argv  NULL-terminated argument array (argv[0] is the executable path)
 * @param log_path  File to append the child's stdout and stderr to
 * @return Child PID on success, -1 on failure (including an unwritable log)
 */
pid_t process_spawn_logged(char *const argv[], const char *log_path);

#define PROCESS_CHECK_TIMED_OUT        (-1)
#define PROCESS_CHECK_INTERRUPTED      (-2)
#define PROCESS_CHECK_FAILED_TO_START  (-3)

/**
 * Run `/bin/sh -c command` in cwd and wait for it, for a goal check.
 *
 * The child runs in its own process group with stdin from /dev/null and
 * without PYTHONHOME or PYTHONDONTWRITEBYTECODE, which scaffold sets for its
 * embedded Python. When the shell exits, times out, or interrupt_pending()
 * becomes true, the whole group is killed with SIGKILL, so processes the
 * command left running do not outlive it.
 *
 * @param exit_status  Output: the shell's exit code (128 + signal number when
 *                     a signal killed it), or PROCESS_CHECK_TIMED_OUT,
 *                     PROCESS_CHECK_INTERRUPTED or PROCESS_CHECK_FAILED_TO_START
 * @param tail         Output: NUL-terminated last tail_size - 1 bytes of the
 *                     combined stdout and stderr
 * @return 0 when exit_status was set, -1 on invalid arguments
 */
int process_spawn_check(const char *command, const char *cwd, int timeout_sec,
                        int *exit_status, char *tail, size_t tail_size);

typedef struct process_shell_job process_shell_job_t;

/**
 * Start `/bin/sh -c command` in cwd as a non-blocking job.
 *
 * The child has the same setup as process_spawn_check: its own process
 * group (whose id is the shell's pid), stdin from /dev/null, and no
 * PYTHONHOME or PYTHONDONTWRITEBYTECODE. Output (merged stdout and stderr)
 * arrives on the job's output pipe and is read as it is produced; the job is
 * advanced by process_shell_poll(), which the caller calls from its own
 * event loop. Only one thread (the owner) may use the job.
 *
 * @param out          Output: the new job on success, NULL on failure
 * @param command      Shell command line
 * @param cwd          Directory the command runs in
 * @param timeout_sec  Seconds before the job is killed and reports
 *                     PROCESS_CHECK_TIMED_OUT, must be positive
 * @return 0 on success; -1 on invalid arguments, malloc, pipe or fork
 *         failure (nothing to reap, nothing left open)
 */
int process_shell_start(process_shell_job_t **out, const char *command,
                        const char *cwd, int timeout_sec);

/** The job's output read end, or -1 once it was closed. Non-blocking. */
int process_shell_out_fd(const process_shell_job_t *job);

/** The exec-handshake read end, or -1 once the handshake resolved.
 * Non-blocking. */
int process_shell_status_fd(const process_shell_job_t *job);

/** The shell's pid, which is also its process group id. */
pid_t process_shell_pid(const process_shell_job_t *job);

/** The caller saw read() return 0 on the output fd: close it. */
void process_shell_out_eof(process_shell_job_t *job);

/**
 * Advance a job: resolve the exec handshake, reap the shell when it exits,
 * and enforce the timeout. Safe to call at any time, as often as wanted.
 *
 * Each call reads the handshake pipe non-blocking while the handshake is
 * unresolved (4 bytes = failed to start, EOF = exec succeeded, EAGAIN =
 * wait), reaps with waitpid(WNOHANG), kills the group with SIGKILL as soon
 * as the child is observed reaped (children it left outlive the shell, as
 * with process_spawn_check), and kills the group and reaps when the
 * monotonic deadline has passed. A child observed reaped while the
 * handshake is still unresolved has its verdict read once more: the child
 * closed the write end by then, so EOF means the exec succeeded and 4 bytes
 * mean it failed. Reaps that block retry while waitpid() is interrupted.
 *
 * @param job          The job
 * @param exit_status  Output: set when the return value is 1
 * @return 0 while the job is still running; 1 once it finished, with
 *         *exit_status set to the shell's exit code (128 + signal number
 *         when a signal killed it), PROCESS_CHECK_TIMED_OUT or
 *         PROCESS_CHECK_FAILED_TO_START. Once finished, further calls keep
 *         returning 1 with the same status and never signal again.
 */
int process_shell_poll(process_shell_job_t *job, int *exit_status);

/**
 * Cancel a job (Ctrl+C). A job whose child already exited reports its real
 * result, exactly as process_shell_poll would; otherwise the group is
 * killed, the child reaped, and *exit_status is PROCESS_CHECK_INTERRUPTED.
 * Output already written stays readable on the output fd until
 * process_shell_out_eof() or process_shell_destroy().
 *
 * @param job          The job
 * @param exit_status  Output: set when the return value is 1
 * @return 1 always, with *exit_status set
 */
int process_shell_cancel(process_shell_job_t *job, int *exit_status);

/**
 * Free a job. A job that has not finished has its process group killed
 * with SIGKILL and its child reaped; the fds are closed. A job that
 * already finished was signalled when it settled, so it is not signalled
 * again. NULL is a no-op.
 */
void process_shell_destroy(process_shell_job_t *job);

#endif /* PROCESS_SPAWN_H */
