#include "goap_tools.h"
#include "subagent_tool.h"
#include "tool_param_dsl.h"
#include "tool_result_builder.h"
#include "../util/common_utils.h"
#include "../util/uuid_utils.h"
#include "../util/executable_path.h"
#include "../util/config.h"
#include "db/goal_store.h"
#include "db/action_store.h"
#include "services/services.h"
#include "workflow/workflow.h"
#include "orchestrator/role_prompts.h"
#include "orchestrator/goap_state.h"
#include "orchestrator/check_runner.h"
#include <defaults.h>
#include <cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAX_RESULT_PREVIEW 4000

static Services *g_services = NULL;
static SubagentManager *g_subagent_manager = NULL;

void goap_tools_set_services(Services *services) {
    g_services = services;
}

void goap_tools_set_subagent_manager(SubagentManager *mgr) {
    g_subagent_manager = mgr;
}

/* ========================================================================
 * Parameter definitions
 * ======================================================================== */


/* ========================================================================
 * Tool definitions table
 * ======================================================================== */

static const char *GOAP_OPERATIONS[] = {
    "get_goal", "list_actions", "create_goal", "create_actions",
    "update_action", "dispatch_action", "update_world_state",
    "check_complete", "get_action_results", "save_plan_document", NULL
};

static const ParamDef GOAP_DISPATCH_PARAMS[] = {
    {"operation", "string", "Operation to perform: get_goal, list_actions, create_goal, create_actions, update_action, dispatch_action, update_world_state, check_complete, get_action_results, save_plan_document", GOAP_OPERATIONS, 1},
    {"goal_id", "string", "ID of the goal", NULL, 0},
    {"name", "string", "Short name for the goal (create_goal)", NULL, 0},
    {"description", "string", "Full goal description (create_goal)", NULL, 0},
    {"goal_state", "object", "Acceptance criteria (create_goal): an object of named assertions. A value of true is set by update_world_state, e.g. {\"schema_created\": true}. A value of {\"check\": \"<shell command>\"} is decided by running the command in the project directory, exit 0 meaning it holds, e.g. {\"tests_pass\": {\"check\": \"make test\"}}; it cannot be set with update_world_state, and a goal with checks completes only when check_complete runs every check and they all pass. Prefer checks for anything a command can verify.", NULL, 0},
    {"queue_name", "string", "Work queue name (create_goal)", NULL, 0},
    {"persistent", "boolean", "If true, goal stays ACTIVE across wake cycles (create_goal)", NULL, 0},
    {"actions", "array", "Array of action objects (create_actions)", NULL, 0},
    {"action_id", "string", "ID of the action (update_action, dispatch_action)", NULL, 0},
    {"status", "string", "Action status: pending, running, completed, failed, skipped (update_action, list_actions)", NULL, 0},
    {"result", "string", "Result text (update_action)", NULL, 0},
    {"assertions", "object", "Boolean assertion key/value pairs (update_world_state)", NULL, 0},
    {"summary", "string", "Progress notes (update_world_state)", NULL, 0},
    {"parent_action_id", "string", "Filter by parent action (list_actions)", NULL, 0},
    {"action_ids", "array", "Specific action IDs to get results for (get_action_results)", NULL, 0},
    {"plan_document", "string", "Plan document text (save_plan_document)", NULL, 0},
};

static const ToolDef GOAP_TOOLS[] = {
    {"goap", "Goal-Oriented Action Planning: create/manage goals, create/update/dispatch actions, update world state, check completion, save plan documents. Use 'operation' to select the action.",
     GOAP_DISPATCH_PARAMS, sizeof(GOAP_DISPATCH_PARAMS) / sizeof(GOAP_DISPATCH_PARAMS[0]), execute_goap_dispatch},
};

#define GOAP_TOOL_COUNT (sizeof(GOAP_TOOLS) / sizeof(GOAP_TOOLS[0]))

static const OperationDispatchEntry GOAP_DISPATCH[] = {
    {"get_goal",          execute_goap_get_goal},
    {"list_actions",      execute_goap_list_actions},
    {"create_goal",       execute_goap_create_goal},
    {"create_actions",    execute_goap_create_actions},
    {"update_action",     execute_goap_update_action},
    {"dispatch_action",   execute_goap_dispatch_action},
    {"update_world_state", execute_goap_update_world_state},
    {"check_complete",    execute_goap_check_complete},
    {"get_action_results", execute_goap_get_action_results},
    {"save_plan_document", execute_goap_save_plan_document},
};

int execute_goap_dispatch(const ToolCall *tc, ToolResult *result) {
    return dispatch_by_operation(tc, result, GOAP_DISPATCH,
        sizeof(GOAP_DISPATCH) / sizeof(GOAP_DISPATCH[0]));
}

int register_goap_tools(ToolRegistry *registry) {
    if (registry == NULL) return -1;
    int registered = register_tools_from_defs(registry, GOAP_TOOLS, GOAP_TOOL_COUNT);
    return (registered == (int)GOAP_TOOL_COUNT) ? 0 : -1;
}

/* ========================================================================
 * Helpers
 * ======================================================================== */

static bool is_valid_action_status(const char *s) {
    return s && (strcmp(s, "pending") == 0 || strcmp(s, "running") == 0 ||
                 strcmp(s, "completed") == 0 || strcmp(s, "failed") == 0 ||
                 strcmp(s, "skipped") == 0);
}

