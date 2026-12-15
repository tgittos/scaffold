#include "../../test/unity/unity.h"
#include "lib/tools/vector_db_tool.h"
#include "lib/tools/tools_system.h"
#include "db/vector_db.h"
#include "db/document_store.h"
#include "services/services.h"
#include "llm/embeddings_service.h"
#include "util/config.h"
#include "util/app_home.h"
#include "session/conversation_tracker.h"
#include "lib/tools/memory_tool.h"
#include "ui/memory_commands.h"
#include "agent/session.h"
#include <cJSON.h>
#include "../mock_api_server.h"
#include "../mock_embeddings.h"
#include "../mock_embeddings_server.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <sqlite3.h>
#include "../test_fs_utils.h"

extern void hnswlib_clear_all(void);

static char g_test_home[256];
static MockAPIServer mock_server;
static MockAPIResponse mock_responses[1];
static Services* test_services = NULL;
static char* saved_api_key = NULL;
static char* saved_api_url = NULL;

void setUp(void) {
    snprintf(g_test_home, sizeof(g_test_home), "/tmp/test_vdb_tool_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_test_home));
    app_home_init(g_test_home);

    mock_embeddings_init_test_groups();

    memset(&mock_server, 0, sizeof(mock_server));
    mock_server.port = 18890;
    mock_responses[0] = mock_embeddings_server_response();
    mock_server.responses = mock_responses;
    mock_server.response_count = 1;

    mock_api_server_start(&mock_server);
    mock_api_server_wait_ready(&mock_server, 2000);

    // Save and set env vars so embeddings_service_create() picks them up
    const char* key = getenv("OPENAI_API_KEY");
    const char* url = getenv("EMBEDDING_API_URL");
    saved_api_key = key ? strdup(key) : NULL;
    saved_api_url = url ? strdup(url) : NULL;
    setenv("OPENAI_API_KEY", "mock-test-key", 1);
    setenv("EMBEDDING_API_URL", "http://127.0.0.1:18890/v1/embeddings", 1);

    config_init();

    test_services = services_create_default();

    document_store_set_services(test_services);

    ToolRegistry registry = {0};
    init_tool_registry(&registry);
    registry.services = test_services;
    register_vector_db_tool(&registry);
    cleanup_tool_registry(&registry);
}

void tearDown(void) {
    config_cleanup();

    mock_api_server_stop(&mock_server);
    mock_embeddings_cleanup();

    document_store_set_services(NULL);

    if (test_services) {
        services_destroy(test_services);
        test_services = NULL;
    }

    hnswlib_clear_all();

    // Restore env vars
    if (saved_api_key) {
        setenv("OPENAI_API_KEY", saved_api_key, 1);
        free(saved_api_key);
        saved_api_key = NULL;
    } else {
        unsetenv("OPENAI_API_KEY");
    }
    if (saved_api_url) {
        setenv("EMBEDDING_API_URL", saved_api_url, 1);
        free(saved_api_url);
        saved_api_url = NULL;
    } else {
        unsetenv("EMBEDDING_API_URL");
    }

    rmdir_recursive(g_test_home);
    app_home_cleanup();
}

void test_register_vector_db_tool(void) {
    ToolRegistry registry = {0};
    init_tool_registry(&registry);

    int result = register_vector_db_tool(&registry);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Should have registered 1 consolidated tool
    TEST_ASSERT_EQUAL_INT(1, registry.functions.count);
    TEST_ASSERT_EQUAL_STRING("vector_db", registry.functions.data[0].name);

    cleanup_tool_registry(&registry);
}

void test_vector_db_create_index(void) {
    ToolCall tool_call = {
        .id = "test_id",
        .name = "vector_db_create_index",
        .arguments = "{\"index_name\": \"test_index\", \"dimension\": 128}"
    };
    
    ToolResult result = {0};
    int exec_result = execute_vector_db_create_index_tool_call(&tool_call, &result);
    
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_TRUE(strstr(result.result, "\"success\": true") != NULL);
    TEST_ASSERT_TRUE(strstr(result.result, "test_index") != NULL);
    
    free(result.tool_call_id);
    free(result.result);
}

void test_vector_db_create_index_with_all_params(void) {
    ToolCall tool_call = {
        .id = "test_id",
        .name = "vector_db_create_index",
        .arguments = "{\"index_name\": \"advanced_index\", \"dimension\": 256, "
                    "\"max_elements\": 50000, \"M\": 32, \"ef_construction\": 400, "
                    "\"metric\": \"cosine\"}"
    };
    
    ToolResult result = {0};
    int exec_result = execute_vector_db_create_index_tool_call(&tool_call, &result);
    
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_TRUE(strstr(result.result, "\"success\": true") != NULL);
    
    free(result.tool_call_id);
    free(result.result);
}

void test_vector_db_list_indices(void) {
    // First create an index
    ToolCall create_call = {
        .id = "create_id",
        .name = "vector_db_create_index",
        .arguments = "{\"index_name\": \"list_test_index\", \"dimension\": 64}"
    };
    
    ToolResult create_result = {0};
    execute_vector_db_create_index_tool_call(&create_call, &create_result);
    free(create_result.tool_call_id);
    free(create_result.result);
    
    // Now list indices
    ToolCall list_call = {
        .id = "list_id",
        .name = "vector_db_list_indices",
        .arguments = "{}"
    };
    
    ToolResult list_result = {0};
    int exec_result = execute_vector_db_list_indices_tool_call(&list_call, &list_result);
    
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(list_result.result);
    TEST_ASSERT_EQUAL_INT(1, list_result.success);
    TEST_ASSERT_TRUE(strstr(list_result.result, "\"success\":true") != NULL);
    TEST_ASSERT_TRUE(strstr(list_result.result, "list_test_index") != NULL);
    
    free(list_result.tool_call_id);
    free(list_result.result);
}

void test_vector_db_add_vector(void) {
    // First create an index
    ToolCall create_call = {
        .id = "create_id",
        .name = "vector_db_create_index",
        .arguments = "{\"index_name\": \"add_test_index\", \"dimension\": 3}"
    };
    
    ToolResult create_result = {0};
    execute_vector_db_create_index_tool_call(&create_call, &create_result);
    free(create_result.tool_call_id);
    free(create_result.result);
    
    // Add a vector
    ToolCall add_call = {
        .id = "add_id",
        .name = "vector_db_add_vector",
        .arguments = "{\"index_name\": \"add_test_index\", \"vector\": [1.0, 2.0, 3.0]}"
    };
    
    ToolResult add_result = {0};
    int exec_result = execute_vector_db_add_vector_tool_call(&add_call, &add_result);
    
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(add_result.result);
    TEST_ASSERT_EQUAL_INT(1, add_result.success);
    TEST_ASSERT_TRUE(strstr(add_result.result, "\"success\": true") != NULL);
    TEST_ASSERT_TRUE(strstr(add_result.result, "\"label\": 0") != NULL);
    
    free(add_result.tool_call_id);
    free(add_result.result);
}

void test_vector_db_get_vector(void) {
    // First create an index and add a vector
    ToolCall create_call = {
        .id = "create_id",
        .name = "vector_db_create_index",
        .arguments = "{\"index_name\": \"get_test_index\", \"dimension\": 3}"
    };
    
    ToolResult create_result = {0};
    execute_vector_db_create_index_tool_call(&create_call, &create_result);
    free(create_result.tool_call_id);
    free(create_result.result);
    
    ToolCall add_call = {
        .id = "add_id",
        .name = "vector_db_add_vector",
        .arguments = "{\"index_name\": \"get_test_index\", \"vector\": [4.0, 5.0, 6.0]}"
    };
    
    ToolResult add_result = {0};
    execute_vector_db_add_vector_tool_call(&add_call, &add_result);
    free(add_result.tool_call_id);
    free(add_result.result);
    
    // Get the vector
    ToolCall get_call = {
        .id = "get_id",
        .name = "vector_db_get_vector",
        .arguments = "{\"index_name\": \"get_test_index\", \"label\": 0}"
    };
    
    ToolResult get_result = {0};
    int exec_result = execute_vector_db_get_vector_tool_call(&get_call, &get_result);
    
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(get_result.result);
    TEST_ASSERT_EQUAL_INT(1, get_result.success);
    TEST_ASSERT_TRUE(strstr(get_result.result, "\"success\":true") != NULL);
    TEST_ASSERT_TRUE(strstr(get_result.result, "4") != NULL);
    TEST_ASSERT_TRUE(strstr(get_result.result, "5") != NULL);
    TEST_ASSERT_TRUE(strstr(get_result.result, "6") != NULL);
    
    free(get_result.tool_call_id);
    free(get_result.result);
}

void test_vector_db_search(void) {
    // Create index and add multiple vectors
    ToolCall create_call = {
        .id = "create_id",
        .name = "vector_db_create_index",
        .arguments = "{\"index_name\": \"search_test_index\", \"dimension\": 3}"
    };
    
    ToolResult create_result = {0};
    execute_vector_db_create_index_tool_call(&create_call, &create_result);
    free(create_result.tool_call_id);
    free(create_result.result);
    
    // Add first vector
    ToolCall add_call1 = {
        .id = "add_id1",
        .name = "vector_db_add_vector",
        .arguments = "{\"index_name\": \"search_test_index\", \"vector\": [1.0, 0.0, 0.0]}"
    };
    
    ToolResult add_result1 = {0};
    execute_vector_db_add_vector_tool_call(&add_call1, &add_result1);
    free(add_result1.tool_call_id);
    free(add_result1.result);
    
    // Add second vector
    ToolCall add_call2 = {
        .id = "add_id2",
        .name = "vector_db_add_vector",
        .arguments = "{\"index_name\": \"search_test_index\", \"vector\": [0.0, 1.0, 0.0]}"
    };
    
    ToolResult add_result2 = {0};
    execute_vector_db_add_vector_tool_call(&add_call2, &add_result2);
    free(add_result2.tool_call_id);
    free(add_result2.result);
    
    // Add third vector
    ToolCall add_call3 = {
        .id = "add_id3",
        .name = "vector_db_add_vector",
        .arguments = "{\"index_name\": \"search_test_index\", \"vector\": [0.0, 0.0, 1.0]}"
    };
    
    ToolResult add_result3 = {0};
    execute_vector_db_add_vector_tool_call(&add_call3, &add_result3);
    free(add_result3.tool_call_id);
    free(add_result3.result);
    
    // Search for nearest neighbors
    ToolCall search_call = {
        .id = "search_id",
        .name = "vector_db_search",
        .arguments = "{\"index_name\": \"search_test_index\", \"query_vector\": [1.0, 0.1, 0.0], \"k\": 2}"
    };
    
    ToolResult search_result = {0};
    int exec_result = execute_vector_db_search_tool_call(&search_call, &search_result);
    
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(search_result.result);
    TEST_ASSERT_EQUAL_INT(1, search_result.success);
    TEST_ASSERT_TRUE(strstr(search_result.result, "\"success\":true") != NULL);
    TEST_ASSERT_TRUE(strstr(search_result.result, "\"results\"") != NULL);
    
    free(search_result.tool_call_id);
    free(search_result.result);
}

void test_vector_db_update_vector(void) {
    // Create index and add a vector
    ToolCall create_call = {
        .id = "create_id",
        .name = "vector_db_create_index",
        .arguments = "{\"index_name\": \"update_test_index\", \"dimension\": 3}"
    };
    
    ToolResult create_result = {0};
    execute_vector_db_create_index_tool_call(&create_call, &create_result);
    free(create_result.tool_call_id);
    free(create_result.result);
    
    ToolCall add_call = {
        .id = "add_id",
        .name = "vector_db_add_vector",
        .arguments = "{\"index_name\": \"update_test_index\", \"vector\": [1.0, 1.0, 1.0]}"
    };
    
    ToolResult add_result = {0};
    execute_vector_db_add_vector_tool_call(&add_call, &add_result);
    free(add_result.tool_call_id);
    free(add_result.result);
    
    // Update the vector
    ToolCall update_call = {
        .id = "update_id",
        .name = "vector_db_update_vector",
        .arguments = "{\"index_name\": \"update_test_index\", \"label\": 0, \"vector\": [2.0, 2.0, 2.0]}"
    };
    
    ToolResult update_result = {0};
    int exec_result = execute_vector_db_update_vector_tool_call(&update_call, &update_result);
    
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(update_result.result);
    TEST_ASSERT_EQUAL_INT(1, update_result.success);
    TEST_ASSERT_TRUE(strstr(update_result.result, "\"success\": true") != NULL);
    
    free(update_result.tool_call_id);
    free(update_result.result);
}

void test_vector_db_delete_vector(void) {
    // Create index and add a vector
    ToolCall create_call = {
        .id = "create_id",
        .name = "vector_db_create_index",
        .arguments = "{\"index_name\": \"delete_test_index\", \"dimension\": 3}"
    };
    
    ToolResult create_result = {0};
    execute_vector_db_create_index_tool_call(&create_call, &create_result);
    free(create_result.tool_call_id);
    free(create_result.result);
    
    ToolCall add_call = {
        .id = "add_id",
        .name = "vector_db_add_vector",
        .arguments = "{\"index_name\": \"delete_test_index\", \"vector\": [1.0, 2.0, 3.0]}"
    };
    
    ToolResult add_result = {0};
    execute_vector_db_add_vector_tool_call(&add_call, &add_result);
    free(add_result.tool_call_id);
    free(add_result.result);
    
    // Delete the vector
    ToolCall delete_call = {
        .id = "delete_id",
        .name = "vector_db_delete_vector",
        .arguments = "{\"index_name\": \"delete_test_index\", \"label\": 0}"
    };
    
    ToolResult delete_result = {0};
    int exec_result = execute_vector_db_delete_vector_tool_call(&delete_call, &delete_result);
    
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(delete_result.result);
    TEST_ASSERT_EQUAL_INT(1, delete_result.success);
    TEST_ASSERT_TRUE(strstr(delete_result.result, "\"success\": true") != NULL);
    
    free(delete_result.tool_call_id);
    free(delete_result.result);
}

void test_vector_db_delete_index(void) {
    // Create an index
    ToolCall create_call = {
        .id = "create_id",
        .name = "vector_db_create_index",
        .arguments = "{\"index_name\": \"to_delete_index\", \"dimension\": 64}"
    };
    
    ToolResult create_result = {0};
    execute_vector_db_create_index_tool_call(&create_call, &create_result);
    free(create_result.tool_call_id);
    free(create_result.result);
    
    // Delete the index
    ToolCall delete_call = {
        .id = "delete_id",
        .name = "vector_db_delete_index",
        .arguments = "{\"index_name\": \"to_delete_index\"}"
    };
    
    ToolResult delete_result = {0};
    int exec_result = execute_vector_db_delete_index_tool_call(&delete_call, &delete_result);
    
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(delete_result.result);
    TEST_ASSERT_EQUAL_INT(1, delete_result.success);
    TEST_ASSERT_TRUE(strstr(delete_result.result, "\"success\": true") != NULL);
    
    free(delete_result.tool_call_id);
    free(delete_result.result);
}

void test_vector_db_error_handling(void) {
    // Test missing required parameters
    ToolCall bad_call = {
        .id = "bad_id",
        .name = "vector_db_create_index",
        .arguments = "{\"dimension\": 128}"  // Missing index_name
    };
    
    ToolResult bad_result = {0};
    int exec_result = execute_vector_db_create_index_tool_call(&bad_call, &bad_result);
    
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(bad_result.result);
    TEST_ASSERT_EQUAL_INT(0, bad_result.success);
    TEST_ASSERT_TRUE(strstr(bad_result.result, "\"success\": false") != NULL);
    
    free(bad_result.tool_call_id);
    free(bad_result.result);
    
    // Test invalid dimension
    ToolCall invalid_dim_call = {
        .id = "invalid_dim_id",
        .name = "vector_db_create_index",
        .arguments = "{\"index_name\": \"test\", \"dimension\": 0}"
    };
    
    ToolResult invalid_dim_result = {0};
    exec_result = execute_vector_db_create_index_tool_call(&invalid_dim_call, &invalid_dim_result);
    
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(invalid_dim_result.result);
    TEST_ASSERT_EQUAL_INT(0, invalid_dim_result.success);
    TEST_ASSERT_TRUE(strstr(invalid_dim_result.result, "\"success\": false") != NULL);
    
    free(invalid_dim_result.tool_call_id);
    free(invalid_dim_result.result);
}

void test_vector_db_add_text(void) {
    // First create an index with appropriate dimension for text embeddings
    ToolCall create_call = {
        .id = "create_id",
        .name = "vector_db_create_index",
        .arguments = "{\"index_name\": \"text_test_index\", \"dimension\": 1536}"  // text-embedding-3-small dimension
    };
    
    ToolResult create_result = {0};
    execute_vector_db_create_index_tool_call(&create_call, &create_result);
    TEST_ASSERT_EQUAL_INT(1, create_result.success);
    free(create_result.tool_call_id);
    free(create_result.result);
    
    // Now add text to the index
    ToolCall add_text_call = {
        .id = "add_text_id",
        .name = "vector_db_add_text",
        .arguments = "{\"index_name\": \"text_test_index\", \"text\": \"This is a test document about machine learning and AI.\"}"
    };
    
    ToolResult add_result = {0};
    int exec_result = execute_vector_db_add_text_tool_call(&add_text_call, &add_result);
    
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(add_result.result);
    TEST_ASSERT_EQUAL_INT(1, add_result.success);
    TEST_ASSERT_TRUE(strstr(add_result.result, "\"success\": true") != NULL);
    TEST_ASSERT_TRUE(strstr(add_result.result, "\"id\": 0") != NULL);
    TEST_ASSERT_TRUE(strstr(add_result.result, "Text embedded and stored successfully") != NULL);
    
    free(add_result.tool_call_id);
    free(add_result.result);
    
    // Clean up
    ToolCall delete_call = {
        .id = "delete_id",
        .name = "vector_db_delete_index",
        .arguments = "{\"index_name\": \"text_test_index\"}"
    };
    
    ToolResult delete_result = {0};
    execute_vector_db_delete_index_tool_call(&delete_call, &delete_result);
    free(delete_result.tool_call_id);
    free(delete_result.result);
}

void test_vector_db_add_text_error_handling(void) {
    // Test missing required parameters
    ToolCall bad_call = {
        .id = "bad_id",
        .name = "vector_db_add_text",
        .arguments = "{\"index_name\": \"test_index\"}"  // Missing text
    };
    
    ToolResult bad_result = {0};
    int exec_result = execute_vector_db_add_text_tool_call(&bad_call, &bad_result);
    
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(bad_result.result);
    TEST_ASSERT_EQUAL_INT(0, bad_result.success);
    TEST_ASSERT_TRUE(strstr(bad_result.result, "\"success\": false") != NULL);
    TEST_ASSERT_TRUE(strstr(bad_result.result, "Missing required parameters") != NULL);
    
    free(bad_result.tool_call_id);
    free(bad_result.result);
}

static int run_search_text(const char* args, char** out) {
    ToolCall call = {.id = "search_text_id", .name = "vector_db_search_text", .arguments = (char*)args};
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_vector_db_search_text_tool_call(&call, &result));
    int success = result.success;
    *out = result.result;
    free(result.tool_call_id);
    return success;
}

