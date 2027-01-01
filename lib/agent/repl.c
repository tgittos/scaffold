#define LOG_MODULE     LOG_MOD_AGENT
#define LOG_MODULE_STR "agent"
#include "../util/log.h"
#include "repl.h"
#include "recap.h"
#include "async_executor.h"
#include "message_queue.h"
#include "../util/app_home.h"
#include "../session/conversation_tracker.h"
#include "../util/interrupt.h"
#include "../ui/output_formatter.h"
#include "../ui/json_output.h"
#include "../ui/status_line.h"
#include "../ui/slash_commands.h"
#include "../ui/tui/app/ui.h"
#include "../tools/subagent_tool.h"
#include "../tools/background_task.h"
#include "../ipc/message_poller.h"
#include "../ipc/notification_formatter.h"
#include "../orchestrator/orchestrator.h"
#include "../orchestrator/goal_progress.h"
#include "../services/services.h"
#include "../ipc/pipe_notifier.h"
#include "../util/process_spawn.h"
#include "../util/config.h"
#include <cJSON.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/select.h>

/* The UI's line handler takes no user_data, so REPL state is module-level. */
static volatile int g_repl_running = 1;
static AgentSession* g_repl_session = NULL;
static bool g_json_mode = false;
static async_executor_t* g_executor = NULL;
static message_queue_t* g_pending_queue = NULL;
/* Lines the running turn takes in between tool rounds (session->steering_queue);
 * NULL without the terminal sink, where every line waits for the turn. */
static message_queue_t* g_steer_queue = NULL;
/* `!` / `!!` lines typed while a turn or a `!` job runs; started when the
 * turn or job ends, in order. */
static message_queue_t* g_shell_queue = NULL;

/* Bytes one bang_job_read() pass may take before the loop goes back to
 * select(), so a flooding command cannot starve keys, pumps and plugins. */
#define BANG_READ_BUDGET (64 * 1024)
/* Maximum length of a pending output line before it is emitted in chunks. */
#define BANG_LINE_MAX 1024

/* The one `!` / `!!` command the REPL is running, advanced by the select()
 * loop (bang_job_poll) rather than blocking the REPL thread. */
typedef struct {
    process_shell_job_t* proc;
    char* command;        /* strdup: the "$ cmd" line and the Ran message */
    int share;            /* 1 for `!`, 0 for `!!` */
    int cap;              /* tool_result_max_bytes, >= 1024 */
    int timeout_sec;      /* shell_max_timeout, >= 1 */
    char* buf;            /* cap+1, normalised head of output, NUL-terminated */
    size_t len;           /* bytes in buf; buf[len] == '\0' */
    int truncated;        /* 1 after overflow; notice already printed */
    int out_closed;       /* out_fd hit EOF and was closed */
    char line[BANG_LINE_MAX]; /* pending partial line */
    size_t line_len;
    int last_was_cr;      /* previous byte was '\r' (for \r\n split across reads) */
    time_t start_time;
} bang_job_t;
static bang_job_t* g_bang_job = NULL;
/* The job's process group (== shell pid), for the signal handlers; 0 when no
 * job runs. */
static volatile sig_atomic_t g_bang_job_pgid = 0;
/* Disposition carried across a chain of queued `!` jobs: the ASYNC_EVENT_* of
 * the turn that ended before the chain (0 when no turn ended), and whether a
 * shared `!` appended a message since. Non-zero only during a drain. */
static int g_drain_event = 0;
static int g_drain_shared = 0;

static int bang_job_active(void) { return g_bang_job != NULL; }

/* Whether the running executor turn was opened by the REPL with
 * ui_turn_start (a turn command opens and closes its own). */
static bool g_repl_owns_turn = false;
/* Partial line of non-terminal input (the plain sink reads stdin itself). */
static char* g_input_buf = NULL;
static size_t g_input_len = 0;

/* A Ctrl+C during a turn is only recorded here; the loop decides what it
 * cancels. */
static volatile sig_atomic_t g_turn_ctrl_c = 0;
static PipeNotifier g_ctrl_c_wake = {-1, -1};

static void repl_line_callback(char* line);
static void restore_queued_input(void);
static void repl_handle_executor_event(int event);
static void process_pending_notifications(AgentSession* session);
static void repl_drain_queued(void);
static int repl_start_bang_line(char* line);

/* Live = this project's goals that still have a supervisor beating a
 * heartbeat; printed on quit so the user knows background work continues. */
static void repl_print_quit_warning(AgentSession* session) {
    if (session == NULL || session->services == NULL) return;
    goal_store_t* gs = services_get_goal_store(session->services);
    if (gs == NULL) return;

    size_t count = 0;
    Goal** goals = goal_store_list_by_project(gs, goal_project_key(), &count);
    if (goals == NULL) return;

    time_t now = time(NULL);
    const char* names[64];
    size_t live_count = 0;
    for (size_t i = 0; i < count && live_count < 64; i++) {
        Goal* g = goals[i];
        bool running = (g->status == GOAL_STATUS_ACTIVE) ||
                       (g->status == GOAL_STATUS_PLANNING && g->supervisor_pid > 0);
        if (running && orchestrator_supervisor_alive(g, now)) {
            names[live_count++] = g->name;
        }
    }

    if (live_count > 0) {
        char* warning = goal_progress_quit_warning(names, live_count);
        if (warning != NULL) {
            ui_notice(UI_WARN, "%s", warning);
            free(warning);
        }
    }

    goal_free_list(goals, count);
}

