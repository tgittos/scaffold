#include "orchestrator_tool.h"
#include "tool_param_dsl.h"
#include "tool_result_builder.h"
#include "../util/common_utils.h"
#include "db/goal_store.h"
#include "db/action_store.h"
#include "services/services.h"
#include "orchestrator/orchestrator.h"
#include "orchestrator/check_runner.h"
#include "orchestrator/supervisor.h"
#include <cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static Services *g_services = NULL;

void orchestrator_tool_set_services(Services *services) {
    g_services = services;
}

/* ========================================================================
 * Tool definitions table
 * ======================================================================== */

static const char *ORCHESTRATOR_OPERATIONS[] = {
    "list_goals", "goal_status",
    "start_goal", "pause_goal", "cancel_goal", NULL
};

static const ParamDef ORCHESTRATOR_DISPATCH_PARAMS[] = {
    {"operation", "string", "Operation to perform: list_goals, goal_status, start_goal, pause_goal, cancel_goal", ORCHESTRATOR_OPERATIONS, 1},
    {"goal_id", "string", "ID of the goal (goal_status, start_goal, pause_goal, cancel_goal)", NULL, 0},
};

static const ToolDef ORCHESTRATOR_TOOLS[] = {
    {"orchestrator", "Orchestration operations: list/start/pause/cancel goals, get goal status. Use 'operation' to select the action.",
     ORCHESTRATOR_DISPATCH_PARAMS, sizeof(ORCHESTRATOR_DISPATCH_PARAMS) / sizeof(ORCHESTRATOR_DISPATCH_PARAMS[0]), execute_orchestrator_dispatch},
};

#define ORCHESTRATOR_TOOL_COUNT (sizeof(ORCHESTRATOR_TOOLS) / sizeof(ORCHESTRATOR_TOOLS[0]))

static const OperationDispatchEntry ORCHESTRATOR_DISPATCH[] = {
    {"list_goals",   execute_list_goals},
    {"goal_status",  execute_goal_status},
    {"start_goal",   execute_start_goal},
    {"pause_goal",   execute_pause_goal},
    {"cancel_goal",  execute_cancel_goal},
};

int execute_orchestrator_dispatch(const ToolCall *tc, ToolResult *result) {
    return dispatch_by_operation(tc, result, ORCHESTRATOR_DISPATCH,
        sizeof(ORCHESTRATOR_DISPATCH) / sizeof(ORCHESTRATOR_DISPATCH[0]));
}

int register_orchestrator_tools(ToolRegistry *registry) {
    if (registry == NULL) return -1;
    int registered = register_tools_from_defs(registry, ORCHESTRATOR_TOOLS,
                                              ORCHESTRATOR_TOOL_COUNT);
    return (registered == (int)ORCHESTRATOR_TOOL_COUNT) ? 0 : -1;
}

/* ========================================================================
 * list_goals
 * ======================================================================== */

int execute_list_goals(const ToolCall *tc, ToolResult *result) {
    if (!tc || !result) return -1;
    result->tool_call_id = safe_strdup(tc->id);

    goal_store_t *gs = services_get_goal_store(g_services);
    if (!gs) {
        tool_result_set_error(result, "Goal store not available");
        return 0;
    }

    size_t count = 0;
    Goal **goals = goal_store_list_by_project(gs, goal_project_key(), &count);

    cJSON *json = cJSON_CreateObject();
    cJSON_AddBoolToObject(json, "success", cJSON_True);
    cJSON *arr = cJSON_CreateArray();

    for (size_t i = 0; i < count; i++) {
        cJSON *g = cJSON_CreateObject();
        cJSON_AddStringToObject(g, "id", goals[i]->id);
        cJSON_AddStringToObject(g, "name", goals[i]->name);
        cJSON_AddStringToObject(g, "status", goal_status_to_string(goals[i]->status));

        GoapProgress gp = check_runner_progress(gs, goals[i]);
        char progress[32];
        snprintf(progress, sizeof(progress), "%d/%d", gp.satisfied, gp.total);
        cJSON_AddStringToObject(g, "progress", progress);

        if (goals[i]->summary)
            cJSON_AddStringToObject(g, "summary", goals[i]->summary);

        cJSON_AddBoolToObject(g, "supervisor_running",
                              goals[i]->supervisor_pid > 0 ? cJSON_True : cJSON_False);

        cJSON_AddItemToArray(arr, g);
    }

    cJSON_AddItemToObject(json, "goals", arr);
    cJSON_AddNumberToObject(json, "count", (double)count);

    result->result = cJSON_PrintUnformatted(json);
    result->success = 1;

    cJSON_Delete(json);
    goal_free_list(goals, count);
    return 0;
}

