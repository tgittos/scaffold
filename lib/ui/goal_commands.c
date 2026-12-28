#include "goal_commands.h"
#include "terminal.h"
#include "tui/text/text_c.h"
#include "../agent/session.h"
#include "../services/services.h"
#include "../db/goal_store.h"
#include "../db/action_store.h"
#include "../orchestrator/check_runner.h"
#include "../orchestrator/orchestrator.h"
#include "tui/app/ui.h"
#include <cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *goal_status_color(GoalStatus status) {
    switch (status) {
        case GOAL_STATUS_ACTIVE:    return TERM_CYAN;
        case GOAL_STATUS_COMPLETED: return TERM_GREEN;
        case GOAL_STATUS_FAILED:    return TERM_RED;
        case GOAL_STATUS_PAUSED:    return TERM_YELLOW;
        case GOAL_STATUS_PLANNING:  return TERM_DIM;
        default:                    return TERM_RESET;
    }
}

static const char *action_status_color(ActionStatus status) {
    switch (status) {
        case ACTION_STATUS_RUNNING:   return TERM_CYAN;
        case ACTION_STATUS_COMPLETED: return TERM_GREEN;
        case ACTION_STATUS_FAILED:    return TERM_RED;
        case ACTION_STATUS_SKIPPED:   return TERM_DIM;
        case ACTION_STATUS_PENDING:   return TERM_YELLOW;
        default:                      return TERM_RESET;
    }
}

static const char *action_status_symbol(ActionStatus status) {
    switch (status) {
        case ACTION_STATUS_RUNNING:   return TERM_SYM_ACTIVE;
        case ACTION_STATUS_COMPLETED: return TERM_SYM_SUCCESS;
        case ACTION_STATUS_FAILED:    return TERM_SYM_ERROR;
        case ACTION_STATUS_SKIPPED:   return TERM_DIM "-" TERM_RESET;
        case ACTION_STATUS_PENDING:   return TERM_SYM_INFO;
        default:                      return " ";
    }
}