static void repl_update_agent_status(SubagentManager *mgr) {
    StatusAgentInfo infos[8];
    int n = 0;
    subagent_manager_lock(mgr);
    for (size_t i = 0; i < mgr->subagents.count && n < 8; i++) {
        Subagent *sub = &mgr->subagents.data[i];
        if (sub->status == SUBAGENT_STATUS_RUNNING) {
            infos[n].id = sub->id;
            infos[n].task = sub->task;
            infos[n].start_time = sub->start_time;
            infos[n].shell = false;
            n++;
        }
    }
    subagent_manager_unlock(mgr);
    char labels[8][64];
    time_t started[8];
    const int shells = background_tasks_snapshot(&labels[0][0], sizeof(labels[0]), started, 8 - n);
    for (int i = 0; i < shells; i++, n++) {
        infos[n] = (StatusAgentInfo){.id = NULL, .task = labels[i], .start_time = started[i], .shell = true};
    }
    if (g_bang_job != NULL && n < 8) {
        infos[n++] = (StatusAgentInfo){.id = NULL, .task = g_bang_job->command,
                                       .start_time = g_bang_job->start_time, .shell = true};
    }
    status_line_update_agents(n, infos);
}

static void show_follow_ups(const char* const* messages, size_t count, void* ctx) {
    (void)ctx;
    ui_queued(messages, (int)count);
}

static void show_steering(const char* const* messages, size_t count, void* ctx) {
    (void)ctx;
    ui_queued_steering(messages, (int)count);
}

static int start_user_turn(const char* line) {
    ui_turn_start(UI_TURN_USER, line);
    g_repl_owns_turn = true;
    return async_executor_start(g_executor, line);
}

static void start_continue_turn(void) {
    if (bang_job_active()) return;
    if (g_executor == NULL || async_executor_is_running(g_executor)) return;
    ui_turn_start(UI_TURN_CONTINUE, NULL);
    g_repl_owns_turn = true;
    if (async_executor_continue(g_executor) != 0) {
        g_repl_owns_turn = false;
        ui_turn_end(0, 0, 0, "Failed to continue session");
    }
}

/* Takes ownership of line. A turn command opens and closes its own turn. */
static void start_command_turn(char* line) {
    g_repl_owns_turn = false;
    async_executor_run(g_executor, slash_command_run_turn, line, free);
}

static void repl_quit(void) {
    repl_print_quit_warning(g_repl_session);
    g_repl_running = 0;
}

static void repl_on_eof(void) { repl_line_callback(NULL); }

/* Takes ownership of line: a message for the model. */
static void submit_message(char* line) {
    /* A turn is already running in the background: the line enters it before
     * its next model request, or waits for it to end without a steering queue. */
    if (g_executor != NULL && async_executor_is_running(g_executor)) {
        message_queue_push(g_steer_queue != NULL ? g_steer_queue : g_pending_queue, line);
        free(line);
        return;
    }
    /* A `!` job is running: the line waits until it finishes. */
    if (bang_job_active()) {
        message_queue_push(g_pending_queue, line);
        free(line);
        return;
    }

    if (g_executor == NULL || start_user_turn(line) != 0) {
        /* No executor available (creation failed at startup): fall back to
         * the synchronous path rather than silently dropping the message. */
        if (g_executor == NULL) ui_turn_start(UI_TURN_USER, line);
        int result = session_process_message(g_repl_session, line);
        ui_turn_end(result == 0, result == -2, result == SESSION_CONTEXT_FULL,
                    result == SESSION_CONTEXT_FULL ? "Context window full. Try /compact or start a new session."
                    : result != 0 && result != -2 ? "Failed to process message" : NULL);
        g_repl_owns_turn = false;
    }

    free(line);
}

/* Text a plugin submitted: a typed line that is never a command. */
static void submit_plugin_inputs(PluginManager* plugins) {
    char* text;
    while (g_repl_running && (text = plugin_manager_take_input(plugins)) != NULL) {
        submit_message(text);
    }
}

/* Returns a pointer into line at the command text, or NULL when line is not
 * a `!` / `!!` line. Sets *share to 1 for `!` and 0 for `!!`. The pointer
 * may land on the terminating NUL for a bare `!` or `!!`. */
static const char* parse_bang_line(const char* line, int* share) {
    while (*line == ' ' || *line == '\t') line++;
    if (line[0] != '!') return NULL;
    *share = (line[1] != '!');
    line += *share ? 1 : 2;
    while (*line == ' ' || *line == '\t') line++;
    return line;
}

/* Appends up to n bytes of output to the job's head buffer and prints them:
 * end_line means the bytes are a complete line (a normalised terminator
 * follows them); otherwise they are a chunk of a long line and are flushed
 * so the UI's partial-line buffer cannot grow without bound. Bytes that do
 * not fit the cap are dropped and set truncated, printing the truncation
 * notice once. Nothing is inserted that the child did not write, except the
 * newline of a normalised line ending. */
static void bang_job_emit(bang_job_t* j, const char* text, size_t n, int end_line) {
    const size_t room = (size_t)j->cap - j->len;
    const size_t k = n < room ? n : room;
    const int overflowed = k < n;
    if (k > 0) {
        memcpy(j->buf + j->len, text, k);
        j->len += k;
        j->buf[j->len] = '\0';
    }
    if (j->truncated) return;
    if (k > 0) ui_printf(UI_OUT, "%.*s", (int)k, text);
    if (end_line) ui_printf(UI_OUT, "\n");
    if (overflowed) {
        ui_printf(UI_OUT, "\n[... output truncated at %d bytes]\n", j->cap);
        j->truncated = 1;
    }
    if (!end_line || overflowed) ui_print_flush(UI_OUT);
}

