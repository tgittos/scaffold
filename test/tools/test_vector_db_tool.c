#include "../../test/unity/unity.h"
#include "lib/tools/vector_db_tool.h"
#include "lib/tools/tools_system.h"
#include "db/vector_db.h"
#include "db/document_store.h"
#include "services/services.h"
#include "llm/embeddings_service.h"
#include "util/config.h"
#include "util/app_home.h"
#include "../mock_api_server.h"
#include "../mock_embeddings.h"
#include "../mock_embeddings_server.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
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
    
    return UNITY_END();
}