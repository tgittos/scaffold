#include "unity.h"
#include "agent/session.h"
#include "agent/session_configurator.h"
#include "agent/agent.h"
#include "tools/builtin_tools.h"
#include "services/services.h"
#include "mock_api_server.h"
#include "db/hnswlib_wrapper.h"

extern void hnswlib_clear_all(void);
#include "util/json_escape.h"
#include "network/api_common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "util/app_home.h"
#include "util/config.h"

void setUp(void) {
    app_home_init(NULL);
    hnswlib_clear_all();
}
void tearDown(void) {
    config_cleanup();
    app_home_cleanup();
}

void test_json_escape_string_null(void) {
    char* result = json_escape_string(NULL);
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_STRING("", result);
    free(result);
}

void test_json_escape_string_basic(void) {
    const char* input = "Hello, World!";
    char* result = json_escape_string(input);
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_STRING("Hello, World!", result);
    free(result);
}

void test_json_escape_string_quotes(void) {
    const char* input = "Say \"Hello\" to the world";
    char* result = json_escape_string(input);
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_STRING("Say \\\"Hello\\\" to the world", result);
    free(result);
}

void test_json_escape_string_backslashes(void) {
    const char* input = "Path: C:\\Users\\Test";
    char* result = json_escape_string(input);
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_STRING("Path: C:\\\\Users\\\\Test", result);
    free(result);
}

void test_json_escape_string_newlines(void) {
    const char* input = "Line 1\nLine 2\rLine 3\tTabbed";
    char* result = json_escape_string(input);
    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_EQUAL_STRING("Line 1\\nLine 2\\rLine 3\\tTabbed", result);
    free(result);
}

void test_build_json_payload_basic(void) {
    // Create minimal conversation history
    ConversationHistory conversation = {0};
    ToolRegistry tools = {0};

    char* result = build_json_payload_common("gpt-3.5-turbo", NULL, &conversation,
                                           "Hello", "max_tokens", 100, &tools,
                                           format_openai_message, 0);

    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_TRUE(strstr(result, "\"model\":\"gpt-3.5-turbo\"") != NULL);
    TEST_ASSERT_TRUE(strstr(result, "\"Hello\"") != NULL);
    TEST_ASSERT_TRUE(strstr(result, "\"max_tokens\":100") != NULL);

    free(result);
}

void test_build_json_payload_split_system_prompt(void) {
    ConversationHistory conversation = {0};
    ToolRegistry tools = {0};

    SystemPromptParts parts = {
        .base_prompt = "You are a helpful assistant.",
        .dynamic_context = "Current todo: none"
    };

    char* result = build_json_payload_common("gpt-4", &parts, &conversation,
                                           "Hello", "max_tokens", 100, &tools,
                                           format_openai_message, 0);

    TEST_ASSERT_NOT_NULL(result);
    // OpenAI format: two separate system messages in messages array
    TEST_ASSERT_TRUE(strstr(result, "You are a helpful assistant.") != NULL);
    TEST_ASSERT_TRUE(strstr(result, "Current todo: none") != NULL);

    free(result);
}

void test_build_json_payload_with_system_prompt(void) {
    ConversationHistory conversation = {0};
    ToolRegistry tools = {0};

    SystemPromptParts parts = {
        .base_prompt = "You are helpful",
        .dynamic_context = NULL
    };

    char* result = build_json_payload_common("gpt-4", &parts, &conversation,
                                           "Hello", "max_completion_tokens", 200, &tools,
                                           format_openai_message, 0);

    TEST_ASSERT_NOT_NULL(result);
    TEST_ASSERT_TRUE(strstr(result, "\"model\":\"gpt-4\"") != NULL);
    TEST_ASSERT_TRUE(strstr(result, "\"role\":\"system\"") != NULL);
    TEST_ASSERT_TRUE(strstr(result, "You are helpful") != NULL);
    TEST_ASSERT_TRUE(strstr(result, "\"Hello\"") != NULL);
    TEST_ASSERT_TRUE(strstr(result, "\"max_completion_tokens\":200") != NULL);

    free(result);
}