/* Normalises \r\n, bare \r and \n to one line ending each, so progress-bar
 * output does not overwrite the transcript line. A line longer than the
 * pending-line buffer is emitted in chunks without an inserted newline. */
static void bang_job_feed(bang_job_t* j, const char* data, size_t n) {
    for (size_t i = 0; i < n; i++) {
        const char c = data[i];
        if (c == '\n' && j->last_was_cr) {
            j->last_was_cr = 0;
            continue;
        }
        j->last_was_cr = (c == '\r');
        if (c == '\r' || c == '\n') {
            bang_job_emit(j, j->line, j->line_len, 1);
            j->line_len = 0;
            continue;
        }
        j->line[j->line_len++] = c;
        if (j->line_len == sizeof(j->line)) {
            bang_job_emit(j, j->line, j->line_len, 0);
            j->line_len = 0;
        }
    }
}

/* Reads the job's output pipe without blocking. max_bytes > 0 stops after
 * that many bytes so one pass cannot be starved by a flooding command;
 * max_bytes == 0 drains until EAGAIN or EOF. Output is always read, even
 * after truncation, so the child never blocks on a full pipe. */
static void bang_job_read(bang_job_t* j, size_t max_bytes) {
    if (j->out_closed) return;
    char chunk[4096];
    size_t total = 0;
    for (;;) {
        if (max_bytes > 0 && total >= max_bytes) return;
        const ssize_t n = read(process_shell_out_fd(j->proc), chunk, sizeof(chunk));
        if (n > 0) {
            bang_job_feed(j, chunk, (size_t)n);
            total += (size_t)n;
            continue;
        }
        if (n == 0) {
            process_shell_out_eof(j->proc);
            j->out_closed = 1;
            return;
        }
        if (errno == EINTR) continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK) return;
        /* A read error is treated as EOF so a broken pipe cannot spin. */
        process_shell_out_eof(j->proc);
        j->out_closed = 1;
        return;
    }
}

/* Allocates the job and starts the command. Returns 1 when the job runs,
 * else 0 after printing the failure. */
static int bang_job_start(const char* command, int share, const char* cwd) {
    int cap = config_get_int("tool_result_max_bytes", 32768);
    if (cap < 1024) cap = 1024;
    int timeout = config_get_int("shell_max_timeout", 300);
    if (timeout < 1) timeout = 1;

    bang_job_t* j = calloc(1, sizeof(*j));
    if (j != NULL) {
        j->command = strdup(command);
        j->buf = malloc((size_t)cap + 1);
    }
    if (j == NULL || j->command == NULL || j->buf == NULL) {
        if (j != NULL) {
            free(j->command);
            free(j->buf);
            free(j);
        }
        ui_notice(UI_WARN, "Out of memory running shell command");
        return 0;
    }
    j->buf[0] = '\0';
    j->share = share;
    j->cap = cap;
    j->timeout_sec = timeout;
    j->start_time = time(NULL);

    if (process_shell_start(&j->proc, command, cwd, timeout) != 0) {
        ui_printf(UI_OUT, "$ %s\n", command);
        ui_printf(UI_OUT, "\n[failed to start]\n");
        ui_print_flush(UI_OUT);
        free(j->command);
        free(j->buf);
        free(j);
        return 0;
    }
    /* Published before the transcript write, so a signal in between still
     * reaches the job's group instead of nothing at all. */
    g_bang_job = j;
    g_bang_job_pgid = process_shell_pid(j->proc);
    ui_printf(UI_OUT, "$ %s\n", command);
    ui_print_flush(UI_OUT);
    return 1;
}

/* Takes ownership of line. Parses a `!` / `!!` line and starts its job.
 * Returns 1 when a job started, 0 when the line was consumed without
 * starting one (usage, getcwd, OOM or failed to start). */
static int repl_start_bang_line(char* line) {
    int share = 0;
    const char* command = parse_bang_line(line, &share);
    if (command == NULL || *command == '\0') {
        if (command != NULL) {
            ui_notice(UI_WARN, "Usage: !command (share output with the model) or !!command (local only)");
        }
        free(line);
        return 0;
    }
    char cwd[PATH_MAX];
    const int cwd_ok = getcwd(cwd, sizeof(cwd)) != NULL;
    if (!cwd_ok) {
        ui_notice(UI_WARN, "Cannot determine working directory; skipping shell command");
        free(line);
        return 0;
    }
    const int started = bang_job_start(command, share, cwd);
    free(line);
    return started;
}

/* Runs the next queued `!` line, or - when g_shell_queue is empty - the
 * non-shell steps that follow a finished turn or job, using g_drain_event /
 * g_drain_shared and resetting them. A line that starts no job (usage, getcwd,
 * OOM, failed to start) falls through to the next queued line. */
