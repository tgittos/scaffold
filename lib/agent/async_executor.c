#define LOG_MODULE     LOG_MOD_AGENT
#define LOG_MODULE_STR "agent"
#include "../util/log.h"
#include "async_executor.h"
#include "session.h"
#include "../plugin/hook_dispatcher.h"
#include "../util/interrupt.h"
#include "../ipc/pipe_notifier.h"
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>
#include <fcntl.h>
#include <errno.h>

/**
 * Global executor pointer for use by subagent_spawn notification.
 * Set when executor is created in interactive mode.
 * Thread-safety: Protected by g_executor_mutex for all accesses.
 */
static async_executor_t* g_active_executor = NULL;
static pthread_mutex_t g_executor_mutex;
static pthread_once_t g_executor_mutex_once = PTHREAD_ONCE_INIT;

static void init_executor_mutex(void) {
    pthread_mutex_init(&g_executor_mutex, NULL);
}

static void ensure_executor_mutex_initialized(void) {
    pthread_once(&g_executor_mutex_once, init_executor_mutex);
}

struct async_executor {
    AgentSession* session;
    PipeNotifier notifier;
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    atomic_int running;
    atomic_int cancel_requested;
    atomic_int thread_started;  /* Set when thread has been created */
    int settled;                /* Under mutex: the turn has stopped and cancel is a no-op */
    async_turn_fn turn_fn;
    void* turn_arg;
    void (*turn_free)(void*);
    int last_result;
    char* last_error;
};

static void send_event(async_executor_t* executor, AsyncEventType event) {
    if (pipe_notifier_send(&executor->notifier, (char)event) != 0) {
        LOG_ERROR("async_executor: Failed to write event %c to pipe: %s",
                     (char)event, strerror(errno));
    }
}

static void* executor_thread_func(void* arg) {
    async_executor_t* executor = (async_executor_t*)arg;

    int result = executor->turn_fn(executor->session, executor->turn_arg);
    if (executor->turn_free != NULL) executor->turn_free(executor->turn_arg);
    executor->turn_arg = NULL;

    /* The single place a turn settles: every outcome below passes here, and
     * the next turn cannot start until the event after it is consumed. The
     * turn has stopped, so the Ctrl+C that stopped it is spent: turn_end is
     * delivered, and only a new Ctrl+C cuts it short. */
    const bool cancelled = atomic_load(&executor->cancel_requested) || result == -2;
    interrupt_clear();
    hook_dispatch_turn_end(&executor->session->plugin_manager, executor->session,
                           cancelled ? "interrupted" : result == 0 ? "completed" : "error");

    pthread_mutex_lock(&executor->mutex);
    executor->settled = 1;
    interrupt_clear();
    executor->last_result = result;
    free(executor->last_error);
    executor->last_error = NULL;

    if (cancelled) {
        LOG_INFO("async_executor: Execution was cancelled");
        send_event(executor, ASYNC_EVENT_INTERRUPTED);
    } else if (result == SESSION_CONTEXT_FULL) {
        LOG_INFO("async_executor: Context window full");
        executor->last_error = strdup("Context window full. Try /compact or start a new session.");
        send_event(executor, ASYNC_EVENT_ERROR);
    } else if (result != 0) {
        LOG_ERROR("async_executor: Execution failed with result %d", result);
        executor->last_error = strdup("Message processing failed");
        send_event(executor, ASYNC_EVENT_ERROR);
    } else {
        LOG_INFO("async_executor: Execution completed successfully");
        send_event(executor, ASYNC_EVENT_COMPLETE);
    }

    atomic_store(&executor->running, 0);
    pthread_cond_broadcast(&executor->cond);
    pthread_mutex_unlock(&executor->mutex);

    return NULL;
}

async_executor_t* async_executor_create(AgentSession* session) {
    if (session == NULL) {
        return NULL;
    }

    async_executor_t* executor = calloc(1, sizeof(async_executor_t));
    if (executor == NULL) {
        return NULL;
    }

    executor->session = session;
    executor->notifier.read_fd = -1;
    executor->notifier.write_fd = -1;
    atomic_store(&executor->running, 0);
    atomic_store(&executor->cancel_requested, 0);
    atomic_store(&executor->thread_started, 0);
    executor->last_result = 0;
    executor->last_error = NULL;

    if (pthread_mutex_init(&executor->mutex, NULL) != 0) {
        free(executor);
        return NULL;
    }

    if (pthread_cond_init(&executor->cond, NULL) != 0) {
        pthread_mutex_destroy(&executor->mutex);
        free(executor);
        return NULL;
    }

    if (pipe_notifier_init(&executor->notifier) != 0) {
        pthread_cond_destroy(&executor->cond);
        pthread_mutex_destroy(&executor->mutex);
        free(executor);
        return NULL;
    }

    ensure_executor_mutex_initialized();
    pthread_mutex_lock(&g_executor_mutex);
    g_active_executor = executor;
    pthread_mutex_unlock(&g_executor_mutex);

    LOG_DEBUG("async_executor: Created with notify fd %d", executor->notifier.read_fd);
    return executor;
}

