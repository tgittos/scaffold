#include "../../test/unity/unity.h"
#include "tools/memory_tool.h"
#include "tools/tools_system.h"
#include "db/vector_db.h"
#include "llm/embeddings.h"
#include "llm/embeddings_service.h"
#include "services/services.h"
#include "util/config.h"
#include "util/app_home.h"
#include "../mock_api_server.h"
#include "../mock_embeddings.h"
#include "../mock_embeddings_server.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../test_fs_utils.h"
#include "session/conversation_tracker.h"
#include "db/document_store.h"
#include "db/vector_db_service.h"
#include <cJSON.h>

extern void hnswlib_clear_all(void);

#define MOCK_GROUP_SCAFFOLD      6
#define MOCK_GROUP_GEOGRAPHY  7

static char g_test_home[256];
static char *saved_openai_api_key = NULL;
static char *saved_openai_api_url = NULL;
static MockAPIServer mock_server;
static MockAPIResponse mock_responses[1];
static Services* test_services = NULL;
static char g_saved_cwd[PATH_MAX];

void setUp(void) {
    snprintf(g_test_home, sizeof(g_test_home), "/tmp/test_memory_tool_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_test_home));
    app_home_init(g_test_home);
    TEST_ASSERT_NOT_NULL(getcwd(g_saved_cwd, sizeof(g_saved_cwd)));

    // Initialize mock embeddings with semantic groups
    mock_embeddings_init_test_groups();

    // Scaffold-related content group
    mock_embeddings_assign_to_group("Scaffold", MOCK_GROUP_SCAFFOLD);
    mock_embeddings_assign_to_group("Cosmopolitan", MOCK_GROUP_SCAFFOLD);
    mock_embeddings_assign_to_group("portability", MOCK_GROUP_SCAFFOLD);
    mock_embeddings_assign_to_group("mbedtls", MOCK_GROUP_SCAFFOLD);
    mock_embeddings_assign_to_group("TLS", MOCK_GROUP_SCAFFOLD);
    mock_embeddings_assign_to_group("shell command", MOCK_GROUP_SCAFFOLD);
    mock_embeddings_assign_to_group("LLM provider", MOCK_GROUP_SCAFFOLD);
    mock_embeddings_assign_to_group("features", MOCK_GROUP_SCAFFOLD);
    mock_embeddings_assign_to_group("capabilities", MOCK_GROUP_SCAFFOLD);

    // Geography content group
    mock_embeddings_assign_to_group("capital", MOCK_GROUP_GEOGRAPHY);
    mock_embeddings_assign_to_group("France", MOCK_GROUP_GEOGRAPHY);
    mock_embeddings_assign_to_group("Paris", MOCK_GROUP_GEOGRAPHY);

    // Set up mock embeddings server
    memset(&mock_server, 0, sizeof(mock_server));
    mock_server.port = 18892;
    mock_responses[0] = mock_embeddings_server_response();
    mock_server.responses = mock_responses;
    mock_server.response_count = 1;

    mock_api_server_start(&mock_server);
    mock_api_server_wait_ready(&mock_server, 2000);

    // Save original env vars
    const char *orig_key = getenv("OPENAI_API_KEY");
    const char *orig_url = getenv("OPENAI_API_URL");
    saved_openai_api_key = orig_key ? strdup(orig_key) : NULL;
    saved_openai_api_url = orig_url ? strdup(orig_url) : NULL;

    // Set env vars to point to mock server
    setenv("OPENAI_API_URL", "http://127.0.0.1:18892/api.openai.com/v1/embeddings", 1);
    setenv("OPENAI_API_KEY", "mock-test-key", 1);

    // Initialize config system
    config_init();

    // Create services container
    test_services = services_create_default();

    // Force embeddings service to pick up mock config
    embeddings_service_t* embeddings = services_get_embeddings(test_services);
    if (embeddings) {
        embeddings_service_reinitialize(embeddings);
    }

    // Register memory tools so g_services is set for execute_* functions
    ToolRegistry registry = {0};
    init_tool_registry(&registry);
    registry.services = test_services;
    register_memory_tools(&registry);
    cleanup_tool_registry(&registry);
}

void tearDown(void) {
    TEST_ASSERT_EQUAL_INT(0, chdir(g_saved_cwd));
    conversation_tracker_set_session_id(NULL);
    conversation_tracker_set_services(NULL);
    config_cleanup();

    // Restore original env vars
    if (saved_openai_api_key) {
        setenv("OPENAI_API_KEY", saved_openai_api_key, 1);
        free(saved_openai_api_key);
        saved_openai_api_key = NULL;
    } else {
        unsetenv("OPENAI_API_KEY");
    }
    if (saved_openai_api_url) {
        setenv("OPENAI_API_URL", saved_openai_api_url, 1);
        free(saved_openai_api_url);
        saved_openai_api_url = NULL;
    } else {
        unsetenv("OPENAI_API_URL");
    }

    mock_api_server_stop(&mock_server);
    mock_embeddings_cleanup();

    if (test_services) {
        services_destroy(test_services);
        test_services = NULL;
    }

    hnswlib_clear_all();
    rmdir_recursive(g_test_home);
    app_home_cleanup();
}

void test_register_memory_tools(void) {
    ToolRegistry registry = {0};
    init_tool_registry(&registry);
    registry.services = test_services;

    int initial_count = registry.functions.count;
    int result = register_memory_tools(&registry);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Should have registered 3 tools
    TEST_ASSERT_EQUAL_INT(initial_count + 3, registry.functions.count);

    // Check tool names
    int found_remember = 0;
    int found_recall = 0;
    int found_forget = 0;

    for (size_t i = 0; i < registry.functions.count; i++) {
        if (strcmp(registry.functions.data[i].name, "remember") == 0) {
            found_remember = 1;
            TEST_ASSERT_EQUAL_STRING("Store information in long-term memory for semantic retrieval. "
                                   "Use for key facts, user preferences, project conventions, or corrections. "
                                   "Do not store transient or easily re-derivable information.",
                                   registry.functions.data[i].description);
            TEST_ASSERT_EQUAL_INT(6, registry.functions.data[i].parameter_count);
        }
        if (strcmp(registry.functions.data[i].name, "recall_memories") == 0) {
            found_recall = 1;
            TEST_ASSERT_EQUAL_STRING("Search long-term memory by keywords and semantic similarity. "
                                   "Searches both the current project's memories and user-wide memories; each result reports its scope. "
                                   "Use at session start to recall user preferences or context from prior conversations. "
                                   "derived_from lists the conversation messages a memory came from (fetch them with vector_db get_documents); "
                                   "source_missing means one was deleted, provenance none means the memory has no recorded source.",
                                   registry.functions.data[i].description);
            TEST_ASSERT_EQUAL_INT(2, registry.functions.data[i].parameter_count);
        }
        if (strcmp(registry.functions.data[i].name, "forget_memory") == 0) {
            found_forget = 1;
            TEST_ASSERT_EQUAL_STRING("Delete a memory from long-term storage by ID. "
                                   "Use recall_memories first to find and confirm the ID before deleting.",
                                   registry.functions.data[i].description);
            TEST_ASSERT_EQUAL_INT(2, registry.functions.data[i].parameter_count);
        }
    }

    TEST_ASSERT_TRUE(found_remember);
    TEST_ASSERT_TRUE(found_recall);
    TEST_ASSERT_TRUE(found_forget);

    cleanup_tool_registry(&registry);
}

void test_remember_tool_missing_content(void) {
    ToolCall tool_call = {
        .id = "test_id",
        .name = "remember",
        .arguments = "{\"type\": \"fact\"}"
    };

    ToolResult result = {0};
    int exec_result = execute_remember_tool_call(&tool_call, &result);

    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_TRUE(strstr(result.result, "Missing required parameter: content") != NULL);

    free(result.tool_call_id);
    free(result.result);
}

static int run_tool(int (*exec)(const ToolCall*, ToolResult*), const char* args, char** out) {
    ToolCall call = { .id = "scope_test", .name = "t", .arguments = (char*)args };
    ToolResult result = {0};
    exec(&call, &result);
    int success = result.success;
    if (out) *out = result.result; else free(result.result);
    free(result.tool_call_id);
    return success;
}

static void disable_embeddings(void) {
    unsetenv("OPENAI_API_KEY");
    config_set("openai_api_key", "");
    embeddings_service_t* embeddings = services_get_embeddings(test_services);
    embeddings_service_reinitialize(embeddings);
    TEST_ASSERT_FALSE(embeddings_service_is_configured(embeddings));
}

static void enable_embeddings(void) {
    setenv("OPENAI_API_KEY", "mock-test-key", 1);
    embeddings_service_reinitialize(services_get_embeddings(test_services));
}

void test_remember_and_recall_without_embeddings(void) {
    disable_embeddings();

    char* out = NULL;
    int stored = run_tool(execute_remember_tool_call,
        "{\"content\": \"Builds fail with EAGAIN under the sandbox\"}", &out);
    int says_no_vector = out != NULL && strstr(out, "\"vector\": false") != NULL;
    free(out);

    out = NULL;
    int recalled = run_tool(execute_recall_memories_tool_call,
        "{\"query\": \"why does EAGAIN happen\", \"k\": 5}", &out);
    int found = out != NULL && strstr(out, "Builds fail with EAGAIN") != NULL;
    free(out);

    enable_embeddings();

    TEST_ASSERT_EQUAL_INT(1, stored);
    TEST_ASSERT_TRUE(says_no_vector);
    TEST_ASSERT_EQUAL_INT(1, recalled);
    TEST_ASSERT_TRUE(found);
}

void test_remember_tool_with_valid_content(void) {
    ToolCall tool_call = {
        .id = "test_memory_id",
        .name = "remember",
        .arguments = "{\"content\": \"Scaffold is a C program that uses Cosmopolitan for portability\", "
                    "\"type\": \"fact\", \"source\": \"test\", \"importance\": \"high\"}"
    };

    ToolResult result = {0};
    int exec_result = execute_remember_tool_call(&tool_call, &result);

    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_TRUE(strstr(result.result, "\"success\": true") != NULL);
    TEST_ASSERT_TRUE(strstr(result.result, "Memory stored successfully") != NULL);
    TEST_ASSERT_TRUE(strstr(result.result, "\"vector\": true") != NULL);

    free(result.tool_call_id);
    free(result.result);
}

void test_recall_memories_missing_query(void) {
    ToolCall tool_call = {
        .id = "test_id",
        .name = "recall_memories",
        .arguments = "{\"k\": 5}"
    };

    ToolResult result = {0};
    int exec_result = execute_recall_memories_tool_call(&tool_call, &result);

    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_TRUE(strstr(result.result, "Missing required parameter: query") != NULL);

    free(result.tool_call_id);
    free(result.result);
}

void test_recall_memories_with_valid_query(void) {
    // First store a memory
    ToolCall store_call = {
        .id = "store_test",
        .name = "remember",
        .arguments = "{\"content\": \"The capital of France is Paris\", "
                    "\"type\": \"fact\", \"importance\": \"high\"}"
    };

    ToolResult store_result = {0};
    execute_remember_tool_call(&store_call, &store_result);
    free(store_result.tool_call_id);
    free(store_result.result);

    // Now try to recall it
    ToolCall recall_call = {
        .id = "recall_test",
        .name = "recall_memories",
        .arguments = "{\"query\": \"capital of France\", \"k\": 3}"
    };

    ToolResult result = {0};
    int exec_result = execute_recall_memories_tool_call(&recall_call, &result);

    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_TRUE(strstr(result.result, "\"success\":true") != NULL);

    free(result.tool_call_id);
    free(result.result);
}

void test_forget_memory_tool_missing_id(void) {
    ToolCall tool_call = {
        .id = "test_forget",
        .name = "forget_memory",
        .arguments = "{}"
    };

    ToolResult result = {0};
    int exec_result = execute_forget_memory_tool_call(&tool_call, &result);

    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_TRUE(strstr(result.result, "Missing or invalid required parameter: memory_id") != NULL);

    free(result.tool_call_id);
    free(result.result);
}

void test_forget_memory_tool_nonexistent_id(void) {
    ToolCall tool_call = {
        .id = "test_forget",
        .name = "forget_memory",
        .arguments = "{\"memory_id\": 999999}"
    };

    ToolResult result = {0};
    int exec_result = execute_forget_memory_tool_call(&tool_call, &result);

    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_TRUE(strstr(result.result, "Memory with ID 999999 not found") != NULL);

    free(result.tool_call_id);
    free(result.result);
}

void test_memory_tool_json_escaping(void) {
    // Test with content that needs escaping
    ToolCall tool_call = {
        .id = "escape_test",
        .name = "remember",
        .arguments = "{\"content\": \"This has \\\"quotes\\\" and\\nnewlines\\tand tabs\", "
                    "\"type\": \"test\"}"
    };

    ToolResult result = {0};
    int exec_result = execute_remember_tool_call(&tool_call, &result);

    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_EQUAL_INT(1, result.success);

    free(result.tool_call_id);
    free(result.result);
}

void test_memory_persistence_across_calls(void) {
    // Store multiple memories
    const char* memories[] = {
        "Scaffold uses mbedtls for TLS support",
        "Scaffold can execute shell commands",
        "Scaffold supports multiple LLM providers"
    };

    for (int i = 0; i < 3; i++) {
        char args[512];
        snprintf(args, sizeof(args),
                "{\"content\": \"%s\", \"type\": \"fact\", \"importance\": \"normal\"}",
                memories[i]);

        ToolCall call = {
            .id = "store_multi",
            .name = "remember",
            .arguments = args
        };

        ToolResult result = {0};
        execute_remember_tool_call(&call, &result);
        TEST_ASSERT_EQUAL_INT(1, result.success);

        free(result.tool_call_id);
        free(result.result);
    }

    // Recall memories about Scaffold
    ToolCall recall_call = {
        .id = "recall_multi",
        .name = "recall_memories",
        .arguments = "{\"query\": \"Scaffold features and capabilities\", \"k\": 5}"
    };

    ToolResult recall_result = {0};
    int exec_result = execute_recall_memories_tool_call(&recall_call, &recall_result);

    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_EQUAL_INT(1, recall_result.success);
    TEST_ASSERT_TRUE(strstr(recall_result.result, "memories") != NULL);

    free(recall_result.tool_call_id);
    free(recall_result.result);
}

static void register_in(const char* dir) {
    TEST_ASSERT_EQUAL_INT(0, chdir(dir));
    ToolRegistry registry = {0};
    init_tool_registry(&registry);
    registry.services = test_services;
    register_memory_tools(&registry);
    cleanup_tool_registry(&registry);
}

static void make_repo(const char* name, char* out, size_t out_size) {
    char git[512];
    snprintf(out, out_size, "%s/%s", g_test_home, name);
    TEST_ASSERT_EQUAL_INT(0, mkdir(out, 0755));
    snprintf(git, sizeof(git), "%s/.git", out);
    TEST_ASSERT_EQUAL_INT(0, mkdir(git, 0755));
}

static int recall_contains(const char* needle) {
    char* out = NULL;
    run_tool(execute_recall_memories_tool_call, "{\"query\": \"capital of France\", \"k\": 5}", &out);
    int found = out != NULL && strstr(out, needle) != NULL;
    free(out);
    return found;
}

void test_project_memories_isolated_between_repos(void) {
    char a[512], b[512];
    make_repo("repo_a", a, sizeof(a));
    make_repo("repo_b", b, sizeof(b));

    register_in(a);
    TEST_ASSERT_EQUAL_INT(1, run_tool(execute_remember_tool_call,
        "{\"content\": \"Paris is the capital of France\"}", NULL));
    TEST_ASSERT_TRUE(recall_contains("Paris"));

    register_in(b);
    TEST_ASSERT_FALSE(recall_contains("Paris"));

    register_in(a);
    TEST_ASSERT_TRUE(recall_contains("Paris"));
}

void test_user_memories_shared_across_repos(void) {
    char a[512], b[512];
    make_repo("repo_a", a, sizeof(a));
    make_repo("repo_b", b, sizeof(b));

    register_in(a);
    TEST_ASSERT_EQUAL_INT(1, run_tool(execute_remember_tool_call,
        "{\"content\": \"Paris is the capital of France\", \"scope\": \"user\"}", NULL));

    register_in(b);
    TEST_ASSERT_TRUE(recall_contains("\"scope\":\"user\""));
}

void test_invalid_scope_rejected(void) {
    TEST_ASSERT_EQUAL_INT(0, run_tool(execute_remember_tool_call,
        "{\"content\": \"Paris\", \"scope\": \"galaxy\"}", NULL));
    TEST_ASSERT_EQUAL_INT(0, run_tool(execute_forget_memory_tool_call,
        "{\"memory_id\": 0, \"scope\": \"galaxy\"}", NULL));
}

void test_forget_targets_requested_scope(void) {
    TEST_ASSERT_EQUAL_INT(1, run_tool(execute_remember_tool_call,
        "{\"content\": \"Paris is the capital of France\", \"scope\": \"user\"}", NULL));

    TEST_ASSERT_EQUAL_INT(0, run_tool(execute_forget_memory_tool_call, "{\"memory_id\": 0}", NULL));
    TEST_ASSERT_EQUAL_INT(1, run_tool(execute_forget_memory_tool_call,
        "{\"memory_id\": 0, \"scope\": \"user\"}", NULL));
}

static void store_turn(const char* user_text, const char* reply) {
    ConversationHistory history;
    init_conversation_history(&history);
    TEST_ASSERT_EQUAL_INT(0, append_conversation_message(&history, "user", user_text));
    TEST_ASSERT_EQUAL_INT(0, append_conversation_message(&history, "assistant", reply));
    cleanup_conversation_history(&history);
}

static cJSON* run_json(int (*exec)(const ToolCall*, ToolResult*), const char* args, int* success) {
    char* out = NULL;
    *success = run_tool(exec, args, &out);
    cJSON* json = cJSON_Parse(out);
    TEST_ASSERT_NOT_NULL_MESSAGE(json, out);
    free(out);
    return json;
}

static void assert_ref(cJSON* ref, int64_t id) {
    TEST_ASSERT_EQUAL_STRING(conversation_tracker_index_name(),
        cJSON_GetStringValue(cJSON_GetObjectItem(ref, "index")));
    TEST_ASSERT_EQUAL_INT64(id, (int64_t)cJSON_GetObjectItem(ref, "id")->valuedouble);
}

static cJSON* first_memory(cJSON* recall) {
    cJSON* memories = cJSON_GetObjectItem(recall, "memories");
    TEST_ASSERT_TRUE(cJSON_GetArraySize(memories) > 0);
    return cJSON_GetArrayItem(memories, 0);
}

void test_remember_during_turn_records_both_ids(void) {
    conversation_tracker_set_services(test_services);
    conversation_tracker_set_session_id("sess-prov");
    store_turn("we deploy with fly", "noted, fly it is");
    ConversationTurnRefs refs = conversation_tracker_current_turn_refs();
    TEST_ASSERT_TRUE(refs.user_message_id >= 0);
    TEST_ASSERT_TRUE(refs.assistant_message_id > refs.user_message_id);

    int success = 0;
    cJSON* json = run_json(execute_remember_tool_call, "{\"content\": \"Deploys go through fly\"}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    cJSON* metadata = cJSON_GetObjectItem(json, "metadata");
    TEST_ASSERT_EQUAL_STRING("sess-prov", cJSON_GetStringValue(cJSON_GetObjectItem(metadata, "session_id")));
    cJSON* derived = cJSON_GetObjectItem(metadata, "derived_from");
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(derived));
    assert_ref(cJSON_GetArrayItem(derived, 0), refs.user_message_id);
    assert_ref(cJSON_GetArrayItem(derived, 1), refs.assistant_message_id);

    size_t memory_id = (size_t)cJSON_GetObjectItem(json, "memory_id")->valuedouble;
    document_t* row = document_store_get(services_get_document_store(test_services),
                                         memory_tool_project_index(), memory_id);
    TEST_ASSERT_NOT_NULL(row);
    TEST_ASSERT_EQUAL_STRING("sess-prov", row->session_id);
    document_store_free_document(row);
    cJSON_Delete(json);

    json = run_json(execute_recall_memories_tool_call, "{\"query\": \"fly deploys\"}", &success);
    cJSON* memory = first_memory(json);
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(cJSON_GetObjectItem(
        cJSON_GetObjectItem(memory, "metadata"), "derived_from")));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(memory, "source_missing"));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(memory, "provenance"));
    cJSON_Delete(json);
}