static void repl_drain_queued(void) {
    char* bang;
    while ((bang = message_queue_pop(g_shell_queue)) != NULL) {
        if (repl_start_bang_line(bang)) return; /* finish drains again */
    }
    const int event = g_drain_event;
    const int shared = g_drain_shared;
    g_drain_event = 0;
    g_drain_shared = 0;

    char* submit = slash_command_take_submit(event);
    if (submit != NULL) {
        submit_message(submit);
        return;
    }
    if (event == ASYNC_EVENT_INTERRUPTED && g_steer_queue != NULL) {
        restore_queued_input();
        if (shared) start_continue_turn();
        return;
    }
    char* steer = message_queue_take_all(g_steer_queue, "\n\n");
    if (steer != NULL) {
        submit_message(steer);
        return;
    }
    char* next;
    while ((next = message_queue_pop(g_pending_queue)) != NULL) {
        if (slash_command_is_turn(next) && g_executor != NULL) {
            start_command_turn(next);
            return;
        }
        if (!repl_should_forward_to_llm(next)) {
            slash_command_dispatch(next, g_repl_session);
            free(next);
            continue;
        }
        submit_message(next);
        if (g_executor != NULL) return; /* an async turn started */
        /* g_executor == NULL: submit_message ran the turn synchronously;
         * keep going with the next queued line instead of stranding it. */
    }
    if (shared) {
        start_continue_turn();
        return;
    }
    process_pending_notifications(g_repl_session);
}

/* Prints the job's result, records a shared result for the model, frees the
 * job and drains whatever was queued behind it. */
static void bang_job_finish(bang_job_t* j, int exit_status) {
    if (!j->out_closed) bang_job_read(j, 0);
    /* A Ctrl+C that stopped the command must not instantly stop the next one. */
    interrupt_clear();
    if (j->line_len > 0) {
        bang_job_emit(j, j->line, j->line_len, 1);
        j->line_len = 0;
    }
    /* The truncation notice was printed when the output overflowed. */
    if (exit_status == PROCESS_CHECK_TIMED_OUT) {
        ui_printf(UI_OUT, "\n[timed out after %ds]\n", j->timeout_sec);
    } else if (exit_status == PROCESS_CHECK_INTERRUPTED) {
        ui_printf(UI_OUT, "\n[interrupted]\n");
    } else if (exit_status == PROCESS_CHECK_FAILED_TO_START) {
        ui_printf(UI_OUT, "\n[failed to start]\n");
    } else if (exit_status != 0) {
        ui_printf(UI_OUT, "\n[exit %d]\n", exit_status);
    }
    ui_print_flush(UI_OUT);

    int shared = 0;
    if (j->share && exit_status != PROCESS_CHECK_TIMED_OUT &&
        exit_status != PROCESS_CHECK_INTERRUPTED &&
        exit_status != PROCESS_CHECK_FAILED_TO_START) {
        size_t text_size = strlen(j->command) + strlen(j->buf) + 256;
        char* text = malloc(text_size);
        if (text != NULL) {
            if (j->buf[0] == '\0') {
                snprintf(text, text_size, "Ran `%s`\n```\n(no output)\n```", j->command);
            } else {
                snprintf(text, text_size, "Ran `%s`\n```\n%s\n```", j->command, j->buf);
            }
            /* The transcript says the output was cut; the model must know
             * too, or a partial result reads as complete. */
            if (j->truncated) {
                size_t len = strlen(text);
                snprintf(text + len, text_size - len, "\n[... output truncated at %d bytes]", j->cap);
            }
            if (exit_status != 0) {
                size_t len = strlen(text);
                snprintf(text + len, text_size - len, "\nCommand exited with code %d", exit_status);
            }
            if (append_conversation_message(&g_repl_session->session_data.conversation, "user", text) == 0) {
                shared = 1;
            }
            free(text);
        }
    }
    if (shared) g_drain_shared = 1;

    /* Cleared before the drain, so bang_job_active() is false inside it. */
    process_shell_destroy(j->proc);
    g_bang_job = NULL;
    g_bang_job_pgid = 0;
    free(j->command);
    free(j->buf);
    free(j);

    repl_drain_queued();
}

/* One loop pass for the running job: read its output, then advance its
 * process bookkeeping. */
static void bang_job_poll(void) {
    bang_job_t* j = g_bang_job;
    if (j == NULL) return;
    bang_job_read(j, BANG_READ_BUDGET);
    int st = 0;
    if (process_shell_poll(j->proc, &st)) bang_job_finish(j, st);
    /* j is not touched here: bang_job_finish may have started the next job. */
}

/* Ctrl+C: cancel the job (finish prints whatever output was already written
 * and the real status when the child had already exited). */
static void bang_job_cancel(void) {
    bang_job_t* j = g_bang_job;
    if (j == NULL) return;
    int st = 0;
    process_shell_cancel(j->proc, &st);
    bang_job_finish(j, st);
}

/* Teardown: kill the job's group and free it without printing anything. */
static void bang_job_abort(void) {
    bang_job_t* j = g_bang_job;
    if (j == NULL) return;
    process_shell_destroy(j->proc);
    g_bang_job = NULL;
    g_bang_job_pgid = 0;
    free(j->command);
    free(j->buf);
    free(j);
}

static void repl_line_callback(char* line) {
    if (line == NULL) {
        repl_quit();
        return;
    }

    int bang_share = 0;
    if (parse_bang_line(line, &bang_share) != NULL) {
        if (bang_job_active() ||
            (g_executor != NULL && async_executor_is_running(g_executor))) {
            message_queue_push(g_shell_queue, line);
            free(line);
            return;
        }
        repl_start_bang_line(line);
        return;
    }

    if (strcmp(line, "quit") == 0 || strcmp(line, "exit") == 0) {
        ui_printf(UI_OUT, "Goodbye!\n");
        free(line);
        repl_quit();
        return;
    }

    if (strlen(line) == 0) {
        free(line);
        return;
    }

    /* A `!` job is running: every line typed meanwhile waits for it to
     * finish, commands included. */
    if (bang_job_active()) {
        message_queue_push(g_pending_queue, line);
        free(line);
        return;
    }

    if (!repl_should_forward_to_llm(line)) {
        /* Turn and plugin commands wait for a running turn, which may hold
         * the plugin's IPC lock. */
        if (g_executor != NULL && async_executor_is_running(g_executor) &&
            (slash_command_is_turn(line) || slash_command_is_plugin(line))) {
            message_queue_push(g_pending_queue, line);
            free(line);
            return;
        }
        if (slash_command_is_turn(line) && g_executor != NULL) {
            start_command_turn(line);
            return;
        }
        slash_command_dispatch(line, g_repl_session);
        free(line);
        return;
    }

    submit_message(line);
}

