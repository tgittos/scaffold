#ifndef LIB_PLUGIN_MANAGER_H
#define LIB_PLUGIN_MANAGER_H

#include "plugin_protocol.h"
#include "../tools/tools_system.h"
#include "../ipc/pipe_notifier.h"
#include <pthread.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_PLUGINS 16
#define PLUGIN_TIMEOUT_MS 5000
#define PLUGIN_MAX_RESPONSE_BYTES (10 * 1024 * 1024)
/* Bytes of an overlong line kept to identify it when it is dropped. */
#define PLUGIN_LINE_PREFIX_MAX 512
/* Hard cap on lines queued for one plugin by plugin_manager_notify(). */
#define PLUGIN_OUTBOX_MAX 128
#define PLUGIN_TOOL_PREFIX "plugin_"
#define PLUGIN_TOOL_PREFIX_LEN 7
#define PLUGIN_STATUS_MAX_CELLS 32

struct PluginManager;

/** One host-to-plugin notification waiting in the outbox. line is
 * newline-terminated; view and method are the coalescing key (both NULL when
 * the line has no params.view). written is how many bytes of line reached the
 * pipe: a line longer than the pipe's capacity is written in parts, and only
 * a line written whole leaves the queue. A partly written line is never
 * replaced by a coalesced one. Guarded by the plugin's outbox_lock. */
typedef struct {
    char *line;
    char *view;
    char *method;
    size_t written;
} PluginOutboxLine;

typedef struct {
    char *path;
    PluginManifest manifest;
    pid_t pid;
    int stdin_fd;
    int stdout_fd;
    int initialized;
    int request_id;
    pthread_mutex_t ipc_lock;
    struct PluginManager *owner;
    /* Bytes read from stdout_fd and not yet consumed: at most one partial line
     * once a read is handled. Guarded by ipc_lock. */
    char *rbuf;
    size_t rbuf_used;
    size_t rbuf_size;
    /* Set while discarding the rest of a line that filled rbuf to
     * PLUGIN_MAX_RESPONSE_BYTES with no newline; line_prefix holds its first
     * PLUGIN_LINE_PREFIX_MAX bytes until the dropped line is reported.
     * Guarded by ipc_lock. */
    int overlong;
    char line_prefix[PLUGIN_LINE_PREFIX_MAX + 1];
    int media_drop_logged;
    /* An interrupt that found ipc_lock held, sent by the next holder of the
     * lock to release it, or the next plugin_manager_pump(). Accessed only
     * with __atomic builtins. */
    int interrupt_owed;
    int input_drop_logged;
    /* Host-to-plugin notifications waiting to be written to stdin_fd, oldest
     * first. Guarded by outbox_lock, never by ipc_lock. */
    pthread_mutex_t outbox_lock;
    PluginOutboxLine *outbox;
    int outbox_count;
    /* Set when a queued write failed with anything but EAGAIN/EINTR: the
     * channel takes no more notifications. Guarded by outbox_lock. */
    int channel_dead;
    char status[PLUGIN_STATUS_MAX_CELLS * 4 + 1]; /**< Footer segment; guarded by owner->events_lock */
} PluginProcess;

typedef struct PluginManager {
    PluginProcess plugins[MAX_PLUGINS];
    int count;
    char mode[16];         /**< Session mode sent in initialize; empty when unset */
    char session_id[40];   /**< Session id sent in initialize; empty when unset */
    /* Guards status[] of every plugin, inbox and input_enabled. */
    pthread_mutex_t events_lock;
    int input_enabled;
    PipeNotifier wake;     /**< Written when inbox gains a line; fds -1 while input is disabled */
    char **inbox;          /**< input/submit texts, oldest first */
    int inbox_count;
} PluginManager;

/**
 * Initialize a plugin manager (zero-init).
 */
void plugin_manager_init(PluginManager *mgr);

/**
 * Set the session mode ("repl", "oneshot", "json", "subagent", "worker",
 * "supervisor") and session id that the next plugin_manager_start_all() sends
 * in each plugin's initialize params. NULL or empty values are omitted.
 */
void plugin_manager_set_context(PluginManager *mgr, const char *mode, const char *session_id);

/**
 * Scan the plugins directory for executables.
 * Populates mgr->plugins[].path for each discovered plugin.
 *
 * @return Number of plugins discovered, or -1 on error
 */
int plugin_manager_discover(PluginManager *mgr);

/**
 * Spawn all discovered plugins, perform handshake, register tools.
 *
 * Reads an existing $SCAFFOLD_HOME/config.json (through config_init_existing(),
 * which never writes one) so the rlimit gate sees plugin_unrestricted, and
 * drops that config again when this call was what loaded it: the session
 * loads the config itself later, and the update commands never did.
 *
 * @param mgr Plugin manager
 * @param registry Tool registry to register plugin-provided tools into
 * @return 0 on success (individual plugin failures are non-fatal)
 */
int plugin_manager_start_all(PluginManager *mgr, ToolRegistry *registry);

/**
 * Gracefully shut down all plugin processes.
 * Sends shutdown message, waits briefly, then SIGTERM/SIGKILL. Also disables
 * input and destroys the manager's lock: the manager needs
 * plugin_manager_init() before further use.
 */