static void format_elapsed_since(int64_t started_at_ms, char *buf, size_t buf_size) {
    if (started_at_ms <= 0) {
        snprintf(buf, buf_size, "--");
        return;
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    int64_t now_ms = (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    int elapsed = (int)((now_ms - started_at_ms) / 1000);
    if (elapsed < 0) elapsed = 0;

    if (elapsed < 60) {
        snprintf(buf, buf_size, "%ds", elapsed);
    } else if (elapsed < 3600) {
        snprintf(buf, buf_size, "%dm%ds", elapsed / 60, elapsed % 60);
    } else {
        snprintf(buf, buf_size, "%dh%dm", elapsed / 3600, (elapsed % 3600) / 60);
    }
}

/* Completed/total actions for a goal; counts are 0 when there are none. */
static void count_actions(action_store_t *store, const char *goal_id,
                           int *out_completed, int *out_total) {
    *out_completed = 0;
    *out_total = 0;
    if (store == NULL) return;

    size_t count = 0;
    Action **actions = action_store_list_by_goal(store, goal_id, &count);
    if (actions == NULL) return;

    for (size_t i = 0; i < count; i++) {
        if (actions[i]->status == ACTION_STATUS_COMPLETED) (*out_completed)++;
    }
    *out_total = (int)count;
    action_free_list(actions, count);
}

/* A goal that needs a supervisor but has none alive is stalled: nothing is
 * driving it until the next launch respawns one. A PLANNING goal that never
 * had a supervisor has simply not been started yet. */
static bool goal_is_stalled(const Goal *g, time_t now) {
    if (g->status == GOAL_STATUS_ACTIVE) {
        return !orchestrator_supervisor_alive(g, now);
    }
    if (g->status == GOAL_STATUS_PLANNING && g->supervisor_pid > 0) {
        return !orchestrator_supervisor_alive(g, now);
    }
    return false;
}

static int cmd_goals_list(AgentSession *session) {
    goal_store_t *store = services_get_goal_store(session->services);
    action_store_t *astore = services_get_action_store(session->services);
    if (store == NULL) {
        ui_printf(UI_OUT, TERM_DIM "  No goal store available.\n" TERM_RESET);
        return 0;
    }

    size_t count = 0;
    Goal **goals = goal_store_list_by_project(store, goal_project_key(), &count);
    if (goals == NULL || count == 0) {
        ui_printf(UI_OUT, TERM_DIM "  No goals in this project.\n" TERM_RESET);
        if (goals) goal_free_list(goals, count);
        return 0;
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Goals" TERM_RESET " (%zu)\n", count);
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");

    time_t now = time(NULL);
    for (size_t i = 0; i < count; i++) {
        Goal *g = goals[i];
        GoapProgress gp = check_runner_progress(store, g);
        int total = gp.total, satisfied = gp.satisfied;

        char state_progress[32];
        if (total > 0) {
            snprintf(state_progress, sizeof(state_progress), "state %d/%d",
                     satisfied, total);
        } else {
            snprintf(state_progress, sizeof(state_progress), "state --");
        }

        int done_actions = 0, total_actions = 0;
        count_actions(astore, g->id, &done_actions, &total_actions);

        char action_progress[32];
        if (total_actions > 0) {
            snprintf(action_progress, sizeof(action_progress), "actions %d/%d",
                     done_actions, total_actions);
        } else {
            snprintf(action_progress, sizeof(action_progress), "actions --");
        }

        char name_trunc[35 * 4 + 1];
        ui_text_truncate(name_trunc, sizeof(name_trunc), g->name, 35, "...");

        bool stalled = goal_is_stalled(g, now);
        const char *status_label = stalled ? "stalled" : goal_status_to_string(g->status);
        const char *status_color = stalled ? TERM_YELLOW : goal_status_color(g->status);

        const char *sup_indicator = "";
        if (!stalled && g->supervisor_pid > 0) {
            sup_indicator = TERM_DIM " [sup]" TERM_RESET;
        }

        ui_printf(UI_OUT, "  %.8s  %s%-10s" TERM_RESET "  %-12s  %-10s  %s%s\n",
               g->id,
               status_color, status_label,
               action_progress, state_progress, name_trunc, sup_indicator);
    }
    ui_printf(UI_OUT, "\n");

    goal_free_list(goals, count);
    return 0;
}

static void print_action_tree(action_store_t *store, const char *parent_id,
                               int indent) {
    size_t count = 0;
    Action **actions = action_store_list_children(store, parent_id, &count);
    if (actions == NULL || count == 0) {
        if (actions) action_free_list(actions, count);
        return;
    }

    for (size_t i = 0; i < count; i++) {
        Action *a = actions[i];
        bool is_last = (i == count - 1);

        /* Print indent guides for nested levels */
        for (int d = 0; d < indent; d++) {
            ui_printf(UI_OUT, "  " TERM_DIM TERM_BOX_LIGHT_V TERM_RESET " ");
        }

        const char *connector = is_last ? TERM_TREE_LAST : TERM_TREE_BRANCH;
        const char *type_label = a->is_compound ? TERM_BOLD "+" TERM_RESET : " ";

        char desc_trunc[45 * 4 + 1];
        if (a->description) {
            ui_text_truncate(desc_trunc, sizeof(desc_trunc), a->description, 45, "...");
        } else {
            snprintf(desc_trunc, sizeof(desc_trunc), "(no description)");
        }

        ui_printf(UI_OUT, "%s %s%s" TERM_RESET " %s%s\n",
               connector,
               action_status_color(a->status), action_status_symbol(a->status),
               type_label, desc_trunc);

        if (a->is_compound) {
            print_action_tree(store, a->id, indent + 1);
        }
    }

    action_free_list(actions, count);
}

static int cmd_goals_show(const char *id_prefix, AgentSession *session) {
    goal_store_t *gstore = services_get_goal_store(session->services);
    action_store_t *astore = services_get_action_store(session->services);
    if (gstore == NULL) {
        ui_printf(UI_OUT, TERM_DIM "  No goal store available.\n" TERM_RESET);
        return 0;
    }

    /* Try exact match first, then prefix search */
    Goal *goal = goal_store_get(gstore, id_prefix);
    if (goal == NULL) {
        size_t count = 0;
        Goal **all = goal_store_list_by_project(gstore, goal_project_key(), &count);
        if (all != NULL) {
            size_t prefix_len = strlen(id_prefix);
            for (size_t i = 0; i < count; i++) {
                if (strncmp(all[i]->id, id_prefix, prefix_len) == 0) {
                    goal = goal_store_get(gstore, all[i]->id);
                    break;
                }
            }
            goal_free_list(all, count);
        }
    }

    if (goal == NULL) {
        ui_printf(UI_OUT, "  Goal not found: %s\n", id_prefix);
        return 0;
    }

    GoapProgress gp = check_runner_progress(gstore, goal);
    int total = gp.total, satisfied = gp.satisfied;

    ui_printf(UI_OUT, "\n" TERM_BOLD "Goal %.8s" TERM_RESET "\n", goal->id);
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    bool stalled = goal_is_stalled(goal, time(NULL));
    ui_printf(UI_OUT, "  " TERM_BOLD "Name:     " TERM_RESET "%s\n", goal->name);
    ui_printf(UI_OUT, "  " TERM_BOLD "Status:   " TERM_RESET "%s%s" TERM_RESET "%s\n",
           stalled ? TERM_YELLOW : goal_status_color(goal->status),
           stalled ? "stalled" : goal_status_to_string(goal->status),
           stalled ? TERM_DIM " (no live supervisor)" TERM_RESET : "");
    if (total > 0) {
        ui_printf(UI_OUT, "  " TERM_BOLD "Progress: " TERM_RESET "%d/%d assertions\n",
               satisfied, total);
    }
    if (goal->description && goal->description[0]) {
        char desc_trunc[75 * 4 + 1];
        ui_text_truncate(desc_trunc, sizeof(desc_trunc), goal->description, 75, "...");
        ui_printf(UI_OUT, "  " TERM_BOLD "Desc:     " TERM_RESET "%s\n", desc_trunc);
    }
    if (goal->supervisor_pid > 0) {
        char elapsed[16];
        format_elapsed_since(goal->supervisor_started_at, elapsed, sizeof(elapsed));
        ui_printf(UI_OUT, "  " TERM_BOLD "Super:    " TERM_RESET "pid %d (%s)\n",
               goal->supervisor_pid, elapsed);
    }
    if (goal->summary && goal->summary[0]) {
        ui_printf(UI_OUT, "  " TERM_BOLD "Summary:  " TERM_RESET "%s\n", goal->summary);
    }
    char *log_path = orchestrator_supervisor_log_path(goal->id);
    if (log_path != NULL) {
        ui_printf(UI_OUT, "  " TERM_BOLD "Log:      " TERM_RESET "%s\n", log_path);
        free(log_path);
    }

    /* World state progress */
    if (goal->world_state && goal->world_state[0]) {
        cJSON *ws = cJSON_Parse(goal->world_state);
        if (ws != NULL) {
            int ws_count = cJSON_GetArraySize(ws);
            if (ws_count > 0) {
                ui_printf(UI_OUT, "\n  " TERM_BOLD "World State:" TERM_RESET "\n");
                cJSON *item = NULL;
                cJSON_ArrayForEach(item, ws) {
                    const char *sym = cJSON_IsTrue(item)
                        ? TERM_GREEN TERM_SYM_SUCCESS TERM_RESET
                        : TERM_DIM TERM_SYM_INFO TERM_RESET;
                    ui_printf(UI_OUT, "    %s %s\n", sym, item->string);
                }
            }
            cJSON_Delete(ws);
        }
    }

    cJSON *checks = check_runner_latest_results(gstore, goal, false);
    if (checks != NULL && cJSON_GetArraySize(checks) > 0) {
        ui_printf(UI_OUT, "\n  " TERM_BOLD "Checks:" TERM_RESET "\n");
        const cJSON *item = NULL;
        cJSON_ArrayForEach(item, checks) {
            const cJSON *exit_status = cJSON_GetObjectItem(item, "exit_status");
            if (!cJSON_IsNumber(exit_status)) {
                ui_printf(UI_OUT, "    " TERM_DIM TERM_SYM_INFO TERM_RESET " %s " TERM_DIM "(not run)" TERM_RESET "\n",
                          item->string);
            } else if (cJSON_IsTrue(cJSON_GetObjectItem(item, "passed"))) {
                ui_printf(UI_OUT, "    " TERM_GREEN TERM_SYM_SUCCESS TERM_RESET " %s\n", item->string);
            } else {
                ui_printf(UI_OUT, "    " TERM_RED TERM_SYM_ERROR TERM_RESET " %s " TERM_DIM "(exit %d)" TERM_RESET "\n",
                          item->string, exit_status->valueint);
            }
        }
    }
    cJSON_Delete(checks);

    /* Action tree */
    if (astore != NULL) {
        size_t action_count = 0;
        Action **actions = action_store_list_by_goal(astore, goal->id, &action_count);
        if (actions != NULL && action_count > 0) {
            /* Count by status */
            int pending = 0, running = 0, completed = 0, failed = 0;
            for (size_t i = 0; i < action_count; i++) {
                switch (actions[i]->status) {
                    case ACTION_STATUS_PENDING:   pending++;   break;
                    case ACTION_STATUS_RUNNING:    running++;   break;
                    case ACTION_STATUS_COMPLETED:  completed++; break;
                    case ACTION_STATUS_FAILED:     failed++;    break;
                    default: break;
                }
            }

            ui_printf(UI_OUT, "\n  " TERM_BOLD "Actions" TERM_RESET " (%zu)", action_count);
            if (running > 0)   ui_printf(UI_OUT, "  " TERM_CYAN "%d running" TERM_RESET, running);
            if (completed > 0) ui_printf(UI_OUT, "  " TERM_GREEN "%d done" TERM_RESET, completed);
            if (pending > 0)   ui_printf(UI_OUT, "  " TERM_YELLOW "%d pending" TERM_RESET, pending);
            if (failed > 0)    ui_printf(UI_OUT, "  " TERM_RED "%d failed" TERM_RESET, failed);
            ui_printf(UI_OUT, "\n");

            /* Print top-level actions (no parent) as tree roots */
            for (size_t i = 0; i < action_count; i++) {
                Action *a = actions[i];
                if (a->parent_action_id[0] != '\0') continue;

                bool is_last_top = true;
                for (size_t j = i + 1; j < action_count; j++) {
                    if (actions[j]->parent_action_id[0] == '\0') {
                        is_last_top = false;
                        break;
                    }
                }

                const char *connector = is_last_top ? TERM_TREE_LAST : TERM_TREE_BRANCH;
                const char *type_label = a->is_compound ? TERM_BOLD "+" TERM_RESET : " ";

                char desc_trunc[45 * 4 + 1];
                if (a->description) {
                    ui_text_truncate(desc_trunc, sizeof(desc_trunc), a->description, 45, "...");
                } else {
                    snprintf(desc_trunc, sizeof(desc_trunc), "(no description)");
                }

                ui_printf(UI_OUT, "  %s %s%s" TERM_RESET " %s%s",
                       connector,
                       action_status_color(a->status), action_status_symbol(a->status),
                       type_label, desc_trunc);

                if (a->role[0] && strcmp(a->role, "implementation") != 0) {
                    ui_printf(UI_OUT, TERM_DIM " [%s]" TERM_RESET, a->role);
                }
                ui_printf(UI_OUT, "\n");

                if (a->is_compound) {
                    print_action_tree(astore, a->id, 1);
                }
            }
        }
        if (actions) action_free_list(actions, action_count);
    }

    ui_printf(UI_OUT, "\n");
    goal_free(goal);
    return 0;
}

static void print_goals_help(void) {
    ui_printf(UI_OUT, "\n" TERM_BOLD "Goal Commands" TERM_RESET "\n");
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    ui_printf(UI_OUT, "  " TERM_BOLD "/goals" TERM_RESET "              List all goals\n");
    ui_printf(UI_OUT, "  " TERM_BOLD "/goals show <id>" TERM_RESET "    Show goal details + action tree (prefix match)\n");
    ui_printf(UI_OUT, "  " TERM_BOLD "/goals help" TERM_RESET "         Show this help\n\n");
}

int process_goals_command(const char *args, AgentSession *session) {
    if (session == NULL) return -1;

    if (args == NULL || args[0] == '\0' || strcmp(args, "list") == 0) {
        return cmd_goals_list(session);
    }
    if (strcmp(args, "help") == 0) {
        print_goals_help();
        return 0;
    }
    if (strncmp(args, "show ", 5) == 0) {
        const char *id = args + 5;
        while (*id == ' ') id++;
        if (*id == '\0') {
            ui_printf(UI_OUT, "  Usage: /goals show <id>\n");
            return 0;
        }
        return cmd_goals_show(id, session);
    }

    /* Treat bare argument as goal ID shorthand for /goals show <id> */
    return cmd_goals_show(args, session);
}