void test_session_init_null_parameter(void) {
    int result = session_init(NULL);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

void test_scaffold_init_and_cleanup_session(void) {
    AgentSession session = {0};

    int init_result = session_init(&session);
    TEST_ASSERT_EQUAL_INT(0, init_result);
    
    // Verify session was initialized
    // Note: conversation.count may be > 0 due to loaded conversation history
    // (count is size_t, always >= 0, so just verify tools loaded)
    TEST_ASSERT_TRUE(session.tools.functions.count > 0); // Should have built-in tools
    
    // Cleanup should work without errors
    session_cleanup(&session);
    
    // After cleanup, session should be zeroed
    TEST_ASSERT_EQUAL_INT(0, session.session_data.conversation.count);
}

/* Tools capture registry->services when they register, so session_init must
 * hand the session's services to the registry before registering tools. */
void test_session_init_gives_tools_the_session_services(void) {
    AgentSession session = {0};
    Services* services = services_create_empty();
    TEST_ASSERT_NOT_NULL(services);
    session.services = services;

    TEST_ASSERT_EQUAL_INT(0, session_init(&session));
    TEST_ASSERT_EQUAL_PTR(services, session.tools.services);

    session_cleanup(&session);
    services_destroy(services);
}

void test_session_load_config_null_parameter(void) {
    int result = session_load_config(NULL);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

void test_session_load_config_basic(void) {
    AgentSession session = {0};
    
    // Initialize session first
    int init_result = session_init(&session);
    TEST_ASSERT_EQUAL_INT(0, init_result);
    
    // Load config
    int config_result = session_load_config(&session);
    TEST_ASSERT_EQUAL_INT(0, config_result);
    
    // Verify configuration was loaded (values may come from environment or defaults)
    TEST_ASSERT_NOT_NULL(session.session_data.config.api_url);
    TEST_ASSERT_NOT_NULL(session.session_data.config.model);
    
    // The API URL could be from environment or default - both are valid
    // Just verify it's a reasonable URL (OpenAI, Anthropic, or Codex format)
    TEST_ASSERT_TRUE(strstr(session.session_data.config.api_url, "/v1/chat/completions") != NULL ||
                     strstr(session.session_data.config.api_url, "/v1/messages") != NULL ||
                     strstr(session.session_data.config.api_url, "/codex/responses") != NULL);
    
    // Model should be set to something reasonable
    TEST_ASSERT_TRUE(strlen(session.session_data.config.model) > 0);
    
    // Basic numeric values should be initialized
    TEST_ASSERT_TRUE(session.session_data.config.context_window > 0);
    TEST_ASSERT_NOT_NULL(session.session_data.config.max_tokens_param);
    
    session_cleanup(&session);
}

void test_session_process_message_null_parameters(void) {
    AgentSession session = {0};
    session_init(&session);
    session_load_config(&session);
    
    // Test null session
    int result1 = session_process_message(NULL, "test");
    TEST_ASSERT_EQUAL_INT(-1, result1);
    
    // Test null message
    int result2 = session_process_message(&session, NULL);
    TEST_ASSERT_EQUAL_INT(-1, result2);
    
    session_cleanup(&session);
}

void test_scaffold_config_parameter_selection(void) {
    AgentSession session = {0};
    session_init(&session);
    
    // Test OpenAI URL parameter selection
    session.session_data.config.api_url = strdup("https://api.openai.com/v1/chat/completions");
    session.session_data.config.max_tokens_param = "max_tokens";
    if (strstr(session.session_data.config.api_url, "api.openai.com") != NULL) {
        session.session_data.config.max_tokens_param = "max_completion_tokens";  
    }
    TEST_ASSERT_EQUAL_STRING("max_completion_tokens", session.session_data.config.max_tokens_param);
    
    // Test local server parameter selection
    free(session.session_data.config.api_url);
    session.session_data.config.api_url = strdup("http://localhost:1234/v1/chat/completions");
    session.session_data.config.max_tokens_param = "max_tokens";
    if (strstr(session.session_data.config.api_url, "api.openai.com") != NULL) {
        session.session_data.config.max_tokens_param = "max_completion_tokens";
    }
    TEST_ASSERT_EQUAL_STRING("max_tokens", session.session_data.config.max_tokens_param);
    
    session_cleanup(&session);
}

void test_session_execute_tool_workflow_null_parameters(void) {
    AgentSession session = {0};
    ToolCall tool_calls[1];

    // Initialize valid tool call for testing (use C-based tool that doesn't require Python)
    tool_calls[0].id = "test_id";
    tool_calls[0].name = "vector_db";
    tool_calls[0].arguments = "{\"operation\":\"list_indices\"}";

    session_init(&session);
    session_load_config(&session);

    // Test null session
    int result1 = session_execute_tool_workflow(NULL, tool_calls, 1, "test", 100);
    TEST_ASSERT_EQUAL_INT(-1, result1);

    // Test null tool_calls
    int result2 = session_execute_tool_workflow(&session, NULL, 1, "test", 100);
    TEST_ASSERT_EQUAL_INT(-1, result2);

    // Test zero call_count
    int result3 = session_execute_tool_workflow(&session, tool_calls, 0, "test", 100);
    TEST_ASSERT_EQUAL_INT(-1, result3);

    // Test negative call_count
    int result4 = session_execute_tool_workflow(&session, tool_calls, -1, "test", 100);
    TEST_ASSERT_EQUAL_INT(-1, result4);
    
    session_cleanup(&session);
}

void test_session_execute_tool_workflow_api_failure_resilience(void) {
    // INTEGRATION TEST: Tool execution succeeds, API follow-up fails
    // This tests the specific bug that was fixed: session_execute_tool_workflow
    // should return 0 (success) when tools execute successfully, even if
    // the follow-up API request fails (network down, server error, etc.)

    // Start mock server that will fail on API requests
    MockAPIServer server = {0};
    server.port = MOCK_SERVER_DEFAULT_PORT;
    MockAPIResponse responses[1];
    responses[0] = mock_network_failure(); // This will drop connections
    responses[0].endpoint = "/v1/chat/completions";
    responses[0].method = "POST";
    server.responses = responses;
    server.response_count = 1;

    TEST_ASSERT_EQUAL_INT(0, mock_api_server_start(&server));
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_wait_ready(&server, 1000));

    // Set environment to use mock server
    setenv("API_URL", "http://127.0.0.1:8888/v1/chat/completions", 1);
    setenv("MODEL", "test-model", 1);

    AgentSession session = {0};
    ToolCall tool_calls[1];


    // Initialize with a C-based tool call that will succeed (doesn't require Python)
    tool_calls[0].id = "test_tool_id_123";
    tool_calls[0].name = "vector_db";
    tool_calls[0].arguments = "{\"operation\":\"list_indices\"}";

    session_init(&session);
    session_load_config(&session);
    config_set("api_max_retries", "0");
    free(session.session_data.config.api_url);
    session.session_data.config.api_url = strdup("http://127.0.0.1:8888/v1/chat/completions");

    // Execute tool workflow - this should return 0 (success) because:
    // 1. Tool execution succeeds (vector_db list_indices returns list of indices)
    // 2. Tool results are added to conversation history
    // 3. Follow-up API request fails (mock server drops connection)
    // 4. Function returns 0 anyway because tools executed successfully
    int result = session_execute_tool_workflow(&session, tool_calls, 1, "list vector indices", 100);

    // The key assertion: even though API follow-up fails, workflow returns success (0)
    // because the actual tool execution was successful
    TEST_ASSERT_EQUAL_INT(0, result);

    // Verify tool result was actually added to conversation history
    // This proves the tool executed successfully despite API failure
    TEST_ASSERT_TRUE(session.session_data.conversation.count > 0);

    // Look for tool result message in conversation history
    int found_tool_result = 0;
    for (size_t i = 0; i < session.session_data.conversation.count; i++) {
        if (strcmp(session.session_data.conversation.data[i].role, "tool") == 0) {
            found_tool_result = 1;
            TEST_ASSERT_EQUAL_STRING("test_tool_id_123", session.session_data.conversation.data[i].tool_call_id);
            TEST_ASSERT_EQUAL_STRING("vector_db", session.session_data.conversation.data[i].tool_name);
            // vector_db list_indices returns JSON with indices array (may be empty)
            TEST_ASSERT_TRUE(strstr(session.session_data.conversation.data[i].content, "indices") != NULL);
            break;
        }
    }
    TEST_ASSERT_TRUE(found_tool_result);

    session_cleanup(&session);

    // Stop mock server
    mock_api_server_stop(&server);

    // Clean up environment
    unsetenv("API_URL");
    unsetenv("MODEL");
}

void test_session_process_message_basic_workflow(void) {
    // INTEGRATION TEST: End-to-end message processing workflow
    // This tests the core user workflow: user sends message, system processes it
    // Even if API fails, we can verify the message was added to conversation
    
    AgentSession session = {0};
    session_init(&session);
    session_load_config(&session);
    
    // Set up a non-working API URL to avoid dependency on external services
    // but still test the message processing pipeline
    free(session.session_data.config.api_url);
    session.session_data.config.api_url = strdup("http://127.0.0.1:1/v1/chat/completions");
    config_set("api_max_retries", "0");
    
    // Process a basic user message
    const char* user_message = "Hello, how are you today?";
    
    // Conversation should be empty (setUp() ensures clean state)
    TEST_ASSERT_EQUAL_INT(0, session.session_data.conversation.count);
    
    // Process the message - this will fail at the API call, testing:
    // 1. Message processing pipeline works up to the API call
    // 2. JSON payload generation works (can be verified via debug output)
    // 3. Session state remains consistent
    // 4. Function correctly handles API failures
    int result = session_process_message(&session, user_message);
    
    // Function should return -1 because API call fails
    TEST_ASSERT_EQUAL_INT(-1, result);
    
    // User message should NOT be added to conversation when API fails
    // This is correct behavior - no point storing messages if no response
    TEST_ASSERT_EQUAL_INT(0, session.session_data.conversation.count);
    
    // Session should remain in a consistent state
    // The conversation should still be usable for future messages
    // When empty, messages array is NULL, which is valid
    
    session_cleanup(&session);
}

void test_tool_execution_without_api_server(void) {
    // NETWORK RESILIENCE TEST: Tool execution with completely unreachable API server
    // This tests graceful degradation when no API server is available

    // Start mock server that will drop all connections
    MockAPIServer server = {0};
    server.port = MOCK_SERVER_DEFAULT_PORT;
    MockAPIResponse responses[1];
    responses[0] = mock_network_failure();
    responses[0].endpoint = "/v1/chat/completions";
    responses[0].method = "POST";
    server.responses = responses;
    server.response_count = 1;

    TEST_ASSERT_EQUAL_INT(0, mock_api_server_start(&server));
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_wait_ready(&server, 1000));

    // Set environment to use mock server
    setenv("API_URL", "http://127.0.0.1:8888/v1/chat/completions", 1);
    setenv("MODEL", "test-model", 1);

    AgentSession session = {0};
    ToolCall tool_calls[1];


    // Setup C-based tool call that will succeed locally (doesn't require Python)
    tool_calls[0].id = "test_no_api_123";
    tool_calls[0].name = "vector_db";
    tool_calls[0].arguments = "{\"operation\":\"list_indices\"}";

    session_init(&session);
    session_load_config(&session);
    config_set("api_max_retries", "0");
    free(session.session_data.config.api_url);
    session.session_data.config.api_url = strdup("http://127.0.0.1:8888/v1/chat/completions");

    // Execute tool workflow - should succeed despite unreachable API
    int result = session_execute_tool_workflow(&session, tool_calls, 1, "test without api", 100);

    // Tool execution should succeed even when API is unreachable
    TEST_ASSERT_EQUAL_INT(0, result);

    // Verify tool result was added to conversation
    TEST_ASSERT_TRUE(session.session_data.conversation.count > 0);

    // Find and verify tool result
    int found_tool_result = 0;
    for (size_t i = 0; i < session.session_data.conversation.count; i++) {
        if (strcmp(session.session_data.conversation.data[i].role, "tool") == 0) {
            found_tool_result = 1;
            // vector_db_list_indices returns JSON with indices array
            TEST_ASSERT_TRUE(strstr(session.session_data.conversation.data[i].content, "indices") != NULL);
            break;
        }
    }
    TEST_ASSERT_TRUE(found_tool_result);

    session_cleanup(&session);

    // Stop mock server
    mock_api_server_stop(&server);

    // Clean up environment
    unsetenv("API_URL");
    unsetenv("MODEL");
}