static cJSON *action_to_json(const Action *a) {
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "id", a->id);
    cJSON_AddStringToObject(obj, "goal_id", a->goal_id);
    if (a->parent_action_id[0])
        cJSON_AddStringToObject(obj, "parent_action_id", a->parent_action_id);
    if (a->description)
        cJSON_AddStringToObject(obj, "description", a->description);
    cJSON_AddStringToObject(obj, "status", action_status_to_string(a->status));
    cJSON_AddBoolToObject(obj, "is_compound", a->is_compound);
    if (a->role[0])
        cJSON_AddStringToObject(obj, "role", a->role);
    if (a->preconditions) {
        cJSON *p = cJSON_Parse(a->preconditions);
        if (p) cJSON_AddItemToObject(obj, "preconditions", p);
    }
    if (a->effects) {
        cJSON *e = cJSON_Parse(a->effects);
        if (e) cJSON_AddItemToObject(obj, "effects", e);
    }
    if (a->result)
        cJSON_AddStringToObject(obj, "result", a->result);
    cJSON_AddNumberToObject(obj, "attempt_count", a->attempt_count);
    return obj;
}

/* ========================================================================
 * goap_get_goal
 * ======================================================================== */

int execute_goap_get_goal(const ToolCall *tc, ToolResult *result) {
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
    free(goal_id);
    if (!goal) {
        tool_result_set_error(result, "Goal not found");
        return 0;
    }

    cJSON *json = cJSON_CreateObject();
    cJSON_AddBoolToObject(json, "success", cJSON_True);
    cJSON_AddStringToObject(json, "id", goal->id);
    cJSON_AddStringToObject(json, "name", goal->name);
    if (goal->description)
        cJSON_AddStringToObject(json, "description", goal->description);
    cJSON_AddStringToObject(json, "status", goal_status_to_string(goal->status));
    if (goal->queue_name[0])
        cJSON_AddStringToObject(json, "queue_name", goal->queue_name);
    if (goal->summary)
        cJSON_AddStringToObject(json, "summary", goal->summary);
    if (goal->plan_document)
        cJSON_AddStringToObject(json, "plan_document", goal->plan_document);

    if (goal->goal_state) {
        cJSON *gs_obj = cJSON_Parse(goal->goal_state);
        if (gs_obj) cJSON_AddItemToObject(json, "goal_state", gs_obj);
        else cJSON_AddStringToObject(json, "goal_state_raw", goal->goal_state);
    }
    if (goal->world_state) {
        cJSON *ws_obj = cJSON_Parse(goal->world_state);
        if (ws_obj) cJSON_AddItemToObject(json, "world_state", ws_obj);
        else cJSON_AddStringToObject(json, "world_state_raw", goal->world_state);
    }

    cJSON *checks = check_runner_latest_results(gs, goal, false);
    if (checks) cJSON_AddItemToObject(json, "checks", checks);

    cJSON_AddNumberToObject(json, "supervisor_pid", (double)goal->supervisor_pid);

    result->result = cJSON_PrintUnformatted(json);
    result->success = 1;
    cJSON_Delete(json);
    goal_free(goal);
    return 0;
}

/* ========================================================================
 * goap_list_actions
 * ======================================================================== */

int execute_goap_list_actions(const ToolCall *tc, ToolResult *result) {
    if (!tc || !result) return -1;
    result->tool_call_id = safe_strdup(tc->id);

    char *goal_id = extract_string_param(tc->arguments, "goal_id");
    if (!goal_id) {
        tool_result_set_error(result, "Missing required parameter: goal_id");
        return 0;
    }

    char *status_str = extract_string_param(tc->arguments, "status");
    char *parent_id = extract_string_param(tc->arguments, "parent_action_id");

    if (status_str && !is_valid_action_status(status_str)) {
        tool_result_set_error(result, "Invalid status filter (must be: pending, running, completed, failed, skipped)");
        free(goal_id);
        free(status_str);
        free(parent_id);
        return 0;
    }

    action_store_t *as = services_get_action_store(g_services);
    if (!as) {
        tool_result_set_error(result, "Action store not available");
        free(goal_id);
        free(status_str);
        free(parent_id);
        return 0;
    }

    Action **actions = NULL;
    size_t count = 0;

    if (parent_id) {
        actions = action_store_list_children(as, parent_id, &count);
    } else {
        actions = action_store_list_by_goal(as, goal_id, &count);
    }

    bool has_status_filter = (status_str != NULL);
    ActionStatus filter_status = has_status_filter ? action_status_from_string(status_str) : 0;

    cJSON *json = cJSON_CreateObject();
    cJSON_AddBoolToObject(json, "success", cJSON_True);
    cJSON *arr = cJSON_CreateArray();

    for (size_t i = 0; i < count; i++) {
        if (has_status_filter && actions[i]->status != filter_status)
            continue;
        cJSON_AddItemToArray(arr, action_to_json(actions[i]));
    }

    cJSON_AddItemToObject(json, "actions", arr);
    cJSON_AddNumberToObject(json, "count", cJSON_GetArraySize(arr));

    result->result = cJSON_PrintUnformatted(json);
    result->success = 1;

    cJSON_Delete(json);
    action_free_list(actions, count);
    free(goal_id);
    free(status_str);
    free(parent_id);
    return 0;
}

/* ========================================================================
 * goap_create_goal
 * ======================================================================== */

