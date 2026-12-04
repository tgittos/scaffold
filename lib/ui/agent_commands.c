#include "agent_commands.h"
#include "terminal.h"
#include "tui/text/text_c.h"
#include "../agent/session.h"
#include "../services/services.h"
#include "../db/goal_store.h"
#include "../tools/subagent_tool.h"
#include "tui/app/ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *agent_status_color(SubagentStatus status) {
    switch (status) {
        case SUBAGENT_STATUS_RUNNING:   return TERM_CYAN;
        case SUBAGENT_STATUS_COMPLETED: return TERM_GREEN;
        case SUBAGENT_STATUS_FAILED:    return TERM_RED;
        case SUBAGENT_STATUS_TIMEOUT:   return TERM_YELLOW;
        case SUBAGENT_STATUS_PENDING:   return TERM_DIM;
        default:                        return TERM_RESET;
    }
}

static void format_elapsed(time_t start, char *buf, size_t buf_size) {
    if (start == 0) {
        snprintf(buf, buf_size, "--");
        return;
    }
    int elapsed = (int)(time(NULL) - start);
    if (elapsed < 60) {
        snprintf(buf, buf_size, "%ds", elapsed);
    } else if (elapsed < 3600) {
        snprintf(buf, buf_size, "%dm%ds", elapsed / 60, elapsed % 60);
    } else {
        snprintf(buf, buf_size, "%dh%dm", elapsed / 3600, (elapsed % 3600) / 60);
    }
}