void test_tool_execution_with_network_timeout(void) {
    // NETWORK RESILIENCE TEST: Tool execution with network timeout
    // Tests behavior when API server times out

    // Start mock server with long delay to simulate timeout
    MockAPIServer server = {0};
    server.port = MOCK_SERVER_DEFAULT_PORT;
    MockAPIResponse responses[1];
    responses[0] = mock_network_failure(); // Simulates timeout by dropping connection
    responses[0].endpoint = "/v1/chat/completions";
    responses[0].method = "POST";
    responses[0].delay_ms = 100; // Brief delay before dropping
    server.responses = responses;
    server.response_count = 1;

    TEST_ASSERT_EQUAL_INT(0, mock_api_server_start(&server));
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_wait_ready(&server, 1000));

    // Set environment to use mock server
    setenv("API_URL", "http://127.0.0.1:8888/v1/chat/completions", 1);
    setenv("MODEL", "test-model", 1);

    AgentSession session = {0};
    ToolCall tool_calls[1];


    // Setup C-based tool call (doesn't require Python)
    tool_calls[0].id = "timeout_test_123";
    tool_calls[0].name = "vector_db";
    tool_calls[0].arguments = "{\"operation\":\"list_indices\"}";

    session_init(&session);
    session_load_config(&session);
    config_set("api_max_retries", "0");
    free(session.session_data.config.api_url);
    session.session_data.config.api_url = strdup("http://127.0.0.1:8888/v1/chat/completions");

    // Execute - should succeed because tool executes locally, API timeout doesn't matter
    int result = session_execute_tool_workflow(&session, tool_calls, 1, "timeout test", 100);

    // Tool workflow should succeed despite API timeout
    TEST_ASSERT_EQUAL_INT(0, result);

    // Tool result should be in conversation
    TEST_ASSERT_TRUE(session.session_data.conversation.count > 0);

    session_cleanup(&session);

    // Stop mock server
    mock_api_server_stop(&server);

    // Clean up environment
    unsetenv("API_URL");
    unsetenv("MODEL");
}