void async_executor_destroy(async_executor_t* executor) {
    if (executor == NULL) {
        return;
    }

    ensure_executor_mutex_initialized();
    pthread_mutex_lock(&g_executor_mutex);
    if (g_active_executor == executor) {
        g_active_executor = NULL;
    }
    pthread_mutex_unlock(&g_executor_mutex);

    if (atomic_load(&executor->running)) {
        async_executor_cancel(executor);
    }

    if (atomic_load(&executor->thread_started)) {
        pthread_join(executor->thread, NULL);
        atomic_store(&executor->thread_started, 0);
    }

    pipe_notifier_destroy(&executor->notifier);

    pthread_cond_destroy(&executor->cond);
    pthread_mutex_destroy(&executor->mutex);

    free(executor->last_error);
    free(executor);

    LOG_DEBUG("async_executor: Destroyed");
}

int async_executor_run(async_executor_t* executor, async_turn_fn fn, void* arg, void (*free_arg)(void*)) {
    if (executor == NULL || fn == NULL || atomic_load(&executor->running)) {
        if (free_arg != NULL) free_arg(arg);
        return -1;
    }

    /* Avoid thread leak before reusing executor->thread */
    if (atomic_load(&executor->thread_started)) {
        pthread_join(executor->thread, NULL);
        atomic_store(&executor->thread_started, 0);
    }

    pthread_mutex_lock(&executor->mutex);
    executor->turn_fn = fn;
    executor->turn_arg = arg;
    executor->turn_free = free_arg;
    free(executor->last_error);
    executor->last_error = NULL;
    executor->last_result = 0;
    executor->settled = 0;
    atomic_store(&executor->cancel_requested, 0);
    atomic_store(&executor->running, 1);
    pthread_mutex_unlock(&executor->mutex);

    if (pthread_create(&executor->thread, NULL, executor_thread_func, executor) != 0) {
        if (free_arg != NULL) free_arg(arg);
        executor->turn_arg = NULL;
        atomic_store(&executor->running, 0);
        return -1;
    }

    atomic_store(&executor->thread_started, 1);
    return 0;
}

static int process_message_turn(AgentSession* session, void* message) {
    return session_process_message(session, (const char*)message);
}

static int continue_turn(AgentSession* session, void* arg) {
    (void)arg;
    return session_continue(session);
}

int async_executor_start(async_executor_t* executor, const char* message) {
    if (executor == NULL || message == NULL) return -1;
    char* copy = strdup(message);
    if (copy == NULL) return -1;
    return async_executor_run(executor, process_message_turn, copy, free);
}

int async_executor_continue(async_executor_t* executor) {
    return async_executor_run(executor, continue_turn, NULL, NULL);
}

int async_executor_get_notify_fd(async_executor_t* executor) {
    if (executor == NULL) {
        return -1;
    }
    return pipe_notifier_get_read_fd(&executor->notifier);
}

int async_executor_process_events(async_executor_t* executor) {
    if (executor == NULL) {
        return -1;
    }

    char event;
    int result = pipe_notifier_recv(&executor->notifier, &event);
    if (result == 1) {
        LOG_DEBUG("async_executor: Received event '%c'", event);
        /* The thread sends the event and clears running under this mutex, so
         * once it is free the turn has settled and a new one can start. */
        pthread_mutex_lock(&executor->mutex);
        pthread_mutex_unlock(&executor->mutex);
        return (int)event;
    }
    if (result == 0) {
        return 0;  /* No event available */
    }
    return -1;  /* Error */
}

int async_executor_is_running(async_executor_t* executor) {
    if (executor == NULL) {
        return 0;
    }
    return atomic_load(&executor->running);
}

void async_executor_cancel(async_executor_t* executor) {
    if (executor == NULL) {
        return;
    }

    /* Under the mutex, so a cancel after the turn settled cannot raise the
     * interrupt for the next turn. */
    pthread_mutex_lock(&executor->mutex);
    if (atomic_load(&executor->running) && !executor->settled) {
        LOG_INFO("async_executor: Cancel requested");
        atomic_store(&executor->cancel_requested, 1);
        /* Also set the global interrupt flag so existing interrupt_pending() checks
         * in tool_executor.c and other places will trigger */
        interrupt_handler_trigger();
    }
    pthread_mutex_unlock(&executor->mutex);
}

int async_executor_wait(async_executor_t* executor) {
    if (executor == NULL) {
        return -1;
    }

    pthread_mutex_lock(&executor->mutex);
    while (atomic_load(&executor->running)) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 30;

        int rc = pthread_cond_timedwait(&executor->cond, &executor->mutex, &ts);
        if (rc == ETIMEDOUT) {
            pthread_mutex_unlock(&executor->mutex);
            LOG_WARN("async_executor: Wait timed out");
            return -1;
        }
    }
    pthread_mutex_unlock(&executor->mutex);

    /* Guard: thread may never have been created if cancelled before pthread_create */
    if (atomic_load(&executor->thread_started)) {
        pthread_join(executor->thread, NULL);
        atomic_store(&executor->thread_started, 0);
    }

    return 0;
}

const char* async_executor_get_error(async_executor_t* executor) {
    if (executor == NULL) {
        return NULL;
    }
    return executor->last_error;
}

int async_executor_get_result(async_executor_t* executor) {
    if (executor == NULL) {
        return -1;
    }
    return executor->last_result;
}

async_executor_t* async_executor_get_active(void) {
    ensure_executor_mutex_initialized();
    pthread_mutex_lock(&g_executor_mutex);
    async_executor_t* executor = g_active_executor;
    pthread_mutex_unlock(&g_executor_mutex);
    return executor;
}