static void add_text(const char* index_name, const char* text) {
    char args[512];
    snprintf(args, sizeof(args), "{\"index_name\": \"%s\", \"text\": \"%s\"}", index_name, text);
    ToolCall call = {.id = "add_text_id", .name = "vector_db_add_text", .arguments = args};
    ToolResult result = {0};
    execute_vector_db_add_text_tool_call(&call, &result);
    TEST_ASSERT_EQUAL_INT(1, result.success);
    free(result.tool_call_id);
    free(result.result);
}

void test_vector_db_search_text_modes(void) {
    add_text("mode_index", "read failed with EAGAIN");
    add_text("mode_index", "unrelated note about lunch");

    const char* modes[] = {"", ", \"mode\": \"hybrid\"", ", \"mode\": \"fts\"", ", \"mode\": \"vector\""};
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        char args[256];
        snprintf(args, sizeof(args), "{\"index_name\": \"mode_index\", \"query\": \"EAGAIN\"%s}", modes[i]);
        char* out = NULL;
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, run_search_text(args, &out), modes[i]);
        TEST_ASSERT_NOT_NULL(strstr(out, "\"success\":true"));
        if (strstr(modes[i], "vector") == NULL) {
            TEST_ASSERT_NOT_NULL(strstr(out, "read failed with EAGAIN"));
        }
        if (strstr(modes[i], "fts") != NULL) {
            TEST_ASSERT_NULL(strstr(out, "lunch"));
        }
        free(out);
    }

    char* out = NULL;
    TEST_ASSERT_EQUAL_INT(0, run_search_text(
        "{\"index_name\": \"mode_index\", \"query\": \"EAGAIN\", \"mode\": \"fuzzy\"}", &out));
    TEST_ASSERT_NOT_NULL(strstr(out, "Invalid mode"));
    free(out);
}