/* Drain and render any goal progress events published since the last poll.
 * In --json mode these go out as JSON system events (stdout stays JSON-only). */
static void repl_render_goal_progress(AgentSession* session, const char* channel) {
    if (session == NULL || channel == NULL) return;
    message_store_t* ms = services_get_message_store(session->services);
    if (ms == NULL) return;

    size_t count = 0;
    ChannelMessage** msgs = channel_receive(ms, channel, "repl", 20, &count);
    if (msgs == NULL) return;

    for (size_t i = 0; i < count; i++) {
        char* line = goal_progress_format(msgs[i]->content);
        if (line == NULL) continue;
        if (g_json_mode) {
            json_output_system("goal_progress", line);
        } else {
            ui_notice(UI_INFO, "%s", line);
        }
        free(line);
    }

    channel_message_free_list(msgs, count);
}

/* Lines from a non-terminal stdin; the terminal sink edits its own. */
static void read_plain_input(void) {
    char buf[4096];
    const ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
    if (n <= 0) {
        if (g_input_len > 0) {
            g_input_buf[g_input_len] = '\0';
            repl_line_callback(strdup(g_input_buf));
            g_input_len = 0;
        }
        repl_line_callback(NULL);
        return;
    }
    char* grown = realloc(g_input_buf, g_input_len + (size_t)n + 1);
    if (grown == NULL) return;
    g_input_buf = grown;
    memcpy(g_input_buf + g_input_len, buf, (size_t)n);
    g_input_len += (size_t)n;
    size_t start = 0;
    for (size_t i = 0; i < g_input_len && g_repl_running; i++) {
        if (g_input_buf[i] != '\n') continue;
        g_input_buf[i] = '\0';
        repl_line_callback(strdup(g_input_buf + start));
        start = i + 1;
    }
    memmove(g_input_buf, g_input_buf + start, g_input_len - start);
    g_input_len -= start;
}

/* While a turn runs the worker owns the conversation, so messages stay unread
 * in the store; repl_handle_executor_event() delivers them when it ends. */
static void process_pending_notifications(AgentSession* session) {
    if ((g_executor != NULL && async_executor_is_running(g_executor)) || bang_job_active()) {
        return;
    }
    notification_bundle_t* bundle = notification_bundle_create(session->session_id, session->services);
    if (bundle == NULL) {
        return;
    }
    int total_count = notification_bundle_total_count(bundle);
    if (total_count > 0) {
        int generic_count = 0;
        for (size_t i = 0; i < bundle->count; i++) {
            const char *content = bundle->messages[i].content;
            if (content && strstr(content, "task_completion")) {
                cJSON *root = cJSON_Parse(content);
                cJSON *type = root ? cJSON_GetObjectItem(root, "type") : NULL;
                if (cJSON_IsString(type) && strcmp(type->valuestring, "task_completion") == 0) {
                    cJSON *command = cJSON_GetObjectItem(root, "command");
                    cJSON *exit_code = cJSON_GetObjectItem(root, "exit_code");
                    cJSON *elapsed = cJSON_GetObjectItem(root, "elapsed_seconds");
                    display_task_completed(cJSON_IsString(command) ? command->valuestring : "unknown",
                                           cJSON_IsNumber(elapsed) ? elapsed->valueint : 0,
                                           cJSON_IsNumber(exit_code) && exit_code->valueint == 0);
                    cJSON_Delete(root);
                    continue;
                }
                cJSON_Delete(root);
            }
            if (content && strstr(content, "subagent_completion")) {
                cJSON *root = cJSON_Parse(content);
                if (root) {
                    cJSON *type = cJSON_GetObjectItem(root, "type");
                    if (type && cJSON_IsString(type) &&
                        strcmp(type->valuestring, "subagent_completion") == 0) {
                        cJSON *task = cJSON_GetObjectItem(root, "task");
                        cJSON *status = cJSON_GetObjectItem(root, "status");
                        cJSON *elapsed = cJSON_GetObjectItem(root, "elapsed_seconds");
                        const char *task_str = (task && cJSON_IsString(task))
                                               ? task->valuestring : "unknown";
                        bool success = (status && cJSON_IsString(status) &&
                                       strcmp(status->valuestring, "completed") == 0);
                        int elapsed_secs = (elapsed && cJSON_IsNumber(elapsed))
                                           ? elapsed->valueint : 0;
                        display_agent_completed(task_str, elapsed_secs, success);
                        cJSON_Delete(root);
                        continue;
                    }
                    cJSON_Delete(root);
                }
            }
            generic_count++;
        }
        if (generic_count > 0) {
            display_message_notification(generic_count);
        }
        char* notification_text = notification_format_for_llm(bundle);
        if (notification_text != NULL) {
            LOG_DEBUG("Processing %d incoming messages", total_count);
            append_conversation_message(&session->session_data.conversation,
                                        "user", notification_text);
            if (g_executor != NULL) {
                start_continue_turn();
            }
            free(notification_text);
        } else {
            display_message_notification_clear();
        }
    }
    notification_bundle_destroy(bundle);
}