int execute_goap_create_goal(const ToolCall *tc, ToolResult *result) {
    if (!tc || !result) return -1;
    result->tool_call_id = safe_strdup(tc->id);

    cJSON *args = cJSON_Parse(tc->arguments);
    if (!args) {
        tool_result_set_error(result, "Invalid JSON arguments");
        return 0;
    }

    const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(args, "name"));
    const char *description = cJSON_GetStringValue(cJSON_GetObjectItem(args, "description"));
    const char *queue_name = cJSON_GetStringValue(cJSON_GetObjectItem(args, "queue_name"));

    if (!name || !description) {
        tool_result_set_error(result, "Missing required parameters: name, description");
        cJSON_Delete(args);
        return 0;
    }

    /* goal_state can be a JSON object (LLM sends it directly) or a string */
    char *goal_state_str = NULL;
    cJSON *gs_item = cJSON_GetObjectItem(args, "goal_state");
    if (gs_item) {
        cJSON *parsed = cJSON_IsString(gs_item)
            ? cJSON_Parse(cJSON_GetStringValue(gs_item)) : NULL;
        const char *err = goap_validate_goal_state(parsed ? parsed : gs_item);
        if (err == NULL) {
            goal_state_str = cJSON_PrintUnformatted(parsed ? parsed : gs_item);
        }
        cJSON_Delete(parsed);
        if (err != NULL) {
            tool_result_set_error(result, err);
            cJSON_Delete(args);
            return 0;
        }
    }

    /* Auto-generate queue name if not provided */
    char queue_buf[64] = {0};
    if (!queue_name) {
        char uuid_buf[40];
        uuid_generate_v4(uuid_buf);
        snprintf(queue_buf, sizeof(queue_buf), "goal_%.32s", uuid_buf);
        queue_name = queue_buf;
    }

    goal_store_t *store = services_get_goal_store(g_services);
    if (!store) {
        tool_result_set_error(result, "Goal store not available");
        free(goal_state_str);
        cJSON_Delete(args);
        return 0;
    }

    char goal_id[40] = {0};
    int rc = goal_store_insert(store, name, description, goal_state_str, queue_name, goal_id);

    if (rc == 0) {
        const char *status_str = "planning";
        cJSON *persistent = cJSON_GetObjectItem(args, "persistent");
        if (cJSON_IsTrue(persistent)) {
            if (goal_store_update_status(store, goal_id, GOAL_STATUS_ACTIVE) != 0) {
                tool_result_set_error(result, "Goal created but failed to set active status");
                free(goal_state_str);
                cJSON_Delete(args);
                return 0;
            }
            status_str = "active";
        }

        cJSON *resp = cJSON_CreateObject();
        cJSON_AddBoolToObject(resp, "success", cJSON_True);
        cJSON_AddStringToObject(resp, "goal_id", goal_id);
        cJSON_AddStringToObject(resp, "queue_name", queue_name);
        cJSON_AddStringToObject(resp, "status", status_str);
        result->result = cJSON_PrintUnformatted(resp);
        result->success = 1;
        cJSON_Delete(resp);
    } else {
        tool_result_set_error(result, "Failed to create goal");
    }

    free(goal_state_str);
    cJSON_Delete(args);
    return 0;
}

/* ========================================================================
 * goap_create_actions
 * ======================================================================== */

int execute_goap_create_actions(const ToolCall *tc, ToolResult *result) {
    if (!tc || !result) return -1;
    result->tool_call_id = safe_strdup(tc->id);

    cJSON *args = cJSON_Parse(tc->arguments);
    if (!args) {
        tool_result_set_error(result, "Invalid JSON arguments");
        return 0;
    }

    const char *goal_id = cJSON_GetStringValue(cJSON_GetObjectItem(args, "goal_id"));
    cJSON *actions_arr = cJSON_GetObjectItem(args, "actions");

    if (!goal_id || !actions_arr || !cJSON_IsArray(actions_arr)) {
        tool_result_set_error(result, "Missing required parameters: goal_id, actions (array)");
        cJSON_Delete(args);
        return 0;
    }

    action_store_t *as = services_get_action_store(g_services);
    if (!as) {
        tool_result_set_error(result, "Action store not available");
        cJSON_Delete(args);
        return 0;
    }

    /* Load existing actions so we can detect duplicate descriptions. */
    size_t existing_count = 0;
    Action **existing_actions = action_store_list_by_goal(as, goal_id, &existing_count);

    cJSON *ids  = cJSON_CreateArray();
    cJSON *dups = cJSON_CreateArray();
    int failed  = 0;

    cJSON *action_obj;
    cJSON_ArrayForEach(action_obj, actions_arr) {
        const char *desc = cJSON_GetStringValue(
            cJSON_GetObjectItem(action_obj, "description"));
        const char *parent = cJSON_GetStringValue(
            cJSON_GetObjectItem(action_obj, "parent_action_id"));
        const char *role = cJSON_GetStringValue(
            cJSON_GetObjectItem(action_obj, "role"));

        cJSON *precond = cJSON_GetObjectItem(action_obj, "preconditions");
        char *precond_str = (precond && cJSON_IsArray(precond))
            ? cJSON_PrintUnformatted(precond) : safe_strdup("[]");

        cJSON *effects = cJSON_GetObjectItem(action_obj, "effects");
        char *effects_str = (effects && cJSON_IsArray(effects))
            ? cJSON_PrintUnformatted(effects) : safe_strdup("[]");

        cJSON *compound = cJSON_GetObjectItem(action_obj, "is_compound");
        bool is_compound = cJSON_IsTrue(compound);

        if (!desc) {
            failed++;
            free(precond_str);
            free(effects_str);
            continue;
        }

        /* Reject duplicate: description already exists for this goal. */
        bool is_dup = false;
        for (size_t ei = 0; ei < existing_count; ei++) {
            if (existing_actions[ei]->description != NULL &&
                strcmp(existing_actions[ei]->description, desc) == 0) {
                is_dup = true;
                break;
            }
        }
        if (is_dup) {
            cJSON_AddItemToArray(dups, cJSON_CreateString(desc));
            free(precond_str);
            free(effects_str);
            continue;
        }

        char out_id[40] = {0};
        int rc = action_store_insert(as, goal_id, parent, desc,
                                     precond_str, effects_str,
                                     is_compound, role, out_id);
        if (rc == 0) {
            cJSON_AddItemToArray(ids, cJSON_CreateString(out_id));
        } else {
            failed++;
        }

        free(precond_str);
        free(effects_str);
    }

    if (existing_actions != NULL)
        action_free_list(existing_actions, existing_count);

    int created   = cJSON_GetArraySize(ids);
    int dup_count = cJSON_GetArraySize(dups);
    bool ok = (created > 0 || (failed == 0 && dup_count == 0));

    cJSON *json = cJSON_CreateObject();
    if (ok)
        cJSON_AddBoolToObject(json, "success", cJSON_True);
    else
        cJSON_AddFalseToObject(json, "success");
    cJSON_AddItemToObject(json, "action_ids", ids);
    cJSON_AddNumberToObject(json, "created", created);
    if (failed > 0)
        cJSON_AddNumberToObject(json, "failed", failed);
    if (dup_count > 0) {
        cJSON_AddItemToObject(json, "duplicates", dups);
        /* Build a human-readable warning so the agent sees the problem. */
        char warn_buf[512];
        int wlen = snprintf(warn_buf, sizeof(warn_buf),
            "%d duplicate(s) skipped: ", dup_count);
        int first = 1;
        cJSON *dup_arr = cJSON_GetObjectItem(json, "duplicates");
        cJSON *d;
        cJSON_ArrayForEach(d, dup_arr) {
            const char *s = cJSON_GetStringValue(d);
            if (s != NULL && wlen < (int)sizeof(warn_buf) - 2) {
                if (!first)
                    wlen += snprintf(warn_buf + wlen, sizeof(warn_buf) - (size_t)wlen, ", ");
                wlen += snprintf(warn_buf + wlen, sizeof(warn_buf) - (size_t)wlen, "\"%s\"", s);
                first = 0;
            }
        }
        cJSON_AddStringToObject(json, "warning", warn_buf);
    } else {
        cJSON_Delete(dups);
    }

    result->result = cJSON_PrintUnformatted(json);
    result->success = ok ? 1 : 0;

    cJSON_Delete(json);
    cJSON_Delete(args);
    return 0;
}

