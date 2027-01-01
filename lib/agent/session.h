/* Internal to lib/. External code should use agent.h. */
#ifndef LIB_AGENT_SESSION_H
#define LIB_AGENT_SESSION_H

#include "../session/session_manager.h"
#include "../tools/todo_manager.h"
#include "../tools/tools_system.h"
#include "../mcp/mcp_client.h"
#include "prompt_mode.h"
#include "../tools/subagent_tool.h"
#include "../ipc/message_poller.h"
#include "../services/services.h"
#include "../plugin/plugin_manager.h"
#include <time.h>

/** Returned when context window is nearly full after compaction attempts. */
#define SESSION_CONTEXT_FULL -3

/* Forward declaration — full definition in llm/model_capabilities.h */
typedef struct ModelRegistry ModelRegistry;

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    API_TYPE_OPENAI = 0,
    API_TYPE_ANTHROPIC = 1,
    API_TYPE_LOCAL = 2
} APIType;

typedef struct {
    int auto_poll_enabled;      /**< Whether to automatically poll for messages */
    int poll_interval_ms;       /**< Polling interval in milliseconds */
} SessionPollingConfig;

typedef struct AgentSession {
    char session_id[40];                /**< UUID for this session */
    SessionData session_data;           /**< Configuration and conversation history */
    TodoList todo_list;                 /**< Task tracking */
    ToolRegistry tools;                 /**< Registered tools */
    MCPClient mcp_client;               /**< Model Context Protocol client */
    SubagentManager subagent_manager;   /**< Subagent process management */
    message_poller_t* message_poller;   /**< Background message poller thread */
    SessionPollingConfig polling_config;/**< Polling configuration */
    Services* services;                 /**< Dependency injection container */
    ModelRegistry* model_registry;      /**< Model capability registry */
    const char* model_override;         /**< Model override from --model flag */
    int context_window_override;        /**< Context window override from --context-window flag */
    const char* system_prompt_override; /**< System prompt override from -p flag */
    PromptMode current_mode;            /**< Active behavioral prompt mode */
    PluginManager plugin_manager;       /**< Plugin subprocess management */
    int first_turn_context_injected;    /**< Flag: repo context already injected */
    time_t harness_start_time;          /**< When session_init() ran (this process's start); 0 before init */
    time_t previous_session_end;        /**< Last stored conversation message time before this session started; 0 when none */
    struct message_queue* steering_queue; /**< Lines the REPL steers into the running turn; NULL outside the interactive terminal */
    const char* mode_name;              /**< Session mode reported to plugins ("repl", "oneshot", ...); set before session_init, NULL when unknown */
    int mcp_trust_prompt_enabled;       /**< 1 when session_init() may ask whether to trust a project's MCP servers (interactive terminal only); set before session_init() */
    int slash_commands_enabled;         /**< 1 when the REPL dispatches slash commands (interactive mode); set before session_load_config() */
    int mcp_background;                 /**< 1 when MCP servers connect on background threads after session_mcp_start_background() instead of inside session_init(); set before session_init() */
    int mcp_json_summary;               /**< 1 when the synchronous MCP summary is a JSONL event on stdout rather than a stderr line; set before session_init() */
} AgentSession;

/**
 * Initialize an agent session.
 * Sets up all subsystems: tools, MCP, subagents, plugins, etc.
 *
 * Precondition: session must be zero-initialized or have session->services
 * (and optionally session->mode_name) pre-set before calling. session_init
 * does NOT reset either pointer.
 *
 * @param session Session structure to initialize
 * @return 0 on success, -1 on failure
 */
int session_init(AgentSession* session);

/**
 * Starts connecting the MCP servers on background threads when
 * session->mcp_background is set; no-op otherwise. Call once the UI is up. A
 * single summary notice is printed when every server has settled.
 */
int session_mcp_start_background(AgentSession* session);

/**
 * Aborts MCP connects still in flight and joins their threads, so no summary is
 * printed afterwards. Call before the UI shuts down.
 */
void session_mcp_stop_background(AgentSession* session);

/**
 * Registers the tools of MCP servers that connected since the last call. Runs
 * before each request is built; only the thread that runs turns may call it.
 */
void session_sync_mcp_tools(AgentSession* session);

/**
 * Clean up an agent session and free all resources.
 * Calls registered cleanup hooks, then cleans up internal subsystems.
 *
 * @param session Session to clean up
 */
void session_cleanup(AgentSession* session);

/**
 * Wire services into the session and check store availability.
 * Must be called after setting session->services and after session_init.
 *
 * @param session The session with services already set
 */
void session_wire_services(AgentSession* session);

/**
 * Load configuration for a session.
 * Loads API settings, system prompt, and model configuration.
 *
 * @param session The session
 * @return 0 on success, -1 on failure
 */
int session_load_config(AgentSession* session);

/**
 * Process a user message through the LLM and execute any tool calls.
 *
 * @param session The active session
 * @param user_message The message to process
 * @return 0 on success, -1 on error, -2 if interrupted by user (Ctrl+C)
 *
 * Return value -2 indicates the operation was cancelled by the user but the
 * session is still valid. A cancellation message has already been displayed
 * to the user, so callers should not print additional error messages.
 */
int session_process_message(AgentSession* session, const char* user_message);

/**
 * Continue the conversation without a new user message.
 * Triggers an LLM round-trip using the current conversation history as-is.
 * Use this after injecting a system message into conversation history.
 *
 * @param session The active session
 * @return 0 on success, -1 on error, -2 if interrupted by user (Ctrl+C)
 */
int session_continue(AgentSession* session);

/**
 * Start background message polling for the session.
 * Only starts if auto_poll_enabled is set in polling_config.
 *
 * @param session The session
 * @return 0 on success, -1 on failure
 */
int session_start_message_polling(AgentSession* session);

/**
 * Stop background message polling for the session.
 *
 * @param session The session
 */
void session_stop_message_polling(AgentSession* session);

/**
 * Generate a recap/summary of recent conversation for session greeting.
 *
 * @param session The session
 * @param max_messages Maximum number of recent messages to summarize
 * @return 0 on success, -1 on failure
 */
int session_generate_recap(AgentSession* session, int max_messages);

/**
 * Execute a tool workflow (tool calls from LLM response).
 *
 * @param session The session
 * @param tool_calls Array of tool calls to execute
 * @param call_count Number of tool calls
 * @param user_message Original user message (for continuation)
 * @param max_tokens Max tokens for continuation responses
 * @return 0 on success, non-zero on error
 */
int session_execute_tool_workflow(AgentSession* session, ToolCall* tool_calls,
                                   int call_count, const char* user_message,
                                   int max_tokens);

#include "../session/token_manager.h"

/**
 * Manage conversation token allocation with automatic compaction.
 *
 * @param session The session
 * @param user_message The user's message being processed
 * @param config Token configuration
 * @param usage Output token usage information
 * @return 0 on success, -1 on error
 */
int manage_conversation_tokens(AgentSession* session, const char* user_message,
                               TokenConfig* config, TokenUsage* usage);

/**
 * The response budget a request for user_message gets: the configured
 * max_tokens, or when that is -1, what the context window leaves after the
 * session's prompt.
 */
int session_response_token_budget(AgentSession* session, const char* user_message);

/**
 * Compact the conversation to COMPACTION_TARGET_THRESHOLD of the context
 * window after a provider reported a context overflow. Returns 1 when
 * messages were trimmed (the request is worth resending), 0 otherwise.
 */
int session_compact_for_overflow(AgentSession* session);

#ifdef __cplusplus
}
#endif

#endif /* LIB_AGENT_SESSION_H */