/* ========================================================================
 * goal_status
 * ======================================================================== */

static cJSON *build_action_summary(const Action *a) {
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "id", a->id);
    if (a->description)
        cJSON_AddStringToObject(obj, "description", a->description);
    cJSON_AddStringToObject(obj, "status", action_status_to_string(a->status));
    cJSON_AddBoolToObject(obj, "is_compound", a->is_compound);
    if (a->role[0])
        cJSON_AddStringToObject(obj, "role", a->role);
    if (a->effects) {
        cJSON *e = cJSON_Parse(a->effects);
        if (e) cJSON_AddItemToObject(obj, "effects", e);
    }
    if (a->result) {
        size_t rlen = strlen(a->result);
        if (rlen > 200) {
            char preview[220];
            snprintf(preview, sizeof(preview), "%.200s...", a->result);
            cJSON_AddStringToObject(obj, "result_preview", preview);
        } else {
            cJSON_AddStringToObject(obj, "result_preview", a->result);
        }
    }
    return obj;
}

static void build_action_tree(cJSON *parent_arr, Action **all_actions,
                               size_t count, const char *parent_id) {
    for (size_t i = 0; i < count; i++) {
        bool matches;
        if (parent_id == NULL || parent_id[0] == '\0') {
            matches = (all_actions[i]->parent_action_id[0] == '\0');
        } else {
            matches = (strcmp(all_actions[i]->parent_action_id, parent_id) == 0);
        }
        if (!matches) continue;

        cJSON *node = build_action_summary(all_actions[i]);
        if (all_actions[i]->is_compound) {
            cJSON *children = cJSON_CreateArray();
            build_action_tree(children, all_actions, count, all_actions[i]->id);
            if (cJSON_GetArraySize(children) > 0) {
                cJSON_AddItemToObject(node, "children", children);
            } else {
                cJSON_Delete(children);
            }
        }
        cJSON_AddItemToArray(parent_arr, node);
    }
}

