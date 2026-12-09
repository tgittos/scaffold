#include "unity.h"
#include "session/rolling_summary.h"
#include "session/session_manager.h"
#include "session/conversation_tracker.h"
#include "util/app_home.h"
#include <string.h>
#include <stdlib.h>

void setUp(void) {
    app_home_init(NULL);
}

void tearDown(void) {
    app_home_cleanup();
}

void test_rolling_summary_init(void) {
    RollingSummary summary;
    rolling_summary_init(&summary);

    TEST_ASSERT_NULL(summary.summary_text);
    TEST_ASSERT_EQUAL_INT(0, summary.estimated_tokens);
    TEST_ASSERT_EQUAL_INT(0, summary.messages_summarized);
}

void test_rolling_summary_init_null(void) {
    rolling_summary_init(NULL);
}

void test_rolling_summary_cleanup(void) {
    RollingSummary summary;
    rolling_summary_init(&summary);

    summary.summary_text = strdup("test summary");
    summary.estimated_tokens = 100;
    summary.messages_summarized = 5;

    rolling_summary_cleanup(&summary);

    TEST_ASSERT_NULL(summary.summary_text);
    TEST_ASSERT_EQUAL_INT(0, summary.estimated_tokens);
    TEST_ASSERT_EQUAL_INT(0, summary.messages_summarized);
}

void test_rolling_summary_cleanup_null(void) {
    rolling_summary_cleanup(NULL);
}

void test_rolling_summary_cleanup_already_null(void) {
    RollingSummary summary;
    rolling_summary_init(&summary);

    rolling_summary_cleanup(&summary);

    TEST_ASSERT_NULL(summary.summary_text);
}

void test_session_data_init_includes_rolling_summary(void) {
    SessionData session;
    session_data_init(&session);

    TEST_ASSERT_NULL(session.rolling_summary.summary_text);
    TEST_ASSERT_EQUAL_INT(0, session.rolling_summary.estimated_tokens);
    TEST_ASSERT_EQUAL_INT(0, session.rolling_summary.messages_summarized);

    session_data_cleanup(&session);
}

void test_session_data_cleanup_cleans_rolling_summary(void) {
    SessionData session;
    session_data_init(&session);

    session.rolling_summary.summary_text = strdup("test");
    session.rolling_summary.estimated_tokens = 50;
    session.rolling_summary.messages_summarized = 3;

    session_data_cleanup(&session);

    TEST_ASSERT_NULL(session.rolling_summary.summary_text);
    TEST_ASSERT_EQUAL_INT(0, session.rolling_summary.estimated_tokens);
}

void test_generate_rolling_summary_null_params(void) {
    char* result = NULL;

    int ret = generate_rolling_summary(NULL, "key", 0, "model", NULL, 0, NULL, &result);
    TEST_ASSERT_EQUAL_INT(-1, ret);
    TEST_ASSERT_NULL(result);

    ConversationMessage msg = {.role = "user", .content = "hello"};

    ret = generate_rolling_summary("url", "key", 0, NULL, &msg, 1, NULL, &result);
    TEST_ASSERT_EQUAL_INT(-1, ret);

    ret = generate_rolling_summary("url", "key", 0, "model", NULL, 1, NULL, &result);
    TEST_ASSERT_EQUAL_INT(-1, ret);

    ret = generate_rolling_summary("url", "key", 0, "model", &msg, 0, NULL, &result);
    TEST_ASSERT_EQUAL_INT(-1, ret);

    ret = generate_rolling_summary("url", "key", 0, "model", &msg, 1, NULL, NULL);
    TEST_ASSERT_EQUAL_INT(-1, ret);
}

void test_generate_rolling_summary_invalid_url_fails_gracefully(void) {
    ConversationMessage messages[2];
    messages[0].role = strdup("user");
    messages[0].content = strdup("Hello, can you help me?");
    messages[0].tool_call_id = NULL;
    messages[0].tool_name = NULL;
    messages[1].role = strdup("assistant");
    messages[1].content = strdup("Of course, what do you need?");
    messages[1].tool_call_id = NULL;
    messages[1].tool_name = NULL;

    char* result = NULL;
    int ret = generate_rolling_summary(
        "http://invalid.invalid.invalid:99999/v1/chat/completions",
        "fake-key",
        0,
        "gpt-4",
        messages,
        2,
        NULL,
        &result
    );

    TEST_ASSERT_EQUAL_INT(-1, ret);
    TEST_ASSERT_NULL(result);

    free(messages[0].role);
    free(messages[0].content);
    free(messages[1].role);
    free(messages[1].content);
}

void test_rolling_summary_struct_in_session_data(void) {
    SessionData session;
    session_data_init(&session);

    session.rolling_summary.summary_text = strdup("Earlier we discussed implementing a new feature.");
    session.rolling_summary.estimated_tokens = 12;
    session.rolling_summary.messages_summarized = 5;

    TEST_ASSERT_NOT_NULL(session.rolling_summary.summary_text);
    TEST_ASSERT_EQUAL_STRING("Earlier we discussed implementing a new feature.",
                            session.rolling_summary.summary_text);
    TEST_ASSERT_EQUAL_INT(12, session.rolling_summary.estimated_tokens);
    TEST_ASSERT_EQUAL_INT(5, session.rolling_summary.messages_summarized);

    session_data_cleanup(&session);
}

static ConversationMessage assistant_calls(const char* json) {
    ConversationMessage m = { .role = "assistant", .content = (char*)json, .has_tool_calls = 1 };
    return m;
}