void test_remember_checks_source_message_ids_against_index(void) {
    conversation_tracker_set_services(test_services);
    store_turn("the staging db is postgres 16", "ok");
    ConversationTurnRefs earlier = conversation_tracker_current_turn_refs();
    store_turn("remember the staging database version", "will do");
    ConversationTurnRefs current = conversation_tracker_current_turn_refs();

    char args[256];
    snprintf(args, sizeof(args),
        "{\"content\": \"Staging runs postgres 16\", \"source_message_ids\": [%lld]}",
        (long long)earlier.user_message_id);
    int success = 0;
    cJSON* json = run_json(execute_remember_tool_call, args, &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    cJSON* derived = cJSON_GetObjectItem(cJSON_GetObjectItem(json, "metadata"), "derived_from");
    TEST_ASSERT_EQUAL_INT(3, cJSON_GetArraySize(derived));
    assert_ref(cJSON_GetArrayItem(derived, 0), current.user_message_id);
    assert_ref(cJSON_GetArrayItem(derived, 1), current.assistant_message_id);
    assert_ref(cJSON_GetArrayItem(derived, 2), earlier.user_message_id);
    cJSON_Delete(json);

    json = run_json(execute_remember_tool_call,
        "{\"content\": \"Staging runs postgres 15\", \"source_message_ids\": [999999]}", &success);
    TEST_ASSERT_EQUAL_INT(0, success);
    TEST_ASSERT_NOT_NULL(strstr(cJSON_GetStringValue(cJSON_GetObjectItem(json, "error")), "999999"));
    cJSON_Delete(json);

    json = run_json(execute_remember_tool_call,
        "{\"content\": \"Staging runs postgres 15\", \"source_message_ids\": [\"abc\"]}", &success);
    TEST_ASSERT_EQUAL_INT(0, success);
    cJSON_Delete(json);

    char* out = NULL;
    run_tool(execute_recall_memories_tool_call, "{\"query\": \"postgres 15\"}", &out);
    int stored_rejected = out != NULL && strstr(out, "Staging runs postgres 15") != NULL;
    free(out);
    TEST_ASSERT_FALSE(stored_rejected);
}

void test_stale_reference_sets_source_missing(void) {
    conversation_tracker_set_services(test_services);
    store_turn("the cache lives in redis", "understood");
    ConversationTurnRefs refs = conversation_tracker_current_turn_refs();
    TEST_ASSERT_EQUAL_INT(1, run_tool(execute_remember_tool_call,
        "{\"content\": \"The cache lives in redis\"}", NULL));
    TEST_ASSERT_EQUAL_INT(0, document_store_delete(services_get_document_store(test_services),
        conversation_tracker_index_name(), (size_t)refs.assistant_message_id));

    int success = 0;
    cJSON* json = run_json(execute_recall_memories_tool_call, "{\"query\": \"redis cache\"}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(first_memory(json), "source_missing")));
    cJSON_Delete(json);
}

void test_legacy_memory_reports_provenance_none(void) {
    TEST_ASSERT_TRUE(vector_db_service_add_text(test_services, memory_tool_project_index(),
        "The linter is clang-tidy", "memory", "memory_tool",
        "{\"timestamp\": \"2025-01-01 00:00:00\", \"memory_type\": \"fact\"}", NULL) >= 0);

    int success = 0;
    cJSON* json = run_json(execute_recall_memories_tool_call, "{\"query\": \"clang-tidy linter\"}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    cJSON* memory = first_memory(json);
    TEST_ASSERT_EQUAL_STRING("none", cJSON_GetStringValue(cJSON_GetObjectItem(memory, "provenance")));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(memory, "source_missing"));
    cJSON_Delete(json);
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_register_memory_tools);
    RUN_TEST(test_remember_tool_missing_content);
    RUN_TEST(test_remember_and_recall_without_embeddings);
    RUN_TEST(test_remember_tool_with_valid_content);
    RUN_TEST(test_recall_memories_missing_query);
    RUN_TEST(test_recall_memories_with_valid_query);
    RUN_TEST(test_forget_memory_tool_missing_id);
    RUN_TEST(test_forget_memory_tool_nonexistent_id);
    RUN_TEST(test_memory_tool_json_escaping);
    RUN_TEST(test_memory_persistence_across_calls);
    RUN_TEST(test_project_memories_isolated_between_repos);
    RUN_TEST(test_user_memories_shared_across_repos);
    RUN_TEST(test_invalid_scope_rejected);
    RUN_TEST(test_forget_targets_requested_scope);
    RUN_TEST(test_remember_during_turn_records_both_ids);
    RUN_TEST(test_remember_checks_source_message_ids_against_index);
    RUN_TEST(test_stale_reference_sets_source_missing);
    RUN_TEST(test_legacy_memory_reports_provenance_none);

    return UNITY_END();
}