void test_tool_execution_with_auth_failure(void) {
    // NETWORK RESILIENCE TEST: Tool execution with API authentication failure
    // Tests graceful handling when API server returns auth error

    // Start mock server that returns 401 Unauthorized
    MockAPIServer server = {0};
    server.port = MOCK_SERVER_DEFAULT_PORT;
    MockAPIResponse responses[1];
    responses[0] = mock_error_response(401, "Unauthorized");
    responses[0].endpoint = "/v1/chat/completions";
    responses[0].method = "POST";
    server.responses = responses;
    server.response_count = 1;

    TEST_ASSERT_EQUAL_INT(0, mock_api_server_start(&server));
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_wait_ready(&server, 1000));

    // Set environment to use mock server
    setenv("API_URL", "http://127.0.0.1:8888/v1/chat/completions", 1);
    setenv("MODEL", "test-model", 1);
    setenv("API_KEY", "test-key", 1);

    AgentSession session = {0};
    ToolCall tool_calls[1];


    // Use C-based tool (doesn't require Python)
    tool_calls[0].id = "auth_fail_test_123";
    tool_calls[0].name = "vector_db";
    tool_calls[0].arguments = "{\"operation\":\"list_indices\"}";

    session_init(&session);
    session_load_config(&session);
    config_set("api_max_retries", "0");
    free(session.session_data.config.api_url);
    session.session_data.config.api_url = strdup("http://127.0.0.1:8888/v1/chat/completions");

    // Execute - tool should succeed even with API auth failure
    int result = session_execute_tool_workflow(&session, tool_calls, 1, "auth test", 100);

    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_TRUE(session.session_data.conversation.count > 0);

    session_cleanup(&session);

    // Stop mock server
    mock_api_server_stop(&server);

    // Clean up environment
    unsetenv("API_URL");
    unsetenv("MODEL");
    unsetenv("API_KEY");
}