void plugin_manager_shutdown_all(PluginManager *mgr);

/**
 * Stamp a JSON-RPC request template with the next request ID and send it,
 * serialized under the plugin's IPC lock. Thread-safe.
 *
 * @param plugin Target plugin process
 * @param json_template JSON-RPC string with a placeholder "id" field
 * @param timeout_ms Wait limit; <= 0 means PLUGIN_TIMEOUT_MS
 * @param interruptible Nonzero aborts the wait when interrupt_pending()
 * @param response Output: heap-allocated response line with the stamped id (caller frees)
 * @return 0 on success, -1 on error/timeout/interrupt
 */
int plugin_send_stamped_request(PluginProcess *plugin, const char *json_template, int timeout_ms,
                                int interruptible, char **response);

/**
 * Execute a plugin-provided tool via IPC.
 *
 * @param mgr Plugin manager
 * @param tool_call Tool call from the LLM
 * @param result Output result
 * @return 0 on success, -1 on error
 */
int plugin_manager_execute_tool(PluginManager *mgr, const ToolCall *tool_call, ToolResult *result);

/**
 * Get the plugins directory path.
 * @return Heap-allocated path string (caller frees), or NULL on error
 */
char *plugin_manager_get_plugins_dir(void);

/**
 * Shut down a single plugin by index.
 * Sends shutdown message, SIGTERM, waits, SIGKILL if needed.
 * Frees the plugin's resources and marks it uninitialized.
 *
 * @param mgr Plugin manager
 * @param index Plugin index (0-based)
 */
void plugin_manager_shutdown_one(PluginManager *mgr, int index);

/**
 * Check if a plugin process is still alive (non-blocking waitpid).
 * If the process has exited, marks the plugin as uninitialized and closes FDs.
 *
 * @return 1 if alive, 0 if dead or not initialized
 */
int plugin_check_alive(PluginProcess *plugin);

/* --- Messages plugins send unasked (see docs/plugins.md) --- */

/**
 * Accept input/submit texts into the inbox, and create the wake pipe written
 * when one arrives. Without this, input/submit is dropped with one debug log
 * line per plugin. Interactive REPL only.
 */
void plugin_manager_enable_input(PluginManager *mgr);

/** Stop accepting input/submit, free the inbox and close the wake pipe. */
void plugin_manager_disable_input(PluginManager *mgr);

/** Read end of the wake pipe, -1 while input is disabled. */
int plugin_manager_wake_fd(const PluginManager *mgr);

/**
 * Write the stdout fds of running plugins into fds (at most max) for a
 * select() read set; returns how many. A plugin whose request is in flight
 * on another thread is left out: that request reads its stdout, and the
 * wake fd fires when it ends.
 */
int plugin_manager_fds(PluginManager *mgr, int *fds, int max);

/**
 * Handle whatever running plugins have written to stdout, without blocking:
 * a plugin whose request is in flight on another thread is skipped (that
 * request handles its lines). Drains the wake pipe.
 */
void plugin_manager_pump(PluginManager *mgr);

/** Oldest input/submit text (caller frees), or NULL when the inbox is empty. */
char *plugin_manager_take_input(PluginManager *mgr);

/**
 * Send notifications/interrupt to every running plugin without blocking: a
 * full pipe drops it with a warning; a plugin whose request is in flight gets
 * it when that request ends.
 *
 * @return Number of plugins it was written to now
 */
int plugin_manager_send_interrupt(PluginManager *mgr);

/**
 * Queue an id-less JSON-RPC notification line for the named plugin (the
 * manifest name). Callable from any thread, including while the owning thread
 * shuts a plugin down: the lookup and the enqueue hold the manager's
 * events_lock, so a concurrent plugin_manager_shutdown_one() or
 * plugin_manager_shutdown_all() either finds the plugin running or refuses
 * the line. Never blocks on I/O and never takes the plugin's ipc_lock. A line
 * whose (params.view, method) matches one already queued replaces that line
 * in place, keeping its position, unless that line is already partly in the
 * pipe; the outbox is flushed by plugin_manager_pump() and when a request to
 * the plugin ends. A line is removed only once it has been written whole.
 *
 * @return 0 when queued, -1 when the plugin is unknown or not running, its
 *         channel is dead, the outbox is full or allocation failed
 */
int plugin_manager_notify(PluginManager *mgr, const char *plugin_name, const char *json_line);

/**
 * Nonzero when the named plugin is initialized and declares the "media"
 * capability with status ready or partial.
 */
int plugin_manager_media_capable(const PluginManager *mgr, const char *plugin_name);

/**
 * Install the hook that receives media/... notification lines from plugins that
 * declare the media capability (and the captured prefix of a dropped overlong
 * line that started with the media prefix). NULL (the default) drops them
 * with one debug log per plugin.
 */
void plugin_manager_set_media_route(PluginMediaRouteFn fn);

/** The footer text: non-empty status segments in load order, two spaces apart. */
void plugin_manager_format_status(PluginManager *mgr, char *buf, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* LIB_PLUGIN_MANAGER_H */
