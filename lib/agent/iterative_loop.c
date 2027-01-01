#define LOG_MODULE     LOG_MOD_AGENT
#define LOG_MODULE_STR "agent"
#include "../util/log.h"
#include "../util/interrupt.h"

#include "iterative_loop.h"
#include "message_queue.h"
#include "api_round_trip.h"
#include "streaming_handler.h"
#include "message_dispatcher.h"
#include "tool_batch_executor.h"
#include "conversation_state.h"
#include "tool_orchestration.h"
#include "../plugin/hook_dispatcher.h"
#include "../ui/output_formatter.h"
#include "../ui/json_output.h"
#include "../ui/status_line.h"
#include "../session/token_manager.h"
#include "session.h"
#include "../session/conversation_tracker.h"
#include "../ui/tui/app/ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <unistd.h>

#define STREAM_RETRY_MAX 3
#define EMPTY_RETRY_MAX 3

/* A response is "empty" when the model produced neither visible text nor
 * reasoning: nothing was streamed, nothing gets stored, and the loop would
 * otherwise exit the turn in silence. */
static bool is_blank(const char* s) {
    for (const char* p = s; p != NULL && *p != '\0'; p++) {
        if (*p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') {
            return false;
        }
    }
    return true;
}

char* iterative_loop_format_status(int iteration, int max_iterations,
                                   int context_used, int context_window) {
    int near_cap = iteration * 10 >= max_iterations * 9;
    int near_window = context_window > 0 &&
                      (long long)context_used * 10 >= (long long)context_window * 8;
    if (!near_cap && !near_window) return NULL;

    char context_buf[64] = "";
    if (context_window > 0) {
        snprintf(context_buf, sizeof(context_buf), " \xc2\xb7 context %d/%d tokens",
                 context_used, context_window);
    }

    size_t len = 64 + strlen(context_buf);
    char* result = malloc(len);
    if (result == NULL) return NULL;
    snprintf(result, len, "[harness notice] iteration %d/%d%s",
             iteration, max_iterations, context_buf);
    return result;
}

/* Runs only at the top of a round: the conversation then ends with the
 * previous batch's tool results, so the user message never separates a tool
 * call from its result. */
static void inject_steering(AgentSession* session) {
    if (interrupt_requested()) return;
    char* text = message_queue_take_all(session->steering_queue, "\n\n");
    if (text == NULL) return;
    if (append_conversation_message(&session->session_data.conversation, "user", text) == 0) {
        ui_steered(text);
    } else {
        ui_notice(UI_WARN, "Warning: Failed to add steering message to conversation history");
    }
    free(text);
}