void test_vector_db_search_text_without_embeddings(void) {
    unsetenv("OPENAI_API_KEY");
    unsetenv("EMBEDDING_API_URL");
    config_set("openai_api_key", "");
    embeddings_service_t* embeddings = services_get_embeddings(test_services);
    embeddings_service_reinitialize(embeddings);
    TEST_ASSERT_FALSE(embeddings_service_is_configured(embeddings));

    add_text("no_embeddings_index", "read failed with EAGAIN");

    char* out = NULL;
    TEST_ASSERT_EQUAL_INT(1, run_search_text(
        "{\"index_name\": \"no_embeddings_index\", \"query\": \"EAGAIN\"}", &out));
    TEST_ASSERT_NOT_NULL(strstr(out, "read failed with EAGAIN"));
    free(out);

    TEST_ASSERT_EQUAL_INT(1, run_search_text(
        "{\"index_name\": \"no_embeddings_index\", \"query\": \"EAGAIN\", \"mode\": \"fts\"}", &out));
    TEST_ASSERT_NOT_NULL(strstr(out, "read failed with EAGAIN"));
    free(out);

    TEST_ASSERT_EQUAL_INT(0, run_search_text(
        "{\"index_name\": \"no_embeddings_index\", \"query\": \"EAGAIN\", \"mode\": \"vector\"}", &out));
    TEST_ASSERT_NOT_NULL(strstr(out, "Embeddings service not configured"));
    free(out);
}