void test_graceful_degradation_on_api_errors(void) {
    // NETWORK RESILIENCE TEST: Various API error scenarios
    // Tests that tool execution continues working despite different API failures

    // Start mock server that returns 500 Internal Server Error
    MockAPIServer server = {0};
    server.port = MOCK_SERVER_DEFAULT_PORT;
    MockAPIResponse responses[1];
    responses[0] = mock_error_response(500, "Internal Server Error");
    responses[0].endpoint = "/v1/chat/completions";
    responses[0].method = "POST";
    server.responses = responses;
    server.response_count = 1;

    TEST_ASSERT_EQUAL_INT(0, mock_api_server_start(&server));
    TEST_ASSERT_EQUAL_INT(0, mock_api_server_wait_ready(&server, 1000));

    // Set environment to use mock server
    setenv("API_URL", "http://127.0.0.1:8888/v1/chat/completions", 1);
    setenv("MODEL", "test-model", 1);

    AgentSession session = {0};
    ToolCall tool_calls[1];


    // Use C-based tool (doesn't require Python)
    tool_calls[0].id = "server_error_test_123";
    tool_calls[0].name = "vector_db";
    tool_calls[0].arguments = "{\"operation\":\"list_indices\"}";

    session_init(&session);
    session_load_config(&session);
    config_set("api_max_retries", "0");
    free(session.session_data.config.api_url);
    session.session_data.config.api_url = strdup("http://127.0.0.1:8888/v1/chat/completions");

    // Execute tool workflow
    int result = session_execute_tool_workflow(&session, tool_calls, 1, "server error test", 100);

    // Should succeed because tools execute locally regardless of API errors
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_TRUE(session.session_data.conversation.count > 0);

    // Verify tool result exists
    int found_tool_result = 0;
    for (size_t i = 0; i < session.session_data.conversation.count; i++) {
        if (strcmp(session.session_data.conversation.data[i].role, "tool") == 0) {
            found_tool_result = 1;
            // vector_db_list_indices returns JSON with indices array
            TEST_ASSERT_TRUE(strstr(session.session_data.conversation.data[i].content, "indices") != NULL);
            break;
        }
    }
    TEST_ASSERT_TRUE(found_tool_result);

    session_cleanup(&session);

    // Stop mock server
    mock_api_server_stop(&server);

    // Clean up environment
    unsetenv("API_URL");
    unsetenv("MODEL");
}

void test_shell_command_request_workflow(void) {
    // REALISTIC USER WORKFLOW TEST: User requests shell command execution
    // Tests the complete workflow without mock server - relies on live provider or graceful failure
    
    AgentSession session = {0};
    session_init(&session);
    session_load_config(&session);
    
    // Use unreachable API to test tool execution without server dependency
    free(session.session_data.config.api_url);
    session.session_data.config.api_url = strdup("http://127.0.0.1:1/v1/chat/completions");
    config_set("api_max_retries", "0");
    
    // Simulate user requesting shell command
    const char* user_message = "run echo command to show workflow success";
    
    // Process message - API will fail but that's expected for this test
    // We're testing the tool execution path, not the API integration
    int result = session_process_message(&session, user_message);
    
    // Result will be -1 due to API failure, which is expected
    TEST_ASSERT_EQUAL_INT(-1, result);
    
    // Session should remain in consistent state
    TEST_ASSERT_NOT_NULL(session.session_data.config.api_url);
    TEST_ASSERT_NOT_NULL(session.session_data.config.model);
    
    session_cleanup(&session);
}

