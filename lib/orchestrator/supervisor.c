#define LOG_MODULE     LOG_MOD_GOAP
#define LOG_MODULE_STR "goap"
#include "../util/log.h"
#include "supervisor.h"
#include "orchestrator.h"
#include "goap_state.h"
#include "check_runner.h"
#include "../ipc/message_poller.h"
#include "goal_progress.h"
#include "workflow/workflow.h"
#include "../ipc/notification_formatter.h"
#include "../session/conversation_tracker.h"
#include "../tools/subagent_tool.h"
#include "db/goal_store.h"
#include "db/action_store.h"
#include "services/services.h"
#include "../ui/tui/app/ui.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_supervisor_running = 1;

/** Seconds the idle wait blocks before waking to heartbeat and re-check. */
#define SUPERVISOR_IDLE_TIMEOUT_SEC 10

#define DEAD_WORKER_REASON "worker died without reporting a result"

static void supervisor_signal_handler(int sig) {
    (void)sig;
    g_supervisor_running = 0;
}

#define UNCHECKED_DONE_RULE \
    "The goal is done when every acceptance-criteria assertion holds in the world state. "

#define CHECKED_DONE_RULE \
    "The goal is done only when a check_complete call runs every check, they all pass, " \
    "and every other assertion is true in the world state; that call marks the goal " \
    "complete. Call check_complete to evaluate the checks once the work they verify is done. "

/* The checks part of the supervisor message, or NULL for a goal without checks. */
static char *build_checks_section(goal_store_t *gs, const Goal *goal) {
    cJSON *results = check_runner_latest_results(gs, goal, true);
    if (results == NULL || cJSON_GetArraySize(results) == 0) {
        cJSON_Delete(results);
        return NULL;
    }

    size_t names_len = 0;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, results) names_len += strlen(item->string) + 2;

    char *names = calloc(names_len + 1, 1);
    char *latest = cJSON_PrintUnformatted(results);
    char *section = NULL;
    if (names != NULL && latest != NULL) {
        cJSON_ArrayForEach(item, results) {
            if (names[0] != '\0') strcat(names, ", ");
            strcat(names, item->string);
        }
        const char *fmt =
            "Checked assertions: %s. Each is decided only by running its check command; "
            "update_world_state cannot set them, and they never appear in the world state.\n"
            "Latest check results:\n%s\n\n";
        size_t size = strlen(fmt) + strlen(names) + strlen(latest) + 1;
        section = malloc(size);
        if (section != NULL) snprintf(section, size, fmt, names, latest);
    }
    free(names);
    free(latest);
    cJSON_Delete(results);
    return section;
}

