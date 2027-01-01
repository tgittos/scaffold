#ifndef BACKGROUND_TASK_H
#define BACKGROUND_TASK_H

#include "tools_system.h"
#include "../services/services.h"
#include <limits.h>
#include <stddef.h>
#include <time.h>

/*
 * Background shell tasks: background_task_start() (the shell tool's
 * run_in_background path) starts a command detached from the turn, with stdout and stderr in a file under the tool-output spill
 * directory, and returns at once. background_tasks_poll() reaps finished
 * tasks and sends each one's parent agent a "task_completion" message, so the
 * result arrives the same way a subagent's does. Only a caller that polls
 * (the REPL loop) should register the tools; until then starting a task fails.
 */

#define BACKGROUND_TASK_MAX 32
#define BACKGROUND_TASK_ID_MAX 16

/* Registers task_stop and allows background_task_start(); services supplies
 * the message store. */
int register_background_task_tools(ToolRegistry* registry, Services* services);

/* Reaps finished tasks and notifies the parent. Returns how many finished. */
int background_tasks_poll(void);

/* Starts command under sh -c in working_dir (NULL: current directory). Returns 0
 * with the task id and output file path filled in, or -1 with *error set to a
 * static message. */
int background_task_start(const char* command, const char* working_dir, char id[BACKGROUND_TASK_ID_MAX],
                          char path[PATH_MAX], const char** error);

/* Kills every running task's process group, forgets all tasks and disallows
 * background_task_start() until the tools are registered again. */
void background_tasks_cleanup(void);

/* Kills every running task's process group and forgets all tasks without
 * sending completion messages; background tasks stay enabled (Ctrl+C).
 * Returns how many tasks were stopped. */
int background_tasks_cancel_all(void);

/* True once the REPL has registered the background task tools. */
int background_tasks_enabled(void);

/* Copies up to max running tasks' commands (truncated to label_len - 1 bytes)
 * and start times. Returns how many it copied. */
int background_tasks_snapshot(char* labels, size_t label_len, time_t* started, int max);

int execute_task_stop_tool_call(const ToolCall* tool_call, ToolResult* result);

#endif /* BACKGROUND_TASK_H */
