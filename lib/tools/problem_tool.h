#ifndef PROBLEM_TOOL_H
#define PROBLEM_TOOL_H

#include "tools_system.h"

/**
 * Execute the report_problem tool call: append one JSON line to
 * <app home>/problems.jsonl and show a warning notice.
 * Exposed for testing; production code goes through the tool registry.
 */
int execute_report_problem_tool_call(const ToolCall* tool_call, ToolResult* result);

/**
 * Register the report_problem tool into the tool registry.
 * @return 0 on success, -1 on failure
 */
int register_problem_tool(ToolRegistry* registry);

#endif /* PROBLEM_TOOL_H */
