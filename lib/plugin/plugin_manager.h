#ifndef LIB_PLUGIN_MANAGER_H
#define LIB_PLUGIN_MANAGER_H

#include "plugin_protocol.h"
#include "../tools/tools_system.h"
#include <pthread.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_PLUGINS 16
#define PLUGIN_TIMEOUT_MS 5000
#define PLUGIN_MAX_RESPONSE_BYTES (10 * 1024 * 1024)
#define PLUGIN_TOOL_PREFIX "plugin_"
#define PLUGIN_TOOL_PREFIX_LEN 7

typedef struct {
    char *path;
    PluginManifest manifest;
    pid_t pid;
    int stdin_fd;
    int stdout_fd;
    int initialized;
    int request_id;
    pthread_mutex_t ipc_lock;
} PluginProcess;

typedef struct {
    PluginProcess plugins[MAX_PLUGINS];
    int count;
    char mode[16];         /**< Session mode sent in initialize; empty when unset */
    char session_id[40];   /**< Session id sent in initialize; empty when unset */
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
 * @param mgr Plugin manager
 * @param registry Tool registry to register plugin-provided tools into
 * @return 0 on success (individual plugin failures are non-fatal)
 */
int plugin_manager_start_all(PluginManager *mgr, ToolRegistry *registry);

/**
 * Gracefully shut down all plugin processes.
 * Sends shutdown message, waits briefly, then SIGTERM/SIGKILL.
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

#ifdef __cplusplus
}
#endif

#endif /* LIB_PLUGIN_MANAGER_H */
