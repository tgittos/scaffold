#include "unity.h"
#include "orchestrator/goap_state.h"
#include <cJSON.h>

void setUp(void) {}
void tearDown(void) {}

void test_preconditions_met_null(void) {
    TEST_ASSERT_TRUE(goap_preconditions_met(NULL, "{}"));
}

void test_preconditions_met_empty_array(void) {
    TEST_ASSERT_TRUE(goap_preconditions_met("[]", "{}"));
}

void test_preconditions_met_satisfied(void) {
    TEST_ASSERT_TRUE(goap_preconditions_met(
        "[\"a\",\"b\"]",
        "{\"a\":true,\"b\":true,\"c\":false}"));
}

void test_preconditions_met_unsatisfied(void) {
    TEST_ASSERT_FALSE(goap_preconditions_met(
        "[\"a\",\"b\"]",
        "{\"a\":true,\"b\":false}"));
}

void test_preconditions_met_missing_key(void) {
    TEST_ASSERT_FALSE(goap_preconditions_met(
        "[\"a\",\"b\"]",
        "{\"a\":true}"));
}

void test_preconditions_met_null_world_state(void) {
    TEST_ASSERT_FALSE(goap_preconditions_met("[\"a\"]", NULL));
}

void test_preconditions_met_malformed_json(void) {
    TEST_ASSERT_TRUE(goap_preconditions_met("{not valid}", "{}"));
}

void test_preconditions_met_empty_world_state(void) {
    TEST_ASSERT_FALSE(goap_preconditions_met("[\"a\"]", "{}"));
}

void test_check_progress_null_goal_state(void) {
    GoapProgress p = goap_check_progress(NULL, "{\"a\":true}", NULL);
    TEST_ASSERT_FALSE(p.complete);
    TEST_ASSERT_EQUAL(0, p.satisfied);
    TEST_ASSERT_EQUAL(0, p.total);
}

void test_check_progress_empty_goal_state(void) {
    GoapProgress p = goap_check_progress("{}", "{}", NULL);
    TEST_ASSERT_FALSE(p.complete);
    TEST_ASSERT_EQUAL(0, p.total);
}

void test_check_progress_all_satisfied(void) {
    GoapProgress p = goap_check_progress(
        "{\"a\":true,\"b\":true}",
        "{\"a\":true,\"b\":true,\"c\":true}", NULL);
    TEST_ASSERT_TRUE(p.complete);
    TEST_ASSERT_EQUAL(2, p.satisfied);
    TEST_ASSERT_EQUAL(2, p.total);
}

void test_check_progress_partial(void) {
    GoapProgress p = goap_check_progress(
        "{\"a\":true,\"b\":true,\"c\":true}",
        "{\"a\":true,\"b\":false}", NULL);
    TEST_ASSERT_FALSE(p.complete);
    TEST_ASSERT_EQUAL(1, p.satisfied);
    TEST_ASSERT_EQUAL(3, p.total);
}

void test_check_progress_null_world_state(void) {
    GoapProgress p = goap_check_progress("{\"a\":true}", NULL, NULL);
    TEST_ASSERT_FALSE(p.complete);
    TEST_ASSERT_EQUAL(0, p.satisfied);
    TEST_ASSERT_EQUAL(1, p.total);
}

void test_check_progress_malformed_goal_state(void) {
    GoapProgress p = goap_check_progress("not json", "{\"a\":true}", NULL);
    TEST_ASSERT_FALSE(p.complete);
    TEST_ASSERT_EQUAL(0, p.total);
}

void test_check_progress_single_assertion(void) {
    GoapProgress p = goap_check_progress("{\"done\":true}", "{\"done\":true}", NULL);
    TEST_ASSERT_TRUE(p.complete);
    TEST_ASSERT_EQUAL(1, p.satisfied);
    TEST_ASSERT_EQUAL(1, p.total);
}

void test_check_progress_checked_key_ignores_world_state(void) {
    GoapProgress p = goap_check_progress(
        "{\"tests_pass\":{\"check\":\"true\"}}",
        "{\"tests_pass\":true}",
        "{\"tests_pass\":{\"passed\":false}}");
    TEST_ASSERT_FALSE(p.complete);
    TEST_ASSERT_EQUAL(0, p.satisfied);
    TEST_ASSERT_EQUAL(1, p.total);
}

void test_check_progress_checked_key_without_ledger_is_unsatisfied(void) {
    GoapProgress p = goap_check_progress(
        "{\"tests_pass\":{\"check\":\"true\"}}",
        "{\"tests_pass\":true}", NULL);
    TEST_ASSERT_EQUAL(0, p.satisfied);
}

void test_check_progress_mixes_checked_and_unchecked(void) {
    GoapProgress p = goap_check_progress(
        "{\"a\":true,\"tests_pass\":{\"check\":\"true\"}}",
        "{\"a\":true}",
        "{\"tests_pass\":{\"passed\":true}}");
    TEST_ASSERT_TRUE(p.complete);
    TEST_ASSERT_EQUAL(2, p.satisfied);
}

