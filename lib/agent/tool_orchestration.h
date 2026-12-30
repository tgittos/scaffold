#ifndef LIB_AGENT_TOOL_ORCHESTRATION_H
#define LIB_AGENT_TOOL_ORCHESTRATION_H

#include "../types.h"
#include "../util/ptrarray.h"

/**
 * Tool Orchestration Module
 *
 * Tool call deduplication across loop iterations.
 */

typedef struct {
    StringArray executed_tracker;
} ToolOrchestrationContext;

int tool_orchestration_init(ToolOrchestrationContext* ctx);
void tool_orchestration_cleanup(ToolOrchestrationContext* ctx);

/**
 * Returns 1 if the tool call ID has already been executed, 0 if not.
 */
int tool_orchestration_is_duplicate(ToolOrchestrationContext* ctx,
                                    const char* tool_call_id);

/**
 * Record a tool call ID as executed.
 * Returns 0 on success, -1 on failure.
 */
int tool_orchestration_mark_executed(ToolOrchestrationContext* ctx,
                                     const char* tool_call_id);

#endif /* LIB_AGENT_TOOL_ORCHESTRATION_H */
