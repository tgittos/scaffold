#define LOG_MODULE     LOG_MOD_AGENT
#define LOG_MODULE_STR "agent"
#include "../util/log.h"
#include "agent.h"
#include "../util/interrupt.h"
#include "repl.h"
#include "oneshot_wait.h"
#include "../workflow/workflow.h"
#include "../session/conversation_tracker.h"
#include "../util/ansi_codes.h"
#include "../ui/output_formatter.h"
#include "../ui/json_output.h"
#include "../util/app_home.h"
#include "../ui/tui/app/ui.h"
#include "../ui/status_line.h"
#include "../tools/subagent_tool.h"
#include "../tools/tool_extension.h"
#include "../ui/slash_commands.h"
#include "../tools/memory_tool.h"
#include "../tools/goap_tools.h"
#include "../tools/orchestrator_tool.h"
#include "../util/context_retriever.h"
#include "../orchestrator/supervisor.h"
#include "../orchestrator/orchestrator.h"
#include "../services/services.h"
#include "../ipc/message_poller.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_worker_running = 1;

static void worker_signal_handler(int signum) {
    (void)signum;
    g_worker_running = 0;
}

/* The mode name plugins receive in initialize; "json" covers the interactive
 * and one-shot runs that emit JSONL instead of drawing the terminal UI. */
static const char* agent_mode_name(const AgentConfig* config) {
    switch (config->mode) {
        case AGENT_MODE_INTERACTIVE: return config->json_mode ? "json" : "repl";
        case AGENT_MODE_SINGLE_SHOT: return config->json_mode ? "json" : "oneshot";
        case AGENT_MODE_BACKGROUND:  return "subagent";
        case AGENT_MODE_WORKER:      return "worker";
        case AGENT_MODE_SUPERVISOR:  return "supervisor";
    }
    return NULL;
}

