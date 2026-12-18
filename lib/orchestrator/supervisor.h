#ifndef SUPERVISOR_H
#define SUPERVISOR_H

#include "../agent/session.h"
#include "services/services.h"
#include <stdbool.h>
#include <stddef.h>

#define SUPERVISOR_EXIT_COMPLETE    0
#define SUPERVISOR_EXIT_ERROR      -1
#define SUPERVISOR_EXIT_CONTEXT    -3

/** Consecutive idle timeout wakes before the model is re-prompted. */
#define SUPERVISOR_IDLE_WAKES_BEFORE_REPROMPT 2

/** Idle re-prompt bookkeeping for one phase. Zero-initialise before use. */
typedef struct {
    int idle_wakes;              /* consecutive idle timeout wakes with no work */
    int unproductive_reprompts;  /* re-prompts that produced no work */
} SupervisorIdle;

typedef enum {
    SUPERVISOR_IDLE_WAIT = 0,  /* keep waiting */
    SUPERVISOR_IDLE_REPROMPT,  /* nudge the model with the current world state */
    SUPERVISOR_IDLE_GIVE_UP    /* re-prompting is not making progress */
} SupervisorIdleAction;

/**
 * Decide what an idle supervisor should do on this wake.
 *
 * Only idle timeout wakes count toward a re-prompt: a notification wake means
 * something reported in, so it never shortens the idle window. Work in flight
 * (or produced by the last re-prompt) resets the whole tracker. Re-prompts that
 * produce nothing are capped at max_reprompts so a model that never creates
 * work cannot be prompted forever.
 *
 * @param idle  Tracker, updated in place
 * @param timeout_wake  True when the idle wait expired with no fd ready
 * @param work_in_flight  True when the goal has work running (or, in the plan
 *                        phase, actions to execute)
 * @param max_reprompts  Budget of unproductive re-prompts for this phase
 */
SupervisorIdleAction supervisor_idle_next(SupervisorIdle *idle, bool timeout_wake,
                                           bool work_in_flight, int max_reprompts);

/**
 * Mark the goal FAILED (terminal) with a human-readable reason. Called from the
 * supervisor's give-up / error exits so a terminally-stuck goal resolves to a
 * terminal state: oneshot_wait_for_goals() then returns 1 and
 * orchestrator_respawn_dead() stops respawning it (a one-shot run cannot hang).
 * Signal shutdowns are deliberately NOT marked failed — the goal stays ACTIVE
 * so it can be resumed.
 */
void supervisor_mark_goal_failed(AgentSession *session, const char *goal_id,
                                 const char *reason);

/**
 * Recover orphaned RUNNING actions for a goal.
 *
 * Checks each RUNNING action's work_item_id against the work queue:
 * - COMPLETED work item → mark action COMPLETED with work item result
 * - FAILED work item → mark action FAILED
 * - PENDING or missing → reset action to PENDING
 *
 * @param services  Services container with goal/action stores
 * @param goal_id   UUID of the goal to recover
 * @return Number of actions recovered, or -1 on error
 */
int supervisor_recover_orphaned_actions(Services *services, const char *goal_id);

/** Bound on per-goal actions tracked for progress-event deltas (see
 *  ProgressSnapshotEntry). Goals with more actions than this simply stop
 *  getting new-action progress events once the snapshot fills up, rather
 *  than growing memory unboundedly. */
#define SUPERVISOR_PROGRESS_SNAPSHOT_MAX 512

/** Tracks the last-seen status of one action, so progress events fire only
 *  on a transition rather than on every poll. `status` holds an ActionStatus
 *  value (declared as int here so this header doesn't need action_store.h). */
typedef struct {
    char id[40];
    int status;
} ProgressSnapshotEntry;

/**
 * Seed `snapshot` with the goal's CURRENT action statuses without publishing
 * anything. Callers must run this once, before the first call to
 * supervisor_publish_action_events(), so a supervisor that starts or
 * restarts on a goal with pre-existing RUNNING/COMPLETED/FAILED actions
 * (routine after a respawn) doesn't treat all of them as brand-new
 * transitions and flood the progress channel with duplicate events.
 *
 * @param services       Services container with the action store
 * @param goal_id        UUID of the goal
 * @param snapshot       Caller-owned array of at least SUPERVISOR_PROGRESS_SNAPSHOT_MAX entries
 * @param snapshot_count In/out: number of entries populated so far
 */
void supervisor_seed_action_snapshot(Services *services, const char *goal_id,
                                      ProgressSnapshotEntry *snapshot,
                                      size_t *snapshot_count);

/**
 * Diff the goal's current actions against `snapshot` and publish a progress
 * event (via goal_progress_publish) for each action that newly transitioned
 * into RUNNING, COMPLETED, FAILED, or SKIPPED since the last call. Updates
 * `snapshot` in place. No-op when the message store or action store is
 * unavailable.
 *
 * @param services       Services container with the message + action stores
 * @param goal_id        UUID of the goal
 * @param project        Project scope key for the progress channel
 * @param goal_name      Goal name included in published events
 * @param snapshot       Caller-owned array, previously seeded/updated by this
 *                       function or supervisor_seed_action_snapshot()
 * @param snapshot_count In/out: number of entries populated so far
 */
void supervisor_publish_action_events(Services *services, const char *goal_id,
                                       const char *project, const char *goal_name,
                                       ProgressSnapshotEntry *snapshot,
                                       size_t *snapshot_count);

/**
 * Build the initial/re-prompt message for a goal's supervisor: goal name,
 * description, plan document and progress summary (when present), goal
 * state, current world state, and action counts. Caller owns the returned
 * string.
 *
 * @param session  Agent session with services wired
 * @param goal_id  UUID of the goal
 * @return malloc'd message, or NULL if the goal can't be loaded
 */
char *build_supervisor_message(AgentSession *session, const char *goal_id);

/**
 * True when the goal is COMPLETED, or when it has no checked assertions and
 * every assertion is true in its world state. A goal with checked
 * assertions is completed only by goap check_complete.
 */
bool supervisor_goal_is_complete(AgentSession *session, const char *goal_id);

/**
 * Run the supervisor event loop for a goal.
 *
 * The supervisor drives a goal to completion as a single agent that gets
 * the goal, its acceptance criteria and the current world state, and
 * decides what to do via the goap tool. It operates as a headless REPL: no
 * stdin, just message poller notifications from worker completions.
 *
 * A goal found in PLANNING status is promoted to ACTIVE when the supervisor
 * starts (covering both a fresh goal and one left in PLANNING by an older
 * binary, with or without actions/plan_document already present).
 *
 * Lifecycle:
 *   1. Build initial message from goal state
 *   2. session_process_message() — LLM examines state, calls GOAP tools
 *   3. select() on message poller fd (no stdin)
 *   4. Worker completion → inject notification → session_continue()
 *   5. Repeat 3-4 until the goal is complete
 *
 * @param session  Initialized session with services wired and message polling started
 * @param goal_id  UUID of the goal to supervise
 * @return SUPERVISOR_EXIT_COMPLETE (0) on goal completion,
 *         SUPERVISOR_EXIT_ERROR (-1) on failure,
 *         SUPERVISOR_EXIT_CONTEXT (-3) if context window filled up (respawn needed)
 */
int supervisor_run(AgentSession *session, const char *goal_id);

#endif /* SUPERVISOR_H */
