#include "task_commands.h"
#include "terminal.h"
#include "tui/text/text_c.h"
#include "../agent/session.h"
#include "../services/services.h"
#include "../db/task_store.h"
#include "../tools/todo_tool.h"
#include "tui/app/ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *status_color(TaskStatus status) {
    switch (status) {
        case TASK_STATUS_IN_PROGRESS: return TERM_CYAN;
        case TASK_STATUS_PENDING:     return TERM_YELLOW;
        case TASK_STATUS_COMPLETED:   return TERM_DIM;
        default:                      return TERM_RESET;
    }
}

static const char *priority_label(TaskPriority p) {
    switch (p) {
        case TASK_PRIORITY_HIGH:   return TERM_RED "high" TERM_RESET;
        case TASK_PRIORITY_MEDIUM: return TERM_YELLOW "med" TERM_RESET;
        case TASK_PRIORITY_LOW:    return TERM_DIM "low" TERM_RESET;
        default:                   return "";
    }
}

enum { TASK_ID_LEN = 9, TASK_CELL_LEN = 64, TASK_CONTENT_LEN = 50 * 4 + 1 };

/* Table rows for tasks, in display order; `with_status` adds the Status
 * column. The ID, Status and Content cells carry the status colour. */
static void print_task_table(Task **tasks, size_t count, const TaskStatus *order, int groups, int with_status) {
    static const char *with[] = {"ID", "Status", "Priority", "Content"};
    static const char *without[] = {"ID", "Priority", "Content"};
    const int cols = with_status ? 4 : 3;
    const char **cells = calloc(count * (size_t)cols, sizeof(*cells));
    char (*ids)[TASK_CELL_LEN] = calloc(count, sizeof(*ids));
    char (*statuses)[TASK_CELL_LEN] = calloc(count, sizeof(*statuses));
    char (*contents)[TASK_CONTENT_LEN + TASK_CELL_LEN] = calloc(count, sizeof(*contents));
    if (!cells || !ids || !statuses || !contents) {
        ui_printf(UI_OUT, "  Memory allocation failed\n");
    } else {
        size_t row = 0;
        for (int g = 0; g < groups; g++) {
            for (size_t i = 0; i < count; i++) {
                const Task *t = tasks[i];
                if (order && t->status != order[g]) continue;
                const char *color = status_color(t->status);
                char trunc[TASK_CONTENT_LEN];
                ui_text_truncate(trunc, sizeof(trunc), t->content ? t->content : "", 50, "...");
                snprintf(ids[row], sizeof(ids[row]), "%s%.8s" TERM_RESET, color, t->id);
                snprintf(statuses[row], sizeof(statuses[row]), "%s%s" TERM_RESET, color, task_status_to_string(t->status));
                snprintf(contents[row], sizeof(contents[row]), "%s%s" TERM_RESET, with_status ? color : "", trunc);
                const char **r = &cells[row * (size_t)cols];
                int c = 0;
                r[c++] = ids[row];
                if (with_status) r[c++] = statuses[row];
                r[c++] = priority_label(t->priority);
                r[c++] = contents[row];
                row++;
            }
        }
        ui_table(with_status ? with : without, cols, cells, (int)row);
    }
    free(cells);
    free(ids);
    free(statuses);
    free(contents);
}