/* SIGINT handler. At an idle prompt it raises the interrupt, so work running
 * on the REPL thread (a plugin command) stops. Every press records it and
 * writes one wake byte, so the loop decides what it cancels and can tell
 * plugins about each press; with a turn or a `!` job running the interrupt
 * is left to the loop's cancel path, and typed text survives. */
static void repl_on_ctrl_c(void) {
    const int saved_errno = errno;
    g_turn_ctrl_c = 1;
    if (!((g_executor != NULL && async_executor_is_running(g_executor)) || g_bang_job_pgid != 0)) {
        interrupt_handler_trigger();
    }
    pipe_notifier_send(&g_ctrl_c_wake, 'c');
    errno = saved_errno;
}

static struct sigaction g_prev_sigterm;
static volatile sig_atomic_t g_sigterm_hooked = 0;

/* Kill the job's group, then hand SIGTERM on to whoever held it (the
 * terminal sink's on_term, which restores the terminal and re-raises), so
 * the process still dies by SIGTERM. Async-signal-safe. */
static void repl_on_sigterm(int sig) {
    const int saved_errno = errno;
    const pid_t pg = (pid_t)g_bang_job_pgid;
    if (pg > 0) kill(-pg, SIGKILL);
    if (g_sigterm_hooked) sigaction(SIGTERM, &g_prev_sigterm, NULL);
    raise(sig);
    errno = saved_errno;
}

/* Installs repl_on_sigterm ahead of the current disposition (keeping a
 * parent's SIG_IGN). */
static void repl_hook_sigterm(void) {
    struct sigaction mine = {0};
    mine.sa_handler = repl_on_sigterm;
    sigemptyset(&mine.sa_mask);
    struct sigaction prev;
    if (sigaction(SIGTERM, &mine, &prev) != 0) return;
    g_prev_sigterm = prev;
    if (prev.sa_handler == SIG_IGN) {
        sigaction(SIGTERM, &prev, NULL);
        g_sigterm_hooked = 0;
        return;
    }
    g_sigterm_hooked = 1;
}

static void add_fd(int fd, fd_set* set, int* max_fd) {
    if (fd < 0) return;
    FD_SET(fd, set);
    if (fd > *max_fd) *max_fd = fd;
}

/* Ctrl+C: stop the subagents and background tasks that are still running,
 * telling the user what was stopped. */
static void repl_cancel_workers(AgentSession* session) {
    const int agents = subagent_cancel_all(&session->subagent_manager);
    const int tasks = background_tasks_cancel_all();
    if (agents > 0) {
        ui_notice(UI_INFO, "Cancelled %d subagent%s", agents, agents == 1 ? "" : "s");
    }
    if (tasks > 0) {
        ui_notice(UI_INFO, "Cancelled %d background task%s", tasks, tasks == 1 ? "" : "s");
    }
}