int execute_goal_status(const ToolCall *tc, ToolResult *result) {
    if (!tc || !result) return -1;
    result->tool_call_id = safe_strdup(tc->id);

    char *goal_id = extract_string_param(tc->arguments, "goal_id");
    if (!goal_id) {
        tool_result_set_error(result, "Missing required parameter: goal_id");
        return 0;
    }

    goal_store_t *gs = services_get_goal_store(g_services);
    action_store_t *as = services_get_action_store(g_services);
    if (!gs || !as) {
        tool_result_set_error(result, "Stores not available");
        free(goal_id);
        return 0;
    }

    Goal *goal = goal_store_get(gs, goal_id);
    if (!goal) {
        tool_result_set_error(result, "Goal not found");
        free(goal_id);
        return 0;
    }

    cJSON *json = cJSON_CreateObject();
    cJSON_AddBoolToObject(json, "success", cJSON_True);
    cJSON_AddStringToObject(json, "id", goal->id);
    cJSON_AddStringToObject(json, "name", goal->name);
    if (goal->description)
        cJSON_AddStringToObject(json, "description", goal->description);
    cJSON_AddStringToObject(json, "status", goal_status_to_string(goal->status));

    if (goal->goal_state) {
        cJSON *gst = cJSON_Parse(goal->goal_state);
        if (gst) cJSON_AddItemToObject(json, "goal_state", gst);
    }
    if (goal->world_state) {
        cJSON *wst = cJSON_Parse(goal->world_state);
        if (wst) cJSON_AddItemToObject(json, "world_state", wst);
    }

    cJSON *checks = check_runner_latest_results(gs, goal, false);
    if (checks) cJSON_AddItemToObject(json, "checks", checks);

    GoapProgress gp = check_runner_progress(gs, goal);
    cJSON_AddNumberToObject(json, "assertions_satisfied", gp.satisfied);
    cJSON_AddNumberToObject(json, "assertions_total", gp.total);

    if (goal->summary)
        cJSON_AddStringToObject(json, "summary", goal->summary);
    cJSON_AddNumberToObject(json, "supervisor_pid", (double)goal->supervisor_pid);

    /* Action counts by status */
    cJSON *counts = cJSON_CreateObject();
    cJSON_AddNumberToObject(counts, "pending",
        (double)action_store_count_by_status(as, goal_id, ACTION_STATUS_PENDING));
    cJSON_AddNumberToObject(counts, "running",
        (double)action_store_count_by_status(as, goal_id, ACTION_STATUS_RUNNING));
    cJSON_AddNumberToObject(counts, "completed",
        (double)action_store_count_by_status(as, goal_id, ACTION_STATUS_COMPLETED));
    cJSON_AddNumberToObject(counts, "failed",
        (double)action_store_count_by_status(as, goal_id, ACTION_STATUS_FAILED));
    cJSON_AddNumberToObject(counts, "skipped",
        (double)action_store_count_by_status(as, goal_id, ACTION_STATUS_SKIPPED));
    cJSON_AddItemToObject(json, "action_counts", counts);

    /* Action tree */
    size_t action_count = 0;
    Action **actions = action_store_list_by_goal(as, goal_id, &action_count);
    cJSON *tree = cJSON_CreateArray();
    build_action_tree(tree, actions, action_count, NULL);
    cJSON_AddItemToObject(json, "action_tree", tree);
    action_free_list(actions, action_count);

    result->result = cJSON_PrintUnformatted(json);
    result->success = 1;

    cJSON_Delete(json);
    goal_free(goal);
    free(goal_id);
    return 0;
}

/* ========================================================================
 * start_goal
 * ======================================================================== */

int execute_start_goal(const ToolCall *tc, ToolResult *result) {
    if (!tc || !result) return -1;
    result->tool_call_id = safe_strdup(tc->id);

    char *goal_id = extract_string_param(tc->arguments, "goal_id");
    if (!goal_id) {
        tool_result_set_error(result, "Missing required parameter: goal_id");
        return 0;
    }

    goal_store_t *gs = services_get_goal_store(g_services);
    if (!gs) {
        tool_result_set_error(result, "Goal store not available");
        free(goal_id);
        return 0;
    }

    Goal *goal = goal_store_get(gs, goal_id);
    if (!goal) {
        tool_result_set_error(result, "Goal not found");
        free(goal_id);
        return 0;
    }

    if (goal->status != GOAL_STATUS_PLANNING && goal->status != GOAL_STATUS_PAUSED) {
        char err[128];
        snprintf(err, sizeof(err), "Cannot start goal in %s status (must be planning or paused)",
                 goal_status_to_string(goal->status));
        tool_result_set_error(result, err);
        goal_free(goal);
        free(goal_id);
        return 0;
    }

    if (orchestrator_supervisor_alive(goal, time(NULL))) {
        tool_result_set_error(result, "Supervisor already running for this goal");
        goal_free(goal);
        free(goal_id);
        return 0;
    }

    GoalStatus original_status = goal->status;
    goal_free(goal);
    goal = NULL;

    /* The supervisor runs as a single agent with no separate plan phase, so
     * start_goal always activates the goal before spawning. */
    int activate_rc = goal_store_update_status(gs, goal_id, GOAL_STATUS_ACTIVE);
    if (activate_rc != 0) {
        tool_result_set_error(result, "Failed to activate goal");
        free(goal_id);
        return 0;
    }

    int rc = orchestrator_spawn_supervisor(gs, goal_id);
    if (rc != 0) {
        tool_result_set_error(result, "Failed to spawn supervisor");
        goal_store_update_status(gs, goal_id, original_status);
        free(goal_id);
        return 0;
    }

    /* Re-read to get the updated PID and current status */
    goal = goal_store_get(gs, goal_id);

    const char *status_str = goal ? goal_status_to_string(goal->status) : "unknown";

    cJSON *json = cJSON_CreateObject();
    cJSON_AddBoolToObject(json, "success", cJSON_True);
    cJSON_AddStringToObject(json, "goal_id", goal_id);
    cJSON_AddStringToObject(json, "status", status_str);
    if (goal)
        cJSON_AddNumberToObject(json, "supervisor_pid", (double)goal->supervisor_pid);

    result->result = cJSON_PrintUnformatted(json);
    result->success = 1;

    cJSON_Delete(json);
    goal_free(goal);
    free(goal_id);
    return 0;
}

