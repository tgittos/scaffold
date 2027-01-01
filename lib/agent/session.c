/* lib/ boundary: this file must not depend on src/. */
#define LOG_MODULE     LOG_MOD_AGENT
#define LOG_MODULE_STR "agent"
#include "../util/log.h"

#include "session.h"
#include "session_configurator.h"
#include "message_dispatcher.h"
#include "message_processor.h"
#include "context_enhancement.h"
#include "tool_executor.h"
#include "tool_batch_executor.h"
#include "streaming_handler.h"
#include "recap.h"
#include "../tools/todo_tool.h"
#include "../tools/todo_display.h"
#include "../tools/builtin_tools.h"
#include "../tools/mode_tool.h"
#include "../tools/tool_extension.h"
#include "../tools/messaging_tool.h"
#include "../util/uuid_utils.h"
#include "../session/conversation_tracker.h"
#include "../session/session_manager.h"
#include "../ipc/message_store.h"
#include "../network/api_common.h"
#include "../network/image_attachment.h"
#include "../session/conversation_compactor.h"
#include "../session/rolling_summary.h"
#include "../llm/llm_provider.h"
#include "../llm/llm_client.h"
#include "async_executor.h"
#include "../util/config.h"
#include "../mcp/mcp_config_discovery.h"
#include "../plugin/plugin_manager.h"
#include "../plugin/hook_dispatcher.h"
#include "../ui/status_line.h"
#include "../ui/json_output.h"
#include "../ui/tui/app/ui.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The text comes from an untrusted project file: control characters (terminal
 * escapes, newlines that fake extra lines) are shown as '?'. */
static void print_clean(const char* text) {
    char clean[1024];
    size_t n = 0;
    for (const char* p = text ? text : ""; *p && n + 1 < sizeof(clean); p++) {
        unsigned char c = (unsigned char)*p;
        clean[n++] = (c < 0x20 || c == 0x7f) ? '?' : (char)c;
    }
    clean[n] = '\0';
    ui_printf(UI_ERR, "%s", clean);
}

static void print_key_names(const char* label, const KeyValueArray* items) {
    if (items->count == 0) {
        return;
    }
    ui_printf(UI_ERR, "    %s:", label);
    for (size_t i = 0; i < items->count; i++) {
        ui_printf(UI_ERR, " ");
        print_clean(items->data[i].key);
    }
    ui_printf(UI_ERR, "\n");
}

/* Asks on the terminal before session_init() has started the UI. Anything but "y" refuses. */
static int mcp_trust_prompt(const char* project_root, const MCPServerConfigArray* servers, void* ctx) {
    (void)ctx;
    ui_printf(UI_ERR, "\nThe project at ");
    print_clean(project_root);
    ui_printf(UI_ERR, " configures MCP servers:\n");
    for (size_t i = 0; i < servers->count; i++) {
        const MCPServerConfig* s = &servers->data[i];
        ui_printf(UI_ERR, "  ");
        print_clean(s->name);
        ui_printf(UI_ERR, ": ");
        print_clean(s->command ? s->command : s->url);
        for (size_t a = 0; a < s->args.count; a++) {
            ui_printf(UI_ERR, " ");
            print_clean(s->args.data[a]);
        }
        ui_printf(UI_ERR, "\n");
        print_key_names("env vars", &s->env_vars);
        print_key_names("headers", &s->headers);
    }
    ui_printf(UI_ERR, "Starting them can run these commands and contact these URLs. Trust this project's MCP servers? [y/N] ");
    ui_print_flush(UI_ERR);

    char answer[16] = "";
    if (fgets(answer, sizeof(answer), stdin) == NULL) {
        return 0;
    }
    return answer[0] == 'y' || answer[0] == 'Y';
}

/* One summary line once every server has settled; per-server reasons are in the log. */
static void mcp_emit_summary(MCPClient* client, int hint, int json) {
    char line[256];
    MCPStatusCounts counts = mcp_client_counts(client);
    if (!mcp_format_summary(&counts, hint, line, sizeof(line))) {
        return;
    }
    if (json) {
        json_output_system("mcp", line);
    } else if (hint) {
        ui_notice(UI_INFO, "%s", line);
    } else {
        ui_printf(UI_ERR, "%s\n", line);
    }
}

static void mcp_settled(MCPClient* client, void* ctx) {
    (void)ctx;
    /* Once teardown has begun the UI may be gone. */
    if (__atomic_load_n(&client->cancel, __ATOMIC_ACQUIRE)) {
        return;
    }
    mcp_emit_summary(client, 1, 0);
}