static cJSON* run_tool(int (*execute)(const ToolCall*, ToolResult*), const char* args, int* success) {
    ToolCall call = {.id = "call_id", .name = "vector_db", .arguments = (char*)args};
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute(&call, &result));
    *success = result.success;
    cJSON* json = cJSON_Parse(result.result);
    TEST_ASSERT_NOT_NULL_MESSAGE(json, result.result);
    free(result.tool_call_id);
    free(result.result);
    return json;
}

static cJSON* find_by_string(cJSON* array, const char* key, const char* value) {
    cJSON* item = NULL;
    cJSON_ArrayForEach(item, array) {
        const char* v = cJSON_GetStringValue(cJSON_GetObjectItem(item, key));
        if (v != NULL && strcmp(v, value) == 0) return item;
    }
    return NULL;
}

static double number_of(cJSON* item, const char* key) {
    cJSON* n = cJSON_GetObjectItem(item, key);
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsNumber(n), key);
    return n->valuedouble;
}

void test_list_indices_reports_kind_counts_and_current_project(void) {
    conversation_tracker_set_services(test_services);
    memory_tool_set_services(test_services);
    const char* conversations = conversation_tracker_index_name();
    add_text(conversations, "hello there");
    add_text(conversations, "second message");
    add_text("memory_user", "user preference");
    add_text("my_notes", "a note");

    int success = 0;
    cJSON* json = run_tool(execute_vector_db_list_indices_tool_call, "{}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    cJSON* indices = cJSON_GetObjectItem(json, "indices");
    TEST_ASSERT_TRUE(cJSON_IsArray(indices));

    cJSON* conv = find_by_string(indices, "name", conversations);
    TEST_ASSERT_NOT_NULL(conv);
    TEST_ASSERT_EQUAL_STRING("conversation", cJSON_GetStringValue(cJSON_GetObjectItem(conv, "kind")));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(conv, "current_project")));
    TEST_ASSERT_EQUAL_INT(2, (int)number_of(conv, "count"));
    TEST_ASSERT_EQUAL_INT(2, (int)number_of(conv, "with_vectors"));
    TEST_ASSERT_TRUE(number_of(conv, "first_timestamp") > 0);
    TEST_ASSERT_TRUE(number_of(conv, "last_timestamp") >= number_of(conv, "first_timestamp"));

    cJSON* user = find_by_string(indices, "name", "memory_user");
    TEST_ASSERT_NOT_NULL(user);
    TEST_ASSERT_EQUAL_STRING("memory", cJSON_GetStringValue(cJSON_GetObjectItem(user, "kind")));
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(user, "current_project")));

    cJSON* notes = find_by_string(indices, "name", "my_notes");
    TEST_ASSERT_NOT_NULL(notes);
    TEST_ASSERT_EQUAL_STRING("other", cJSON_GetStringValue(cJSON_GetObjectItem(notes, "kind")));
    TEST_ASSERT_EQUAL_INT(1, (int)number_of(notes, "count"));

    cJSON_Delete(json);
    memory_tool_set_services(NULL);
    conversation_tracker_set_services(NULL);
}

