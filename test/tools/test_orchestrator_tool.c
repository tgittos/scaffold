#include "unity.h"
#include "tools/orchestrator_tool.h"
#include "tools/goap_tools.h"
#include "db/goal_store.h"
#include "db/action_store.h"
#include "services/services.h"
#include "util/app_home.h"
#include "util/common_utils.h"
#include <cJSON.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <limits.h>
#include <sys/stat.h>
#include "../test_fs_utils.h"

static const char *TEST_DB = "/tmp/test_orchestrator_tool.db";
static Services *svc = NULL;
static goal_store_t *gs = NULL;
static action_store_t *as = NULL;

void setUp(void) {
    app_home_init(NULL);
    unlink_sqlite_db(TEST_DB);
    gs = goal_store_create(TEST_DB);
    as = action_store_create(TEST_DB);
    svc = services_create_empty();
    svc->goal_store = gs;
    svc->action_store = as;
    orchestrator_tool_set_services(svc);
    goap_tools_set_services(svc);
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

/* Helpers */

static ToolCall make_tc(const char *id, const char *name, const char *args) {
    ToolCall tc;
    tc.id = strdup(id);
    tc.name = strdup(name);
    tc.arguments = args ? strdup(args) : strdup("{}");
    return tc;
}

static void free_tc(ToolCall *tc) {
    free(tc->id);
    free(tc->name);
    free(tc->arguments);
}

static void free_tr(ToolResult *tr) {
    free(tr->tool_call_id);
    free(tr->result);
}

static cJSON *parse_result(ToolResult *tr) {
    return cJSON_Parse(tr->result);
}

static void create_test_goal(char *out_id) {
    goal_store_insert(gs, "Test goal", "Build something",
                      "{\"done\":true,\"tested\":true}", "test-q", out_id);
}

/* ========================================================================
 * execute_plan
 *
 * Removed: orchestrator(execute_plan) no longer exists. Calling it through
 * the dispatch table returns an unknown-operation error.
 * ======================================================================== */

void test_execute_plan_unknown_operation(void) {
    ToolCall tc = make_tc("1", "orchestrator",
        "{\"operation\":\"execute_plan\",\"plan_text\":\"Build a Twitter clone\"}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_orchestrator_dispatch(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(resp);
    const char *err = cJSON_GetStringValue(cJSON_GetObjectItem(resp, "error"));
    TEST_ASSERT_NOT_NULL(err);

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * list_goals
 * ======================================================================== */

void test_list_goals_empty(void) {
    ToolCall tc = make_tc("3", "list_goals", "{}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_list_goals(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL(0, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "count")));
    cJSON *goals = cJSON_GetObjectItem(resp, "goals");
    TEST_ASSERT_EQUAL(0, cJSON_GetArraySize(goals));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_list_goals_with_data(void) {
    char id1[40], id2[40];
    goal_store_insert(gs, "Goal A", "First goal",
                      "{\"a\":true}", "q1", id1);
    goal_store_insert(gs, "Goal B", "Second goal",
                      "{\"b\":true,\"c\":true}", "q2", id2);
    goal_store_update_world_state(gs, id2, "{\"b\":true}");

    ToolCall tc = make_tc("4", "list_goals", "{}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_list_goals(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL(2, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "count")));

    cJSON *goals = cJSON_GetObjectItem(resp, "goals");
    cJSON *g1 = cJSON_GetArrayItem(goals, 0);
    TEST_ASSERT_EQUAL_STRING("Goal A",
        cJSON_GetStringValue(cJSON_GetObjectItem(g1, "name")));
    TEST_ASSERT_EQUAL_STRING("0/1",
        cJSON_GetStringValue(cJSON_GetObjectItem(g1, "progress")));

    cJSON *g2 = cJSON_GetArrayItem(goals, 1);
    TEST_ASSERT_EQUAL_STRING("Goal B",
        cJSON_GetStringValue(cJSON_GetObjectItem(g2, "name")));
    TEST_ASSERT_EQUAL_STRING("1/2",
        cJSON_GetStringValue(cJSON_GetObjectItem(g2, "progress")));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

static void make_git_repo(const char *path) {
    mkdir(path, 0755);
    char git_dir[PATH_MAX];
    int n = snprintf(git_dir, sizeof(git_dir) - 1, "%s", path);
    if (n > 0 && n < (int)(sizeof(git_dir) - 6)) {
        memcpy(git_dir + n, "/.git", 6);
        mkdir(git_dir, 0755);
    }
}

/* list_goals is project-scoped: a goal created in project A must not be
 * visible from project B (the orchestrator tool must not leak other
 * projects' goal state to the LLM). */
void test_list_goals_scoped_to_project(void) {
    char saved_cwd[PATH_MAX];
    TEST_ASSERT_NOT_NULL(getcwd(saved_cwd, sizeof(saved_cwd)));

    char base[] = "/tmp/test_orch_scope_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(base));

    char proj_a[PATH_MAX], proj_b[PATH_MAX];
    int base_len = (int)strlen(base);
    memcpy(proj_a, base, (size_t)base_len);
    memcpy(proj_a + base_len, "/projA", 7);
    memcpy(proj_b, base, (size_t)base_len);
    memcpy(proj_b + base_len, "/projB", 7);
    make_git_repo(proj_a);
    make_git_repo(proj_b);

    /* Create a goal while project A is the working directory. */
    TEST_ASSERT_EQUAL_INT(0, chdir(proj_a));
    char id[40];
    TEST_ASSERT_EQUAL_INT(0, goal_store_insert(gs, "ProjAGoal", "only project A",
                                               "{\"done\": true}", "a_queue", id));

    ToolCall tc = make_tc("scope1", "list_goals", "{}");
    ToolResult tr = {0};
    TEST_ASSERT_EQUAL(0, execute_list_goals(&tc, &tr));
    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL(1, (int)cJSON_GetNumberValue(cJSON_GetObjectItem(resp, "count")));
    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);

    /* Project B must not see project A's goal. */
    TEST_ASSERT_EQUAL_INT(0, chdir(proj_b));
    tc = make_tc("scope2", "list_goals", "{}");
    memset(&tr, 0, sizeof(tr));
    TEST_ASSERT_EQUAL(0, execute_list_goals(&tc, &tr));
    resp = parse_result(&tr);
    TEST_ASSERT_EQUAL(0, (int)cJSON_GetNumberValue(cJSON_GetObjectItem(resp, "count")));
    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);

    TEST_ASSERT_EQUAL_INT(0, chdir(saved_cwd));
}

/* ========================================================================
 * goal_status
 * ======================================================================== */

void test_goal_status(void) {
    char goal_id[40];
    create_test_goal(goal_id);
    goal_store_update_world_state(gs, goal_id, "{\"done\":true}");
    goal_store_update_summary(gs, goal_id, "In progress");

    /* Create some actions */
    char a1[40], a2[40], a3[40];
    action_store_insert(as, goal_id, NULL, "Phase 1",
                        "[]", "[\"phase1\"]", true, NULL, a1);
    action_store_insert(as, goal_id, a1, "Subtask A",
                        "[]", "[\"done\"]", false, "implementation", a2);
    action_store_insert(as, goal_id, NULL, "Phase 2",
                        "[\"phase1\"]", "[\"tested\"]", true, NULL, a3);
    action_store_update_status(as, a2, ACTION_STATUS_COMPLETED, "Built it");

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("5", "goal_status", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goal_status(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(resp);
    TEST_ASSERT_EQUAL_STRING("Test goal",
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "name")));
    TEST_ASSERT_EQUAL_STRING("In progress",
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "summary")));
    TEST_ASSERT_EQUAL(1, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "assertions_satisfied")));
    TEST_ASSERT_EQUAL(2, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "assertions_total")));

    /* Check action counts */
    cJSON *counts = cJSON_GetObjectItem(resp, "action_counts");
    TEST_ASSERT_NOT_NULL(counts);
    TEST_ASSERT_EQUAL(2, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(counts, "pending")));
    TEST_ASSERT_EQUAL(1, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(counts, "completed")));

    /* Check action tree — should have 2 top-level actions */
    cJSON *tree = cJSON_GetObjectItem(resp, "action_tree");
    TEST_ASSERT_NOT_NULL(tree);
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(tree));

    /* First top-level action should be compound with children */
    cJSON *phase1 = cJSON_GetArrayItem(tree, 0);
    TEST_ASSERT_EQUAL_STRING("Phase 1",
        cJSON_GetStringValue(cJSON_GetObjectItem(phase1, "description")));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(phase1, "is_compound")));
    cJSON *children = cJSON_GetObjectItem(phase1, "children");
    TEST_ASSERT_NOT_NULL(children);
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(children));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_goal_status_not_found(void) {
    ToolCall tc = make_tc("6", "goal_status",
        "{\"goal_id\":\"nonexistent\"}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goal_status(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);

    free_tc(&tc);
    free_tr(&tr);
}

static const char *CHECKED_GOAL_STATE =
    "{\"done\":true,\"tested\":{\"check\":\"make test\"},"
    "\"linted\":{\"check\":\"make lint\"}}";

void test_goal_status_includes_check_results(void) {
    char goal_id[40];
    TEST_ASSERT_EQUAL_INT(0, goal_store_insert(gs, "Checked goal", "Build it",
        CHECKED_GOAL_STATE, "test-q", goal_id));
    goal_store_update_world_state(gs, goal_id, "{\"done\":true}");
    GoalCheckRun run = {
        .goal_id = goal_id, .key = "tested", .command = "make test",
        .exit_status = 2, .started_at = 100, .finished_at = 101,
        .commit_sha = NULL, .tree_dirty = -1, .output_tail = "1 failed",
    };
    TEST_ASSERT_EQUAL_INT(0, goal_store_record_check(gs, &run));

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("gs_chk", "goal_status", args);
    ToolResult tr = {0};
    TEST_ASSERT_EQUAL(0, execute_goal_status(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(resp);
    TEST_ASSERT_EQUAL(1, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "assertions_satisfied")));
    TEST_ASSERT_EQUAL(3, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "assertions_total")));

    cJSON *checks = cJSON_GetObjectItem(resp, "checks");
    TEST_ASSERT_NOT_NULL(checks);
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(checks));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(checks, "done"));

    cJSON *tested = cJSON_GetObjectItem(checks, "tested");
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(tested, "passed")));
    TEST_ASSERT_EQUAL(2, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(tested, "exit_status")));
    TEST_ASSERT_EQUAL(101, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(tested, "finished_at")));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(tested, "output_tail"));

    cJSON *linted = cJSON_GetObjectItem(checks, "linted");
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(linted, "passed")));
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(linted, "run")));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_goal_state_unchanged_by_orchestrator_operations(void) {
    char goal_id[40];
    TEST_ASSERT_EQUAL_INT(0, goal_store_insert(gs, "Checked goal", "Build it",
        CHECKED_GOAL_STATE, "test-q", goal_id));

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    struct {
        const char *name;
        int (*execute)(const ToolCall *, ToolResult *);
        const char *args;
    } ops[] = {
        {"list_goals", execute_list_goals, "{}"},
        {"goal_status", execute_goal_status, args},
        {"start_goal", execute_start_goal, args},
        {"pause_goal", execute_pause_goal, args},
        {"cancel_goal", execute_cancel_goal, args},
    };
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        ToolCall tc = make_tc("op", ops[i].name, ops[i].args);
        ToolResult tr = {0};
        TEST_ASSERT_EQUAL(0, ops[i].execute(&tc, &tr));
        free_tc(&tc);
        free_tr(&tr);

        Goal *goal = goal_store_get(gs, goal_id);
        TEST_ASSERT_NOT_NULL(goal);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(CHECKED_GOAL_STATE, goal->goal_state,
                                         ops[i].name);
        goal_free(goal);
    }
}

