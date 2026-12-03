#include "../test/unity/unity.h"
#include "db/metadata_store.h"
#include "ui/memory_commands.h"
#include "agent/session.h"
#include "services/services.h"
#include "util/app_home.h"
#include "ui/tui/app/ui.h"
#include "tools/memory_tool.h"
#include "../test/test_fs_utils.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

static metadata_store_t* test_store = NULL;
static AgentSession g_session;
static char g_test_home[256];

void setUp(void) {
    snprintf(g_test_home, sizeof(g_test_home), "/tmp/test_memory_mgmt_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_test_home));
    app_home_init(g_test_home);

    test_store = metadata_store_create(NULL);
}

void tearDown(void) {
    if (test_store != NULL) {
        metadata_store_destroy(test_store);
        test_store = NULL;
    }

    rmdir_recursive(g_test_home);
    app_home_cleanup();
}

void test_metadata_store_create_and_destroy(void) {
    metadata_store_t* store = metadata_store_create("/tmp/test_metadata");
    TEST_ASSERT_NOT_NULL(store);

    metadata_store_destroy(store);
}

void test_metadata_store_save_and_get(void) {
    metadata_store_t* store = test_store;
    TEST_ASSERT_NOT_NULL(store);

    ChunkMetadata metadata = {
        .chunk_id = 12345,
        .content = "This is test content",
        .index_name = "test_index",
        .type = "test",
        .source = "unit_test",
        .importance = "high",
        .timestamp = time(NULL),
        .custom_metadata = "{\"test\": true}"
    };

    // Save metadata
    int result = metadata_store_save(store, &metadata);
    TEST_ASSERT_EQUAL(0, result);

    // Retrieve metadata
    ChunkMetadata* retrieved = metadata_store_get(store, "test_index", 12345);
    TEST_ASSERT_NOT_NULL(retrieved);
    TEST_ASSERT_EQUAL(12345, retrieved->chunk_id);
    TEST_ASSERT_EQUAL_STRING("This is test content", retrieved->content);
    TEST_ASSERT_EQUAL_STRING("test", retrieved->type);
    TEST_ASSERT_EQUAL_STRING("unit_test", retrieved->source);
    TEST_ASSERT_EQUAL_STRING("high", retrieved->importance);

    metadata_store_free_chunk(retrieved);
}

void test_metadata_store_delete(void) {
    metadata_store_t* store = test_store;
    TEST_ASSERT_NOT_NULL(store);

    ChunkMetadata metadata = {
        .chunk_id = 99999,
        .content = "Delete me",
        .index_name = "test_index",
        .type = "temp",
        .source = "test",
        .importance = "low",
        .timestamp = time(NULL),
        .custom_metadata = NULL
    };

    // Save metadata
    int result = metadata_store_save(store, &metadata);
    TEST_ASSERT_EQUAL(0, result);

    // Verify it exists
    ChunkMetadata* exists = metadata_store_get(store, "test_index", 99999);
    TEST_ASSERT_NOT_NULL(exists);
    metadata_store_free_chunk(exists);

    // Delete it
    result = metadata_store_delete(store, "test_index", 99999);
    TEST_ASSERT_EQUAL(0, result);

    // Verify it's gone
    ChunkMetadata* gone = metadata_store_get(store, "test_index", 99999);
    TEST_ASSERT_NULL(gone);
}

void test_metadata_store_list(void) {
    const char* test_index = "test_index_list";

    metadata_store_t* store = test_store;
    TEST_ASSERT_NOT_NULL(store);

    // Add multiple chunks
    for (size_t i = 1; i <= 3; i++) {
        char content[128];
        snprintf(content, sizeof(content), "Test content %zu", i);

        ChunkMetadata metadata = {
            .chunk_id = i * 100000 + i,  // Use unique IDs to avoid conflicts
            .content = content,
            .index_name = (char*)test_index,
            .type = "test",
            .source = "unit_test",
            .importance = "normal",
            .timestamp = time(NULL),
            .custom_metadata = NULL
        };

        int result = metadata_store_save(store, &metadata);
        TEST_ASSERT_EQUAL(0, result);
    }

    // List all chunks
    size_t count = 0;
    ChunkMetadata** chunks = metadata_store_list(store, test_index, &count);
    TEST_ASSERT_NOT_NULL(chunks);
    TEST_ASSERT_EQUAL(3, count);

    // Verify chunks
    for (size_t i = 0; i < count; i++) {
        TEST_ASSERT_NOT_NULL(chunks[i]);
        TEST_ASSERT_NOT_NULL(chunks[i]->content);
    }

    metadata_store_free_chunks(chunks, count);
}

void test_metadata_store_search(void) {
    metadata_store_t* store = test_store;
    TEST_ASSERT_NOT_NULL(store);

    // Add chunks with different content
    ChunkMetadata metadata1 = {
        .chunk_id = 10001,
        .content = "The quick brown fox",
        .index_name = "test_index",
        .type = "animal",
        .source = "test",
        .importance = "normal",
        .timestamp = time(NULL),
        .custom_metadata = NULL
    };

    ChunkMetadata metadata2 = {
        .chunk_id = 10002,
        .content = "The lazy dog",
        .index_name = "test_index",
        .type = "animal",
        .source = "test",
        .importance = "normal",
        .timestamp = time(NULL),
        .custom_metadata = NULL
    };

    ChunkMetadata metadata3 = {
        .chunk_id = 10003,
        .content = "Programming is fun",
        .index_name = "test_index",
        .type = "tech",
        .source = "test",
        .importance = "normal",
        .timestamp = time(NULL),
        .custom_metadata = NULL
    };

    metadata_store_save(store, &metadata1);
    metadata_store_save(store, &metadata2);
    metadata_store_save(store, &metadata3);

    // Search for "animal" in type
    size_t count = 0;
    ChunkMetadata** results = metadata_store_search(store, "test_index", "animal", &count);
    TEST_ASSERT_NOT_NULL(results);
    TEST_ASSERT_EQUAL(2, count);
    metadata_store_free_chunks(results, count);

    // Search for "fox" in content
    results = metadata_store_search(store, "test_index", "fox", &count);
    TEST_ASSERT_NOT_NULL(results);
    TEST_ASSERT_EQUAL(1, count);
    TEST_ASSERT_EQUAL(10001, results[0]->chunk_id);
    metadata_store_free_chunks(results, count);

    // Search for non-existent term
    results = metadata_store_search(store, "test_index", "nonexistent", &count);
    TEST_ASSERT_NULL(results);
    TEST_ASSERT_EQUAL(0, count);
}

void test_metadata_store_update(void) {
    metadata_store_t* store = test_store;
    TEST_ASSERT_NOT_NULL(store);

    ChunkMetadata metadata = {
        .chunk_id = 55555,
        .content = "Original content",
        .index_name = "test_index",
        .type = "original",
        .source = "test",
        .importance = "low",
        .timestamp = time(NULL),
        .custom_metadata = NULL
    };

    // Save original
    int result = metadata_store_save(store, &metadata);
    TEST_ASSERT_EQUAL(0, result);

    // Update it
    metadata.content = "Updated content";
    metadata.type = "updated";
    metadata.importance = "high";

    result = metadata_store_update(store, &metadata);
    TEST_ASSERT_EQUAL(0, result);

    // Verify update
    ChunkMetadata* updated = metadata_store_get(store, "test_index", 55555);
    TEST_ASSERT_NOT_NULL(updated);
    TEST_ASSERT_EQUAL_STRING("Updated content", updated->content);
    TEST_ASSERT_EQUAL_STRING("updated", updated->type);
    TEST_ASSERT_EQUAL_STRING("high", updated->importance);

    metadata_store_free_chunk(updated);
}

static char *run_memory_command(const char *args) {
    char path[] = "/tmp/test_memory_out_XXXXXX";
    int fd = mkstemp(path);
    fflush(stdout);
    int saved = dup(STDOUT_FILENO);
    dup2(fd, STDOUT_FILENO);
    close(fd);
    ui_init(UI_SINK_PLAIN, 0, 0);
    process_memory_command(args, &g_session);
    ui_shutdown();
    fflush(stdout);
    dup2(saved, STDOUT_FILENO);
    close(saved);
    FILE *f = fopen(path, "r");
    static char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    unlink(path);
    return buf;
}

static void save_fixture_chunk(void) {
    ChunkMetadata chunk = {
        .chunk_id = 4242,
        .content = "Paris is the capital of France",
        .index_name = (char *)memory_tool_project_index(),
        .type = "fact",
        .source = "unit_test",
        .importance = "high",
        .timestamp = 0,
    };
    TEST_ASSERT_EQUAL(0, metadata_store_save(test_store, &chunk));
}

/* /memory list and /memory search show the same fields as before, as a table. */
void test_memory_list_and_search_render_table(void) {
    setenv("TZ", "UTC", 1);
    tzset();
    Services *saved_services = g_session.services;
    Services *svc = services_create_empty();
    svc->metadata_store = test_store;
    g_session.services = svc;
    save_fixture_chunk();
    const char *queries[] = {"list", "search Paris"};
    for (int i = 0; i < 2; i++) {
        const char *out = run_memory_command(queries[i]);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "│ ID"), out);
        TEST_ASSERT_NOT_NULL(strstr(out, "Details"));
        TEST_ASSERT_NOT_NULL(strstr(out, "Content"));
        TEST_ASSERT_NOT_NULL(strstr(out, "4242"));
        TEST_ASSERT_NOT_NULL(strstr(out, "fact"));
        TEST_ASSERT_NOT_NULL(strstr(out, "high"));
        TEST_ASSERT_NOT_NULL(strstr(out, "unit_test"));
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "Paris is the capital of France"), out);
        TEST_ASSERT_NOT_NULL(strstr(out, "1970-01-01"));
        TEST_ASSERT_NULL(strchr(out, '\x1b'));
    }
    svc->metadata_store = NULL;
    g_session.services = saved_services;
    services_destroy(svc);
}