/* ========================================================================
 * goap_update_action
 * ======================================================================== */

int execute_goap_update_action(const ToolCall *tc, ToolResult *result) {
    if (!tc || !result) return -1;
    result->tool_call_id = safe_strdup(tc->id);

    char *action_id = extract_string_param(tc->arguments, "action_id");
    char *status_str = extract_string_param(tc->arguments, "status");
    char *result_text = extract_string_param(tc->arguments, "result");

    if (!action_id || !status_str) {
        tool_result_set_error(result, "Missing required parameters: action_id, status");
        free(action_id);
        free(status_str);
        free(result_text);
        return 0;
    }

    if (!is_valid_action_status(status_str)) {
        tool_result_set_error(result, "Invalid status (must be: pending, running, completed, failed, skipped)");
        free(action_id);
        free(status_str);
        free(result_text);
        return 0;
    }

    action_store_t *as = services_get_action_store(g_services);
    if (!as) {
        tool_result_set_error(result, "Action store not available");
        free(action_id);
        free(status_str);
        free(result_text);
        return 0;
    }

    ActionStatus status = action_status_from_string(status_str);
    int rc = action_store_update_status(as, action_id, status, result_text);

    if (rc == 0) {
        cJSON *resp = cJSON_CreateObject();
        cJSON_AddBoolToObject(resp, "success", cJSON_True);
        cJSON_AddStringToObject(resp, "action_id", action_id);
        cJSON_AddStringToObject(resp, "status", action_status_to_string(status));
        result->result = cJSON_PrintUnformatted(resp);
        result->success = 1;
        cJSON_Delete(resp);
    } else {
        tool_result_set_error(result, "Failed to update action");
    }

    free(action_id);
    free(status_str);
    free(result_text);
    return 0;
}

/* ========================================================================
 * goap_dispatch_action (worker spawning)
 * ======================================================================== */