void session_mcp_stop_background(AgentSession* session) {
    if (session != NULL && session->mcp_client.initialized) {
        mcp_client_disconnect_servers(&session->mcp_client);
    }
}

int session_mcp_start_background(AgentSession* session) {
    if (session == NULL || !session->mcp_background) return 0;
    return mcp_client_start_connect(&session->mcp_client, mcp_settled, session);
}

void session_sync_mcp_tools(AgentSession* session) {
    if (session != NULL && session->mcp_client.initialized) {
        mcp_client_register_tools(&session->mcp_client, &session->tools);
    }
}

int session_init(AgentSession* session) {
    if (session == NULL) return -1;

    session->model_registry = NULL;
    session->current_mode = PROMPT_MODE_DEFAULT;
    session->first_turn_context_injected = 0;

    if (uuid_generate_v4(session->session_id) != 0) {
        ui_printf(UI_ERR, "Warning: Failed to generate session ID, using fallback\n");
        snprintf(session->session_id, sizeof(session->session_id), "fallback-%ld", (long)time(NULL));
    }
    conversation_tracker_set_session_id(session->session_id);

    /* Capture when this process started, and when the session before it last
     * stored a message, before anything of this session is written: the newest
     * stored message belongs to the previous session when the harness was
     * restarted. Reported to the model through the "# Session Times" section
     * of the dynamic context. */
    session->harness_start_time = time(NULL);
    session->previous_session_end = conversation_tracker_last_message_time();

    tool_result_spill_sweep_stale();

    session->polling_config.auto_poll_enabled = 1;
    session->polling_config.poll_interval_ms = MESSAGE_POLLER_DEFAULT_INTERVAL_MS;
    session->message_poller = NULL;

    session_data_init(&session->session_data);

    if (load_conversation_history(&session->session_data.conversation) != 0) {
        ui_printf(UI_ERR, "Error: Failed to load conversation history\n");
        goto cleanup_session_data;
    }

    init_tool_registry(&session->tools);
    /* Tools capture registry->services when they register. */
    session->tools.services = session->services;
    if (register_builtin_tools(&session->tools) != 0) {
        ui_printf(UI_ERR, "Warning: Failed to register built-in tools\n");
    }

    mode_tool_set_session(session);

    if (tool_extension_init_all(&session->tools) != 0) {
        ui_printf(UI_ERR, "Warning: Some tool extensions failed to initialize\n");
    }

    if (todo_list_init(&session->todo_list) != 0) {
        ui_printf(UI_ERR, "Error: Failed to initialize todo list\n");
        goto cleanup_tools;
    }

    if (register_todo_tool(&session->tools, &session->todo_list, session->services) != 0) {
        ui_printf(UI_ERR, "Warning: Failed to register todo tools\n");
    }

    TodoDisplayConfig display_config = {
        .enabled = true,
        .show_completed = false,
        .compact_mode = true,
        .max_display_items = 5
    };
    if (todo_display_init(&display_config) != 0) {
        ui_printf(UI_ERR, "Warning: Failed to initialize todo display\n");
    }

    /* MCP servers are optional; initialization failures are non-fatal */
    if (mcp_client_init(&session->mcp_client) != 0) {
        ui_printf(UI_ERR, "Warning: Failed to initialize MCP client\n");
    } else {
        session->mcp_client.sign_in_available = session->mcp_background;
        MCPDiscoveryOptions discovery = {0};
        if (session->mcp_trust_prompt_enabled) {
            discovery.trust_prompt = mcp_trust_prompt;
        }
        if (mcp_client_discover_config(&session->mcp_client, &discovery) == 0 &&
            !session->mcp_background &&
            mcp_client_connect_servers(&session->mcp_client) == 0) {
            session_sync_mcp_tools(session);
            mcp_emit_summary(&session->mcp_client, 0, session->mcp_json_summary);
        }
    }

    if (subagent_manager_init_with_config(&session->subagent_manager,
                                          config_get_int("max_subagents",
                                                         SUBAGENT_MAX_DEFAULT),
                                          subagent_timeout_from_config()) != 0) {
        ui_printf(UI_ERR, "Warning: Failed to initialize subagent manager\n");
    } else {
        if (register_subagent_tool(&session->tools, &session->subagent_manager) != 0) {
            ui_printf(UI_ERR, "Warning: Failed to register subagent tool\n");
        }
        if (register_subagent_status_tool(&session->tools, &session->subagent_manager) != 0) {
            ui_printf(UI_ERR, "Warning: Failed to register subagent_status tool\n");
        }
    }

    if (llm_client_init() != 0) {
        ui_printf(UI_ERR, "Error: Failed to initialize LLM HTTP subsystem\n");
        goto cleanup_subsystems;
    }

    /* Plugins are optional; failures are non-fatal */
    plugin_manager_init(&session->plugin_manager);
    plugin_manager_set_context(&session->plugin_manager, session->mode_name, session->session_id);
    plugin_manager_discover(&session->plugin_manager);
    plugin_manager_start_all(&session->plugin_manager, &session->tools);

    return 0;

cleanup_subsystems:
    subagent_manager_cleanup(&session->subagent_manager);
    mcp_client_cleanup(&session->mcp_client);
    clear_todo_tool_reference();
    todo_display_cleanup();
    todo_list_destroy(&session->todo_list);
cleanup_tools:
    tool_extension_shutdown_all();
    cleanup_tool_registry(&session->tools);
cleanup_session_data:
    session_data_cleanup(&session->session_data);
    return -1;
}