/* ========================================================================
 * pause_goal
 * ======================================================================== */

int execute_pause_goal(const ToolCall *tc, ToolResult *result) {
    if (!tc || !result) return -1;
    result->tool_call_id = safe_strdup(tc->id);

    char *goal_id = extract_string_param(tc->arguments, "goal_id");
    if (!goal_id) {
        tool_result_set_error(result, "Missing required parameter: goal_id");
        return 0;
    }

    goal_store_t *gs = services_get_goal_store(g_services);
    if (!gs) {
        tool_result_set_error(result, "Goal store not available");
        free(goal_id);
        return 0;
    }

    Goal *goal = goal_store_get(gs, goal_id);
    if (!goal) {
        tool_result_set_error(result, "Goal not found");
        free(goal_id);
        return 0;
    }

    if (goal->status != GOAL_STATUS_ACTIVE) {
        char err[128];
        snprintf(err, sizeof(err), "Cannot pause goal in %s status (must be active)",
                 goal_status_to_string(goal->status));
        tool_result_set_error(result, err);
        goal_free(goal);
        free(goal_id);
        return 0;
    }

    /* Kill supervisor — orchestrator_kill_supervisor updates status to PAUSED */
    int rc = orchestrator_kill_supervisor(gs, goal_id);
    goal_free(goal);

    if (rc == 0) {
        cJSON *json = cJSON_CreateObject();
        cJSON_AddBoolToObject(json, "success", cJSON_True);
        cJSON_AddStringToObject(json, "goal_id", goal_id);
        cJSON_AddStringToObject(json, "status", "paused");
        result->result = cJSON_PrintUnformatted(json);
        result->success = 1;
        cJSON_Delete(json);
    } else {
        tool_result_set_error(result, "Failed to pause goal (no supervisor running?)");
    }

    free(goal_id);
    return 0;
}

/* ========================================================================
 * cancel_goal
 * ======================================================================== */

int execute_cancel_goal(const ToolCall *tc, ToolResult *result) {
    if (!tc || !result) return -1;
    result->tool_call_id = safe_strdup(tc->id);

    char *goal_id = extract_string_param(tc->arguments, "goal_id");
    if (!goal_id) {
        tool_result_set_error(result, "Missing required parameter: goal_id");
        return 0;
    }

    goal_store_t *gs = services_get_goal_store(g_services);
    if (!gs) {
        tool_result_set_error(result, "Goal store not available");
        free(goal_id);
        return 0;
    }

    Goal *goal = goal_store_get(gs, goal_id);
    if (!goal) {
        tool_result_set_error(result, "Goal not found");
        free(goal_id);
        return 0;
    }

    if (goal->status == GOAL_STATUS_COMPLETED || goal->status == GOAL_STATUS_FAILED) {
        char err[128];
        snprintf(err, sizeof(err), "Goal already in terminal state: %s",
                 goal_status_to_string(goal->status));
        tool_result_set_error(result, err);
        goal_free(goal);
        free(goal_id);
        return 0;
    }

    /* Kill supervisor if running */
    if (goal->supervisor_pid > 0) {
        orchestrator_kill_supervisor(gs, goal_id);
    }

    goal_store_update_status(gs, goal_id, GOAL_STATUS_FAILED);
    goal_free(goal);

    cJSON *json = cJSON_CreateObject();
    cJSON_AddBoolToObject(json, "success", cJSON_True);
    cJSON_AddStringToObject(json, "goal_id", goal_id);
    cJSON_AddStringToObject(json, "status", "failed");
    result->result = cJSON_PrintUnformatted(json);
    result->success = 1;

    cJSON_Delete(json);
    free(goal_id);
    return 0;
}