static char *build_work_context(const Goal *goal, action_store_t *as,
                                Action *action) {

    cJSON *ctx = cJSON_CreateObject();
    cJSON_AddStringToObject(ctx, "goal",
        goal->description ? goal->description : goal->name);
    cJSON_AddStringToObject(ctx, "action", action->description);
    cJSON_AddStringToObject(ctx, "role",
        action->role[0] ? action->role : "implementation");

    if (goal->world_state) {
        cJSON *ws = cJSON_Parse(goal->world_state);
        if (ws) cJSON_AddItemToObject(ctx, "world_state", ws);
    }

    /* Include plan guidance from planning phase if available */
    if (goal->plan_document) {
        size_t plen = strlen(goal->plan_document);
        if (plen > MAX_RESULT_PREVIEW) {
            char *trunc = malloc(MAX_RESULT_PREVIEW + 20);
            if (trunc) {
                snprintf(trunc, MAX_RESULT_PREVIEW + 20,
                         "%.*s...[truncated]",
                         (int)MAX_RESULT_PREVIEW, goal->plan_document);
                cJSON_AddStringToObject(ctx, "plan_guidance", trunc);
                free(trunc);
            }
        } else {
            cJSON_AddStringToObject(ctx, "plan_guidance", goal->plan_document);
        }
    }

    /* Collect results from completed actions whose effects overlap with
       this action's preconditions — the prerequisite chain. */
    if (action->preconditions) {
        cJSON *prereqs = cJSON_Parse(action->preconditions);
        if (prereqs && cJSON_IsArray(prereqs) && cJSON_GetArraySize(prereqs) > 0) {
            cJSON *prereq_results = cJSON_CreateObject();
            size_t all_count = 0;
            Action **all_actions = action_store_list_by_goal(as, action->goal_id, &all_count);

            for (size_t i = 0; i < all_count; i++) {
                if (all_actions[i]->status != ACTION_STATUS_COMPLETED) continue;
                if (!all_actions[i]->result || !all_actions[i]->effects) continue;

                cJSON *effects = cJSON_Parse(all_actions[i]->effects);
                if (!effects || !cJSON_IsArray(effects)) {
                    cJSON_Delete(effects);
                    continue;
                }

                bool overlap = false;
                cJSON *eff;
                cJSON_ArrayForEach(eff, effects) {
                    if (!cJSON_IsString(eff)) continue;
                    cJSON *pre;
                    cJSON_ArrayForEach(pre, prereqs) {
                        if (cJSON_IsString(pre) &&
                            strcmp(pre->valuestring, eff->valuestring) == 0) {
                            overlap = true;
                            break;
                        }
                    }
                    if (overlap) break;
                }
                cJSON_Delete(effects);

                if (overlap) {
                    size_t rlen = strlen(all_actions[i]->result);
                    if (rlen > MAX_RESULT_PREVIEW) {
                        char *trunc = malloc(MAX_RESULT_PREVIEW + 20);
                        if (trunc) {
                            snprintf(trunc, MAX_RESULT_PREVIEW + 20,
                                     "%.*s...[truncated]",
                                     (int)MAX_RESULT_PREVIEW,
                                     all_actions[i]->result);
                            cJSON_AddStringToObject(prereq_results,
                                all_actions[i]->id, trunc);
                            free(trunc);
                        }
                    } else {
                        cJSON_AddStringToObject(prereq_results,
                            all_actions[i]->id, all_actions[i]->result);
                    }
                }
            }

            if (cJSON_GetArraySize(prereq_results) > 0) {
                cJSON_AddItemToObject(ctx, "prerequisite_results", prereq_results);
            } else {
                cJSON_Delete(prereq_results);
            }
            action_free_list(all_actions, all_count);
        }
        cJSON_Delete(prereqs);
    }

    char *context_str = cJSON_PrintUnformatted(ctx);
    cJSON_Delete(ctx);
    return context_str;
}

int execute_goap_dispatch_action(const ToolCall *tc, ToolResult *result) {
    if (!tc || !result) return -1;
    result->tool_call_id = safe_strdup(tc->id);

    char *action_id = extract_string_param(tc->arguments, "action_id");
    if (!action_id) {
        tool_result_set_error(result, "Missing required parameter: action_id");
        return 0;
    }

    action_store_t *as = services_get_action_store(g_services);
    goal_store_t *gs = services_get_goal_store(g_services);
    if (!as || !gs) {
        tool_result_set_error(result, "Stores not available");
        free(action_id);
        return 0;
    }

    Action *action = action_store_get(as, action_id);
    if (!action) {
        tool_result_set_error(result, "Action not found");
        free(action_id);
        return 0;
    }

    if (action->is_compound) {
        tool_result_set_error(result, "Cannot dispatch compound action - decompose it first");
        action_free(action);
        free(action_id);
        return 0;
    }

    if (action->status != ACTION_STATUS_PENDING) {
        tool_result_set_error(result, "Action is not pending");
        action_free(action);
        free(action_id);
        return 0;
    }

    /* Check worker capacity */
    int running = action_store_count_by_status(as, action->goal_id,
                                                ACTION_STATUS_RUNNING);
    int max_workers = config_get_int("max_workers_per_goal", 3);
    if (running >= max_workers) {
        tool_result_set_error(result, "Worker capacity reached for this goal");
        action_free(action);
        free(action_id);
        return 0;
    }

    Goal *goal = goal_store_get(gs, action->goal_id);
    if (!goal) {
        tool_result_set_error(result, "Goal not found for action");
        action_free(action);
        free(action_id);
        return 0;
    }

    char *context = build_work_context(goal, as, action);

    WorkQueue *wq = work_queue_create(goal->queue_name);
    if (!wq) {
        tool_result_set_error(result, "Failed to create work queue");
        goal_free(goal);
        action_free(action);
        free(action_id);
        free(context);
        return 0;
    }

    char work_item_id[40] = {0};
    int rc = work_queue_enqueue(wq, action->description, context, 3, work_item_id);
    if (rc != 0) {
        tool_result_set_error(result, "Failed to enqueue work item");
        work_queue_destroy(wq);
        goal_free(goal);
        action_free(action);
        free(action_id);
        free(context);
        return 0;
    }

    /* Write system prompt to temp file if a role prompt exists */
    const char *role_name = action->role[0] ? action->role : "implementation";
    char *system_prompt = role_prompt_load(role_name);
    char prompt_file[256] = {0};
    if (system_prompt != NULL && strlen(system_prompt) > 0) {
        snprintf(prompt_file, sizeof(prompt_file), "/tmp/scaffold_prompt_XXXXXX");
        int fd = mkstemp(prompt_file);
        if (fd >= 0) {
            size_t plen = strlen(system_prompt);
            ssize_t written = write(fd, system_prompt, plen);
            close(fd);
            if (written < 0 || (size_t)written != plen) {
                unlink(prompt_file);
                prompt_file[0] = '\0';
            }
        } else {
            prompt_file[0] = '\0';
        }
    }
    free(system_prompt);

    /* Build argv for the worker process */
    char *exe_path = get_executable_path();
    if (!exe_path) {
        if (prompt_file[0]) unlink(prompt_file);
        work_queue_remove(wq, work_item_id);
        tool_result_set_error(result, "Failed to get executable path");
        work_queue_destroy(wq);
        goal_free(goal);
        action_free(action);
        free(action_id);
        free(context);
        return 0;
    }

    char *spawn_args[12];
    int ai = 0;
    spawn_args[ai++] = exe_path;
    spawn_args[ai++] = "--worker";
    spawn_args[ai++] = "--queue";
    spawn_args[ai++] = goal->queue_name;
    if (prompt_file[0]) {
        spawn_args[ai++] = "--system-prompt-file";
        spawn_args[ai++] = prompt_file;
    }
    spawn_args[ai] = NULL;

    char subagent_id[SUBAGENT_ID_LENGTH + 1] = {0};
    int spawn_rc = -1;
    if (g_subagent_manager != NULL) {
        spawn_rc = subagent_spawn_with_args(g_subagent_manager, spawn_args,
                                             action->description, subagent_id);
    }
    free(exe_path);

    if (spawn_rc != 0) {
        if (prompt_file[0]) unlink(prompt_file);
        work_queue_remove(wq, work_item_id);
        tool_result_set_error(result, "Failed to spawn worker");
        work_queue_destroy(wq);
        goal_free(goal);
        action_free(action);
        free(action_id);
        free(context);
        return 0;
    }

    action_store_update_status(as, action_id, ACTION_STATUS_RUNNING, NULL);
    action_store_update_work_item(as, action_id, work_item_id);

    cJSON *resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "success", cJSON_True);
    cJSON_AddStringToObject(resp, "action_id", action_id);
    cJSON_AddStringToObject(resp, "subagent_id", subagent_id);
    cJSON_AddStringToObject(resp, "work_item_id", work_item_id);
    result->result = cJSON_PrintUnformatted(resp);
    result->success = 1;
    cJSON_Delete(resp);

    work_queue_destroy(wq);
    goal_free(goal);
    action_free(action);
    free(action_id);
    free(context);
    return 0;
}