void session_cleanup(AgentSession* session) {
    if (session == NULL) return;

    if (session->message_poller != NULL) {
        message_poller_stop(session->message_poller);
        message_poller_destroy(session->message_poller);
        session->message_poller = NULL;
    }

    plugin_manager_shutdown_all(&session->plugin_manager);

    provider_registry_cleanup();
    llm_client_cleanup();

    tool_extension_shutdown_all();

    subagent_manager_cleanup(&session->subagent_manager);
    mcp_client_cleanup(&session->mcp_client);

    messaging_tool_cleanup();
    mode_tool_set_session(NULL);

    /* Cleanup ordering: todo tool holds a pointer to todo_list, which the registry references */
    clear_todo_tool_reference();
    todo_display_cleanup();

    todo_list_destroy(&session->todo_list);
    cleanup_tool_registry(&session->tools);
    session_data_cleanup(&session->session_data);
    tool_result_spill_cleanup();
    config_cleanup();
}

void session_wire_services(AgentSession* session) {
    if (session == NULL) return;

    if (services_get_task_store(session->services) == NULL) {
        ui_printf(UI_ERR, "Warning: Task store unavailable, using in-memory tasks only\n");
    }

    if (services_get_message_store(session->services) == NULL) {
        ui_printf(UI_ERR, "Warning: Message store unavailable, messaging disabled\n");
    } else {
        messaging_tool_set_services(session->services);
        messaging_tool_set_agent_id(session->session_id);
        const char* parent_id = getenv(SCAFFOLD_PARENT_AGENT_ID_ENV);
        if (parent_id != NULL && parent_id[0] != '\0') {
            messaging_tool_set_parent_agent_id(parent_id);
        }
    }
}

int session_load_config(AgentSession* session) {
    if (session == NULL) return -1;
    return session_configurator_load(session);
}

int session_start_message_polling(AgentSession* session) {
    if (session == NULL) {
        return -1;
    }

    if (!session->polling_config.auto_poll_enabled) {
        LOG_DEBUG("Message polling disabled by configuration");
        return 0;
    }

    if (services_get_message_store(session->services) == NULL) {
        LOG_DEBUG("Message store unavailable, skipping message polling");
        return 0;
    }

    if (session->message_poller != NULL) {
        return 0;
    }

    session->message_poller = message_poller_create(session->session_id,
                                                     session->polling_config.poll_interval_ms,
                                                     session->services);
    if (session->message_poller == NULL) {
        ui_printf(UI_ERR, "Warning: Failed to create message poller\n");
        return -1;
    }

    if (message_poller_start(session->message_poller) != 0) {
        ui_printf(UI_ERR, "Warning: Failed to start message poller\n");
        message_poller_destroy(session->message_poller);
        session->message_poller = NULL;
        return -1;
    }

    LOG_INFO("Message polling started (interval: %dms)", session->polling_config.poll_interval_ms);
    return 0;
}

void session_stop_message_polling(AgentSession* session) {
    if (session == NULL || session->message_poller == NULL) {
        return;
    }

    message_poller_stop(session->message_poller);
    message_poller_destroy(session->message_poller);
    session->message_poller = NULL;
    LOG_DEBUG("Message polling stopped");
}

int session_generate_recap(AgentSession* session, int max_messages) {
    return recap_generate(session, max_messages);
}

int session_execute_tool_workflow(AgentSession* session, ToolCall* tool_calls,
                                   int call_count, const char* user_message,
                                   int max_tokens) {
    return tool_executor_run_workflow(session, tool_calls, call_count,
                                      user_message, max_tokens);
}