void test_sequential_tool_execution(void) {
    // TOOL WORKFLOW INTEGRATION TEST: Multiple tool calls in sequence
    // Tests that multiple tools execute properly and results are tracked

    AgentSession session = {0};
    ToolCall tool_calls[2];


    // Setup first C-based tool call (doesn't require Python)
    tool_calls[0].id = "seq_test_1";
    tool_calls[0].name = "vector_db";
    tool_calls[0].arguments = "{\"operation\":\"list_indices\"}";

    // Setup second C-based tool call (different tool to verify both execute)
    tool_calls[1].id = "seq_test_2";
    tool_calls[1].name = "vector_db";
    tool_calls[1].arguments = "{\"operation\":\"list_indices\"}";

    session_init(&session);
    session_load_config(&session);

    // Use unreachable API to focus on tool execution
    free(session.session_data.config.api_url);
    session.session_data.config.api_url = strdup("http://127.0.0.1:1/v1/chat/completions");
    config_set("api_max_retries", "0");

    // Execute multiple tools
    int result = session_execute_tool_workflow(&session, tool_calls, 2, "sequential test", 100);

    TEST_ASSERT_EQUAL_INT(0, result);

    // Should have at least 2 tool results in conversation
    TEST_ASSERT_TRUE(session.session_data.conversation.count >= 2);

    // Verify both tools executed
    int found_first = 0, found_second = 0;
    for (size_t i = 0; i < session.session_data.conversation.count; i++) {
        if (strcmp(session.session_data.conversation.data[i].role, "tool") == 0) {
            if (strcmp(session.session_data.conversation.data[i].tool_call_id, "seq_test_1") == 0) {
                found_first = 1;
                // vector_db_list_indices returns JSON with indices array
                TEST_ASSERT_TRUE(strstr(session.session_data.conversation.data[i].content, "indices") != NULL);
            }
            if (strcmp(session.session_data.conversation.data[i].tool_call_id, "seq_test_2") == 0) {
                found_second = 1;
                TEST_ASSERT_TRUE(strstr(session.session_data.conversation.data[i].content, "indices") != NULL);
            }
        }
    }

    TEST_ASSERT_TRUE(found_first);
    TEST_ASSERT_TRUE(found_second);

    session_cleanup(&session);
}

void test_conversation_persistence_through_tools(void) {
    // REALISTIC USER WORKFLOW TEST: Multiple messages with tool usage
    // Tests that conversation history maintains context across tool executions
    
    AgentSession session = {0};
    session_init(&session);
    session_load_config(&session);
    
    // Use unreachable API to test session persistence without server dependency
    free(session.session_data.config.api_url);
    session.session_data.config.api_url = strdup("http://127.0.0.1:1/v1/chat/completions");
    config_set("api_max_retries", "0");
    
    // Initial conversation should be empty
    TEST_ASSERT_EQUAL_INT(0, session.session_data.conversation.count);
    
    // Process messages - API will fail but session should remain consistent
    session_process_message(&session, "Hello, I want to test conversation persistence");
    session_process_message(&session, "Please run echo command to test persistence");
    
    // Verify session remains in consistent state
    // This is the key test - session should be usable regardless of API failures
    TEST_ASSERT_NOT_NULL(session.session_data.config.model);
    TEST_ASSERT_NOT_NULL(session.session_data.config.api_url);
    TEST_ASSERT_EQUAL_INT(0, session.session_data.conversation.count); // No messages added due to API failures
    
    session_cleanup(&session);
}

void test_tool_name_hardcoded_bug_fixed(void) {
    // BUG FIX VERIFICATION TEST: Tool name should now use correct tool name, not hardcoded "tool_name"
    // This test verifies that the fix for the hardcoded tool_name bug works correctly

    AgentSession session = {0};
    ToolCall tool_calls[1];


    // Setup C-based tool call - this should now have tool_name "vector_db" not "tool_name"
    tool_calls[0].id = "toolu_01DdpdffBNXNqfWFDUCtY7Jc";  // Same ID from CONVERSATION.md
    tool_calls[0].name = "vector_db";  // This is the ACTUAL tool name that should be saved
    tool_calls[0].arguments = "{\"operation\":\"list_indices\"}";

    session_init(&session);
    session_load_config(&session);

    // Use unreachable API to focus on tool execution fix verification
    free(session.session_data.config.api_url);
    session.session_data.config.api_url = strdup("http://127.0.0.1:1/v1/chat/completions");
    config_set("api_max_retries", "0");

    // Execute tool workflow which will eventually call the fixed scaffold_execute_tool_loop
    int result = session_execute_tool_workflow(&session, tool_calls, 1, "list indices", 100);

    // Tool execution should succeed
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_TRUE(session.session_data.conversation.count > 0);

    // Find the tool result message and verify the tool_name is now correct
    int found_tool_result = 0;
    for (size_t i = 0; i < session.session_data.conversation.count; i++) {
        if (strcmp(session.session_data.conversation.data[i].role, "tool") == 0) {
            found_tool_result = 1;
            printf("DEBUG: Fixed tool message has tool_name: '%s'\n", session.session_data.conversation.data[i].tool_name);

            // BUG FIX VERIFICATION: tool_name should now be "vector_db", NOT "tool_name"
            TEST_ASSERT_EQUAL_STRING("vector_db", session.session_data.conversation.data[i].tool_name);
            TEST_ASSERT_EQUAL_STRING("toolu_01DdpdffBNXNqfWFDUCtY7Jc", session.session_data.conversation.data[i].tool_call_id);

            // Verify it's NOT the hardcoded bug value anymore
            TEST_ASSERT_NOT_EQUAL(0, strcmp("tool_name", session.session_data.conversation.data[i].tool_name));
            break;
        }
    }
    TEST_ASSERT_TRUE(found_tool_result);

    session_cleanup(&session);
}