int agent_init(Agent* agent, const AgentConfig* config) {
    if (agent == NULL) {
        return -1;
    }

    /* Ignore SIGPIPE process-wide so writes to broken pipes (crashed plugins,
     * closed sockets) return EPIPE instead of killing the process. */
    struct sigaction sa_pipe = { .sa_handler = SIG_IGN, .sa_flags = 0 };
    sigemptyset(&sa_pipe.sa_mask);
    sigaction(SIGPIPE, &sa_pipe, NULL);

    memset(agent, 0, sizeof(Agent));

    if (config != NULL) {
        agent->config = *config;
    } else {
        agent->config = agent_config_default();
    }

    /* Initialize home directory FIRST - services depend on it */
    app_home_set_app_name(agent->config.app_name);
    if (app_home_init(agent->config.home_dir) != 0) {
        return -1;
    }
    app_home_ensure_exists();

    if (agent->config.services != NULL) {
        agent->services = agent->config.services;
        agent->owns_services = false;
    } else {
        agent->services = services_create_default();
        if (agent->services == NULL) {
            return -1;
        }
        agent->owns_services = true;
    }

    /* Initialize structured logging.
     * --debug (legacy) maps to LOG_DEBUG + all modules.
     * --log <level> takes priority over --debug. */
    {
        LogLevel lvl;
        uint32_t mods;

        if (agent->config.log_level >= 0) {
            lvl  = (LogLevel)agent->config.log_level;
            mods = agent->config.log_modules ? agent->config.log_modules
                                             : (uint32_t)LOG_MOD_ALL;
        } else if (agent->config.debug) {
            lvl  = LOG_DEBUG;
            mods = (uint32_t)LOG_MOD_ALL;
        } else {
            lvl  = LOG_ERROR;
            mods = 0;
        }

        log_init(lvl, mods);
        log_http_body_enabled = agent->config.log_http_body;
    }

    /* For BACKGROUND mode (subagent), set env var BEFORE session init
     * so tool registration knows to skip subagent tools */
    if (agent->config.mode == AGENT_MODE_BACKGROUND) {
        setenv("AGENT_IS_SUBAGENT", "1", 1);
        conversation_tracker_set_persistent(0);
    }

    /* conversation_tracker needs services before session_init because
     * load_conversation_history() is called during session_init. */
    conversation_tracker_set_services(agent->services);

    /* Wire services BEFORE session_init: it hands them to the tool registry
     * before register_*_tools() captures them. */
    agent->session.services = agent->services;
    agent->session.mcp_trust_prompt_enabled =
        agent->config.mode == AGENT_MODE_INTERACTIVE && !agent->config.json_mode;
    agent->session.mcp_background = agent->session.mcp_trust_prompt_enabled;
    agent->session.slash_commands_enabled = agent->config.mode == AGENT_MODE_INTERACTIVE;
    agent->session.mcp_json_summary = agent->config.json_mode;

    agent->session.mode_name = agent_mode_name(&agent->config);

    if (session_init(&agent->session) != 0) {
        return -1;
    }
    agent->session.current_mode = agent->config.prompt_mode;
    status_line_set_mode(agent->config.prompt_mode);

    agent->session.model_override = agent->config.model_override;
    agent->session.context_window_override = agent->config.context_window_override;
    agent->session.system_prompt_override = agent->config.system_prompt_override;
    subagent_manager_set_services(&agent->session.subagent_manager, agent->services);
    document_store_set_services(agent->services);
    memory_tool_set_services(agent->services);
    goap_tools_set_services(agent->services); /* no-op when GOAP tools not registered (non-scaffold) */
    goap_tools_set_subagent_manager(&agent->session.subagent_manager); /* no-op when GOAP tools not registered */
    orchestrator_tool_set_services(agent->services); /* no-op when not registered (non-scaffold) */
    context_retriever_set_services(agent->services);
    session_wire_services(&agent->session);

    if (agent->config.mode == AGENT_MODE_BACKGROUND) {
        agent->session.subagent_manager.is_subagent_process = 1;
    }

    agent->initialized = true;

    if (agent->config.no_auto_messages) {
        agent->session.polling_config.auto_poll_enabled = 0;
    }
    if (agent->config.message_poll_interval_ms > 0) {
        agent->session.polling_config.poll_interval_ms = agent->config.message_poll_interval_ms;
    }

    return 0;
}

int agent_load_config(Agent* agent) {
    if (agent == NULL || !agent->initialized) {
        return -1;
    }

    if (session_load_config(&agent->session) != 0) {
        return -1;
    }

    if (agent->config.worker_system_prompt != NULL) {
        char *dup = strdup(agent->config.worker_system_prompt);
        if (dup == NULL) {
            return -1;
        }
        free(agent->session.session_data.config.system_prompt);
        agent->session.session_data.config.system_prompt = dup;
    }

    if (agent->config.no_stream) {
        agent->session.session_data.config.enable_streaming = false;
    }

    if (agent->config.json_mode) {
        agent->session.session_data.config.json_output_mode = true;
        set_json_output_mode(true);
        json_output_init();
    }

    agent->config_loaded = true;
    return 0;
}

int agent_oneshot_turn(AgentSession* session, const char* message, bool json_mode) {
    session->polling_config.auto_poll_enabled = 0;
    /* The terminal is never read: no prompt, no cursor, no choices. It stays
     * cooked, so Ctrl+C arrives as SIGINT; this replaces the embedded
     * Python's SIGINT handler, which only Python code would act on. */
    ui_set_interactive(0);
    if (interrupt_init() != 0) {
        ui_notice(UI_WARN, "Failed to initialize interrupt handling");
    }
    ui_set_plugin_manager(&session->plugin_manager);
    ui_init(UI_SINK_AUTO, json_mode, 0);
    if (ui_sink() == UI_SINK_TTY) ui_start_thread();
    status_line_init();
    status_line_set_model(session->session_data.config.model, session->session_data.config.context_window);
    ui_turn_start(UI_TURN_USER, NULL);
    const int ss_result = session_process_message(session, message);
    /* A turn stopped mid-request can fail with any code, not only -2. */
    const bool cancelled = ss_result == -2 || (ss_result != 0 && interrupt_requested());
    ui_turn_end(ss_result == 0, cancelled, ss_result == SESSION_CONTEXT_FULL, NULL);
    status_line_cleanup();
    /* The terminal goes back to plain writes before goal progress and the
     * change report. */
    ui_stop_thread();
    ui_shutdown();
    return cancelled ? 130 : ss_result;
}