int session_response_token_budget(AgentSession* session, const char* user_message) {
    if (session->session_data.config.max_tokens != -1) {
        return session->session_data.config.max_tokens;
    }
    TokenConfig config;
    token_config_init(&config, session->session_data.config.context_window);
    TokenUsage usage;
    if (calculate_token_allocation(&session->session_data, user_message, &config, &usage) != 0) {
        return config.min_response_tokens;
    }
    return usage.available_response_tokens;
}

int session_compact_for_overflow(AgentSession* session) {
    if (session == NULL) return 0;

    CompactionConfig config;
    compaction_config_init(&config);
    config.summarize = 1;
    int target = (int)(session->session_data.config.context_window * COMPACTION_TARGET_THRESHOLD);

    CompactionResult result;
    if (compact_conversation(&session->session_data, &config, target, &result) != COMPACT_SUCCESS_TRIMMED) {
        LOG_WARN("Context overflow: compaction trimmed nothing, not retrying");
        return 0;
    }
    status_line_invalidate_context();
    LOG_WARN("Context overflow: trimmed %d messages, retrying once", result.messages_trimmed);
    if (!session->session_data.config.json_output_mode) {
        ui_notice(UI_WARN, "Context window exceeded; compacted %d messages and retrying",
                  result.messages_trimmed);
    }
    return 1;
}

/* All payload construction routes through message_dispatcher_build_payload()
 * to guarantee the pre_llm_send plugin hook fires exactly once per request. */

int manage_conversation_tokens(AgentSession* session, const char* user_message,
                               TokenConfig* config, TokenUsage* usage) {
    if (session == NULL || config == NULL || usage == NULL) {
        return -1;
    }

    session_sync_mcp_tools(session);
    session->session_data.tool_count = session->tools.functions.count;

    int result = calculate_token_allocation(&session->session_data, user_message, config, usage);
    if (result != 0) {
        return result;
    }

    CompactionConfig compact_config;
    compaction_config_init(&compact_config);

    compact_config.background_threshold = (int)(config->context_window * COMPACTION_TRIGGER_THRESHOLD);

    CompactionResult background_result = {0};
    int background_status = background_compact_conversation(&session->session_data, &compact_config, &background_result);

    if (background_status == 0 && background_result.tokens_saved > 0) {
        LOG_DEBUG("Background trimming saved %d tokens, recalculating allocation", background_result.tokens_saved);
        cleanup_compaction_result(&background_result);
        status_line_invalidate_context();

        result = calculate_token_allocation(&session->session_data, user_message, config, usage);
        if (result != 0) {
            return result;
        }
        LOG_DEBUG("After background trimming: %d response tokens available", usage->available_response_tokens);
    } else if (background_status == 0) {
        cleanup_compaction_result(&background_result);
    }

    if (usage->available_response_tokens < config->min_response_tokens * 2) {
        LOG_WARN("Available response tokens (%d) below comfortable threshold, attempting emergency trimming",
                 usage->available_response_tokens);

        int target_tokens = (int)(config->context_window * 0.7);

        CompactionResult compact_result = {0};
        int compact_status = compact_conversation(&session->session_data, &compact_config, target_tokens, &compact_result);

        if (compact_status == 0 && compact_result.tokens_saved > 0) {
            LOG_DEBUG("Trimming saved %d tokens, recalculating allocation", compact_result.tokens_saved);
            cleanup_compaction_result(&compact_result);
            status_line_invalidate_context();

            result = calculate_token_allocation(&session->session_data, user_message, config, usage);
            if (result == 0) {
                LOG_DEBUG("After trimming: %d response tokens available", usage->available_response_tokens);
            }

            /* Check if context is still nearly full after emergency compaction */
            if (result == 0 && config->context_window > 0) {
                float utilization = (float)usage->total_prompt_tokens / (float)config->context_window;
                if (utilization >= CONTEXT_FULL_THRESHOLD) {
                    LOG_WARN("Context utilization %.1f%% >= %.0f%% threshold after compaction",
                             utilization * 100.0f, CONTEXT_FULL_THRESHOLD * 100.0f);
                    return SESSION_CONTEXT_FULL;
                }
            }

            return result;
        } else {
            LOG_DEBUG("Trimming failed or ineffective, using original allocation");
            cleanup_compaction_result(&compact_result);
        }
    }

    /* Final utilization check after all compaction attempts */
    if (config->context_window > 0) {
        float utilization = (float)usage->total_prompt_tokens / (float)config->context_window;
        if (utilization >= CONTEXT_FULL_THRESHOLD) {
            LOG_WARN("Context utilization %.1f%% >= %.0f%% threshold",
                 utilization * 100.0f, CONTEXT_FULL_THRESHOLD * 100.0f);
            return SESSION_CONTEXT_FULL;
        }
    }

    return 0;
}