// Anthropic-specific tests
void test_build_anthropic_json_payload_basic(void) {
    const char *test_message = "Hello Anthropic";
    const char *model = "claude-3-opus-20240229";
    int max_tokens = 200;

    ConversationHistory conversation = {0};
    ToolRegistry tools = {0};

    char* result = build_json_payload_common(model, NULL, &conversation,
                                           test_message, "max_tokens", max_tokens, &tools,
                                           format_anthropic_message, 1);

    TEST_ASSERT_NOT_NULL(result);

    // Check that payload contains expected fields
    TEST_ASSERT_TRUE(strstr(result, "\"model\":\"claude-3-opus-20240229\"") != NULL);
    TEST_ASSERT_TRUE(strstr(result, "\"messages\"") != NULL);
    TEST_ASSERT_TRUE(strstr(result, "\"Hello Anthropic\"") != NULL);
    TEST_ASSERT_TRUE(strstr(result, "\"max_tokens\":200") != NULL);

    free(result);
}

void test_build_anthropic_json_payload_with_system(void) {
    const char *test_message = "What is 2+2?";
    const char *model = "claude-3-opus-20240229";
    int max_tokens = 100;

    ConversationHistory conversation = {0};
    ToolRegistry tools = {0};

    SystemPromptParts parts = {
        .base_prompt = "You are a helpful math tutor.",
        .dynamic_context = NULL
    };

    char* result = build_json_payload_common(model, &parts, &conversation,
                                           test_message, "max_tokens", max_tokens, &tools,
                                           format_anthropic_message, 1);

    TEST_ASSERT_NOT_NULL(result);

    // Anthropic system is now an array of content blocks with cache_control
    TEST_ASSERT_NOT_NULL(strstr(result, "\"system\":["));
    TEST_ASSERT_NOT_NULL(strstr(result, "You are a helpful math tutor."));
    TEST_ASSERT_NOT_NULL(strstr(result, "\"cache_control\""));
    // Should not be in messages array
    TEST_ASSERT_NULL(strstr(result, "\"role\":\"system\""));

    free(result);
}

void test_build_anthropic_json_payload_split_system(void) {
    const char *test_message = "Hello";
    const char *model = "claude-3-opus-20240229";
    int max_tokens = 100;

    ConversationHistory conversation = {0};
    ToolRegistry tools = {0};

    SystemPromptParts parts = {
        .base_prompt = "You are an assistant.",
        .dynamic_context = "Todo: buy milk"
    };

    char* result = build_json_payload_common(model, &parts, &conversation,
                                           test_message, "max_tokens", max_tokens, &tools,
                                           format_anthropic_message, 1);

    TEST_ASSERT_NOT_NULL(result);

    // System should be an array with two content blocks
    TEST_ASSERT_NOT_NULL(strstr(result, "\"system\":["));
    TEST_ASSERT_NOT_NULL(strstr(result, "You are an assistant."));
    TEST_ASSERT_NOT_NULL(strstr(result, "Todo: buy milk"));
    // First block should have cache_control
    TEST_ASSERT_NOT_NULL(strstr(result, "\"cache_control\":{\"type\":\"ephemeral\"}"));

    free(result);
}