void test_track_files_from_tool_calls(void) {
    RollingSummary summary;
    rolling_summary_init(&summary);

    ConversationMessage msgs[] = {
        { .role = "user", .content = "read the config" },
        assistant_calls("{\"role\": \"assistant\", \"content\": null, \"tool_calls\": ["
            "{\"id\": \"c1\", \"type\": \"function\", \"function\": {\"name\": \"read_file\", "
            "\"arguments\": \"{\\\"path\\\": \\\"src/a.c\\\"}\"}},"
            "{\"id\": \"c2\", \"type\": \"function\", \"function\": {\"name\": \"search_files\", "
            "\"arguments\": \"{\\\"path\\\": \\\"lib\\\", \\\"pattern\\\": \\\"foo\\\"}\"}}]}"),
        { .role = "tool", .content = "{\"content\":\"...\"}", .tool_call_id = "c1", .tool_name = "read_file" },
        assistant_calls("{\"role\": \"assistant\", \"content\": \"editing\", \"tool_calls\": ["
            "{\"id\": \"c3\", \"type\": \"function\", \"function\": {\"name\": \"write_file\", "
            "\"arguments\": \"{\\\"path\\\": \\\"src/b.c\\\", \\\"content\\\": \\\"x\\\"}\"}},"
            "{\"id\": \"c4\", \"type\": \"function\", \"function\": {\"name\": \"apply_patch\", "
            "\"arguments\": \"{\\\"patch\\\": \\\"*** Begin Patch\\\\n*** Update File: src/a.c\\\\n@@\\\\n-x\\\\n+y\\\\n"
            "*** Add File: src/new.c\\\\n+z\\\\n*** Delete File: src/old.c\\\\n*** End Patch\\\"}\"}}]}"),
    };

    rolling_summary_track_files(&summary, msgs, 4);

    TEST_ASSERT_EQUAL_STRING("src/a.c\nlib", summary.files_read);
    TEST_ASSERT_EQUAL_STRING("src/b.c\nsrc/a.c\nsrc/new.c\nsrc/old.c", summary.files_modified);
    rolling_summary_cleanup(&summary);
    TEST_ASSERT_NULL(summary.files_read);
    TEST_ASSERT_NULL(summary.files_modified);
}

void test_track_files_merges_with_previous_list(void) {
    RollingSummary summary;
    rolling_summary_init(&summary);
    summary.files_read = strdup("src/a.c");
    summary.files_modified = strdup("src/b.c");

    ConversationMessage msgs[] = {
        assistant_calls("{\"role\": \"assistant\", \"content\": null, \"tool_calls\": ["
            "{\"id\": \"c1\", \"type\": \"function\", \"function\": {\"name\": \"read_file\", "
            "\"arguments\": \"{\\\"path\\\": \\\"src/a.c\\\"}\"}},"
            "{\"id\": \"c2\", \"type\": \"function\", \"function\": {\"name\": \"read_file\", "
            "\"arguments\": \"{\\\"path\\\": \\\"src/c.c\\\"}\"}},"
            "{\"id\": \"c3\", \"type\": \"function\", \"function\": {\"name\": \"write_file\", "
            "\"arguments\": \"{\\\"path\\\": \\\"src/b.c\\\", \\\"content\\\": \\\"x\\\"}\"}}]}"),
        { .role = "assistant", .content = "{\"tool_calls\": \"not tool calls\"}" },
    };

    rolling_summary_track_files(&summary, msgs, 2);

    TEST_ASSERT_EQUAL_STRING("src/a.c\nsrc/c.c", summary.files_read);
    TEST_ASSERT_EQUAL_STRING("src/b.c", summary.files_modified);
    rolling_summary_cleanup(&summary);
}

void test_render_includes_summary_and_files(void) {
    RollingSummary summary;
    rolling_summary_init(&summary);
    TEST_ASSERT_NULL(rolling_summary_render(&summary));

    summary.files_modified = strdup("src/b.c\nsrc/d.c");
    char* only_files = rolling_summary_render(&summary);
    TEST_ASSERT_EQUAL_STRING("Files modified: src/b.c, src/d.c\n", only_files);
    free(only_files);

    summary.summary_text = strdup("Built the parser.");
    summary.files_read = strdup("src/a.c");
    char* full = rolling_summary_render(&summary);
    TEST_ASSERT_EQUAL_STRING("Built the parser.\nFiles read: src/a.c\nFiles modified: src/b.c, src/d.c\n", full);
    free(full);
    rolling_summary_cleanup(&summary);
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_rolling_summary_init);
    RUN_TEST(test_rolling_summary_init_null);
    RUN_TEST(test_rolling_summary_cleanup);
    RUN_TEST(test_rolling_summary_cleanup_null);
    RUN_TEST(test_rolling_summary_cleanup_already_null);
    RUN_TEST(test_session_data_init_includes_rolling_summary);
    RUN_TEST(test_session_data_cleanup_cleans_rolling_summary);
    RUN_TEST(test_generate_rolling_summary_null_params);
    RUN_TEST(test_generate_rolling_summary_invalid_url_fails_gracefully);
    RUN_TEST(test_rolling_summary_struct_in_session_data);

    RUN_TEST(test_track_files_from_tool_calls);
    RUN_TEST(test_track_files_merges_with_previous_list);
    RUN_TEST(test_render_includes_summary_and_files);
    return UNITY_END();
}
