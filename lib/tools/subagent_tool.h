#ifndef SUBAGENT_TOOL_H
#define SUBAGENT_TOOL_H

#include "tools_system.h"
#include "../util/darray.h"
#include <sys/types.h>
#include <time.h>

typedef struct Services Services;

#define SUBAGENT_MAX_DEFAULT 5
#define SUBAGENT_TIMEOUT_DEFAULT 3600      // Default timeout: 60 minutes
#define SUBAGENT_ID_LENGTH 16
#define SUBAGENT_MAX_OUTPUT_LENGTH 131072  // 128KB max output per subagent

#define SUBAGENT_PATH_BUFFER_SIZE 4096     // Buffer size for executable paths
#define SUBAGENT_POLL_INTERVAL_USEC 50000  // 50ms polling interval
#define SUBAGENT_GRACE_PERIOD_USEC 100000  // 100ms grace period before SIGKILL
#define SUBAGENT_HARD_CAP 20               // Absolute maximum concurrent subagents

typedef enum {
    SUBAGENT_STATUS_PENDING,    // Created but not yet started
    SUBAGENT_STATUS_RUNNING,    // Currently executing
    SUBAGENT_STATUS_COMPLETED,  // Completed successfully
    SUBAGENT_STATUS_FAILED,     // Failed with error
    SUBAGENT_STATUS_TIMEOUT     // Killed due to timeout
} SubagentStatus;

typedef struct {
    char id[SUBAGENT_ID_LENGTH + 1];  // Unique identifier (hex string)
    pid_t pid;                         // Process ID of spawned process
    SubagentStatus status;             // Current execution status
    int stdout_pipe[2];                // Pipe for reading child output
    char *task;                        // Task description passed to subagent
    char *context;                     // Optional context information
    char *output;                      // Accumulated output from child
    size_t output_len;                 // Length of accumulated output
    char *result;                      // Final result (when completed)
    char *error;                       // Error message (when failed)
    int timeout_seconds;               // Timeout for this subagent; 0 = no timeout
    time_t start_time;                 // Unix timestamp when spawned
} Subagent;

DARRAY_DECLARE(SubagentArray, Subagent)

typedef struct SubagentManager {
    SubagentArray subagents;           // Dynamic array of subagents
    int max_subagents;                 // Maximum allowed concurrent subagents
    int timeout_seconds;               // Default timeout for spawned subagents; 0 = no timeout
    int is_subagent_process;           // Flag: 1 if running as subagent (prevents nesting)
    Services *services;                // Dependency injection container
} SubagentManager;

/**
 * Initialize with explicit limits. max_subagents below 1 falls back to
 * SUBAGENT_MAX_DEFAULT and above SUBAGENT_HARD_CAP is clamped to it.
 * timeout_seconds is this manager's default for subagents: 0 = no timeout, a
 * positive value is used as given (no upper cap), a negative value falls back
 * to SUBAGENT_TIMEOUT_DEFAULT.
 */
int subagent_manager_init_with_config(SubagentManager *manager, int max_subagents, int timeout_seconds);

/**
 * Worker timeout in seconds from the `subagent_timeout` config key.
 * 0 means no timeout; negative values fall back to SUBAGENT_TIMEOUT_DEFAULT.
 */
int subagent_timeout_from_config(void);

/** Set the Services container for dependency injection. */
void subagent_manager_set_services(SubagentManager *manager, Services *services);

/** Kills any running subagents and frees all memory. */
void subagent_manager_cleanup(SubagentManager *manager);

/* Kills every running subagent and marks it failed ("Interrupted by user")
 * without notifying the parent (Ctrl+C). A subagent_get_status(wait=true)
 * loop notices the status change and returns. Returns how many were stopped. */
int subagent_cancel_all(SubagentManager *manager);

/* Serialises access to manager->subagents for code outside this module (e.g.
 * the REPL reading running subagents for the agents row). */
void subagent_manager_lock(SubagentManager *manager);
void subagent_manager_unlock(SubagentManager *manager);

/** subagent_id_out must be at least SUBAGENT_ID_LENGTH + 1 bytes. model may be NULL to inherit parent's model. */
int subagent_spawn(SubagentManager *manager, const char *task, const char *context, const char *model, const char *mode, char *subagent_id_out);

/**
 * Like subagent_spawn(), with a per-subagent timeout override:
 *   < 0 inherits manager->timeout_seconds,
 *   0   removes the timeout for this subagent,
 *   > 0 sets that timeout in seconds for this subagent (no upper cap).
 */
int subagent_spawn_with_timeout(SubagentManager *manager, const char *task, const char *context,
                                const char *model, const char *mode, int timeout_override,
                                char *subagent_id_out);

/** Spawn a subagent with a custom argv. The child execv's args[0] with args. task_desc populates the Subagent.task field for completion notifications. */
int subagent_spawn_with_args(SubagentManager *manager, char *args[],
                             const char *task_desc, char *subagent_id_out);

/** If wait is non-zero, blocks until subagent completes. Caller must free result/error. */
int subagent_get_status(SubagentManager *manager, const char *subagent_id, int wait,
                        SubagentStatus *status, char **result, char **error);

/** Non-blocking poll. Returns number of subagents that changed state. */
int subagent_poll_all(SubagentManager *manager);

Subagent* subagent_find_by_id(SubagentManager *manager, const char *subagent_id);
const char* subagent_status_to_string(SubagentStatus status);

int register_subagent_tool(ToolRegistry *registry, SubagentManager *manager);
int register_subagent_status_tool(ToolRegistry *registry, SubagentManager *manager);

/* Model to pass to subagent_spawn() for a `model` argument: the argument
 * verbatim when non-empty, so the child resolves a model_configs entry
 * (model, api_url, context_window) itself; otherwise the current config
 * model. Returns a borrowed pointer into model_raw or the config; do not
 * free. */
const char *subagent_tool_model_for_spawn(const char *model_raw);

int execute_subagent_tool_call(const ToolCall *tool_call, ToolResult *result);
int execute_subagent_status_tool_call(const ToolCall *tool_call, ToolResult *result);

/** Uses /dev/urandom with time/pid fallback. id_out must be >= SUBAGENT_ID_LENGTH + 1. */
void generate_subagent_id(char *id_out);

int read_subagent_output_nonblocking(Subagent *sub);

/** Blocking read of remaining output after subagent exit. */
int read_subagent_output(Subagent *sub);

void cleanup_subagent(Subagent *sub, Services *services);

#endif // SUBAGENT_TOOL_H
