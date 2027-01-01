#include "../../test/unity/unity.h"
#include "agent/session.h"
#include "agent/context_enhancement.h"
#include "agent/prompt_mode.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

static AgentSession g_session;

void setUp(void) {
    memset(&g_session, 0, sizeof(g_session));
    g_session.session_data.config.system_prompt = strdup("Base prompt.");
    g_session.current_mode = PROMPT_MODE_DEFAULT;
    g_session.mode_name = "repl";
    todo_list_init(&g_session.todo_list);
}

void tearDown(void) {
    free(g_session.session_data.config.system_prompt);
    todo_list_destroy(&g_session.todo_list);
}

/* Same absolute format the implementation renders. */
static void format_abs(time_t t, char* buf, size_t n) {
    struct tm tmv;
    localtime_r(&t, &tmv);
    strftime(buf, n, "%Y-%m-%d %H:%M:%S", &tmv);
}

void test_session_times_section_present(void) {
    time_t now = time(NULL);
    g_session.harness_start_time = now - 240;           /* 4 minutes ago */
    g_session.previous_session_end = now - 240 - 4200;  /* 1h10m before the start */

    EnhancedPromptParts parts;
    TEST_ASSERT_EQUAL_INT(0, build_enhanced_prompt_parts(&g_session, NULL, &parts));
    TEST_ASSERT_NOT_NULL(parts.dynamic_context);
    TEST_ASSERT_NOT_NULL(strstr(parts.dynamic_context, "# Session Times"));

    char expect[64];
    format_abs(g_session.harness_start_time, expect, sizeof(expect));
    TEST_ASSERT_NOT_NULL(strstr(parts.dynamic_context, expect));
    format_abs(g_session.previous_session_end, expect, sizeof(expect));
    TEST_ASSERT_NOT_NULL(strstr(parts.dynamic_context, expect));
    TEST_ASSERT_NOT_NULL(strstr(parts.dynamic_context, "4 minutes"));
    TEST_ASSERT_NOT_NULL(strstr(parts.dynamic_context, "1 hour 10 minutes"));
    free_enhanced_prompt_parts(&parts);
}

void test_session_times_no_previous_session(void) {
    g_session.harness_start_time = time(NULL);
    g_session.previous_session_end = 0;

    EnhancedPromptParts parts;
    TEST_ASSERT_EQUAL_INT(0, build_enhanced_prompt_parts(&g_session, NULL, &parts));
    TEST_ASSERT_NOT_NULL(parts.dynamic_context);
    TEST_ASSERT_NOT_NULL(strstr(parts.dynamic_context, "# Session Times"));
    TEST_ASSERT_NOT_NULL(strstr(parts.dynamic_context, "No earlier conversation"));
    free_enhanced_prompt_parts(&parts);
}

void test_session_times_absent_when_not_started(void) {
    /* Zero-initialized session (unit-test default): no start captured, no section. */
    EnhancedPromptParts parts;
    TEST_ASSERT_EQUAL_INT(0, build_enhanced_prompt_parts(&g_session, NULL, &parts));
    if (parts.dynamic_context != NULL) {
        TEST_ASSERT_NULL(strstr(parts.dynamic_context, "# Session Times"));
    }
    free_enhanced_prompt_parts(&parts);
}

void test_session_times_absent_for_subagent(void) {
    /* Subagent workers see their live parent session as "previous", so the
     * restart line would be wrong there; it must not be rendered. */
    g_session.mode_name = "subagent";
    g_session.harness_start_time = time(NULL);
    g_session.previous_session_end = time(NULL) - 100;

    EnhancedPromptParts parts;
    TEST_ASSERT_EQUAL_INT(0, build_enhanced_prompt_parts(&g_session, NULL, &parts));
    if (parts.dynamic_context != NULL) {
        TEST_ASSERT_NULL(strstr(parts.dynamic_context, "# Session Times"));
    }
    free_enhanced_prompt_parts(&parts);
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_session_times_section_present);
    RUN_TEST(test_session_times_no_previous_session);
    RUN_TEST(test_session_times_absent_when_not_started);
    RUN_TEST(test_session_times_absent_for_subagent);

    return UNITY_END();
}