static void write_conversation(const char* session_id, const char* user_text, const char* reply) {
    ConversationHistory history;
    init_conversation_history(&history);
    conversation_tracker_set_session_id(session_id);
    TEST_ASSERT_EQUAL_INT(0, append_conversation_message(&history, "user", user_text));
    TEST_ASSERT_EQUAL_INT(0, append_conversation_message(&history, "assistant", reply));
    cleanup_conversation_history(&history);
}

void test_list_sessions_defaults_to_project_conversations(void) {
    conversation_tracker_set_services(test_services);
    write_conversation("sess-a", "question in a", "answer in a");
    write_conversation("sess-b", "question in b", "answer in b");
    conversation_tracker_set_session_id(NULL);

    int success = 0;
    cJSON* json = run_tool(execute_vector_db_list_sessions_tool_call, "{}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    TEST_ASSERT_EQUAL_STRING(conversation_tracker_index_name(),
                             cJSON_GetStringValue(cJSON_GetObjectItem(json, "index_name")));
    cJSON* sessions = cJSON_GetObjectItem(json, "sessions");
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(sessions));
    cJSON* a = find_by_string(sessions, "session_id", "sess-a");
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_EQUAL_INT(2, (int)number_of(a, "message_count"));
    TEST_ASSERT_EQUAL_STRING("question in a", cJSON_GetStringValue(cJSON_GetObjectItem(a, "preview")));
    TEST_ASSERT_TRUE(number_of(a, "first_timestamp") > 0);
    TEST_ASSERT_TRUE(number_of(a, "last_timestamp") >= number_of(a, "first_timestamp"));
    cJSON_Delete(json);

    json = run_tool(execute_vector_db_list_sessions_tool_call, "{\"limit\": 1}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    TEST_ASSERT_EQUAL_INT(1, cJSON_GetArraySize(cJSON_GetObjectItem(json, "sessions")));
    cJSON_Delete(json);

    conversation_tracker_set_services(NULL);
}

