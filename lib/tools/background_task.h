#ifndef BACKGROUND_TASK_H
#define BACKGROUND_TASK_H

#include "tools_system.h"
#include "../services/services.h"

/*
 * Background shell tasks: shell_background starts a command detached from the
 * turn, with stdout and stderr in a file under the tool-output spill
 * directory, and returns at once. background_tasks_poll() reaps finished
 * tasks and sends each one's parent agent a "task_completion" message, so the
 * result arrives the same way a subagent's does. Only a caller that polls
 * (the REPL loop) should register the tools.
 */

#define BACKGROUND_TASK_MAX 32

/* Registers shell_background and task_stop; services supplies the message store. */
int register_background_task_tools(ToolRegistry* registry, Services* services);

/* Reaps finished tasks and notifies the parent. Returns how many finished. */
int background_tasks_poll(void);

/* Kills every running task's process group and forgets all tasks. */
void background_tasks_cleanup(void);

int execute_shell_background_tool_call(const ToolCall* tool_call, ToolResult* result);
int execute_task_stop_tool_call(const ToolCall* tool_call, ToolResult* result);

#endif /* BACKGROUND_TASK_H */
