#include "../../test/unity/unity.h"
#include "tools/problem_tool.h"
#include "session/conversation_tracker.h"
#include "util/app_home.h"
#include <cJSON.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pthread.h>

static char g_test_home[PATH_MAX];

void setUp(void) {
    snprintf(g_test_home, sizeof(g_test_home), "/tmp/test_problem_tool_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(g_test_home));
    app_home_init(g_test_home);
    conversation_tracker_set_session_id("sess-123");
}

void tearDown(void) {
    char path[PATH_MAX + 32];
    snprintf(path, sizeof(path), "%s/problems.jsonl", g_test_home);
    unlink(path);
    rmdir(g_test_home);
    conversation_tracker_set_session_id(NULL);
    app_home_cleanup();
}

static ToolResult run(const char *args) {
    ToolCall call = { .id = "call-1", .name = "report_problem", .arguments = (char *)args };
    ToolResult result = {0};
    TEST_ASSERT_EQUAL_INT(0, execute_report_problem_tool_call(&call, &result));
    return result;
}

static void free_result(ToolResult *r) {
    free(r->result);
    free(r->tool_call_id);
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    static char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

void test_report_appends_one_json_line(void) {
    ToolResult r = run("{\"problem\":\"x\",\"details\":\"y\"}");
    TEST_ASSERT_EQUAL_INT(1, r.success);
    TEST_ASSERT_NOT_NULL(strstr(r.result, "\"recorded\""));
    TEST_ASSERT_NOT_NULL(strstr(r.result, "problems.jsonl"));

    char path[PATH_MAX + 32];
    snprintf(path, sizeof(path), "%s/problems.jsonl", g_test_home);
    char *content = read_file(path);
    TEST_ASSERT_NOT_NULL(content);

    char *newline = strchr(content, '\n');
    TEST_ASSERT_NOT_NULL(newline);
    TEST_ASSERT_EQUAL_CHAR('\0', newline[1]);
    *newline = '\0';

    cJSON *line = cJSON_Parse(content);
    TEST_ASSERT_NOT_NULL(line);
    TEST_ASSERT_EQUAL_STRING("x", cJSON_GetStringValue(cJSON_GetObjectItem(line, "problem")));
    TEST_ASSERT_EQUAL_STRING("y", cJSON_GetStringValue(cJSON_GetObjectItem(line, "details")));
    TEST_ASSERT_EQUAL_STRING("sess-123", cJSON_GetStringValue(cJSON_GetObjectItem(line, "session_id")));
    TEST_ASSERT_NOT_NULL(cJSON_GetStringValue(cJSON_GetObjectItem(line, "cwd")));
    TEST_ASSERT_NOT_NULL(cJSON_GetStringValue(cJSON_GetObjectItem(line, "timestamp")));
    cJSON_Delete(line);
    free_result(&r);
}

void test_second_report_appends(void) {
    ToolResult a = run("{\"problem\":\"first\"}");
    ToolResult b = run("{\"problem\":\"second\"}");
    free_result(&a);
    free_result(&b);

    char path[PATH_MAX + 32];
    snprintf(path, sizeof(path), "%s/problems.jsonl", g_test_home);
    char *content = read_file(path);
    TEST_ASSERT_NOT_NULL(content);
    TEST_ASSERT_NOT_NULL(strstr(content, "first"));
    TEST_ASSERT_NOT_NULL(strstr(content, "second"));
    int lines = 0;
    for (char *p = content; *p; p++) if (*p == '\n') lines++;
    TEST_ASSERT_EQUAL_INT(2, lines);
}

void test_missing_problem_is_error(void) {
    ToolResult r = run("{\"details\":\"y\"}");
    TEST_ASSERT_EQUAL_INT(0, r.success);
    TEST_ASSERT_NOT_NULL(strstr(r.result, "problem"));
    free_result(&r);
}

void test_unwritable_home_is_error(void) {
    /* A directory where the log file should be makes the append fail, even as root */
    char path[PATH_MAX + 32];
    snprintf(path, sizeof(path), "%s/problems.jsonl", g_test_home);
    TEST_ASSERT_EQUAL_INT(0, mkdir(path, 0700));
    ToolResult r = run("{\"problem\":\"x\"}");
    TEST_ASSERT_EQUAL_INT(0, r.success);
    free_result(&r);
    rmdir(path);
}

#define CONCURRENT_THREADS 8
#define LONG_DETAILS 65536

static void *report_long(void *arg) {
    (void)arg;
    static const char prefix[] = "{\"problem\":\"concurrent\",\"details\":\"";
    size_t plen = strlen(prefix);
    char *args = malloc(plen + LONG_DETAILS + 3);
    memcpy(args, prefix, plen);
    memset(args + plen, 'a', LONG_DETAILS);
    memcpy(args + plen + LONG_DETAILS, "\"}", 3);
    ToolCall call = { .id = "call-c", .name = "report_problem", .arguments = args };
    ToolResult result = {0};
    execute_report_problem_tool_call(&call, &result);
    free(result.result);
    free(result.tool_call_id);
    free(args);
    return NULL;
}

void test_concurrent_long_reports_stay_whole_lines(void) {
    pthread_t threads[CONCURRENT_THREADS];
    for (int i = 0; i < CONCURRENT_THREADS; i++)
        TEST_ASSERT_EQUAL_INT(0, pthread_create(&threads[i], NULL, report_long, NULL));
    for (int i = 0; i < CONCURRENT_THREADS; i++)
        pthread_join(threads[i], NULL);

    char path[PATH_MAX + 32];
    snprintf(path, sizeof(path), "%s/problems.jsonl", g_test_home);
    FILE *f = fopen(path, "r");
    TEST_ASSERT_NOT_NULL(f);
    size_t cap = (LONG_DETAILS + 1024) * CONCURRENT_THREADS;
    char *content = malloc(cap + 1);
    size_t n = fread(content, 1, cap, f);
    content[n] = '\0';
    fclose(f);

    int lines = 0;
    char *save = NULL;
    for (char *line = strtok_r(content, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        cJSON *obj = cJSON_Parse(line);
        TEST_ASSERT_NOT_NULL_MESSAGE(obj, "interleaved or truncated JSONL line");
        TEST_ASSERT_EQUAL_size_t(LONG_DETAILS,
            strlen(cJSON_GetStringValue(cJSON_GetObjectItem(obj, "details"))));
        cJSON_Delete(obj);
        lines++;
    }
    TEST_ASSERT_EQUAL_INT(CONCURRENT_THREADS, lines);
    free(content);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_report_appends_one_json_line);
    RUN_TEST(test_second_report_appends);
    RUN_TEST(test_missing_problem_is_error);
    RUN_TEST(test_unwritable_home_is_error);
    RUN_TEST(test_concurrent_long_reports_stay_whole_lines);
    return UNITY_END();
}
