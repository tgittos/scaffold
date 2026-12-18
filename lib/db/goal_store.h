#ifndef GOAL_STORE_H
#define GOAL_STORE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

typedef enum {
    GOAL_STATUS_PLANNING = 0,
    GOAL_STATUS_ACTIVE = 1,
    GOAL_STATUS_PAUSED = 2,
    GOAL_STATUS_COMPLETED = 3,
    GOAL_STATUS_FAILED = 4
} GoalStatus;

typedef struct {
    char id[40];
    char name[128];
    char* description;
    char* goal_state;
    char* world_state;
    char* summary;
    char* plan_document;
    GoalStatus status;
    char queue_name[64];
    char* project;            // Per-project scope key; NULL for pre-scoping rows
    pid_t supervisor_pid;
    int64_t supervisor_started_at;
    time_t supervisor_heartbeat_at;
    time_t created_at;
    time_t updated_at;
} Goal;

typedef struct goal_store goal_store_t;
typedef struct sqlite_dal sqlite_dal_t;

// Per-project scope key for goals, derived from the nearest .git ancestor of
// the current working directory (same helper as the todo store uses).
// Returns a pointer into a static buffer overwritten on each call.
const char* goal_project_key(void);

goal_store_t* goal_store_create(const char* db_path);
goal_store_t* goal_store_create_with_dal(sqlite_dal_t* dal);
void goal_store_destroy(goal_store_t* store);

// out_id must be at least 40 bytes.
int goal_store_insert(goal_store_t* store, const char* name,
                      const char* description, const char* goal_state_json,
                      const char* queue_name, char* out_id);

// Caller owns returned Goal and must free with goal_free().
Goal* goal_store_get(goal_store_t* store, const char* id);

int goal_store_update_status(goal_store_t* store, const char* id, GoalStatus status);
int goal_store_update_world_state(goal_store_t* store, const char* id,
                                   const char* world_state_json);
int goal_store_update_summary(goal_store_t* store, const char* id, const char* summary);
int goal_store_update_plan_document(goal_store_t* store, const char* id,
                                     const char* plan_document);

// Lock/unlock for callers that need atomic read-modify-write sequences.
// goal_store_get and goal_store_update_* each acquire their own locks, so
// callers performing a read+modify+write must hold the lock across all steps.
void goal_store_lock(goal_store_t* store);
void goal_store_unlock(goal_store_t* store);
int goal_store_update_supervisor(goal_store_t* store, const char* id,
                                  pid_t pid, int64_t started_at);

// Record that the supervisor for this goal is still alive at `now`.
// Written on every wake of the supervisor loop; read by
// orchestrator_supervisor_alive() to distinguish a live supervisor from a
// stale pid.
void goal_store_heartbeat(goal_store_t* store, const char* goal_id, time_t now);

// Caller owns returned arrays and must free with goal_free_list().
Goal** goal_store_list_all(goal_store_t* store, size_t* count);
Goal** goal_store_list_by_status(goal_store_t* store, GoalStatus status, size_t* count);
// Goals belonging to one project. Rows written before project scoping have a
// NULL project and are never returned.
Goal** goal_store_list_by_project(goal_store_t* store, const char* project,
                                   size_t* count);

int goal_store_has_active_goals(goal_store_t* store);

// One run of a goal check, appended to the check ledger.
typedef struct {
    const char* goal_id;
    const char* key;
    const char* command;
    int exit_status;          // exit code or a PROCESS_CHECK_* marker
    time_t started_at;
    time_t finished_at;
    const char* commit_sha;   // NULL outside a git repository
    int tree_dirty;           // 1 or 0; -1 outside a git repository
    const char* output_tail;
} GoalCheckRun;

// Append one row to the check ledger. Rows are never updated or deleted.
int goal_store_record_check(goal_store_t* store, const GoalCheckRun* run);

// JSON object with one member per key that has a recorded run for this goal,
// from the run with the greatest started_at (ties broken by insert order):
// {"<key>": {"passed", "exit_status", "finished_at", "output_tail"}}.
// Caller frees. NULL on error.
char* goal_store_latest_checks(goal_store_t* store, const char* goal_id);

void goal_free(Goal* goal);
void goal_free_list(Goal** goals, size_t count);

const char* goal_status_to_string(GoalStatus status);
GoalStatus goal_status_from_string(const char* status_str);

#endif // GOAL_STORE_H