void test_list_sessions_reports_size_and_current(void) {
    conversation_tracker_set_services(test_services);
    write_conversation("sess-old", "12345", "123");
    write_conversation("sess-now", "question", "answer");

    int success = 0;
    cJSON* json = run_tool(execute_vector_db_list_sessions_tool_call, "{}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    cJSON* sessions = cJSON_GetObjectItem(json, "sessions");
    cJSON* old = find_by_string(sessions, "session_id", "sess-old");
    cJSON* now = find_by_string(sessions, "session_id", "sess-now");
    TEST_ASSERT_NOT_NULL(old);
    TEST_ASSERT_NOT_NULL(now);
    TEST_ASSERT_EQUAL_INT(8, (int)number_of(old, "content_bytes"));
    TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(old, "with_vectors"));
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(old, "current")));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(now, "current")));
    cJSON_Delete(json);

    conversation_tracker_set_session_id(NULL);
    conversation_tracker_set_services(NULL);
}

/* Moves a session's rows `days` into the past through a second connection to scaffold.db. */
static void age_session(const char* session_id, int days) {
    char path[512];
    snprintf(path, sizeof(path), "%s/scaffold.db", g_test_home);
    sqlite3* db = NULL;
    TEST_ASSERT_EQUAL_INT(SQLITE_OK, sqlite3_open(path, &db));
    char sql[256];
    snprintf(sql, sizeof(sql),
             "UPDATE documents SET timestamp = timestamp - %d WHERE COALESCE(session_id, 'legacy') = '%s';",
             days * 86400, session_id);
    TEST_ASSERT_EQUAL_INT(SQLITE_OK, sqlite3_exec(db, sql, NULL, NULL, NULL));
    sqlite3_close(db);
}

static int session_count(void) {
    int success = 0;
    cJSON* json = run_tool(execute_vector_db_list_sessions_tool_call, "{\"limit\": 0}", &success);
    int n = cJSON_GetArraySize(cJSON_GetObjectItem(json, "sessions"));
    cJSON_Delete(json);
    return n;
}