static int cmd_tasks_list(AgentSession *session) {
    task_store_t *store = services_get_task_store(session->services);
    if (store == NULL) {
        ui_printf(UI_OUT, TERM_DIM "  No task store available.\n" TERM_RESET);
        return 0;
    }

    size_t count = 0;
    Task **tasks = task_store_list_by_session(store, todo_session_key(), -1, &count);
    if (tasks == NULL || count == 0) {
        ui_printf(UI_OUT, TERM_DIM "  No tasks.\n" TERM_RESET);
        if (tasks) task_free_list(tasks, count);
        return 0;
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Tasks" TERM_RESET " (%zu)\n", count);

    /* Grouped by status: in_progress, pending, completed */
    const TaskStatus order[] = { TASK_STATUS_IN_PROGRESS, TASK_STATUS_PENDING, TASK_STATUS_COMPLETED };
    print_task_table(tasks, count, order, 3, 1);

    task_free_list(tasks, count);
    return 0;
}

static int cmd_tasks_ready(AgentSession *session) {
    task_store_t *store = services_get_task_store(session->services);
    if (store == NULL) {
        ui_printf(UI_OUT, TERM_DIM "  No task store available.\n" TERM_RESET);
        return 0;
    }

    size_t count = 0;
    Task **tasks = task_store_list_ready(store, todo_session_key(), &count);
    if (tasks == NULL || count == 0) {
        ui_printf(UI_OUT, TERM_DIM "  No ready tasks.\n" TERM_RESET);
        if (tasks) task_free_list(tasks, count);
        return 0;
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Ready Tasks" TERM_RESET " (%zu)\n", count);

    print_task_table(tasks, count, NULL, 1, 0);

    task_free_list(tasks, count);
    return 0;
}

static int cmd_tasks_show(const char *id_prefix, AgentSession *session) {
    task_store_t *store = services_get_task_store(session->services);
    if (store == NULL) {
        ui_printf(UI_OUT, TERM_DIM "  No task store available.\n" TERM_RESET);
        return 0;
    }

    /* Try exact match first, then prefix search among session tasks */
    Task *task = task_store_get_task(store, id_prefix);
    if (task == NULL) {
        size_t count = 0;
        Task **all = task_store_list_by_session(store, todo_session_key(), -1, &count);
        if (all != NULL) {
            size_t prefix_len = strlen(id_prefix);
            for (size_t i = 0; i < count; i++) {
                if (strncmp(all[i]->id, id_prefix, prefix_len) == 0) {
                    task = task_store_get_task(store, all[i]->id);
                    break;
                }
            }
            task_free_list(all, count);
        }
    }

    if (task == NULL) {
        ui_printf(UI_OUT, "  Task not found: %s\n", id_prefix);
        return 0;
    }

    ui_printf(UI_OUT, "\n" TERM_BOLD "Task %.8s" TERM_RESET "\n", task->id);
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    ui_printf(UI_OUT, "  " TERM_BOLD "ID:       " TERM_RESET "%s\n", task->id);
    ui_printf(UI_OUT, "  " TERM_BOLD "Status:   " TERM_RESET "%s%s" TERM_RESET "\n",
           status_color(task->status), task_status_to_string(task->status));
    ui_printf(UI_OUT, "  " TERM_BOLD "Priority: " TERM_RESET "%s\n", priority_label(task->priority));
    if (task->content) {
        ui_printf(UI_OUT, "  " TERM_BOLD "Content:  " TERM_RESET "%s\n", task->content);
    }
    if (task->parent_id[0]) {
        ui_printf(UI_OUT, "  " TERM_BOLD "Parent:   " TERM_RESET "%.8s\n", task->parent_id);
    }

    size_t blocker_count = 0;
    char **blockers = task_store_get_blockers(store, task->id, &blocker_count);
    if (blockers != NULL && blocker_count > 0) {
        ui_printf(UI_OUT, "  " TERM_BOLD "Blocked by:" TERM_RESET);
        for (size_t i = 0; i < blocker_count; i++) {
            ui_printf(UI_OUT, " %.8s", blockers[i]);
        }
        ui_printf(UI_OUT, "\n");
    }
    if (blockers) task_free_id_list(blockers, blocker_count);

    size_t blocking_count = 0;
    char **blocking = task_store_get_blocking(store, task->id, &blocking_count);
    if (blocking != NULL && blocking_count > 0) {
        ui_printf(UI_OUT, "  " TERM_BOLD "Blocks:   " TERM_RESET);
        for (size_t i = 0; i < blocking_count; i++) {
            ui_printf(UI_OUT, " %.8s", blocking[i]);
        }
        ui_printf(UI_OUT, "\n");
    }
    if (blocking) task_free_id_list(blocking, blocking_count);

    ui_printf(UI_OUT, "\n");
    task_free(task);
    return 0;
}

static void print_task_help(void) {
    ui_printf(UI_OUT, "\n" TERM_BOLD "Task Commands" TERM_RESET "\n");
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    ui_printf(UI_OUT, "  " TERM_BOLD "/tasks" TERM_RESET "              List all tasks\n");
    ui_printf(UI_OUT, "  " TERM_BOLD "/tasks ready" TERM_RESET "        Show unblocked pending tasks\n");
    ui_printf(UI_OUT, "  " TERM_BOLD "/tasks show <id>" TERM_RESET "    Show task details (prefix match)\n");
    ui_printf(UI_OUT, "  " TERM_BOLD "/tasks help" TERM_RESET "         Show this help\n\n");
}

int process_task_command(const char *args, AgentSession *session) {
    if (args == NULL || args[0] == '\0' || strcmp(args, "list") == 0) {
        return cmd_tasks_list(session);
    }
    if (strcmp(args, "ready") == 0) {
        return cmd_tasks_ready(session);
    }
    if (strcmp(args, "help") == 0) {
        print_task_help();
        return 0;
    }
    if (strncmp(args, "show ", 5) == 0) {
        const char *id = args + 5;
        while (*id == ' ') id++;
        if (*id == '\0') {
            ui_printf(UI_OUT, "  Usage: /tasks show <id>\n");
            return 0;
        }
        return cmd_tasks_show(id, session);
    }
    ui_printf(UI_OUT, "  Unknown subcommand: %s\n", args);
    print_task_help();
    return 0;
}
