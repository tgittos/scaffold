#ifndef LIB_AGENT_TOOL_BATCH_EXECUTOR_H
#define LIB_AGENT_TOOL_BATCH_EXECUTOR_H

#include "session.h"
#include "tool_orchestration.h"
#include "../types.h"

/**
 * Tool Batch Executor
 *
 * Executes a batch of tool calls with dedup, and interrupt
 * handling. Supports two indexing modes:
 *
 * Direct mode (call_indices == NULL):
 *   results[i] maps to calls[i]. All slots are filled even on abort/interrupt.
 *   No deduplication. *executed_count is always set to call_count.
 *
 * Compact mode (call_indices != NULL):
 *   Deduplication via orchestration context. Only non-duplicate calls produce
 *   results. results[k] maps to calls[call_indices[k]]. On abort, only the
 *   aborting tool is added. On interrupt, remaining non-duplicates get results.
 */

typedef struct {
    AgentSession* session;
    ToolOrchestrationContext* orchestration;
} ToolBatchContext;

/**
 * Execute a batch of tool calls.
 *
 * @param ctx             Batch context (session + orchestration)
 * @param calls           Tool calls to execute
 * @param call_count      Number of tool calls
 * @param results         Pre-allocated result array (at least call_count elements)
 * @param call_indices    Index mapping array, or NULL for direct 1:1 mode
 * @param executed_count  Output: number of results populated
 * @return 0 on success, -1 on abort, -2 on interrupt
 */
int tool_batch_execute(ToolBatchContext* ctx,
                       ToolCall* calls,
                       int call_count,
                       ToolResult* results,
                       int* call_indices,
                       int* executed_count);

/* The result of a tool call the user's cancel stopped or skipped. */
extern const char TOOL_BATCH_INTERRUPTED_RESULT[];

/**
 * Execute one tool call through the pre/post tool hooks and MCP, plugin or
 * registry dispatch. No result cap, display or dedup. Re-entrant: a tool may
 * dispatch further calls while it runs.
 */
void tool_batch_dispatch(AgentSession* session, ToolCall* call, ToolResult* result);

/**
 * The session whose tool call is executing on this thread, or NULL outside
 * tool_batch_dispatch().
 */
AgentSession* tool_batch_current_session(void);

/**
 * Cap result->result at max_bytes of content, keeping the head and tail
 * around a "[... N bytes omitted; full output: <path> ...]" marker. The full
 * text is written to <path>, $TMPDIR/scaffold-tool-output/<pid>/<call id>.txt
 * (TMPDIR defaults to /tmp); if that write fails the marker omits the path.
 * Cuts never split a UTF-8 sequence. Results at or under max_bytes, and
 * max_bytes == 0, are untouched.
 */
void tool_result_apply_cap(ToolResult* result, size_t max_bytes);

/**
 * Write this process's spill directory path, $TMPDIR/scaffold-tool-output/<pid>,
 * into buf, creating it (mode 0700) if needed. Returns 0, or -1 if the path
 * does not fit or the directory cannot be created or is not ours.
 */
int tool_result_spill_dir(char* buf, size_t n);

/** Delete this process's spill directory and the files in it. */
void tool_result_spill_cleanup(void);

/** Delete spill directories left by scaffold processes that are no longer running. */
void tool_result_spill_sweep_stale(void);

#endif /* LIB_AGENT_TOOL_BATCH_EXECUTOR_H */