char *build_supervisor_message(AgentSession *session, const char *goal_id) {
    goal_store_t *gs = services_get_goal_store(session->services);
    action_store_t *as = services_get_action_store(session->services);
    if (gs == NULL || as == NULL) return NULL;

    Goal *goal = goal_store_get(gs, goal_id);
    if (goal == NULL) return NULL;

    size_t action_count = 0;
    Action **actions = action_store_list_by_goal(as, goal_id, &action_count);

    int pending = 0, running = 0, completed = 0, failed = 0;
    for (size_t i = 0; i < action_count; i++) {
        switch (actions[i]->status) {
            case ACTION_STATUS_PENDING:   pending++;   break;
            case ACTION_STATUS_RUNNING:   running++;   break;
            case ACTION_STATUS_COMPLETED: completed++; break;
            case ACTION_STATUS_FAILED:    failed++;    break;
            case ACTION_STATUS_SKIPPED:   break;
        }
    }

    GoapProgress progress = check_runner_progress(gs, goal);
    char *checks_section = build_checks_section(gs, goal);

    size_t buf_size = 2048 + strlen(goal->name) + strlen(goal_id)
        + (checks_section ? strlen(checks_section) : 0)
        + (goal->description ? strlen(goal->description) : 0)
        + (goal->goal_state ? strlen(goal->goal_state) : 0)
        + (goal->world_state ? strlen(goal->world_state) : 0)
        + (goal->plan_document ? strlen(goal->plan_document) : 0)
        + (goal->summary ? strlen(goal->summary) : 0);
    char *msg = malloc(buf_size);
    if (msg == NULL) goto cleanup;

    int written = snprintf(msg, buf_size,
        "You are the supervisor for goal \"%s\" (ID: %s).\n\n"
        "Description: %s\n\n",
        goal->name, goal_id,
        goal->description ? goal->description : "(none)");
    if (written < 0 || (size_t)written >= buf_size) goto cleanup_msg;

    if (goal->plan_document) {
        int n = snprintf(msg + written, buf_size - written,
            "Plan document:\n%s\n\n",
            goal->plan_document);
        if (n > 0) written += n;
    }

    if (goal->summary) {
        int n = snprintf(msg + written, buf_size - written,
            "Previous progress summary:\n%s\n\n",
            goal->summary);
        if (n > 0) written += n;
    }

    if ((size_t)written >= buf_size) goto cleanup_msg;

    snprintf(msg + written, buf_size - written,
        "Goal state (acceptance criteria):\n%s\n\n"
        "Current world state:\n%s\n\n"
        "%s"
        "Progress: %d/%d assertions satisfied.\n"
        "Actions: %d pending, %d running, %d completed, %d failed (total: %zu).\n\n"
        "%s"
        "The goap tool lets you create and decompose actions, dispatch primitive actions to "
        "worker agents, read their results, update world state and check completion. Workers "
        "start with no context beyond the action and earlier action results, so make each "
        "action self-contained. Update world state only for effects you have confirmed. If the "
        "goal needs research first, save what you learn with save_plan_document: a respawned "
        "supervisor reads it when your context fills.",
        goal->goal_state ? goal->goal_state : "{}",
        goal->world_state ? goal->world_state : "{}",
        checks_section ? checks_section : "",
        progress.satisfied, progress.total,
        pending, running, completed, failed, action_count,
        checks_section ? CHECKED_DONE_RULE : UNCHECKED_DONE_RULE);

    goto cleanup;

cleanup_msg:
    free(msg);
    msg = NULL;
cleanup:
    free(checks_section);
    action_free_list(actions, action_count);
    goal_free(goal);
    return msg;
}

/**
 * Check if the goal is complete by inspecting world_state vs goal_state.
 * Pure C check — no LLM call.
 */
bool supervisor_goal_is_complete(AgentSession *session, const char *goal_id) {
    goal_store_t *gs = services_get_goal_store(session->services);
    if (gs == NULL) return false;

    Goal *goal = goal_store_get(gs, goal_id);
    if (goal == NULL) return false;

    if (goal->status == GOAL_STATUS_COMPLETED) {
        goal_free(goal);
        return true;
    }

    /* A goal with checks completes only inside check_complete, which sets
     * COMPLETED after a full passing run; nothing here may complete it. */
    if (goap_goal_has_checks(goal->goal_state)) {
        goal_free(goal);
        return false;
    }

    GoapProgress progress = goap_check_progress(goal->goal_state, goal->world_state, NULL);
    goal_free(goal);
    return progress.complete;
}

/**
 * Process pending notifications from the message poller.
 * Injects them into conversation history and calls session_continue().
 * Returns 0 on success, SUPERVISOR_EXIT_ERROR on error.
 */
static int process_notifications(AgentSession *session) {
    notification_bundle_t *bundle = notification_bundle_create(
        session->session_id, session->services);
    if (bundle == NULL) return 0;

    int result = 0;
    int total_count = notification_bundle_total_count(bundle);
    if (total_count > 0) {
        char *notification_text = notification_format_for_llm(bundle);
        if (notification_text != NULL) {
            LOG_INFO("Supervisor: processing %d incoming messages", total_count);
            append_conversation_message(&session->session_data.conversation,
                                        "user", notification_text);
            int rc = session_continue(session);
            if (rc == SESSION_CONTEXT_FULL) {
                LOG_WARN("Supervisor: session_continue returned context full");
                result = SUPERVISOR_EXIT_CONTEXT;
            } else if (rc != 0) {
                LOG_ERROR("Supervisor: session_continue returned %d", rc);
                result = SUPERVISOR_EXIT_ERROR;
            }
            free(notification_text);
        }
    }

    notification_bundle_destroy(bundle);
    return result;
}

/**
 * Record that this supervisor is still alive.
 */
static void supervisor_heartbeat(AgentSession *session, const char *goal_id) {
    goal_store_t *gs = services_get_goal_store(session->services);
    if (gs != NULL) goal_store_heartbeat(gs, goal_id, time(NULL));
}