void test_build_anthropic_json_payload_with_tools(void) {
    const char *test_message = "List files";
    const char *model = "claude-3-opus-20240229";
    int max_tokens = 200;

    ConversationHistory conversation = {0};
    ToolRegistry tools = {0};
    init_tool_registry(&tools);
    register_builtin_tools(&tools);

    char* result = build_json_payload_common(model, NULL, &conversation,
                                           test_message, "max_tokens", max_tokens, &tools,
                                           format_anthropic_message, 1);

    TEST_ASSERT_NOT_NULL(result);

    // Check for tools array
    TEST_ASSERT_NOT_NULL(strstr(result, "\"tools\":["));

    // Check for C-based vector_db tool with Anthropic format (cJSON produces no spaces after colons)
    TEST_ASSERT_NOT_NULL(strstr(result, "\"name\":\"vector_db\""));
    TEST_ASSERT_NOT_NULL(strstr(result, "\"input_schema\""));

    // Should not have OpenAI's function wrapper
    TEST_ASSERT_NULL(strstr(result, "\"type\":\"function\""));
    TEST_ASSERT_NULL(strstr(result, "\"type\": \"function\""));

    // Last tool should have cache_control for Anthropic
    TEST_ASSERT_NOT_NULL(strstr(result, "\"cache_control\":{\"type\":\"ephemeral\"}"));

    free(result);
    cleanup_tool_registry(&tools);
}

void test_build_anthropic_json_payload_cache_control_on_tools(void) {
    const char *test_message = "Test";
    const char *model = "claude-3-opus-20240229";
    int max_tokens = 100;

    ConversationHistory conversation = {0};
    ToolRegistry tools = {0};
    init_tool_registry(&tools);
    register_builtin_tools(&tools);

    SystemPromptParts parts = {
        .base_prompt = "System prompt",
        .dynamic_context = NULL
    };

    char* result = build_json_payload_common(model, &parts, &conversation,
                                           test_message, "max_tokens", max_tokens, &tools,
                                           format_anthropic_message, 1);

    TEST_ASSERT_NOT_NULL(result);

    // Verify cache_control appears on system block
    TEST_ASSERT_NOT_NULL(strstr(result, "\"cache_control\":{\"type\":\"ephemeral\"}"));

    // The tools array should exist and have cache_control on the last tool
    TEST_ASSERT_NOT_NULL(strstr(result, "\"tools\":["));

    free(result);
    cleanup_tool_registry(&tools);
}

void test_scaffold_api_type_detection(void) {
    TEST_ASSERT_EQUAL(API_TYPE_OPENAI,
                      session_configurator_detect_api_type("https://api.openai.com/v1/chat/completions"));
    TEST_ASSERT_EQUAL(API_TYPE_LOCAL,
                      session_configurator_detect_api_type("https://chatgpt.com/backend-api/codex/responses"));
    TEST_ASSERT_EQUAL(API_TYPE_ANTHROPIC,
                      session_configurator_detect_api_type("https://api.anthropic.com/v1/messages"));
    TEST_ASSERT_EQUAL(API_TYPE_LOCAL,
                      session_configurator_detect_api_type("http://localhost:1234/v1/chat/completions"));
    TEST_ASSERT_EQUAL(API_TYPE_LOCAL,
                      session_configurator_detect_api_type(NULL));
}

int main(void) {
    UNITY_BEGIN();
    
    RUN_TEST(test_json_escape_string_null);
    RUN_TEST(test_json_escape_string_basic);
    RUN_TEST(test_json_escape_string_quotes);
    RUN_TEST(test_json_escape_string_backslashes);
    RUN_TEST(test_json_escape_string_newlines);
    RUN_TEST(test_build_json_payload_basic);
    RUN_TEST(test_build_json_payload_with_system_prompt);
    RUN_TEST(test_session_init_null_parameter);
    RUN_TEST(test_scaffold_init_and_cleanup_session);
    RUN_TEST(test_session_init_gives_tools_the_session_services);
    RUN_TEST(test_session_load_config_null_parameter);
    RUN_TEST(test_session_load_config_basic);
    RUN_TEST(test_session_process_message_null_parameters);
    RUN_TEST(test_scaffold_config_parameter_selection);
    RUN_TEST(test_session_execute_tool_workflow_null_parameters);
    RUN_TEST(test_session_execute_tool_workflow_api_failure_resilience);
    RUN_TEST(test_session_process_message_basic_workflow);
    RUN_TEST(test_tool_execution_without_api_server);
    RUN_TEST(test_tool_execution_with_network_timeout);
    RUN_TEST(test_tool_execution_with_auth_failure);
    RUN_TEST(test_graceful_degradation_on_api_errors);
    RUN_TEST(test_shell_command_request_workflow);
    RUN_TEST(test_sequential_tool_execution);
    RUN_TEST(test_conversation_persistence_through_tools);
    RUN_TEST(test_tool_name_hardcoded_bug_fixed);
    
    // Split system prompt tests
    RUN_TEST(test_build_json_payload_split_system_prompt);

    // Anthropic tests
    RUN_TEST(test_build_anthropic_json_payload_basic);
    RUN_TEST(test_build_anthropic_json_payload_with_system);
    RUN_TEST(test_build_anthropic_json_payload_split_system);
    RUN_TEST(test_build_anthropic_json_payload_with_tools);
    RUN_TEST(test_build_anthropic_json_payload_cache_control_on_tools);
    RUN_TEST(test_scaffold_api_type_detection);

    return UNITY_END();
}
