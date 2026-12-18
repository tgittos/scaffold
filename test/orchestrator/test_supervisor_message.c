#include "unity.h"
#include "orchestrator/supervisor.h"
#include "db/goal_store.h"
#include "db/action_store.h"
#include "services/services.h"
#include "agent/session.h"
#include "util/app_home.h"
#include "../test_fs_utils.h"
#include <stdlib.h>
#include <string.h>

static const char *TEST_DB = "/tmp/test_supervisor_message.db";
static goal_store_t *gs = NULL;
static action_store_t *as = NULL;
static Services *svc = NULL;
static AgentSession session;

void setUp(void) {
    app_home_init(NULL);
    unlink_sqlite_db(TEST_DB);
    gs = goal_store_create(TEST_DB);
    as = action_store_create(TEST_DB);
    svc = services_create_empty();
    svc->goal_store = gs;
    svc->action_store = as;

    memset(&session, 0, sizeof(session));
    session.services = svc;
}

void tearDown(void) {
    if (svc) {
        services_destroy(svc);
        svc = NULL;
        gs = NULL;
        as = NULL;
    }
    unlink_sqlite_db(TEST_DB);
    app_home_cleanup();
}

static void create_test_goal(char *out_id) {
    goal_store_insert(gs, "Ship the widget", "Build and ship the widget feature",
                      "{\"shipped\":true,\"tested\":true}", "test-q", out_id);
}

/* The supervisor message must name the goal, state the acceptance criteria
 * and the current world state, and must not contain any trace of the old
 * PLANNER/EXECUTOR split or a numbered step list. */
void test_message_contains_goal_name_and_state(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char *msg = build_supervisor_message(&session, goal_id);
    TEST_ASSERT_NOT_NULL(msg);

    TEST_ASSERT_NOT_NULL(strstr(msg, "Ship the widget"));
    TEST_ASSERT_NOT_NULL(strstr(msg, goal_id));
    TEST_ASSERT_NOT_NULL(strstr(msg, "shipped"));
    TEST_ASSERT_NOT_NULL(strstr(msg, "Goal state (acceptance criteria):"));
    TEST_ASSERT_NOT_NULL(strstr(msg, "Current world state:"));

    TEST_ASSERT_NULL(strstr(msg, "PLANNER"));
    TEST_ASSERT_NULL(strstr(msg, "EXECUTOR"));
    TEST_ASSERT_NULL(strstr(msg, "1. "));

    free(msg);
}

void test_message_includes_plan_document_when_present(void) {
    char goal_id[40];
    create_test_goal(goal_id);
    goal_store_update_plan_document(gs, goal_id, "Research notes: use library X.");

    char *msg = build_supervisor_message(&session, goal_id);
    TEST_ASSERT_NOT_NULL(msg);
    TEST_ASSERT_NOT_NULL(strstr(msg, "Plan document:"));
    TEST_ASSERT_NOT_NULL(strstr(msg, "use library X"));
    free(msg);
}

void test_message_omits_plan_document_when_absent(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char *msg = build_supervisor_message(&session, goal_id);
    TEST_ASSERT_NOT_NULL(msg);
    TEST_ASSERT_NULL(strstr(msg, "Plan document:"));
    free(msg);
}

void test_message_reports_action_counts(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char action_id[40];
    action_store_insert(as, goal_id, NULL, "Step 1", "[]", "[]", false, NULL, action_id);

    char *msg = build_supervisor_message(&session, goal_id);
    TEST_ASSERT_NOT_NULL(msg);
    TEST_ASSERT_NOT_NULL(strstr(msg, "1 pending"));
    free(msg);
}

void test_message_unknown_goal_returns_null(void) {
    char *msg = build_supervisor_message(&session, "nonexistent-goal-id");
    TEST_ASSERT_NULL(msg);
}