static void format_elapsed_millis(int64_t started_at_ms, char *buf, size_t buf_size) {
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

static void print_supervisors(AgentSession *session) {
    if (session->services == NULL) return;
    goal_store_t *store = services_get_goal_store(session->services);
    if (store == NULL) return;

    size_t count = 0;
    Goal **goals = goal_store_list_by_project(store, goal_project_key(), &count);
    if (goals == NULL || count == 0) {
        if (goals) goal_free_list(goals, count);
        return;
    }

    /* Count supervisors */
    int sup_count = 0;
    for (size_t i = 0; i < count; i++) {
        if (goals[i]->supervisor_pid > 0) sup_count++;
    }

    if (sup_count == 0) {
        goal_free_list(goals, count);
        return;
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Supervisors" TERM_RESET " (%d)\n", sup_count);

    static const char *headers[] = {"ID", "PID", "Elapsed", "Goal"};
    enum { COLS = 4, CELL = 32, NAME = 30 * 4 + 1 };
    const char **cells = calloc((size_t)sup_count * COLS, sizeof(*cells));
    char (*text)[3][CELL] = calloc((size_t)sup_count, sizeof(*text));
    char (*names)[NAME] = calloc((size_t)sup_count, sizeof(*names));
    if (!cells || !text || !names) {
        ui_printf(UI_OUT, "  Memory allocation failed\n");
    } else {
        int row = 0;
        for (size_t i = 0; i < count && row < sup_count; i++) {
            Goal *g = goals[i];
            if (g->supervisor_pid <= 0) continue;
            snprintf(text[row][0], CELL, "%.8s", g->id);
            snprintf(text[row][1], CELL, TERM_CYAN "%d" TERM_RESET, g->supervisor_pid);
            format_elapsed_millis(g->supervisor_started_at, text[row][2], CELL);
            ui_text_truncate(names[row], NAME, g->name, 30, "...");
            const char *r[COLS] = {text[row][0], text[row][1], text[row][2], names[row]};
            memcpy(&cells[row * COLS], r, sizeof(r));
            row++;
        }
        ui_table(headers, COLS, cells, row);
    }
    free(cells);
    free(text);
    free(names);

    goal_free_list(goals, count);
}

static int cmd_agents_list(AgentSession *session) {
    print_supervisors(session);

    SubagentManager *mgr = &session->subagent_manager;
    subagent_poll_all(mgr);

    size_t count = mgr->subagents.count;
    if (count == 0) {
        ui_printf(UI_OUT, TERM_DIM "  No subagents.\n" TERM_RESET);
        return 0;
    }

    int running = 0, completed = 0, failed = 0;
    for (size_t i = 0; i < count; i++) {
        switch (mgr->subagents.data[i].status) {
            case SUBAGENT_STATUS_RUNNING:   running++;   break;
            case SUBAGENT_STATUS_COMPLETED: completed++; break;
            case SUBAGENT_STATUS_FAILED:
            case SUBAGENT_STATUS_TIMEOUT:   failed++;    break;
            default: break;
        }
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Subagents" TERM_RESET " (%zu)", count);
    ui_printf(UI_OUT, "  " TERM_CYAN "%d running" TERM_RESET, running);
    if (completed > 0) ui_printf(UI_OUT, "  " TERM_GREEN "%d done" TERM_RESET, completed);
    if (failed > 0)    ui_printf(UI_OUT, "  " TERM_RED "%d failed" TERM_RESET, failed);
    ui_printf(UI_OUT, "\n");

    static const char *headers[] = {"ID", "Status", "Elapsed", "Task"};
    enum { COLS = 4, CELL = 32, TASK = 45 * 4 + 1 };
    const char **cells = calloc(count * COLS, sizeof(*cells));
    char (*text)[3][CELL] = calloc(count, sizeof(*text));
    char (*tasks)[TASK] = calloc(count, sizeof(*tasks));
    if (!cells || !text || !tasks) {
        ui_printf(UI_OUT, "  Memory allocation failed\n");
    } else {
        for (size_t i = 0; i < count; i++) {
            const Subagent *sub = &mgr->subagents.data[i];
            snprintf(text[i][0], CELL, "%.8s", sub->id);
            snprintf(text[i][1], CELL, "%s%s" TERM_RESET, agent_status_color(sub->status),
                     subagent_status_to_string(sub->status));
            format_elapsed(sub->start_time, text[i][2], CELL);
            if (sub->task) {
                ui_text_truncate(tasks[i], TASK, sub->task, 45, "...");
            } else {
                snprintf(tasks[i], TASK, "(no task)");
            }
            const char *r[COLS] = {text[i][0], text[i][1], text[i][2], tasks[i]};
            memcpy(&cells[i * COLS], r, sizeof(r));
        }
        ui_table(headers, COLS, cells, (int)count);
    }
    free(cells);
    free(text);
    free(tasks);
    return 0;
}

static int cmd_agents_show(const char *id_prefix, AgentSession *session) {
    SubagentManager *mgr = &session->subagent_manager;
    subagent_poll_all(mgr);

    /* Prefix match */
    Subagent *found = NULL;
    size_t prefix_len = strlen(id_prefix);
    for (size_t i = 0; i < mgr->subagents.count; i++) {
        if (strncmp(mgr->subagents.data[i].id, id_prefix, prefix_len) == 0) {
            found = &mgr->subagents.data[i];
            break;
        }
    }

    if (found == NULL) {
        ui_printf(UI_OUT, "  Subagent not found: %s\n", id_prefix);
        return 0;
    }

    char elapsed[16];
    format_elapsed(found->start_time, elapsed, sizeof(elapsed));

    ui_printf(UI_OUT, "\n" TERM_BOLD "Subagent %.8s" TERM_RESET "\n", found->id);
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    ui_printf(UI_OUT, "  " TERM_BOLD "ID:      " TERM_RESET "%s\n", found->id);
    ui_printf(UI_OUT, "  " TERM_BOLD "Status:  " TERM_RESET "%s%s" TERM_RESET "\n",
           agent_status_color(found->status), subagent_status_to_string(found->status));
    ui_printf(UI_OUT, "  " TERM_BOLD "Elapsed: " TERM_RESET "%s\n", elapsed);
    if (found->task) {
        ui_printf(UI_OUT, "  " TERM_BOLD "Task:    " TERM_RESET "%s\n", found->task);
    }
    if (found->result) {
        ui_printf(UI_OUT, "  " TERM_BOLD "Result:  " TERM_RESET "%.200s%s\n",
               found->result, strlen(found->result) > 200 ? "..." : "");
    }
    if (found->error) {
        ui_printf(UI_OUT, "  " TERM_BOLD "Error:   " TERM_RESET TERM_RED "%s" TERM_RESET "\n", found->error);
    }
    if (found->output && found->output_len > 0) {
        /* Show last 200 chars of output */
        size_t show_start = found->output_len > 200 ? found->output_len - 200 : 0;
        ui_printf(UI_OUT, "  " TERM_BOLD "Output:  " TERM_RESET "%s%.200s\n",
               show_start > 0 ? "..." : "", found->output + show_start);
    }
    ui_printf(UI_OUT, "\n");
    return 0;
}

static void print_agent_help(void) {
    ui_printf(UI_OUT, "\n" TERM_BOLD "Agent Commands" TERM_RESET "\n");
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    ui_printf(UI_OUT, "  " TERM_BOLD "/agents" TERM_RESET "             List supervisors and subagents\n");
    ui_printf(UI_OUT, "  " TERM_BOLD "/agents show <id>" TERM_RESET "   Show subagent details (prefix match)\n");
    ui_printf(UI_OUT, "  " TERM_BOLD "/agents help" TERM_RESET "        Show this help\n\n");
}

int process_agent_command(const char *args, AgentSession *session) {
    if (session == NULL) return -1;

    if (args == NULL || args[0] == '\0' || strcmp(args, "list") == 0) {
        return cmd_agents_list(session);
    }
    if (strcmp(args, "help") == 0) {
        print_agent_help();
        return 0;
    }
    if (strncmp(args, "show ", 5) == 0) {
        const char *id = args + 5;
        while (*id == ' ') id++;
        if (*id == '\0') {
            ui_printf(UI_OUT, "  Usage: /agents show <id>\n");
            return 0;
        }
        return cmd_agents_show(id, session);
    }
    ui_printf(UI_OUT, "  Unknown subcommand: %s\n", args);
    print_agent_help();
    return 0;
}