int iterative_loop_run(AgentSession* session, ToolOrchestrationContext* ctx) {
    if (session == NULL || ctx == NULL) {
        return -1;
    }

    int loop_count = 0;
    int stream_retries = 0;
    int empty_retries = 0;

    LOG_INFO("Starting iterative tool calling loop");

    while (1) {
        /* Once Ctrl+C has cancelled this turn, stop before another round:
         * an interrupt a tool acknowledged is still a cancelled turn. */
        if (interrupt_requested()) return -2;
        loop_count++;
        if (loop_count > ITERATIVE_LOOP_MAX_ITERATIONS) {
            ui_notice(UI_ERROR, "Error: Iterative tool loop exceeded safety limit of %d iterations",
                    ITERATIVE_LOOP_MAX_ITERATIONS);
            return -1;
        }
        LOG_DEBUG("Tool calling loop iteration %d", loop_count);
        inject_steering(session);

        TokenConfig token_config;
        token_config_init(&token_config, session->session_data.config.context_window);
        TokenUsage token_usage;
        int token_rc = manage_conversation_tokens(session, "", &token_config, &token_usage);
        if (token_rc == SESSION_CONTEXT_FULL) {
            LOG_WARN("iterative_loop: context full, propagating");
            return SESSION_CONTEXT_FULL;
        }
        if (token_rc != 0) {
            ui_notice(UI_ERROR, "Error: Failed to calculate token allocation for tool loop iteration %d", loop_count);
            return -1;
        }

        int iteration_max_tokens = session->session_data.config.max_tokens != -1
                                       ? session->session_data.config.max_tokens
                                       : token_usage.available_response_tokens;
        LOG_DEBUG("Using %d max_tokens for tool loop iteration %d", iteration_max_tokens, loop_count);

        LLMRoundTripResult rt;
        LOG_DEBUG("Making API request for tool loop iteration %d", loop_count);

        char* status_line = iterative_loop_format_status(
            loop_count, ITERATIVE_LOOP_MAX_ITERATIONS,
            token_usage.total_prompt_tokens,
            session->session_data.config.context_window);

        DispatchDecision dispatch = message_dispatcher_select_mode(session);
        /* Streaming callbacks display text/thinking live; only the buffered
         * path needs it re-displayed after the round trip. */
        int streamed = dispatch.mode == DISPATCH_STREAMING && dispatch.provider != NULL;
        int rt_rc;
        if (streamed) {
            rt_rc = streaming_round_trip_execute(session, dispatch.provider,
                                                  "", iteration_max_tokens, status_line, &rt);
        } else {
            rt_rc = api_round_trip_execute(session, "", iteration_max_tokens, status_line, &rt);
        }
        free(status_line);
        if (rt_rc != 0) {
            if (interrupt_requested()) {
                LOG_INFO("iterative_loop: round cancelled, not retrying");
                return -2;
            }
            stream_retries++;
            if (stream_retries <= STREAM_RETRY_MAX) {
                int delay_ms = 1000 * (1 << (stream_retries - 1));
                LOG_WARN("API request failed in tool loop iteration %d, retry %d/%d in %dms",
                         loop_count, stream_retries, STREAM_RETRY_MAX, delay_ms);
                usleep(delay_ms * 1000);
                continue;
            }
            return -1;
        }
        stream_retries = 0;

        const char* assistant_content = rt.parsed.response_content ?
                                        rt.parsed.response_content :
                                        rt.parsed.thinking_content;

        ToolCall *tool_calls = rt.tool_calls;
        int call_count = rt.tool_call_count;
        rt.tool_calls = NULL;
        rt.tool_call_count = 0;

        /* A round with no tool calls, no visible text and no reasoning is a
         * degenerate completion (thinking models occasionally spend the whole
         * turn in reasoning and emit nothing else): retry it a bounded number
         * of times before ending the turn with a visible warning. */
        if (call_count == 0 &&
            is_blank(rt.parsed.response_content) &&
            is_blank(rt.parsed.thinking_content)) {
            empty_retries++;
            if (empty_retries <= EMPTY_RETRY_MAX) {
                int delay_ms = 1000 * (1 << (empty_retries - 1));
                LOG_WARN("Empty model response in tool loop iteration %d, retry %d/%d in %dms",
                         loop_count, empty_retries, EMPTY_RETRY_MAX, delay_ms);
                if (!session->session_data.config.json_output_mode) {
                    ui_notice(UI_WARN,
                            "Warning: model returned an empty response; retrying (%d/%d)",
                            empty_retries, EMPTY_RETRY_MAX);
                    ui_print_flush(UI_ERR);
                }
                api_round_trip_cleanup(&rt);
                usleep(delay_ms * 1000);
                continue;
            }
            LOG_WARN("Empty model response persisted after %d retries; ending turn",
                     empty_retries);
            if (!session->session_data.config.json_output_mode) {
                ui_notice(UI_WARN,
                        "Warning: the model returned no visible response after %d attempts; ending the turn.",
                        empty_retries);
                ui_print_flush(UI_ERR);
            }
            /* Do not store a blank assistant message; fall through to the
             * normal (empty) completion display below. */
            assistant_content = NULL;
        } else {
            empty_retries = 0;
        }

        /* Visible text only: reasoning never reaches plugins. A rewrite
         * replaces the stored text; streamed text is already on screen. */
        if (hook_rewrite_post_llm_text(&session->plugin_manager, session,
                                       &rt.parsed.response_content,
                                       tool_calls, call_count))
            assistant_content = rt.parsed.response_content;

        if (call_count > 0) {
            if (rt.parsed.response_content != NULL && strlen(rt.parsed.response_content) > 0) {
                if (!session->session_data.config.json_output_mode) {
                    if (!streamed) display_streaming_text(rt.parsed.response_content,
                                           strlen(rt.parsed.response_content));
                } else {
                    json_output_assistant_text(rt.parsed.response_content,
                                               rt.parsed.prompt_tokens,
                                               rt.parsed.completion_tokens);
                }
            }

            if (!session->session_data.config.json_output_mode) {
                display_streaming_complete(rt.parsed.prompt_tokens,
                                           rt.parsed.completion_tokens);
            } else {
                json_output_assistant_tool_calls_buffered(tool_calls, call_count,
                                                          rt.parsed.prompt_tokens,
                                                          rt.parsed.completion_tokens);
            }

            /* Without response text the reasoning is already the content,
             * unless it travels as replayable blocks. */
            conversation_append_assistant(session,
                                          rt.parsed.reasoning_blocks ? rt.parsed.response_content : assistant_content,
                                          rt.parsed.response_content ? rt.parsed.thinking_content : NULL,
                                          rt.parsed.reasoning_blocks, tool_calls, call_count);
        } else {
            conversation_append_assistant(session, assistant_content, NULL, NULL, NULL, 0);

            if (assistant_content != NULL && session->session_data.config.json_output_mode) {
                json_output_assistant_text(assistant_content,
                                           rt.parsed.prompt_tokens,
                                           rt.parsed.completion_tokens);
            }
        }

        if (call_count == 0) {
            LOG_INFO("No more tool calls - ending loop after %d iterations", loop_count);
            if (!session->session_data.config.json_output_mode) {
                if (!streamed && rt.parsed.thinking_content != NULL) {
                    display_streaming_thinking(rt.parsed.thinking_content,
                                               strlen(rt.parsed.thinking_content));
                }
                if (!streamed && rt.parsed.response_content != NULL) {
                    display_streaming_text(rt.parsed.response_content,
                                           strlen(rt.parsed.response_content));
                }
                display_streaming_complete(rt.parsed.prompt_tokens,
                                           rt.parsed.completion_tokens);
            }

            api_round_trip_cleanup(&rt);
            return 0;
        }

        api_round_trip_cleanup(&rt);
        assistant_content = NULL;  /* borrowed from rt; invalidated by cleanup */

        int new_tool_calls = 0;
        for (int i = 0; i < call_count; i++) {
            if (!tool_orchestration_is_duplicate(ctx, tool_calls[i].id)) {
                new_tool_calls++;
            }
        }

        if (new_tool_calls == 0) {
            LOG_INFO("All %d tool calls already executed - ending loop to prevent infinite iteration", call_count);
            cleanup_tool_calls(tool_calls, call_count);
            return 0;
        }

        LOG_DEBUG("Found %d new tool calls (out of %d total) in iteration %d",
                  new_tool_calls, call_count, loop_count);

        ToolResult *results = calloc(call_count, sizeof(ToolResult));
        if (results == NULL) {
            cleanup_tool_calls(tool_calls, call_count);
            return -1;
        }

        int *tool_call_indices = malloc(call_count * sizeof(int));
        if (tool_call_indices == NULL) {
            free(results);
            cleanup_tool_calls(tool_calls, call_count);
            return -1;
        }

        ToolBatchContext batch_ctx = { .session = session, .orchestration = ctx };
        int executed_count = 0;
        int batch_status = tool_batch_execute(&batch_ctx, tool_calls, call_count,
                                               results, tool_call_indices, &executed_count);

        conversation_append_tool_results(session, results, executed_count,
                                         tool_calls, tool_call_indices);

        /* A tool that handled the interrupt (a subagent wait acknowledges it)
         * leaves the batch reporting 0; the turn is still cancelled. */
        if (batch_status == 0 && interrupt_requested()) batch_status = -2;

        if (batch_status != 0) {
            free(tool_call_indices);
            cleanup_tool_results(results, executed_count);
            cleanup_tool_calls(tool_calls, call_count);
            return batch_status;
        }

        free(tool_call_indices);
        cleanup_tool_results(results, executed_count);
        cleanup_tool_calls(tool_calls, call_count);
    }
}