/* ========================================================================
 * goap_update_world_state
 * ======================================================================== */

/* The first key of assertions that goal_state makes checked, or NULL.
 * The returned string is owned by assertions. */
static const char *first_checked_key(const char *goal_state_json, const cJSON *assertions) {
    cJSON *goal_state = goal_state_json ? cJSON_Parse(goal_state_json) : NULL;
    const char *found = NULL;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, assertions) {
        if (goap_key_check(goal_state, item->string) != NULL) { found = item->string; break; }
    }
    cJSON_Delete(goal_state);
    return found;
}

int execute_goap_update_world_state(const ToolCall *tc, ToolResult *result) {
    if (!tc || !result) return -1;
    result->tool_call_id = safe_strdup(tc->id);

    char *goal_id = extract_string_param(tc->arguments, "goal_id");
    if (!goal_id) {
        tool_result_set_error(result, "Missing required parameter: goal_id");
        return 0;
    }

    cJSON *args = cJSON_Parse(tc->arguments);
    if (!args) {
        tool_result_set_error(result, "Invalid JSON arguments");
        free(goal_id);
        return 0;
    }

    cJSON *assertions = cJSON_GetObjectItem(args, "assertions");
    if (!assertions || !cJSON_IsObject(assertions)) {
        tool_result_set_error(result, "Missing required parameter: assertions (object)");
        cJSON_Delete(args);
        free(goal_id);
        return 0;
    }

    goal_store_t *gs = services_get_goal_store(g_services);
    if (!gs) {
        tool_result_set_error(result, "Goal store not available");
        cJSON_Delete(args);
        free(goal_id);
        return 0;
    }

    /* Hold store lock across the read-modify-write to prevent concurrent
     * workers from losing updates to world_state. */
    goal_store_lock(gs);

    Goal *goal = goal_store_get(gs, goal_id);
    if (!goal) {
        goal_store_unlock(gs);
        tool_result_set_error(result, "Goal not found");
        cJSON_Delete(args);
        free(goal_id);
        return 0;
    }

    const char *checked_key = first_checked_key(goal->goal_state, assertions);
    if (checked_key != NULL) {
        char msg[512];
        snprintf(msg, sizeof(msg),
                 "'%.200s' is a checked assertion: only its check command decides it. "
                 "Call check_complete to run the checks. Nothing was written.", checked_key);
        goal_store_unlock(gs);
        tool_result_set_error(result, msg);
        goal_free(goal);
        cJSON_Delete(args);
        free(goal_id);
        return 0;
    }

    cJSON *world_state = goal->world_state
        ? cJSON_Parse(goal->world_state) : cJSON_CreateObject();
    if (!world_state) world_state = cJSON_CreateObject();

    cJSON *item;
    cJSON_ArrayForEach(item, assertions) {
        if (cJSON_IsBool(item)) {
            cJSON_DeleteItemFromObjectCaseSensitive(world_state, item->string);
            cJSON_AddBoolToObject(world_state, item->string, cJSON_IsTrue(item));
        }
    }

    char *new_ws = cJSON_PrintUnformatted(world_state);
    int rc = goal_store_update_world_state(gs, goal_id, new_ws);

    const char *summary_str = cJSON_GetStringValue(cJSON_GetObjectItem(args, "summary"));
    int summary_ok = 1;
    if (rc == 0 && summary_str) {
        summary_ok = goal_store_update_summary(gs, goal_id, summary_str) == 0;
    }

    goal_store_unlock(gs);

    if (rc == 0) {
        if (summary_ok) {
            cJSON *resp = cJSON_CreateObject();
            cJSON_AddBoolToObject(resp, "success", cJSON_True);
            cJSON_AddItemToObject(resp, "world_state", world_state);
            result->result = cJSON_PrintUnformatted(resp);
            result->success = 1;
            cJSON_Delete(resp);
        } else {
            tool_result_set_error(result, "World state updated but failed to save summary");
            cJSON_Delete(world_state);
        }
    } else {
        tool_result_set_error(result, "Failed to update world state");
        cJSON_Delete(world_state);
    }

    free(new_ws);
    goal_free(goal);
    cJSON_Delete(args);
    free(goal_id);
    return 0;
}