/* ========================================================================
 * start_goal (validation only — supervisor spawn requires fork/exec)
 * ======================================================================== */

/* start_goal always activates the goal before spawning the supervisor —
 * there is no separate plan phase to skip. */
void test_start_goal_activates_goal(void) {
    char goal_id[40];
    create_test_goal(goal_id);
    /* Goal is in PLANNING status (default from goal_store_insert), no
     * actions yet — activation no longer depends on actions existing. */

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("sg_act", "start_goal", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_start_goal(&tc, &tr));

    Goal *goal = goal_store_get(gs, goal_id);
    TEST_ASSERT_NOT_NULL(goal);
    TEST_ASSERT_EQUAL(GOAL_STATUS_ACTIVE, goal->status);
    goal_free(goal);

    /* Tool must report success and status="active" */
    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(resp);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "success")));
    TEST_ASSERT_EQUAL_STRING("active",
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "status")));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_start_goal_wrong_status(void) {
    char goal_id[40];
    create_test_goal(goal_id);
    goal_store_update_status(gs, goal_id, GOAL_STATUS_ACTIVE);

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("7", "start_goal", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_start_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(strstr(
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "error")),
        "Cannot start"));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_start_goal_not_found(void) {
    ToolCall tc = make_tc("8", "start_goal",
        "{\"goal_id\":\"nonexistent\"}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_start_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);

    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * pause_goal
 * ======================================================================== */

void test_pause_goal_wrong_status(void) {
    char goal_id[40];
    create_test_goal(goal_id);
    /* Goal starts in PLANNING status, can't pause */

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("9", "pause_goal", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_pause_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(strstr(
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "error")),
        "Cannot pause"));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_pause_goal_not_found(void) {
    ToolCall tc = make_tc("10", "pause_goal",
        "{\"goal_id\":\"nonexistent\"}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_pause_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);

    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * cancel_goal
 * ======================================================================== */

void test_cancel_goal(void) {
    char goal_id[40];
    create_test_goal(goal_id);
    goal_store_update_status(gs, goal_id, GOAL_STATUS_ACTIVE);

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("11", "cancel_goal", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_cancel_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "success")));
    TEST_ASSERT_EQUAL_STRING("failed",
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "status")));

    /* Verify in store */
    Goal *goal = goal_store_get(gs, goal_id);
    TEST_ASSERT_EQUAL(GOAL_STATUS_FAILED, goal->status);
    goal_free(goal);

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_cancel_goal_already_completed(void) {
    char goal_id[40];
    create_test_goal(goal_id);
    goal_store_update_status(gs, goal_id, GOAL_STATUS_COMPLETED);

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("12", "cancel_goal", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_cancel_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(strstr(
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "error")),
        "terminal state"));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_cancel_goal_not_found(void) {
    ToolCall tc = make_tc("13", "cancel_goal",
        "{\"goal_id\":\"nonexistent\"}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_cancel_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);

    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * Runner
 * ======================================================================== */

int main(int argc, char **argv) {
    (void)argv;
    /* Spawned agents exec this test binary with agent flags; exit as a failed launch. */
    if (argc > 1) {
        return 127;
    }
    UNITY_BEGIN();

    /* execute_plan (removed op) */
    RUN_TEST(test_execute_plan_unknown_operation);

    /* list_goals */
    RUN_TEST(test_list_goals_empty);
    RUN_TEST(test_list_goals_with_data);
    RUN_TEST(test_list_goals_scoped_to_project);

    /* goal_status */
    RUN_TEST(test_goal_status);
    RUN_TEST(test_goal_status_not_found);
    RUN_TEST(test_goal_status_includes_check_results);

    /* start_goal */
    RUN_TEST(test_start_goal_activates_goal);
    RUN_TEST(test_start_goal_wrong_status);
    RUN_TEST(test_start_goal_not_found);

    /* pause_goal */
    RUN_TEST(test_pause_goal_wrong_status);
    RUN_TEST(test_pause_goal_not_found);

    /* cancel_goal */
    RUN_TEST(test_cancel_goal);
    RUN_TEST(test_cancel_goal_already_completed);
    RUN_TEST(test_cancel_goal_not_found);

    /* goal_state is immutable after insert */
    RUN_TEST(test_goal_state_unchanged_by_orchestrator_operations);

    return UNITY_END();
}