int repl_run_session(AgentSession* session, bool json_mode) {
    g_repl_session = session;
    g_repl_running = 1;
    g_json_mode = json_mode;

    if (interrupt_init() != 0) {
        ui_notice(UI_WARN, "Failed to initialize interrupt handling");
    }

    /* With the terminal sink the prompt edits and keeps history; otherwise
     * input is read line by line from stdin. */
    ui_set_line_handler(repl_line_callback, repl_on_eof);
    const bool tty_input = ui_input_fd() >= 0;
    char* history_path = tty_input ? app_home_path("history") : NULL;
    if (history_path != NULL) {
        ui_history_load(history_path);
    }

    g_executor = async_executor_create(session);
    if (pipe_notifier_init(&g_ctrl_c_wake) != 0) {
        ui_notice(UI_WARN, "Failed to initialize interrupt handling");
    }
    interrupt_set_press_handler(repl_on_ctrl_c);
    repl_hook_sigterm();
    /* Only this loop polls background tasks, so only the REPL offers them. */
    if (register_background_task_tools(&session->tools, session->services) != 0) {
        ui_printf(UI_ERR, "Warning: Failed to register background task tools\n");
    }
    g_pending_queue = message_queue_create();
    message_queue_observe(g_pending_queue, show_follow_ups, NULL);
    g_shell_queue = message_queue_create();
    if (tty_input) {
        g_steer_queue = message_queue_create();
        message_queue_observe(g_steer_queue, show_steering, NULL);
        session->steering_queue = g_steer_queue;
        plugin_manager_enable_input(&session->plugin_manager);
    }

    int notify_fd = -1;
    if (session->message_poller != NULL) {
        notify_fd = message_poller_get_notify_fd(session->message_poller);
    }

    goal_store_t *recovery_gs = services_get_goal_store(session->services);
    time_t last_recovery_check = time(NULL);
    const int recovery_check_interval_secs = 5;

    message_store_t *progress_store = services_get_message_store(session->services);
    char *progress_channel = goal_progress_channel_name(goal_project_key());
    if (progress_store != NULL && progress_channel != NULL) {
        goal_progress_subscribe(progress_store, goal_project_key(), "repl");
    }

    ui_pump(0);

    while (g_repl_running) {
        fd_set read_fds;
        FD_ZERO(&read_fds);
        int max_fd = -1;
        const int input_fd = tty_input ? ui_input_fd() : STDIN_FILENO;
        add_fd(input_fd, &read_fds, &max_fd);
        add_fd(ui_wake_fd(), &read_fds, &max_fd);
        add_fd(g_ctrl_c_wake.read_fd, &read_fds, &max_fd);
        add_fd(notify_fd, &read_fds, &max_fd);
        const int executor_fd = (g_executor != NULL) ? async_executor_get_notify_fd(g_executor) : -1;
        add_fd(executor_fd, &read_fds, &max_fd);
        add_fd(plugin_manager_wake_fd(&session->plugin_manager), &read_fds, &max_fd);
        if (g_bang_job != NULL) {
            add_fd(process_shell_out_fd(g_bang_job->proc), &read_fds, &max_fd);
            add_fd(process_shell_status_fd(g_bang_job->proc), &read_fds, &max_fd);
        }
        int plugin_fds[MAX_PLUGINS];
        const int plugin_fd_count = plugin_manager_fds(&session->plugin_manager, plugin_fds, MAX_PLUGINS);
        for (int i = 0; i < plugin_fd_count; i++) add_fd(plugin_fds[i], &read_fds, &max_fd);

        SubagentManager* mgr = &session->subagent_manager;

        int wait_ms = 1000;
        const int ui_due = ui_timeout_ms();
        if (ui_due >= 0 && ui_due < wait_ms) wait_ms = ui_due;
        /* A running job needs its deadline, an exited child and the elapsed
         * footer second noticed promptly. */
        if (g_bang_job != NULL && wait_ms > 100) wait_ms = 100;
        struct timeval timeout = {wait_ms / 1000, (wait_ms % 1000) * 1000};

        int ready = select(max_fd + 1, &read_fds, NULL, NULL, &timeout);

        /* Keys first: a Ctrl+C the terminal sent as CSI u becomes SIGINT
         * while it is decoded, and is handled just below in this pass. */
        const bool input_ready = ready > 0 && input_fd >= 0 && FD_ISSET(input_fd, &read_fds);
        if (input_ready && tty_input) ui_pump(1);

        /* Checked regardless of select()'s return value/sign: a signal that
         * interrupted select() makes ready < 0 (and the fd_sets undefined),
         * but a signal landing right as select() times out or returns data
         * is still possible. While a turn runs, Ctrl+C cancels it - queued
         * lines go back into the prompt so nothing typed is lost - and stops
         * the subagents and background tasks it started: they do not outlive
         * the cancelled turn and their completion notices do not wake it
         * again. At an idle prompt Ctrl+C clears the input, like a shell, and
         * stops any subagents or tasks still running. */
        char wake;
        while (pipe_notifier_recv(&g_ctrl_c_wake, &wake) == 1) {
            plugin_manager_send_interrupt(&session->plugin_manager);
        }
        const bool running = g_executor != NULL && async_executor_is_running(g_executor);
        if (g_turn_ctrl_c) {
            g_turn_ctrl_c = 0;
            const bool queued = running &&
                (message_queue_count(g_steer_queue) > 0 || message_queue_count(g_pending_queue) > 0);
            if (queued) restore_queued_input();
            if (running) {
                async_executor_cancel(g_executor);
                repl_cancel_workers(session);
            } else if (bang_job_active()) {
                bang_job_cancel();
            } else {
                if (!queued) ui_input_clear();
                repl_cancel_workers(session);
            }
        }
        if (!running && interrupt_pending()) {
            interrupt_clear();
            ui_input_clear();
        }

        /* Before the ready < 0 shortcut: an interrupted select() still needs
         * the job's output drained, its deadline checked and the child
         * reaped. */
        bang_job_poll();

        if (ready < 0) {
            ui_pump(0);
            continue;
        }

        if (executor_fd >= 0 && FD_ISSET(executor_fd, &read_fds)) {
            int event = async_executor_process_events(g_executor);
            repl_handle_executor_event(event);
        }

        const int task_changes = background_tasks_poll();
        int subagent_changes = subagent_poll_all(mgr);
        repl_update_agent_status(mgr);
        if (subagent_changes > 0 || task_changes > 0) {
            process_pending_notifications(session);
        }

        if (recovery_gs != NULL) {
            time_t now = time(NULL);
            if (now - last_recovery_check >= recovery_check_interval_secs) {
                last_recovery_check = now;
                orchestrator_reap_supervisors(recovery_gs);
                int respawned = orchestrator_respawn_dead(recovery_gs,
                                                          goal_project_key());
                if (respawned > 0) {
                    LOG_INFO("REPL: respawned %d dead supervisors",
                                 respawned);
                }
                if (progress_store != NULL) {
                    goal_progress_cleanup(progress_store, GOAL_PROGRESS_RETENTION_SECONDS);
                }
            }
        }

        repl_render_goal_progress(session, progress_channel);

        if (notify_fd >= 0 && ready > 0 && FD_ISSET(notify_fd, &read_fds)) {
            message_poller_clear_notification(session->message_poller);
            process_pending_notifications(session);
        }

        if (input_ready && !tty_input) {
            read_plain_input();
        }
        plugin_manager_pump(&session->plugin_manager);
        submit_plugin_inputs(&session->plugin_manager);
        ui_pump(0);
    }

    free(progress_channel);

    /* Cancels any in-flight turn and joins the thread before returning. */
    bang_job_abort();
    interrupt_set_press_handler(NULL);
    if (g_sigterm_hooked) {
        sigaction(SIGTERM, &g_prev_sigterm, NULL);
        g_sigterm_hooked = 0;
    }
    async_executor_destroy(g_executor);
    g_executor = NULL;
    plugin_manager_disable_input(&session->plugin_manager);
    pipe_notifier_destroy(&g_ctrl_c_wake);
    background_tasks_cleanup();
    session->steering_queue = NULL;
    message_queue_destroy(g_steer_queue);
    g_steer_queue = NULL;
    message_queue_destroy(g_pending_queue);
    g_pending_queue = NULL;
    message_queue_destroy(g_shell_queue);
    g_shell_queue = NULL;
    free(g_input_buf);
    g_input_buf = NULL;
    g_input_len = 0;

    if (history_path != NULL) {
        ui_history_save(history_path);
        free(history_path);
    }

    ui_set_line_handler(NULL, NULL);
    ui_flush();
    status_line_cleanup();
    interrupt_cleanup();
    return 0;
}