void test_memory_command_parsing(void) {
    int result = process_memory_command("help", &g_session);
    TEST_ASSERT_EQUAL(0, result);
}

void test_memory_show_invalid_chunk_id(void) {
    // Non-numeric input should fail
    int result = process_memory_command("show abc", &g_session);
    TEST_ASSERT_EQUAL(-1, result);

    // Overflow value should fail (strtoull returns ERANGE)
    result = process_memory_command("show 99999999999999999999999999", &g_session);
    TEST_ASSERT_EQUAL(-1, result);

    // Empty chunk ID should fail
    result = process_memory_command("show", &g_session);
    TEST_ASSERT_EQUAL(-1, result);
}

void test_memory_edit_invalid_chunk_id(void) {
    // Non-numeric chunk ID should fail
    int result = process_memory_command("edit abc type test", &g_session);
    TEST_ASSERT_EQUAL(-1, result);

    // Overflow chunk ID should fail
    result = process_memory_command("edit 99999999999999999999999999 type test", &g_session);
    TEST_ASSERT_EQUAL(-1, result);
}

int main(void) {
    UNITY_BEGIN();

    // Metadata store tests
    RUN_TEST(test_metadata_store_create_and_destroy);
    RUN_TEST(test_metadata_store_save_and_get);
    RUN_TEST(test_metadata_store_delete);
    RUN_TEST(test_metadata_store_list);
    RUN_TEST(test_metadata_store_search);
    RUN_TEST(test_metadata_store_update);

    // Wire Services for memory command tests
    Services* svc = services_create_empty();
    svc->metadata_store = metadata_store_create(NULL);
    memset(&g_session, 0, sizeof(g_session));
    g_session.services = svc;

    RUN_TEST(test_memory_command_parsing);
    RUN_TEST(test_memory_list_and_search_render_table);
    RUN_TEST(test_memory_show_invalid_chunk_id);
    RUN_TEST(test_memory_edit_invalid_chunk_id);

    services_destroy(svc);

    return UNITY_END();
}
