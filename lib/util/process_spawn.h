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

/**
 * Run `/bin/sh -c command` in cwd and wait for it, keeping the head of
 * its combined stdout and stderr in buf.
 *
 * Like process_spawn_check, the child runs in its own process group with
 * stdin from /dev/null and without PYTHONHOME or PYTHONDONTWRITEBYTECODE,
 * and the whole group is killed with SIGKILL on timeout or when
 * interrupt_pending() becomes true. Unlike process_spawn_check, which
 * keeps only the last tail_size bytes, this keeps the first buf_size - 1
 * bytes and discards the rest, setting *truncated (when non-NULL) to 1
 * if any output was discarded.
 *
 * @param exit_status  Output: the shell's exit code (128 + signal number when
 *                     a signal killed it), or PROCESS_CHECK_TIMED_OUT,
 *                     PROCESS_CHECK_INTERRUPTED or PROCESS_CHECK_FAILED_TO_START
 * @param buf          Output: NUL-terminated head of the combined output
 * @param buf_size     Size of buf (including space for NUL terminator)
 * @param truncated    Output (optional): 1 when output was discarded, else 0
 * @return 0 when exit_status was set, -1 on invalid arguments
 */
int process_spawn_shell_capture(const char *command, const char *cwd, int timeout_sec,
                                int *exit_status, char *buf, size_t buf_size, int *truncated);

#endif /* PROCESS_SPAWN_H */