static void create_checked_goal(char *out_id) {
    goal_store_insert(gs, "Checked goal", "Has checks",
                      "{\"docs\":true,\"tests_pass\":{\"check\":\"make test\"},"
                      "\"lint\":{\"check\":\"make lint\"}}", "test-q", out_id);
}

void test_message_describes_checked_assertions(void) {
    char goal_id[40];
    create_checked_goal(goal_id);
    GoalCheckRun failing = { .goal_id = goal_id, .key = "lint", .command = "make lint",
                             .exit_status = 2, .started_at = 10, .finished_at = 11,
                             .tree_dirty = -1, .output_tail = "src/x.c:3: unused variable" };
    TEST_ASSERT_EQUAL(0, goal_store_record_check(gs, &failing));

    char *msg = build_supervisor_message(&session, goal_id);
    TEST_ASSERT_NOT_NULL(msg);
    TEST_ASSERT_NOT_NULL(strstr(msg, "Checked assertions: tests_pass, lint."));
    TEST_ASSERT_NOT_NULL(strstr(msg, "update_world_state cannot set them"));
    TEST_ASSERT_NOT_NULL(strstr(msg, "only when a check_complete call runs every check"));
    TEST_ASSERT_NOT_NULL(strstr(msg, "src/x.c:3: unused variable"));
    TEST_ASSERT_NULL(strstr(msg, "every acceptance-criteria assertion holds in the world state"));
    free(msg);
}

void test_message_without_checks_keeps_world_state_rule(void) {
    char goal_id[40];
    create_test_goal(goal_id);
    char *msg = build_supervisor_message(&session, goal_id);
    TEST_ASSERT_NOT_NULL(strstr(msg, "every acceptance-criteria assertion holds in the world state"));
    TEST_ASSERT_NULL(strstr(msg, "Checked assertions"));
    free(msg);
}

void test_goal_with_checks_completes_only_by_status(void) {
    char goal_id[40];
    create_checked_goal(goal_id);
    GoalCheckRun pass_a = { .goal_id = goal_id, .key = "tests_pass", .command = "make test",
                            .exit_status = 0, .started_at = 10, .finished_at = 11,
                            .tree_dirty = -1, .output_tail = "" };
    GoalCheckRun pass_b = pass_a;
    pass_b.key = "lint";
    TEST_ASSERT_EQUAL(0, goal_store_record_check(gs, &pass_a));
    TEST_ASSERT_EQUAL(0, goal_store_record_check(gs, &pass_b));
    TEST_ASSERT_EQUAL(0, goal_store_update_world_state(gs, goal_id, "{\"docs\":true}"));

    TEST_ASSERT_FALSE(supervisor_goal_is_complete(&session, goal_id));

    TEST_ASSERT_EQUAL(0, goal_store_update_status(gs, goal_id, GOAL_STATUS_COMPLETED));
    TEST_ASSERT_TRUE(supervisor_goal_is_complete(&session, goal_id));
}

void test_goal_without_checks_completes_from_world_state(void) {
    char goal_id[40];
    create_test_goal(goal_id);
    TEST_ASSERT_FALSE(supervisor_goal_is_complete(&session, goal_id));
    TEST_ASSERT_EQUAL(0, goal_store_update_world_state(gs, goal_id,
                                                       "{\"shipped\":true,\"tested\":true}"));
    TEST_ASSERT_TRUE(supervisor_goal_is_complete(&session, goal_id));
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_message_contains_goal_name_and_state);
    RUN_TEST(test_message_includes_plan_document_when_present);
    RUN_TEST(test_message_omits_plan_document_when_absent);
    RUN_TEST(test_message_reports_action_counts);
    RUN_TEST(test_message_unknown_goal_returns_null);
    RUN_TEST(test_message_describes_checked_assertions);
    RUN_TEST(test_message_without_checks_keeps_world_state_rule);
    RUN_TEST(test_goal_with_checks_completes_only_by_status);
    RUN_TEST(test_goal_without_checks_completes_from_world_state);
    return UNITY_END();
}
