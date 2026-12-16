#include "../unity/unity.h"
#include "session/conversation_tracker.h"
#include "db/document_store.h"
#include "db/sqlite_dal.h"
#include "db/vector_db_service.h"
#include "db/hnswlib_wrapper.h"
#include "services/services.h"

extern void hnswlib_clear_all(void);
#include "llm/embeddings_service.h"
#include "util/app_home.h"
#include "../mock_embeddings.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

static Services* g_test_services = NULL;
static char g_test_home[256];

static void rmdir_recursive(const char* path) {
    DIR* dir = opendir(path);
    if (dir == NULL) return;
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        char full_path[1024] = {0};
        snprintf(full_path, sizeof(full_path), "%s/%s", path, entry->d_name);
        struct stat st;
        if (stat(full_path, &st) == 0) {
            if (S_ISDIR(st.st_mode)) {
                rmdir_recursive(full_path);
            } else {
                unlink(full_path);
            }
        }
    }
    closedir(dir);
    rmdir(path);
}

void setUp(void) {
    snprintf(g_test_home, sizeof(g_test_home), "/tmp/test_conv_vdb_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_test_home));
    app_home_init(g_test_home);

    mock_embeddings_init_test_groups();

    mock_embeddings_assign_to_group("Tell me about quantum physics", MOCK_GROUP_QUANTUM);
    mock_embeddings_assign_to_group("Quantum physics is the study of matter at atomic scales", MOCK_GROUP_QUANTUM);
    mock_embeddings_assign_to_group("quantum", MOCK_GROUP_QUANTUM);
    mock_embeddings_assign_to_group("What about classical mechanics?", MOCK_GROUP_CLASSICAL);
    mock_embeddings_assign_to_group("Classical mechanics deals with macroscopic objects", MOCK_GROUP_CLASSICAL);

    g_test_services = services_create_empty();
    g_test_services->vector_db = vector_db_service_create();
    g_test_services->embeddings = embeddings_service_create();
    document_store_set_services(g_test_services);
    sqlite_dal_config_t dal_cfg = SQLITE_DAL_CONFIG_DEFAULT;
    dal_cfg.default_name = "scaffold.db";
    sqlite_dal_t* dal = sqlite_dal_create(&dal_cfg);
    g_test_services->document_store = document_store_create(dal);
    sqlite_dal_destroy(dal);
    conversation_tracker_set_services(g_test_services);
}

void tearDown(void) {
    conversation_tracker_set_persistent(1);
    conversation_tracker_set_services(NULL);
    document_store_set_services(NULL);
    if (g_test_services) {
        services_destroy(g_test_services);
        g_test_services = NULL;
    }
    hnswlib_clear_all();

    mock_embeddings_cleanup();
    rmdir_recursive(g_test_home);
    app_home_cleanup();
}

void test_conversation_stored_in_vector_db(void) {
    ConversationHistory history;
    init_conversation_history(&history);

    int result1 = append_conversation_message(&history, "user", "Hello from vector DB test");
    int result2 = append_conversation_message(&history, "assistant", "Hello! This response is stored in vector DB");

    TEST_ASSERT_EQUAL(0, result1);
    TEST_ASSERT_EQUAL(0, result2);
    TEST_ASSERT_EQUAL(2, history.count);

    cleanup_conversation_history(&history);

    ConversationHistory loaded_history;
    init_conversation_history(&loaded_history);

    int load_result = load_conversation_history(&loaded_history);
    TEST_ASSERT_EQUAL(0, load_result);

    TEST_ASSERT_GREATER_OR_EQUAL(2, loaded_history.count);

    int found_user_msg = 0;
    int found_assistant_msg = 0;

    for (size_t i = 0; i < loaded_history.count; i++) {
        if (strcmp(loaded_history.data[i].role, "user") == 0 &&
            strstr(loaded_history.data[i].content, "Hello from vector DB test") != NULL) {
            found_user_msg = 1;
        }
        if (strcmp(loaded_history.data[i].role, "assistant") == 0 &&
            strstr(loaded_history.data[i].content, "stored in vector DB") != NULL) {
            found_assistant_msg = 1;
        }
    }

    TEST_ASSERT_TRUE(found_user_msg);
    TEST_ASSERT_TRUE(found_assistant_msg);

    cleanup_conversation_history(&loaded_history);
}

void test_extended_conversation_history(void) {
    ConversationHistory history;
    init_conversation_history(&history);

    append_conversation_message(&history, "user", "First message");
    append_conversation_message(&history, "assistant", "First response");
    append_conversation_message(&history, "user", "Second message");
    append_conversation_message(&history, "assistant", "Second response");

    cleanup_conversation_history(&history);

    ConversationHistory extended_history;
    init_conversation_history(&extended_history);

    int result = load_extended_conversation_history(&extended_history, 7, 100);
    TEST_ASSERT_EQUAL(0, result);

    TEST_ASSERT_GREATER_OR_EQUAL(4, extended_history.count);

    cleanup_conversation_history(&extended_history);

}

void test_search_conversation_history(void) {
    ConversationHistory history;
    init_conversation_history(&history);

    append_conversation_message(&history, "user", "Tell me about quantum physics");
    append_conversation_message(&history, "assistant", "Quantum physics is the study of matter at atomic scales");
    append_conversation_message(&history, "user", "What about classical mechanics?");
    append_conversation_message(&history, "assistant", "Classical mechanics deals with macroscopic objects");

    cleanup_conversation_history(&history);

    ConversationHistory* search_results = search_conversation_history("quantum", 10);

    if (search_results != NULL) {
        TEST_ASSERT_GREATER_OR_EQUAL(1, search_results->count);

        int found_quantum = 0;
        for (size_t i = 0; i < search_results->count; i++) {
            if (strstr(search_results->data[i].content, "quantum") != NULL ||
                strstr(search_results->data[i].content, "Quantum") != NULL) {
                found_quantum = 1;
                break;
            }
        }
        TEST_ASSERT_TRUE(found_quantum);

        cleanup_conversation_history(search_results);
        free(search_results);
    }

}

void test_sliding_window_retrieval(void) {
    ConversationHistory history;
    init_conversation_history(&history);

    for (int i = 0; i < 30; i++) {
        char msg[100] = {0};
        snprintf(msg, sizeof(msg), "Message %d", i);
        append_conversation_message(&history, i % 2 == 0 ? "user" : "assistant", msg);
    }

    cleanup_conversation_history(&history);

    ConversationHistory windowed_history;
    init_conversation_history(&windowed_history);

    int result = load_conversation_history(&windowed_history);
    TEST_ASSERT_EQUAL(0, result);

    TEST_ASSERT_LESS_OR_EQUAL(20, windowed_history.count);

    cleanup_conversation_history(&windowed_history);

}

/* History loads at session init, before config is read and the embedding
 * dimension is known; an index created then would be fixed at the wrong size. */
void test_loading_history_does_not_create_index(void) {
    ConversationHistory history;
    init_conversation_history(&history);

    TEST_ASSERT_EQUAL(0, load_conversation_history(&history));
    TEST_ASSERT_EQUAL(0, load_extended_conversation_history(&history, 30, 100));
    ConversationHistory* found = search_conversation_history("quantum", 5);
    if (found) {
        cleanup_conversation_history(found);
        free(found);
    }

    TEST_ASSERT_FALSE(vector_db_service_has_index(g_test_services->vector_db, conversation_tracker_index_name()));

    cleanup_conversation_history(&history);
}

/* A replayed user message with no reply reads to the model as an open request. */
void test_load_skips_unanswered_user_turns(void) {
    ConversationHistory history;
    init_conversation_history(&history);

    append_conversation_message(&history, "user", "interrupted request");
    append_conversation_message(&history, "user", "answered request");
    append_conversation_message(&history, "assistant", "answer");
    append_conversation_message(&history, "user", "dangling request");
    cleanup_conversation_history(&history);

    ConversationHistory loaded;
    TEST_ASSERT_EQUAL(0, load_conversation_history(&loaded));

    TEST_ASSERT_EQUAL(2, loaded.count);
    TEST_ASSERT_EQUAL_STRING("user", loaded.data[0].role);
    TEST_ASSERT_EQUAL_STRING("answered request", loaded.data[0].content);
    TEST_ASSERT_EQUAL_STRING("assistant", loaded.data[1].role);
    TEST_ASSERT_EQUAL_STRING("answer", loaded.data[1].content);

    cleanup_conversation_history(&loaded);
}

void test_conversation_writes_carry_session_id(void) {
    ConversationHistory history;
    init_conversation_history(&history);
    conversation_tracker_set_session_id("session-1234");
    TEST_ASSERT_EQUAL(0, append_conversation_message(&history, "user", "with a session"));
    conversation_tracker_set_session_id(NULL);
    TEST_ASSERT_EQUAL(0, append_conversation_message(&history, "assistant", "without a session"));
    cleanup_conversation_history(&history);

    document_search_results_t* results = document_store_search_by_time(
        g_test_services->document_store, conversation_tracker_index_name(), 0, time(NULL), 0, NULL);
    TEST_ASSERT_NOT_NULL(results);
    TEST_ASSERT_EQUAL_UINT(2, results->results.count);
    for (size_t i = 0; i < results->results.count; i++) {
        document_t* doc = results->results.data[i].document;
        if (strcmp(doc->content, "with a session") == 0) {
            TEST_ASSERT_EQUAL_STRING("session-1234", doc->session_id);
        } else {
            TEST_ASSERT_NULL(doc->session_id);
        }
    }
    document_store_free_results(results);
}

/* A subagent's context is its task: it must not replay the project's
 * conversation, nor add its own messages to it. */
void test_unpersisted_conversation_neither_loads_nor_stores(void) {
    ConversationHistory history;
    init_conversation_history(&history);
    append_conversation_message(&history, "user", "host request");
    append_conversation_message(&history, "assistant", "host answer");
    cleanup_conversation_history(&history);

    conversation_tracker_set_persistent(0);
    ConversationHistory loaded;
    TEST_ASSERT_EQUAL(0, load_conversation_history(&loaded));
    TEST_ASSERT_EQUAL(0, loaded.count);
    TEST_ASSERT_EQUAL(0, append_conversation_message(&loaded, "user", "subagent task"));
    TEST_ASSERT_EQUAL(0, append_conversation_message(&loaded, "assistant", "subagent answer"));
    TEST_ASSERT_EQUAL(2, loaded.count);
    cleanup_conversation_history(&loaded);
    conversation_tracker_set_persistent(1);

    document_search_results_t* results = document_store_search_by_time(
        g_test_services->document_store, conversation_tracker_index_name(), 0, time(NULL), 0, NULL);
    TEST_ASSERT_NOT_NULL(results);
    TEST_ASSERT_EQUAL_UINT(2, results->results.count);
    document_store_free_results(results);
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_loading_history_does_not_create_index);
    RUN_TEST(test_load_skips_unanswered_user_turns);

    RUN_TEST(test_conversation_stored_in_vector_db);
    RUN_TEST(test_extended_conversation_history);
    RUN_TEST(test_search_conversation_history);
    RUN_TEST(test_sliding_window_retrieval);
    RUN_TEST(test_conversation_writes_carry_session_id);
    RUN_TEST(test_unpersisted_conversation_neither_loads_nor_stores);

    return UNITY_END();
}