int agent_run(Agent* agent) {
    if (agent == NULL || !agent->initialized || !agent->config_loaded) {
        return -1;
    }

    switch (agent->config.mode) {
        case AGENT_MODE_SINGLE_SHOT: {
            if (agent->config.initial_message == NULL) {
                return -1;
            }
            const time_t turn_started_at = time(NULL);
            const int turn_result = agent_oneshot_turn(&agent->session, agent->config.initial_message,
                                                       agent->config.json_mode);
            /* A no-phase goal created by this turn keeps running under a
             * supervisor after the turn's LLM call returns; wait for it so
             * `scaffold "build a todo app"` actually finishes instead of
             * handing control back while the goal is still in flight. Only
             * done after a successful turn — a turn-level error (e.g.
             * context full) is reported as-is. */
            if (turn_result != 0) {
                return turn_result;
            }
            return oneshot_wait_for_goals(&agent->session, goal_project_key(),
                                          turn_started_at, 500);
        }

        case AGENT_MODE_BACKGROUND: {
            if (agent->config.subagent_task == NULL) {
                return -1;
            }

            /* Subagents run with fresh context, not parent conversation history */
            cleanup_conversation_history(&agent->session.session_data.conversation);
            init_conversation_history(&agent->session.session_data.conversation);

            char* message = NULL;
            const char* task = agent->config.subagent_task;
            const char* context = agent->config.subagent_context;

            if (context != NULL && strlen(context) > 0) {
                size_t len = strlen("Context: ") + strlen(context) +
                             strlen("\n\nTask: ") + strlen(task) + 1;
                message = malloc(len);
                if (message != NULL) {
                    snprintf(message, len, "Context: %s\n\nTask: %s", context, task);
                }
            } else {
                message = strdup(task);
            }

            if (message == NULL) {
                return -1;
            }

            int result = session_process_message(&agent->session, message);

            free(message);
            return result;
        }

        case AGENT_MODE_WORKER: {
            if (agent->config.worker_queue_name == NULL) {
                ui_printf(UI_ERR, "Error: Worker mode requires queue name\n");
                return -1;
            }

            struct sigaction sa;
            sa.sa_handler = worker_signal_handler;
            sigemptyset(&sa.sa_mask);
            sa.sa_flags = 0;
            sigaction(SIGTERM, &sa, NULL);
            sigaction(SIGINT, &sa, NULL);

            WorkQueue* queue = work_queue_create(agent->config.worker_queue_name);
            if (queue == NULL) {
                ui_printf(UI_ERR, "Error: Failed to open queue '%s'\n",
                        agent->config.worker_queue_name);
                return -1;
            }

            LOG_INFO("Worker started for queue '%s'", agent->config.worker_queue_name);

            int items_processed = 0;
            int errors = 0;

            while (g_worker_running) {
                WorkItem* item = work_queue_claim(queue, agent->session.session_id);
                if (item == NULL) {
                    break;
                }

                LOG_INFO("Worker claimed item %s: %s", item->id,
                         item->task_description ? item->task_description : "(no description)");

                char* message = NULL;
                if (item->context != NULL && strlen(item->context) > 0) {
                    size_t len = strlen(item->task_description) + strlen(item->context) + 32;
                    message = malloc(len);
                    if (message != NULL) {
                        snprintf(message, len, "Context: %s\n\nTask: %s",
                                 item->context, item->task_description);
                    }
                } else {
                    message = strdup(item->task_description);
                }

                if (message == NULL) {
                    work_queue_fail(queue, item->id, "Failed to allocate message");
                    work_item_free(item);
                    errors++;
                    continue;
                }

                cleanup_conversation_history(&agent->session.session_data.conversation);
                init_conversation_history(&agent->session.session_data.conversation);

                int result = session_process_message(&agent->session, message);
                free(message);

                if (result == 0) {
                    const char* worker_result = "Task completed successfully";
                    ConversationHistory* conv = &agent->session.session_data.conversation;
                    for (int ci = (int)conv->count - 1; ci >= 0; ci--) {
                        if (conv->data[ci].role &&
                            strcmp(conv->data[ci].role, "assistant") == 0 &&
                            conv->data[ci].content) {
                            worker_result = conv->data[ci].content;
                            break;
                        }
                    }
                    work_queue_complete(queue, item->id, worker_result);
                    items_processed++;
                    LOG_INFO("Worker completed item %s", item->id);
                } else if (result == -2) {
                    work_queue_complete(queue, item->id, "Task interrupted by user");
                    LOG_INFO("Worker item %s interrupted by user", item->id);
                } else {
                    char error_msg[128];
                    snprintf(error_msg, sizeof(error_msg),
                             "Task processing failed with code %d", result);
                    work_queue_fail(queue, item->id, error_msg);
                    errors++;
                    LOG_ERROR("Worker failed item %s: %s", item->id, error_msg);
                }

                work_item_free(item);
            }

            LOG_INFO("Worker shutting down: %d items processed, %d errors",
                     items_processed, errors);

            work_queue_destroy(queue);
            return (errors > 0) ? -1 : 0;
        }

        case AGENT_MODE_SUPERVISOR: {
            if (agent->config.supervisor_goal_id == NULL) {
                ui_printf(UI_ERR, "Error: Supervisor mode requires goal ID\n");
                return -1;
            }

            cleanup_conversation_history(&agent->session.session_data.conversation);
            init_conversation_history(&agent->session.session_data.conversation);

            session_start_message_polling(&agent->session);

            int result = supervisor_run(&agent->session,
                                        agent->config.supervisor_goal_id);

            session_stop_message_polling(&agent->session);
            return result;
        }

        case AGENT_MODE_INTERACTIVE:
        default: {
            /* Clear stale supervisor PIDs from previous sessions */
            {
                goal_store_t *gs = services_get_goal_store(agent->services);
                if (gs != NULL) {
                    orchestrator_check_stale(gs);
                    orchestrator_respawn_dead(gs, goal_project_key());
                }
            }

            slash_commands_init(&agent->session);
            ui_set_plugin_manager(&agent->session.plugin_manager);
            ui_init(UI_SINK_AUTO, agent->config.json_mode, 0);
            if (!agent->config.json_mode) {
                ui_printf(UI_OUT, TERM_BOLD "Scaffold" TERM_RESET " - autonomous coding agent\n");
                ui_printf(UI_OUT, "Type /help for commands | quit, exit, Ctrl+D to end\n\n");
            }
            status_line_init();
            status_line_set_model(agent->session.session_data.config.model,
                                  agent->session.session_data.config.context_window);
            repl_show_greeting(&agent->session, agent->config.json_mode, 0, 0);
            repl_announce_plugin_hints(&agent->session);

            session_mcp_start_background(&agent->session);

            session_start_message_polling(&agent->session);

            int result = repl_run_session(&agent->session, agent->config.json_mode);

            session_stop_message_polling(&agent->session);
            slash_commands_cleanup();
            session_mcp_stop_background(&agent->session);
            ui_shutdown();

            return result;
        }
    }
}

void agent_cleanup(Agent* agent) {
    if (agent == NULL) {
        return;
    }

    if (agent->initialized) {
        session_cleanup(&agent->session);
        agent->initialized = false;
        agent->config_loaded = false;
    }

    if (agent->owns_services && agent->services != NULL) {
        services_destroy(agent->services);
        agent->services = NULL;
        agent->owns_services = false;
    }

    cleanup_output_formatter();
}