void test_check_progress_is_case_sensitive(void) {
    GoapProgress p = goap_check_progress(
        "{\"tests_pass\":true}", "{\"TESTS_PASS\":true}", NULL);
    TEST_ASSERT_EQUAL(0, p.satisfied);

    p = goap_check_progress(
        "{\"tests_pass\":{\"check\":\"true\"}}", "{}",
        "{\"TESTS_PASS\":{\"passed\":true}}");
    TEST_ASSERT_EQUAL(0, p.satisfied);
}

void test_check_progress_non_check_values_are_unchecked(void) {
    GoapProgress p = goap_check_progress(
        "{\"a\":false,\"b\":\"text\"}", "{\"a\":true,\"b\":true}", NULL);
    TEST_ASSERT_TRUE(p.complete);
    TEST_ASSERT_EQUAL(2, p.satisfied);
}

void test_preconditions_met_is_case_sensitive(void) {
    TEST_ASSERT_FALSE(goap_preconditions_met("[\"a\"]", "{\"A\":true}"));
}

void test_key_check_returns_command(void) {
    cJSON *gs = cJSON_Parse("{\"a\":true,\"t\":{\"check\":\"make test\"}}");
    TEST_ASSERT_EQUAL_STRING("make test", goap_key_check(gs, "t"));
    TEST_ASSERT_NULL(goap_key_check(gs, "a"));
    TEST_ASSERT_NULL(goap_key_check(gs, "T"));
    TEST_ASSERT_NULL(goap_key_check(gs, "missing"));
    TEST_ASSERT_NULL(goap_key_check(NULL, "t"));
    cJSON_Delete(gs);
}

void test_goal_has_checks(void) {
    TEST_ASSERT_TRUE(goap_goal_has_checks("{\"a\":true,\"t\":{\"check\":\"x\"}}"));
    TEST_ASSERT_FALSE(goap_goal_has_checks("{\"a\":true}"));
    TEST_ASSERT_FALSE(goap_goal_has_checks(NULL));
    TEST_ASSERT_FALSE(goap_goal_has_checks("not json"));
}

static void assert_invalid(const char *json) {
    cJSON *gs = cJSON_Parse(json);
    TEST_ASSERT_NOT_NULL_MESSAGE(goap_validate_goal_state(gs), json);
    cJSON_Delete(gs);
}

void test_validate_goal_state_accepts_both_forms(void) {
    cJSON *gs = cJSON_Parse("{\"a\":true,\"t\":{\"check\":\"make test\"}}");
    TEST_ASSERT_NULL(goap_validate_goal_state(gs));
    cJSON_Delete(gs);
}

void test_validate_goal_state_rejects_malformed(void) {
    TEST_ASSERT_NOT_NULL(goap_validate_goal_state(NULL));
    assert_invalid("[true]");
    assert_invalid("{\"a\":false}");
    assert_invalid("{\"a\":\"text\"}");
    assert_invalid("{\"a\":1}");
    assert_invalid("{\"a\":{}}");
    assert_invalid("{\"a\":{\"check\":\"\"}}");
    assert_invalid("{\"a\":{\"check\":3}}");
    assert_invalid("{\"a\":{\"check\":\"x\",\"extra\":1}}");
    assert_invalid("{\"a\":true,\"a\":true}");
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_check_progress_checked_key_ignores_world_state);
    RUN_TEST(test_check_progress_checked_key_without_ledger_is_unsatisfied);
    RUN_TEST(test_check_progress_mixes_checked_and_unchecked);
    RUN_TEST(test_check_progress_is_case_sensitive);
    RUN_TEST(test_check_progress_non_check_values_are_unchecked);
    RUN_TEST(test_preconditions_met_is_case_sensitive);
    RUN_TEST(test_key_check_returns_command);
    RUN_TEST(test_goal_has_checks);
    RUN_TEST(test_validate_goal_state_accepts_both_forms);
    RUN_TEST(test_validate_goal_state_rejects_malformed);

    RUN_TEST(test_preconditions_met_null);
    RUN_TEST(test_preconditions_met_empty_array);
    RUN_TEST(test_preconditions_met_satisfied);
    RUN_TEST(test_preconditions_met_unsatisfied);
    RUN_TEST(test_preconditions_met_missing_key);
    RUN_TEST(test_preconditions_met_null_world_state);
    RUN_TEST(test_preconditions_met_malformed_json);
    RUN_TEST(test_preconditions_met_empty_world_state);
    RUN_TEST(test_check_progress_null_goal_state);
    RUN_TEST(test_check_progress_empty_goal_state);
    RUN_TEST(test_check_progress_all_satisfied);
    RUN_TEST(test_check_progress_partial);
    RUN_TEST(test_check_progress_null_world_state);
    RUN_TEST(test_check_progress_malformed_goal_state);
    RUN_TEST(test_check_progress_single_assertion);

    return UNITY_END();
}
