#include "../test/unity/unity.h"
#include "ui/memory_commands.h"
#include "agent/session.h"
#include "services/services.h"
#include "util/app_home.h"
#include "ui/tui/app/ui.h"
#include "tools/memory_tool.h"
#include "db/document_store.h"
#include "session/conversation_tracker.h"
#include "../test/test_fs_utils.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <sys/stat.h>
#include <cJSON.h>

static Services *test_services = NULL;
static AgentSession g_session;
static char g_test_home[256];

void setUp(void) {
    snprintf(g_test_home, sizeof(g_test_home), "/tmp/test_memory_mgmt_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_test_home));
    app_home_init(g_test_home);

    test_services = services_create_default();
    TEST_ASSERT_NOT_NULL(test_services);

    memory_tool_set_services(test_services);
    conversation_tracker_set_services(test_services);
    memset(&g_session, 0, sizeof(g_session));
    g_session.services = test_services;
}

void tearDown(void) {
    memory_tool_set_services(NULL);
    conversation_tracker_set_services(NULL);
    if (test_services != NULL) {
        services_destroy(test_services);
        test_services = NULL;
    }
    rmdir_recursive(g_test_home);
    app_home_cleanup();
}

/* Inserts a memory through the document store and returns its id. */
static int64_t save_fixture_memory(const char* content, const char* metadata_json) {
    document_store_t* store = services_get_document_store(test_services);
    TEST_ASSERT_NOT_NULL(store);
    const char* index = memory_tool_project_index();
    TEST_ASSERT_NOT_NULL(index);
    TEST_ASSERT_NOT_EQUAL('\0', index[0]);

    int64_t id = document_store_add(store, index, content, NULL, 0,
                                    "memory", "unit_test", metadata_json, NULL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, id);
    return id;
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

/* /memory list and /memory search show the same fields as before, as a table. */
void test_memory_list_and_search_render_table(void) {
    setenv("TZ", "UTC", 1);
    tzset();
    save_fixture_memory("Paris is the capital of France",
                        "{\"memory_type\":\"fact\",\"source\":\"unit_test\",\"importance\":\"high\"}");
    const char *queries[] = {"list", "search Paris"};
    for (int i = 0; i < 2; i++) {
        const char *out = run_memory_command(queries[i]);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "│ ID"), out);
        TEST_ASSERT_NOT_NULL(strstr(out, "Details"));
        TEST_ASSERT_NOT_NULL(strstr(out, "Content"));
        TEST_ASSERT_NOT_NULL(strstr(out, "fact"));
        TEST_ASSERT_NOT_NULL(strstr(out, "high"));
        TEST_ASSERT_NOT_NULL(strstr(out, "unit_test"));
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "Paris is the capital of France"), out);
        TEST_ASSERT_NULL(strchr(out, '\x1b'));
    }
}

void test_memory_search_no_match(void) {
    save_fixture_memory("Paris is the capital of France",
                        "{\"memory_type\":\"fact\",\"importance\":\"normal\"}");
    const char *out = run_memory_command("search zzz_no_such_token");
    TEST_ASSERT_NOT_NULL(strstr(out, "No memories found"));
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

void test_memory_edit_replaces_metadata_field(void) {
    int64_t id = save_fixture_memory("Paris is the capital of France",
                                     "{\"memory_type\":\"fact\",\"importance\":\"normal\"}");
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "edit %lld importance high", (long long)id);
    TEST_ASSERT_EQUAL(0, process_memory_command(cmd, &g_session));

    document_t* doc = document_store_get(services_get_document_store(test_services),
                                         memory_tool_project_index(), (size_t)id);
    TEST_ASSERT_NOT_NULL(doc);
    cJSON* meta = cJSON_Parse(doc->metadata_json);
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(meta));
    TEST_ASSERT_EQUAL_STRING("high", cJSON_GetStringValue(cJSON_GetObjectItem(meta, "importance")));
    TEST_ASSERT_EQUAL_STRING("fact", cJSON_GetStringValue(cJSON_GetObjectItem(meta, "memory_type")));
    cJSON_Delete(meta);
    document_store_free_document(doc);
}

void test_memory_show_ignores_conversation_messages(void) {
    int64_t id = document_store_add(services_get_document_store(test_services),
                                    conversation_tracker_index_name(), "a conversation turn",
                                    NULL, 0, "conversation", "user", NULL, NULL);
    TEST_ASSERT_GREATER_OR_EQUAL(0, id);
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "show %lld", (long long)id);
    TEST_ASSERT_EQUAL(-1, process_memory_command(cmd, &g_session));
}

void test_startup_removes_only_empty_legacy_metadata_dirs(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/metadata", g_test_home);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/metadata/empty_index", g_test_home);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/metadata/kept_index", g_test_home);
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/metadata/kept_index/chunk_0.json", g_test_home);
    FILE* f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("{}", f);
    fclose(f);

    services_destroy(test_services);
    test_services = services_create_default();
    TEST_ASSERT_NOT_NULL(test_services);
    g_session.services = test_services;

    struct stat st;
    snprintf(path, sizeof(path), "%s/metadata/empty_index", g_test_home);
    TEST_ASSERT_NOT_EQUAL(0, stat(path, &st));
    snprintf(path, sizeof(path), "%s/metadata/kept_index/chunk_0.json", g_test_home);
    TEST_ASSERT_EQUAL(0, stat(path, &st));
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_memory_command_parsing);
    RUN_TEST(test_memory_list_and_search_render_table);
    RUN_TEST(test_memory_search_no_match);
    RUN_TEST(test_memory_show_invalid_chunk_id);
    RUN_TEST(test_memory_edit_invalid_chunk_id);
    RUN_TEST(test_memory_edit_replaces_metadata_field);
    RUN_TEST(test_memory_show_ignores_conversation_messages);
    RUN_TEST(test_startup_removes_only_empty_legacy_metadata_dirs);

    return UNITY_END();
}