int session_process_message(AgentSession* session, const char* user_message) {
    if (session == NULL || user_message == NULL) return -1;

    /* Parse image attachments from @path references */
    ImageParseResult image_parse;
    int has_images = 0;
    const char *effective_message = user_message;

    if (image_attachment_parse(user_message, &image_parse) == 0) {
        if (image_parse.count > 0) {
            has_images = 1;
            api_common_set_pending_images(image_parse.items, image_parse.count);
            effective_message = image_parse.cleaned_text;
        } else {
            image_attachment_cleanup(&image_parse);
        }
    }

    /* Plugin hook: post_user_input */
    char *hook_msg = strdup(effective_message);
    if (hook_msg) {
        HookAction hr = hook_dispatch_post_user_input(&session->plugin_manager, session, &hook_msg);
        if (hr == HOOK_SKIP) {
            free(hook_msg);
            if (has_images) {
                api_common_clear_pending_images();
                image_attachment_cleanup(&image_parse);
            }
            return 0;
        }
        effective_message = hook_msg;
    }

    TokenConfig token_config;
    token_config_init(&token_config, session->session_data.config.context_window);

    TokenUsage token_usage;
    int token_rc = manage_conversation_tokens(session, effective_message, &token_config, &token_usage);
    if (token_rc == SESSION_CONTEXT_FULL) {
        LOG_WARN("session_process_message: context full, propagating");
        free(hook_msg);
        if (has_images) {
            api_common_clear_pending_images();
            image_attachment_cleanup(&image_parse);
        }
        return SESSION_CONTEXT_FULL;
    }
    if (token_rc != 0) {
        ui_printf(UI_ERR, "Error: Failed to calculate token allocation\n");
        free(hook_msg);
        if (has_images) {
            api_common_clear_pending_images();
            image_attachment_cleanup(&image_parse);
        }
        return -1;
    }

    int max_tokens = session->session_data.config.max_tokens;
    if (max_tokens == -1) {
        max_tokens = token_usage.available_response_tokens;
    }

    LOG_DEBUG("Token allocation: response=%d, safety_buffer=%d, context_window=%d",
              max_tokens, token_usage.safety_buffer_used, token_usage.context_window_used);

    int result;
    DispatchDecision dispatch = message_dispatcher_select_mode(session);
    if (dispatch.mode == DISPATCH_STREAMING) {
        result = streaming_process_message(session, dispatch.provider, effective_message, max_tokens);
    } else {
        LLMRoundTripResult rt;
        if (api_round_trip_execute(session, effective_message, max_tokens, NULL, &rt) != 0) {
            free(hook_msg);
            if (has_images) {
                api_common_clear_pending_images();
                image_attachment_cleanup(&image_parse);
            }
            return -1;
        }

        result = message_processor_handle_response(session, &rt, effective_message, max_tokens);
        api_round_trip_cleanup(&rt);
    }

    free(hook_msg);
    if (has_images) {
        api_common_clear_pending_images();
        image_attachment_cleanup(&image_parse);
    }
    return result;
}

int session_continue(AgentSession* session) {
    if (session == NULL) return -1;

    TokenConfig token_config;
    token_config_init(&token_config, session->session_data.config.context_window);

    TokenUsage token_usage;
    int token_rc = manage_conversation_tokens(session, NULL, &token_config, &token_usage);
    if (token_rc == SESSION_CONTEXT_FULL) {
        LOG_WARN("session_continue: context full, propagating");
        return SESSION_CONTEXT_FULL;
    }
    if (token_rc != 0) {
        ui_printf(UI_ERR, "Error: Failed to calculate token allocation\n");
        return -1;
    }

    int max_tokens = session->session_data.config.max_tokens;
    if (max_tokens == -1) {
        max_tokens = token_usage.available_response_tokens;
    }

    LOG_DEBUG("session_continue: triggering LLM with current conversation");

    DispatchDecision dispatch = message_dispatcher_select_mode(session);
    if (dispatch.mode == DISPATCH_STREAMING) {
        return streaming_process_message(session, dispatch.provider, NULL, max_tokens);
    }

    LLMRoundTripResult rt;
    if (api_round_trip_execute(session, NULL, max_tokens, NULL, &rt) != 0) {
        return -1;
    }

    int result = message_processor_handle_response(session, &rt, NULL, max_tokens);
    api_round_trip_cleanup(&rt);
    return result;
}