/* ========================================================================
 * goap_check_complete
 * ======================================================================== */

/* Keys of goal_state that are unchecked and not true in world_state. */
static cJSON *missing_unchecked_keys(const cJSON *goal_state, const char *world_state_json) {
    cJSON *missing = cJSON_CreateArray();
    cJSON *world_state = world_state_json ? cJSON_Parse(world_state_json) : NULL;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, goal_state) {
        if (goap_key_check(goal_state, item->string) != NULL) continue;
        if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(world_state, item->string))) {
            cJSON_AddItemToArray(missing, cJSON_CreateString(item->string));
        }
    }
    cJSON_Delete(world_state);
    return missing;
}

/* The last max_bytes of s, moved forward past any split UTF-8 sequence. */
static const char *utf8_tail(const char *s, size_t max_bytes) {
    size_t len = strlen(s);
    if (len <= max_bytes) return s;
    const char *start = s + (len - max_bytes);
    while (*start != '\0' && ((unsigned char)*start & 0xC0) == 0x80) start++;
    return start;
}

/* Serialise the response, shortening the failing checks' output tails evenly
 * until it fits under the tool result cap, so the cap never cuts the JSON. */
static char *print_within_cap(cJSON *response, cJSON *checks, char **full_tails, int count) {
    int cap = config_get_int("tool_result_max_bytes", DEFAULT_TOOL_RESULT_MAX_BYTES);
    size_t longest = 0;
    for (int i = 0; i < count; i++) {
        if (full_tails[i] && strlen(full_tails[i]) > longest) longest = strlen(full_tails[i]);
    }

    for (size_t per = longest;; per /= 2) {
        for (int i = 0; i < count; i++) {
            if (full_tails[i] == NULL) continue;
            cJSON *entry = cJSON_GetArrayItem(checks, i);
            cJSON_DeleteItemFromObjectCaseSensitive(entry, "output_tail");
            cJSON_AddStringToObject(entry, "output_tail", utf8_tail(full_tails[i], per));
        }
        char *out = cJSON_PrintUnformatted(response);
        if (out == NULL || cap <= 0 || strlen(out) < (size_t)cap) return out;
        free(out);
        if (per == 0) break;
    }

    /* Too many keys to fit even without tails: keep only the summary. */
    cJSON *summary = cJSON_CreateObject();
    const char *fields[] = { "success", "complete", "status", "satisfied", "total" };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        cJSON_AddItemToObject(summary, fields[i],
            cJSON_Duplicate(cJSON_GetObjectItem(response, fields[i]), 1));
    }
    cJSON_AddBoolToObject(summary, "truncated", 1);
    char *out = cJSON_PrintUnformatted(summary);
    cJSON_Delete(summary);
    return out;
}

static void check_complete_with_checks(goal_store_t *gs, const Goal *goal, ToolResult *result) {
    bool all_passed = false;
    cJSON *runs = check_runner_run_goal(gs, goal->id, goal->goal_state, &all_passed);
    if (runs == NULL) {
        tool_result_set_error(result, "Failed to run checks");
        return;
    }

    /* Read world state after the runs, which can take minutes. */
    Goal *fresh = goal_store_get(gs, goal->id);
    cJSON *goal_state = cJSON_Parse(goal->goal_state);
    cJSON *missing = missing_unchecked_keys(goal_state, fresh ? fresh->world_state : NULL);
    int unchecked_total = 0;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, goal_state) {
        if (goap_key_check(goal_state, item->string) == NULL) unchecked_total++;
    }

    GoalStatus status = fresh ? fresh->status : goal->status;
    bool complete = all_passed && cJSON_GetArraySize(missing) == 0;
    if (complete && status != GOAL_STATUS_COMPLETED && status != GOAL_STATUS_FAILED) {
        if (goal_store_update_status(gs, goal->id, GOAL_STATUS_COMPLETED) == 0) {
            status = GOAL_STATUS_COMPLETED;
        } else {
            complete = false;
        }
    }
    if (status == GOAL_STATUS_FAILED) complete = false;

    int count = cJSON_GetArraySize(runs);
    int passed_count = 0;
    char **full_tails = calloc((size_t)(count > 0 ? count : 1), sizeof(char *));
    for (int i = 0; i < count; i++) {
        cJSON *entry = cJSON_GetArrayItem(runs, i);
        cJSON *tail = cJSON_DetachItemFromObjectCaseSensitive(entry, "output_tail");
        if (cJSON_IsTrue(cJSON_GetObjectItem(entry, "passed"))) {
            passed_count++;
        } else if (full_tails != NULL && cJSON_IsString(tail)) {
            full_tails[i] = safe_strdup(tail->valuestring);
        }
        cJSON_Delete(tail);
    }

    cJSON *json = cJSON_CreateObject();
    cJSON_AddBoolToObject(json, "success", cJSON_True);
    cJSON_AddBoolToObject(json, "complete", complete);
    cJSON_AddStringToObject(json, "status", goal_status_to_string(status));
    cJSON_AddNumberToObject(json, "satisfied",
        passed_count + unchecked_total - cJSON_GetArraySize(missing));
    cJSON_AddNumberToObject(json, "total", count + unchecked_total);
    cJSON_AddItemToObject(json, "checks", runs);
    cJSON_AddItemToObject(json, "missing", missing);

    result->result = full_tails ? print_within_cap(json, runs, full_tails, count)
                                : cJSON_PrintUnformatted(json);
    result->success = result->result != NULL;

    for (int i = 0; full_tails && i < count; i++) free(full_tails[i]);
    free(full_tails);
    cJSON_Delete(json);
    cJSON_Delete(goal_state);
    goal_free(fresh);
}