/**
 * Is there work in flight for this goal? True when at least one action is
 * RUNNING, so a worker will report back.
 */
static bool work_in_flight(AgentSession *session, const char *goal_id) {
    action_store_t *as = services_get_action_store(session->services);
    if (as == NULL) return false;

    return action_store_count_by_status(as, goal_id, ACTION_STATUS_RUNNING) > 0;
}

SupervisorIdleAction supervisor_idle_next(SupervisorIdle *idle, bool timeout_wake,
                                           bool work_in_flight_now, int max_reprompts) {
    if (idle == NULL) return SUPERVISOR_IDLE_WAIT;

    if (work_in_flight_now) {
        idle->idle_wakes = 0;
        idle->unproductive_reprompts = 0;
        return SUPERVISOR_IDLE_WAIT;
    }

    /* Notification wakes mean something reported in; they must not shorten the
     * idle window. */
    if (!timeout_wake) return SUPERVISOR_IDLE_WAIT;

    idle->idle_wakes++;
    if (idle->idle_wakes < SUPERVISOR_IDLE_WAKES_BEFORE_REPROMPT) {
        return SUPERVISOR_IDLE_WAIT;
    }

    idle->idle_wakes = 0;
    if (idle->unproductive_reprompts >= max_reprompts) {
        return SUPERVISOR_IDLE_GIVE_UP;
    }
    idle->unproductive_reprompts++;
    return SUPERVISOR_IDLE_REPROMPT;
}

/**
 * Rebuild the fd_set with the message poller fd.
 * Returns the max fd value.
 */
static int rebuild_fd_set(fd_set *read_fds, int notify_fd) {
    FD_ZERO(read_fds);

    int max_fd = -1;
    if (notify_fd >= 0) {
        FD_SET(notify_fd, read_fds);
        max_fd = notify_fd;
    }

    return max_fd;
}

int supervisor_recover_orphaned_actions(Services *services, const char *goal_id) {
    if (services == NULL || goal_id == NULL) return -1;

    action_store_t *as = services_get_action_store(services);
    goal_store_t *gs = services_get_goal_store(services);
    if (as == NULL || gs == NULL) return -1;

    Goal *goal = goal_store_get(gs, goal_id);
    if (goal == NULL) return -1;

    size_t count = 0;
    Action **running = action_store_list_running(as, goal_id, &count);
    if (running == NULL || count == 0) {
        goal_free(goal);
        if (running) action_free_list(running, count);
        return 0;
    }

    WorkQueue *wq = work_queue_create(goal->queue_name);
    goal_free(goal);
    if (wq == NULL) {
        action_free_list(running, count);
        return -1;
    }

    int recovered = 0;
    for (size_t i = 0; i < count; i++) {
        Action *a = running[i];

        if (a->work_item_id[0] == '\0') {
            action_store_update_status(as, a->id, ACTION_STATUS_PENDING, NULL);
            recovered++;
            continue;
        }

        WorkItem *wi = work_queue_get_item(wq, a->work_item_id);
        if (wi == NULL) {
            action_store_update_status(as, a->id, ACTION_STATUS_PENDING, NULL);
            recovered++;
            continue;
        }

        switch (wi->status) {
            case WORK_ITEM_COMPLETED:
                action_store_update_status(as, a->id, ACTION_STATUS_COMPLETED,
                                           wi->result);
                recovered++;
                break;
            case WORK_ITEM_FAILED:
                action_store_update_status(as, a->id, ACTION_STATUS_FAILED,
                                           wi->error);
                recovered++;
                break;
            case WORK_ITEM_ASSIGNED: {
                /* Recovery runs when a supervisor starts, before it dispatches
                 * anything, so this item was claimed by a worker of a previous
                 * supervisor that is no longer reporting. Hand it back to the
                 * queue (or fail it once its attempts run out) instead of
                 * letting it hold a worker slot forever. */
                work_queue_fail(wq, a->work_item_id, DEAD_WORKER_REASON);
                WorkItem *after = work_queue_get_item(wq, a->work_item_id);
                bool exhausted = (after != NULL && after->status == WORK_ITEM_FAILED);
                if (after != NULL) work_item_free(after);

                if (exhausted) {
                    action_store_update_status(as, a->id, ACTION_STATUS_FAILED,
                                               DEAD_WORKER_REASON);
                } else {
                    action_store_update_status(as, a->id, ACTION_STATUS_PENDING,
                                               NULL);
                }
                recovered++;
                break;
            }
            default:
                action_store_update_status(as, a->id, ACTION_STATUS_PENDING, NULL);
                recovered++;
                break;
        }
        work_item_free(wi);
    }

    work_queue_destroy(wq);
    action_free_list(running, count);
    return recovered;
}