/* Cancelled, the lines not yet delivered go back to the prompt instead of
 * starting turns of their own. */
static void restore_queued_input(void) {
    char* steer = message_queue_take_all(g_steer_queue, "\n");
    char* follow = message_queue_take_all(g_pending_queue, "\n");
    if (steer != NULL && follow != NULL) {
        const size_t len = strlen(steer) + 1 + strlen(follow) + 1;
        char* both = malloc(len);
        if (both != NULL) {
            snprintf(both, len, "%s\n%s", steer, follow);
            ui_input_restore(both);
            free(both);
        }
    } else {
        ui_input_restore(steer != NULL ? steer : follow);
    }
    free(steer);
    free(follow);
}

/* Handle one event from the async executor's notification pipe: end the
 * turn the REPL opened (a turn command ends its own), then record the event
 * for repl_drain_queued(), which runs the queued `!` lines ahead of the rest
 * and then, in order, a plugin turn command's submit text, the undelivered
 * lines of a cancelled turn or the steering the turn never took, the
 * follow-ups, a shared `!`'s continue turn and the agent messages that
 * arrived during the turn. Event types are ASYNC_EVENT_COMPLETE/ERROR/
 * INTERRUPTED; 0 means no event was available and -1 means
 * pipe_notifier_recv() itself failed — both are no-ops here. */
static void repl_handle_executor_event(int event) {
    if (event != ASYNC_EVENT_COMPLETE &&
        event != ASYNC_EVENT_ERROR &&
        event != ASYNC_EVENT_INTERRUPTED) {
        return;
    }

    if (g_repl_owns_turn) {
        const char* err = NULL;
        if (event == ASYNC_EVENT_ERROR) {
            err = async_executor_get_error(g_executor);
            if (err == NULL) err = "Error: Failed to process message";
        }
        const int context_full = async_executor_get_result(g_executor) == SESSION_CONTEXT_FULL;
        ui_turn_end(event == ASYNC_EVENT_COMPLETE, event == ASYNC_EVENT_INTERRUPTED, context_full, err);
        g_repl_owns_turn = false;
    }

    /* `!` lines typed during the turn run first; the drain carries this
     * event and the accumulated shared flag to the steps after them. */
    g_drain_event = event;
    g_drain_shared = 0;
    repl_drain_queued();
}

/* Format a human-readable relative time string into buf.
 * Both event_time and now are injected so the helper is deterministic in tests.
 * If event_time is 0 or in the future, writes "unknown".
 */
static void format_relative_time(time_t event_time, time_t now,
                                  char* buf, size_t buf_size) {
    if (buf == NULL || buf_size == 0) return;
    if (event_time == 0 || now == 0 || event_time > now) {
        snprintf(buf, buf_size, "unknown");
        return;
    }
    double diff = difftime(now, event_time);
    if (diff < 60.0) {
        snprintf(buf, buf_size, "just now");
    } else if (diff < 3600.0) {
        snprintf(buf, buf_size, "%dm ago", (int)(diff / 60.0));
    } else if (diff < 86400.0) {
        snprintf(buf, buf_size, "%dh ago", (int)(diff / 3600.0));
    } else {
        snprintf(buf, buf_size, "%dd ago", (int)(diff / 86400.0));
    }
}

void repl_show_greeting(AgentSession* session, bool json_mode, time_t last_time, time_t now) {
    if (json_mode) {
        return;
    }

    if (session->session_data.conversation.count == 0) {
        LOG_DEBUG("Showing static welcome banner.");
        ui_printf(UI_OUT, "Hello! I'm scaffold, your AI assistant. "
               "Type a message to get started, or /help for commands.\n");
    } else {
        size_t count = session->session_data.conversation.count;
        LOG_DEBUG("Showing resume banner (%zu messages).", count);
        time_t effective_last = last_time ? last_time : conversation_tracker_last_message_time();
        time_t effective_now  = now        ? now        : time(NULL);
        char rel_time[32];
        format_relative_time(effective_last, effective_now, rel_time, sizeof(rel_time));
        ui_printf(UI_OUT, "Resumed session: %zu messages, last active %s. /recap for a summary.\n",
               count, rel_time);
    }
}

void repl_announce_plugin_hints(AgentSession* session) {
    if (!session || ui_sink() != UI_SINK_TTY) {
        return;
    }
    const PluginManager* mgr = &session->plugin_manager;
    for (int i = 0; i < mgr->count; i++) {
        const PluginProcess* p = &mgr->plugins[i];
        if (!p->initialized) {
            continue;
        }
        const char* hint = plugin_manifest_unready_hint(&p->manifest);
        if (!hint) {
            continue;
        }
        char text[PLUGIN_CAPABILITY_HINT_MAX + 1];
        plugin_protocol_sanitize_text(text, sizeof(text), hint, PLUGIN_CAPABILITY_HINT_MAX);
        if (text[0]) {
            ui_notice(UI_WARN, "%s: %s", p->manifest.name ? p->manifest.name : "?", text);
        }
    }
}