int execute_goap_check_complete(const ToolCall *tc, ToolResult *result) {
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
    free(goal_id);
    if (!goal) {
        tool_result_set_error(result, "Goal not found");
        return 0;
    }

    if (goap_goal_has_checks(goal->goal_state)) {
        check_complete_with_checks(gs, goal, result);
        goal_free(goal);
        return 0;
    }

    GoapProgress progress = goap_check_progress(goal->goal_state, goal->world_state, NULL);

    cJSON *json = cJSON_CreateObject();
    cJSON_AddBoolToObject(json, "success", cJSON_True);
    cJSON_AddBoolToObject(json, "complete", progress.complete);
    cJSON_AddNumberToObject(json, "satisfied", progress.satisfied);
    cJSON_AddNumberToObject(json, "total", progress.total);

    if (!progress.complete) {
        cJSON *goal_state = goal->goal_state ? cJSON_Parse(goal->goal_state) : NULL;
        if (cJSON_IsObject(goal_state)) {
            cJSON_AddItemToObject(json, "missing",
                missing_unchecked_keys(goal_state, goal->world_state));
        } else {
            cJSON_AddItemToObject(json, "missing", cJSON_CreateArray());
        }
        cJSON_Delete(goal_state);
    }

    result->result = cJSON_PrintUnformatted(json);
    result->success = 1;
    cJSON_Delete(json);
    goal_free(goal);
    return 0;
}

/* ========================================================================
 * goap_get_action_results
 * ======================================================================== */

int execute_goap_get_action_results(const ToolCall *tc, ToolResult *result) {
    if (!tc || !result) return -1;
    result->tool_call_id = safe_strdup(tc->id);

    char *goal_id = extract_string_param(tc->arguments, "goal_id");
    if (!goal_id) {
        tool_result_set_error(result, "Missing required parameter: goal_id");
        return 0;
    }

    action_store_t *as = services_get_action_store(g_services);
    if (!as) {
        tool_result_set_error(result, "Action store not available");
        free(goal_id);
        return 0;
    }

    /* Optional action_ids filter */
    cJSON *args = cJSON_Parse(tc->arguments);
    cJSON *filter_ids = args ? cJSON_GetObjectItem(args, "action_ids") : NULL;

    size_t count = 0;
    Action **actions = action_store_list_by_goal(as, goal_id, &count);

    cJSON *json = cJSON_CreateObject();
    cJSON_AddBoolToObject(json, "success", cJSON_True);
    cJSON *results_arr = cJSON_CreateArray();

    for (size_t i = 0; i < count; i++) {
        if (actions[i]->status != ACTION_STATUS_COMPLETED) continue;
        if (!actions[i]->result) continue;

        /* Apply action_ids filter if provided */
        if (filter_ids && cJSON_IsArray(filter_ids)) {
            bool found = false;
            cJSON *fid;
            cJSON_ArrayForEach(fid, filter_ids) {
                if (cJSON_IsString(fid) &&
                    strcmp(fid->valuestring, actions[i]->id) == 0) {
                    found = true;
                    break;
                }
            }
            if (!found) continue;
        }

        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "action_id", actions[i]->id);
        if (actions[i]->description)
            cJSON_AddStringToObject(item, "description", actions[i]->description);
        if (actions[i]->role[0])
            cJSON_AddStringToObject(item, "role", actions[i]->role);

        size_t rlen = strlen(actions[i]->result);
        if (rlen > MAX_RESULT_PREVIEW) {
            char *trunc = malloc(MAX_RESULT_PREVIEW + 20);
            if (trunc) {
                snprintf(trunc, MAX_RESULT_PREVIEW + 20,
                         "%.*s...[truncated]",
                         (int)MAX_RESULT_PREVIEW, actions[i]->result);
                cJSON_AddStringToObject(item, "result", trunc);
                cJSON_AddBoolToObject(item, "truncated", cJSON_True);
                free(trunc);
            }
        } else {
            cJSON_AddStringToObject(item, "result", actions[i]->result);
        }

        cJSON_AddItemToArray(results_arr, item);
    }

    cJSON_AddItemToObject(json, "results", results_arr);
    cJSON_AddNumberToObject(json, "count", cJSON_GetArraySize(results_arr));

    result->result = cJSON_PrintUnformatted(json);
    result->success = 1;

    cJSON_Delete(json);
    if (args) cJSON_Delete(args);
    action_free_list(actions, count);
    free(goal_id);
    return 0;
}

/* ========================================================================
 * goap_save_plan_document
 * ======================================================================== */

int execute_goap_save_plan_document(const ToolCall *tc, ToolResult *result) {
    if (!tc || !result) return -1;
    result->tool_call_id = safe_strdup(tc->id);

    char *goal_id = extract_string_param(tc->arguments, "goal_id");
    char *plan_doc = extract_string_param(tc->arguments, "plan_document");

    if (!goal_id || !plan_doc) {
        tool_result_set_error(result, "Missing required parameters: goal_id, plan_document");
        free(goal_id);
        free(plan_doc);
        return 0;
    }

    goal_store_t *gs = services_get_goal_store(g_services);
    if (!gs) {
        tool_result_set_error(result, "Goal store not available");
        free(goal_id);
        free(plan_doc);
        return 0;
    }

    int rc = goal_store_update_plan_document(gs, goal_id, plan_doc);

    if (rc == 0) {
        cJSON *resp = cJSON_CreateObject();
        cJSON_AddBoolToObject(resp, "success", cJSON_True);
        cJSON_AddStringToObject(resp, "goal_id", goal_id);
        result->result = cJSON_PrintUnformatted(resp);
        result->success = 1;
        cJSON_Delete(resp);
    } else {
        tool_result_set_error(result, "Failed to save plan document");
    }

    free(goal_id);
    free(plan_doc);
    return 0;
}