/**
 * Handle context-full exit: save a summary and return SUPERVISOR_EXIT_CONTEXT.
 */
static int handle_context_full_exit(AgentSession *session, const char *goal_id) {
    LOG_WARN("Supervisor: context full for goal %s", goal_id);
    goal_store_t *gs = services_get_goal_store(session->services);
    if (gs != NULL) {
        goal_store_update_summary(gs, goal_id, "Context full, respawn needed");
    }
    return SUPERVISOR_EXIT_CONTEXT;
}

/**
 * Re-prompt the model with the latest world state.
 * Returns 0 on success, SUPERVISOR_EXIT_CONTEXT when the context filled up,
 * SUPERVISOR_EXIT_ERROR otherwise.
 */
static int reprompt_with_world_state(AgentSession *session, const char *goal_id) {
    char *msg = build_supervisor_message(session, goal_id);
    if (msg == NULL) return SUPERVISOR_EXIT_ERROR;

    LOG_INFO("Supervisor: no workers running for goal %s, re-prompting with "
             "current world state", goal_id);
    int rc = session_process_message(session, msg);
    free(msg);

    if (rc == SESSION_CONTEXT_FULL) return SUPERVISOR_EXIT_CONTEXT;
    return (rc == 0) ? 0 : SUPERVISOR_EXIT_ERROR;
}

/**
 * Check whether the goal is complete; mark it COMPLETED and return
 * SUPERVISOR_EXIT_COMPLETE if so. Returns -1 when not complete yet.
 */
static int check_goal_completion(AgentSession *session, const char *goal_id) {
    if (supervisor_goal_is_complete(session, goal_id)) {
        LOG_INFO("Supervisor: goal %s complete", goal_id);
        goal_store_t *gs = services_get_goal_store(session->services);
        if (gs != NULL)
            goal_store_update_status(gs, goal_id, GOAL_STATUS_COMPLETED);
        return SUPERVISOR_EXIT_COMPLETE;
    }
    return -1;  /* not complete yet */
}

/**
 * Promote a goal left in PLANNING status to ACTIVE. Called when the
 * supervisor starts, so a goal created by (or resumed from) an older binary
 * that still used a separate plan phase becomes ACTIVE regardless of
 * whether it already has actions or a plan_document.
 */
static void supervisor_activate_goal(Services *services, const char *goal_id) {
    goal_store_t *gs = services_get_goal_store(services);
    if (gs == NULL || goal_id == NULL) return;

    Goal *goal = goal_store_get(gs, goal_id);
    if (goal == NULL) return;

    bool is_planning = (goal->status == GOAL_STATUS_PLANNING);
    goal_free(goal);

    if (is_planning) {
        LOG_INFO("Supervisor: activating PLANNING goal %s", goal_id);
        goal_store_update_status(gs, goal_id, GOAL_STATUS_ACTIVE);
    }
}

/**
 * Publish a goal-level progress event (phase/goal transitions, not tied to
 * a specific action). No-op when the message store is unavailable.
 */
static void supervisor_publish_goal_event(Services *services, const char *project,
                                           const char *goal_name, const char *event,
                                           const char *detail) {
    message_store_t *ms = services_get_message_store(services);
    if (ms == NULL || goal_name[0] == '\0') return;
    goal_progress_publish(ms, project, event, goal_name, detail);
}

/**
 * Seed `snapshot` with the goal's CURRENT action statuses without publishing
 * anything. Must run once, before the first diff, so a supervisor that
 * starts/restarts on a goal with pre-existing RUNNING/COMPLETED/FAILED
 * actions (routine after a respawn) doesn't treat all of them as brand new
 * transitions and flood the channel with duplicate events.
 */