void test_delete_session_gates_current_session(void) {
    conversation_tracker_set_services(test_services);
    write_conversation("sess-old", "old question", "old answer");
    write_conversation("sess-now", "question", "answer");

    int success = 0;
    cJSON* json = run_tool(execute_vector_db_delete_session_tool_call, "{\"session_id\": \"sess-now\"}", &success);
    TEST_ASSERT_EQUAL_INT(0, success);
    cJSON_Delete(json);
    TEST_ASSERT_EQUAL_INT(2, session_count());

    json = run_tool(execute_vector_db_delete_session_tool_call, "{\"session_id\": \"sess-old\"}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    TEST_ASSERT_EQUAL_INT(2, (int)number_of(json, "deleted"));
    cJSON_Delete(json);
    TEST_ASSERT_EQUAL_INT(1, session_count());

    json = run_tool(execute_vector_db_delete_session_tool_call,
                    "{\"session_id\": \"sess-now\", \"confirm\": true}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(json, "warning"));
    cJSON_Delete(json);
    TEST_ASSERT_EQUAL_INT(0, session_count());

    conversation_tracker_set_session_id(NULL);
    conversation_tracker_set_services(NULL);
}

void test_memory_sessions_command_uses_the_same_gates(void) {
    conversation_tracker_set_services(test_services);
    write_conversation("sess-old", "old question", "old answer");
    write_conversation("sess-now", "question", "answer");
    age_session("sess-old", 30);
    AgentSession session = {.services = test_services};

    TEST_ASSERT_EQUAL_INT(0, process_memory_command("sessions", &session));
    TEST_ASSERT_EQUAL_INT(0, process_memory_command("sessions prune 7", &session));
    TEST_ASSERT_EQUAL_INT(2, session_count());
    TEST_ASSERT_EQUAL_INT(0, process_memory_command("sessions prune 7 --confirm", &session));
    TEST_ASSERT_EQUAL_INT(1, session_count());

    TEST_ASSERT_EQUAL_INT(-1, process_memory_command("sessions delete sess-now", &session));
    TEST_ASSERT_EQUAL_INT(1, session_count());
    TEST_ASSERT_EQUAL_INT(0, process_memory_command("sessions delete sess-now --confirm", &session));
    TEST_ASSERT_EQUAL_INT(0, session_count());
    TEST_ASSERT_EQUAL_INT(-1, process_memory_command("sessions prune soon", &session));

    conversation_tracker_set_session_id(NULL);
    conversation_tracker_set_services(NULL);
}

void test_prune_sessions_previews_then_deletes_old_sessions(void) {
    conversation_tracker_set_services(test_services);
    write_conversation(NULL, "legacy question", "legacy answer");
    write_conversation("sess-old", "old question", "old answer");
    write_conversation("sess-recent", "recent question", "recent answer");
    write_conversation("sess-now", "question", "answer");
    age_session("legacy", 30);
    age_session("sess-old", 30);
    age_session("sess-now", 30);

    int success = 0;
    cJSON* json = run_tool(execute_vector_db_prune_sessions_tool_call, "{\"older_than_days\": 7}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(json, "preview")));
    cJSON* sessions = cJSON_GetObjectItem(json, "sessions");
    TEST_ASSERT_EQUAL_INT(1, cJSON_GetArraySize(sessions));
    TEST_ASSERT_NOT_NULL(find_by_string(sessions, "session_id", "sess-old"));
    cJSON_Delete(json);
    TEST_ASSERT_EQUAL_INT(4, session_count());

    json = run_tool(execute_vector_db_prune_sessions_tool_call,
                    "{\"older_than_days\": 7, \"include_legacy\": true, \"confirm\": true}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(cJSON_GetObjectItem(json, "sessions")));
    TEST_ASSERT_EQUAL_INT(4, (int)number_of(json, "deleted_messages"));
    cJSON_Delete(json);
    TEST_ASSERT_EQUAL_INT(2, session_count());

    json = run_tool(execute_vector_db_prune_sessions_tool_call, "{\"older_than_days\": 0}", &success);
    TEST_ASSERT_EQUAL_INT(0, success);
    cJSON_Delete(json);

    conversation_tracker_set_session_id(NULL);
    conversation_tracker_set_services(NULL);
}

void test_delete_index_removes_rows_and_spares_project_conversations(void) {
    conversation_tracker_set_services(test_services);
    add_text("scratch_index", "throwaway row");
    add_text(conversation_tracker_index_name(), "kept conversation");

    int success = 0;
    cJSON* json = run_tool(execute_vector_db_delete_index_tool_call,
                           "{\"index_name\": \"scratch_index\"}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    cJSON_Delete(json);
    document_search_results_t* rows = document_store_search_by_time(
        services_get_document_store(test_services), "scratch_index", 0, INT64_MAX, 10, NULL);
    TEST_ASSERT_NULL(rows);

    char args[256];
    snprintf(args, sizeof(args), "{\"index_name\": \"%s\"}", conversation_tracker_index_name());
    json = run_tool(execute_vector_db_delete_index_tool_call, args, &success);
    TEST_ASSERT_EQUAL_INT(0, success);
    cJSON_Delete(json);
    rows = document_store_search_by_time(services_get_document_store(test_services),
                                         conversation_tracker_index_name(), 0, INT64_MAX, 10, NULL);
    TEST_ASSERT_NOT_NULL(rows);
    TEST_ASSERT_EQUAL_UINT(1, rows->results.count);
    document_store_free_results(rows);

    conversation_tracker_set_services(NULL);
}

void test_search_by_time_and_search_text_filter_by_session(void) {
    conversation_tracker_set_services(test_services);
    write_conversation("sess-a", "deploy failed with EAGAIN", "retry the deploy");
    write_conversation("sess-b", "deploy failed with EAGAIN again", "check the logs");
    conversation_tracker_set_session_id(NULL);
    const char* index_name = conversation_tracker_index_name();

    char args[512];
    snprintf(args, sizeof(args), "{\"index_name\": \"%s\", \"session_id\": \"sess-a\"}", index_name);
    int success = 0;
    cJSON* json = run_tool(execute_vector_db_search_by_time_tool_call, args, &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    cJSON* results = cJSON_GetObjectItem(json, "results");
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(results));
    cJSON* item = NULL;
    cJSON_ArrayForEach(item, results) {
        TEST_ASSERT_EQUAL_STRING("sess-a", cJSON_GetStringValue(cJSON_GetObjectItem(item, "session_id")));
    }
    cJSON_Delete(json);

    const char* modes[] = {"hybrid", "fts", "vector"};
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
        snprintf(args, sizeof(args),
                 "{\"index_name\": \"%s\", \"query\": \"EAGAIN\", \"session_id\": \"sess-b\", \"mode\": \"%s\"}",
                 index_name, modes[i]);
        json = run_tool(execute_vector_db_search_text_tool_call, args, &success);
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, success, modes[i]);
        results = cJSON_GetObjectItem(json, "results");
        TEST_ASSERT_TRUE_MESSAGE(cJSON_GetArraySize(results) > 0, modes[i]);
        cJSON_ArrayForEach(item, results) {
            TEST_ASSERT_EQUAL_STRING_MESSAGE("sess-b",
                cJSON_GetStringValue(cJSON_GetObjectItem(item, "session_id")), modes[i]);
        }
        cJSON_Delete(json);
    }

    conversation_tracker_set_services(NULL);
}

void test_get_documents_preserves_id_order_and_reports_missing(void) {
    add_text("ordered", "first row");
    add_text("ordered", "second row");
    add_text("ordered", "third row");

    int success = 0;
    cJSON* json = run_tool(execute_vector_db_get_documents_tool_call,
        "{\"index_name\": \"ordered\", \"ids\": [2, 999, 0]}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);

    cJSON* docs = cJSON_GetObjectItem(json, "documents");
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(docs));
    TEST_ASSERT_EQUAL_INT(2, (int)number_of(cJSON_GetArrayItem(docs, 0), "id"));
    TEST_ASSERT_EQUAL_STRING("third row",
        cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(docs, 0), "content")));
    TEST_ASSERT_EQUAL_INT(0, (int)number_of(cJSON_GetArrayItem(docs, 1), "id"));

    cJSON* missing = cJSON_GetObjectItem(json, "missing");
    TEST_ASSERT_EQUAL_INT(1, cJSON_GetArraySize(missing));
    TEST_ASSERT_EQUAL_INT(999, (int)cJSON_GetArrayItem(missing, 0)->valuedouble);
    cJSON_Delete(json);

    json = run_tool(execute_vector_db_get_documents_tool_call,
        "{\"index_name\": \"ordered\", \"ids\": [\"x\"]}", &success);
    TEST_ASSERT_EQUAL_INT(0, success);
    cJSON_Delete(json);

    json = run_tool(execute_vector_db_get_documents_tool_call, "{\"index_name\": \"ordered\"}", &success);
    TEST_ASSERT_EQUAL_INT(0, success);
    cJSON_Delete(json);
}

void test_history_operations_default_to_project_conversations(void) {
    conversation_tracker_set_services(test_services);
    write_conversation("sess-a", "deploy failed with EAGAIN", "retry the deploy");
    conversation_tracker_set_session_id(NULL);

    int success = 0;
    cJSON* json = run_tool(execute_vector_db_search_by_time_tool_call, "{\"limit\": 1}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    cJSON* newest = cJSON_GetArrayItem(cJSON_GetObjectItem(json, "results"), 0);
    TEST_ASSERT_EQUAL_STRING("retry the deploy", cJSON_GetStringValue(cJSON_GetObjectItem(newest, "content")));
    const int id = (int)number_of(newest, "id");
    cJSON_Delete(json);

    json = run_tool(execute_vector_db_search_text_tool_call,
                    "{\"query\": \"EAGAIN\", \"mode\": \"fts\"}", &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    TEST_ASSERT_TRUE(cJSON_GetArraySize(cJSON_GetObjectItem(json, "results")) > 0);
    cJSON_Delete(json);

    char args[64];
    snprintf(args, sizeof(args), "{\"ids\": [%d]}", id);
    json = run_tool(execute_vector_db_get_documents_tool_call, args, &success);
    TEST_ASSERT_EQUAL_INT(1, success);
    TEST_ASSERT_EQUAL_INT(1, cJSON_GetArraySize(cJSON_GetObjectItem(json, "documents")));
    cJSON_Delete(json);

    conversation_tracker_set_services(NULL);
}

int main(void) {
    UNITY_BEGIN();
    
    RUN_TEST(test_register_vector_db_tool);
    RUN_TEST(test_vector_db_create_index);
    RUN_TEST(test_vector_db_create_index_with_all_params);
    RUN_TEST(test_vector_db_list_indices);
    RUN_TEST(test_vector_db_add_vector);
    RUN_TEST(test_vector_db_get_vector);
    RUN_TEST(test_vector_db_search);
    RUN_TEST(test_vector_db_update_vector);
    RUN_TEST(test_vector_db_delete_vector);
    RUN_TEST(test_vector_db_delete_index);
    RUN_TEST(test_vector_db_error_handling);
    RUN_TEST(test_vector_db_add_text);
    RUN_TEST(test_vector_db_add_text_error_handling);
    RUN_TEST(test_vector_db_search_text_modes);
    RUN_TEST(test_vector_db_search_text_without_embeddings);
    RUN_TEST(test_list_indices_reports_kind_counts_and_current_project);
    RUN_TEST(test_list_sessions_defaults_to_project_conversations);
    RUN_TEST(test_list_sessions_reports_size_and_current);
    RUN_TEST(test_delete_index_removes_rows_and_spares_project_conversations);
    RUN_TEST(test_delete_session_gates_current_session);
    RUN_TEST(test_prune_sessions_previews_then_deletes_old_sessions);
    RUN_TEST(test_memory_sessions_command_uses_the_same_gates);
    RUN_TEST(test_search_by_time_and_search_text_filter_by_session);
    RUN_TEST(test_get_documents_preserves_id_order_and_reports_missing);
    RUN_TEST(test_history_operations_default_to_project_conversations);
    
    return UNITY_END();
}