void supervisor_seed_action_snapshot(Services *services, const char *goal_id,
                                      ProgressSnapshotEntry *snapshot,
                                      size_t *snapshot_count) {
    action_store_t *as = services_get_action_store(services);
    if (as == NULL) return;

    size_t count = 0;
    Action **actions = action_store_list_by_goal(as, goal_id, &count);
    if (actions == NULL) return;

    for (size_t i = 0; i < count && *snapshot_count < SUPERVISOR_PROGRESS_SNAPSHOT_MAX; i++) {
        size_t slot = (*snapshot_count)++;
        strncpy(snapshot[slot].id, actions[i]->id, sizeof(snapshot[slot].id) - 1);
        snapshot[slot].id[sizeof(snapshot[slot].id) - 1] = '\0';
        snapshot[slot].status = actions[i]->status;
    }

    action_free_list(actions, count);
}

/**
 * Trim the progress channel so it doesn't grow unboundedly across a
 * long-lived goal. Safe to call often (plain SQL DELETE); no-op when the
 * message store is unavailable.
 */
static void supervisor_cleanup_progress(Services *services) {
    message_store_t *ms = services_get_message_store(services);
    if (ms == NULL) return;
    goal_progress_cleanup(ms, GOAL_PROGRESS_RETENTION_SECONDS);
}

/**
 * Diff the goal's current actions against `snapshot` and publish a progress
 * event for each action that newly transitioned into RUNNING, COMPLETED,
 * FAILED, or SKIPPED since the last call. Updates `snapshot` in place.
 */
void supervisor_publish_action_events(Services *services, const char *goal_id,
                                       const char *project, const char *goal_name,
                                       ProgressSnapshotEntry *snapshot,
                                       size_t *snapshot_count) {
    message_store_t *ms = services_get_message_store(services);
    action_store_t *as = services_get_action_store(services);
    if (ms == NULL || as == NULL || goal_name == NULL || goal_name[0] == '\0') return;

    size_t count = 0;
    Action **actions = action_store_list_by_goal(as, goal_id, &count);
    if (actions == NULL) return;

    int completed = 0;
    for (size_t i = 0; i < count; i++) {
        if (actions[i]->status == ACTION_STATUS_COMPLETED) completed++;
    }

    for (size_t i = 0; i < count; i++) {
        Action *a = actions[i];

        ActionStatus prev = ACTION_STATUS_PENDING;
        bool known = false;
        size_t slot = *snapshot_count;
        for (size_t j = 0; j < *snapshot_count; j++) {
            if (strcmp(snapshot[j].id, a->id) == 0) {
                prev = snapshot[j].status;
                known = true;
                slot = j;
                break;
            }
        }
        if (!known && *snapshot_count < SUPERVISOR_PROGRESS_SNAPSHOT_MAX) {
            slot = (*snapshot_count)++;
            strncpy(snapshot[slot].id, a->id, sizeof(snapshot[slot].id) - 1);
            snapshot[slot].id[sizeof(snapshot[slot].id) - 1] = '\0';
        }
        if (slot < SUPERVISOR_PROGRESS_SNAPSHOT_MAX) snapshot[slot].status = a->status;

        if (known && prev == a->status) continue;
        if (!known && a->status == ACTION_STATUS_PENDING) continue;

        const char *desc = a->description ? a->description : "(action)";
        char detail[320];

        if (a->status == ACTION_STATUS_COMPLETED) {
            snprintf(detail, sizeof(detail), "%s (%d/%zu)", desc, completed, count);
            goal_progress_publish(ms, project, "action_finished", goal_name, detail);
        } else if (a->status == ACTION_STATUS_FAILED) {
            snprintf(detail, sizeof(detail), "%s (%d/%zu)", desc, completed, count);
            goal_progress_publish(ms, project, "action_failed", goal_name, detail);
        } else if (a->status == ACTION_STATUS_RUNNING) {
            snprintf(detail, sizeof(detail), "%s", desc);
            goal_progress_publish(ms, project, "action_started", goal_name, detail);
        } else if (a->status == ACTION_STATUS_SKIPPED) {
            snprintf(detail, sizeof(detail), "%s (%d/%zu)", desc, completed, count);
            goal_progress_publish(ms, project, "action_skipped", goal_name, detail);
        }
    }

    action_free_list(actions, count);
}

/**
 * Mark the goal FAILED (terminal) with a human-readable reason so that:
 *  - oneshot_wait_for_goals() sees a terminal state and returns 1 (exits 1), and
 *  - orchestrator_respawn_dead() stops respawning it (it only restarts
 *    PLANNING/ACTIVE goals), so a terminally-stuck goal cannot hang a one-shot run.
 * Called from the supervisor's give-up / error exits. Signal shutdowns are NOT
 * marked failed — they leave the goal ACTIVE so it can be resumed.
 */
void supervisor_mark_goal_failed(AgentSession *session, const char *goal_id,
                                        const char *reason) {
    goal_store_t *gs = services_get_goal_store(session->services);
    if (gs == NULL) return;
    goal_store_update_status(gs, goal_id, GOAL_STATUS_FAILED);
    if (reason != NULL) goal_store_update_summary(gs, goal_id, reason);
}

int supervisor_run(AgentSession *session, const char *goal_id) {
    if (session == NULL || goal_id == NULL) return SUPERVISOR_EXIT_ERROR;

    /* A goal left in PLANNING (fresh, or by an older binary that used a
     * separate plan phase, with or without actions/plan_document already
     * present) becomes ACTIVE as soon as the supervisor starts. */
    supervisor_activate_goal(session->services, goal_id);

    /* Progress events are published under the goal's name/project, fetched
     * once up front — both are immutable after goal creation. */
    char progress_goal_name[128] = {0};
    char progress_project[128] = {0};
    goal_store_t *progress_gs = services_get_goal_store(session->services);
    if (progress_gs != NULL) {
        Goal *progress_goal = goal_store_get(progress_gs, goal_id);
        if (progress_goal != NULL) {
            snprintf(progress_goal_name, sizeof(progress_goal_name), "%s", progress_goal->name);
            if (progress_goal->project != NULL) {
                snprintf(progress_project, sizeof(progress_project), "%s", progress_goal->project);
            }
            goal_free(progress_goal);
        }
    }
    ProgressSnapshotEntry progress_snapshot[SUPERVISOR_PROGRESS_SNAPSHOT_MAX];
    size_t progress_snapshot_count = 0;
    /* Seed with whatever this goal's actions already look like: on a fresh
     * goal there are none yet, but on a respawn/restart there may be
     * RUNNING/COMPLETED/FAILED actions from a previous process lifetime that
     * must NOT be replayed as new transitions. */
    supervisor_seed_action_snapshot(session->services, goal_id,
                                     progress_snapshot, &progress_snapshot_count);

    g_supervisor_running = 1;

    struct sigaction sa;
    sa.sa_handler = supervisor_signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    LOG_INFO("Supervisor started for goal %s", goal_id);

    supervisor_publish_goal_event(session->services, progress_project, progress_goal_name,
                                   "phase_started", "running");
    supervisor_cleanup_progress(session->services);

    supervisor_heartbeat(session, goal_id);

    int orphans = supervisor_recover_orphaned_actions(session->services, goal_id);
    if (orphans > 0) {
        LOG_INFO("Supervisor: recovered %d orphaned actions", orphans);
    }

    char *initial_msg = build_supervisor_message(session, goal_id);
    if (initial_msg == NULL) {
        ui_printf(UI_ERR, "Supervisor: failed to build initial message for goal %s\n", goal_id);
        supervisor_mark_goal_failed(session, goal_id,
                                     "Supervisor failed to build the initial message");
        return SUPERVISOR_EXIT_ERROR;
    }

    int rc = session_process_message(session, initial_msg);
    free(initial_msg);

    if (rc == SESSION_CONTEXT_FULL) {
        return handle_context_full_exit(session, goal_id);
    }

    if (rc != 0) {
        ui_printf(UI_ERR, "Supervisor: initial session_process_message failed (%d)\n", rc);
        supervisor_mark_goal_failed(session, goal_id,
                                     "Supervisor failed on the initial message");
        return SUPERVISOR_EXIT_ERROR;
    }

    supervisor_publish_action_events(session->services, goal_id, progress_project, progress_goal_name,
                                      progress_snapshot, &progress_snapshot_count);

    int completion = check_goal_completion(session, goal_id);
    if (completion == SUPERVISOR_EXIT_COMPLETE) {
        supervisor_publish_goal_event(session->services, progress_project, progress_goal_name,
                                       "goal_completed", "all actions complete");
        return SUPERVISOR_EXIT_COMPLETE;
    }

    int notify_fd = -1;
    if (session->message_poller != NULL) {
        notify_fd = message_poller_get_notify_fd(session->message_poller);
    }

    int consecutive_errors = 0;
    /* Single failures may be transient notification issues; give up after 3 */
    const int max_consecutive_errors = 3;
    SupervisorIdle idle = { 0, 0 };

    while (g_supervisor_running) {
        rc = 0;  /* Reset per iteration to avoid stale context-full signals */
        fd_set read_fds;
        int max_fd = rebuild_fd_set(&read_fds, notify_fd);

        struct timeval timeout;
        timeout.tv_sec = SUPERVISOR_IDLE_TIMEOUT_SEC;
        timeout.tv_usec = 0;

        int ready = select(max_fd + 1, &read_fds, NULL, NULL, &timeout);

        supervisor_heartbeat(session, goal_id);
        supervisor_cleanup_progress(session->services);

        if (ready < 0) {
            if (!g_supervisor_running) break;
            continue;
        }

        int changes = subagent_poll_all(&session->subagent_manager);
        if (changes > 0) {
            LOG_DEBUG("Supervisor: %d subagent state changes detected", changes);
        }

        if (notify_fd >= 0 && ready > 0 && FD_ISSET(notify_fd, &read_fds)) {
            message_poller_clear_notification(session->message_poller);
            rc = process_notifications(session);
        }

        /* On timeout with subagent changes, check for notifications
         * that arrived between the poller cycle and the select wake */
        if (changes > 0 && !(notify_fd >= 0 && ready > 0 &&
                             FD_ISSET(notify_fd, &read_fds))) {
            rc = process_notifications(session);
        }

        if (rc == SUPERVISOR_EXIT_CONTEXT) {
            return handle_context_full_exit(session, goal_id);
        }
        if (rc != 0) {
            consecutive_errors++;
            if (consecutive_errors >= max_consecutive_errors) {
                ui_printf(UI_ERR, "Supervisor: too many consecutive errors, exiting\n");
                supervisor_mark_goal_failed(session, goal_id,
                                             "Supervisor gave up: too many consecutive errors");
                return SUPERVISOR_EXIT_ERROR;
            }
        } else {
            consecutive_errors = 0;
        }

        /* Nothing running means nothing will report back: nudge the model
         * with the current world state rather than spinning on an empty
         * queue — but only after two idle timeouts, and only while the
         * re-prompt budget lasts. */
        SupervisorIdleAction idle_action = supervisor_idle_next(
            &idle, ready == 0, work_in_flight(session, goal_id),
            max_consecutive_errors);

        if (idle_action == SUPERVISOR_IDLE_GIVE_UP) {
            ui_printf(UI_ERR, "Supervisor: no progress after %d re-prompts for goal %s, "
                            "exiting\n", max_consecutive_errors, goal_id);
            supervisor_mark_goal_failed(session, goal_id,
                                         "Supervisor gave up: no progress after re-prompt budget");
            return SUPERVISOR_EXIT_ERROR;
        }

        if (idle_action == SUPERVISOR_IDLE_REPROMPT) {
            int reprompt_rc = reprompt_with_world_state(session, goal_id);
            if (reprompt_rc == SUPERVISOR_EXIT_CONTEXT) {
                return handle_context_full_exit(session, goal_id);
            }
            if (reprompt_rc != 0) {
                consecutive_errors++;
                if (consecutive_errors >= max_consecutive_errors) {
                    ui_printf(UI_ERR, "Supervisor: too many consecutive errors, exiting\n");
                    supervisor_mark_goal_failed(session, goal_id,
                                                 "Supervisor gave up: too many consecutive errors");
                    return SUPERVISOR_EXIT_ERROR;
                }
            } else {
                consecutive_errors = 0;
            }
            supervisor_heartbeat(session, goal_id);
        }

        supervisor_publish_action_events(session->services, goal_id, progress_project, progress_goal_name,
                                          progress_snapshot, &progress_snapshot_count);

        completion = check_goal_completion(session, goal_id);
        if (completion == SUPERVISOR_EXIT_COMPLETE) {
            supervisor_publish_goal_event(session->services, progress_project, progress_goal_name,
                                           "goal_completed", "all actions complete");
            return SUPERVISOR_EXIT_COMPLETE;
        }
    }

    LOG_INFO("Supervisor: shutting down (signal received)");
    return SUPERVISOR_EXIT_ERROR;
}
