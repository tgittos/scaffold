#include "unity.h"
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
#include "../test_fs_utils.h"
#include "orchestrator/check_runner.h"
#include "tools/tools_system.h"
#include <time.h>

static const char *TEST_DB = "/tmp/test_goap_tools.db";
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
    goap_tools_set_services(svc);
}

void tearDown(void) {
    /* services_destroy will free stores via NULL checks */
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
    tc.arguments = strdup(args);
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

/* Create a goal directly via store, return goal_id */
static void create_test_goal(char *out_id) {
    goal_store_insert(gs, "Test goal", "Build something",
                      "{\"done\":true,\"tested\":true}", "test-q", out_id);
}

/* ========================================================================
 * goap_create_goal
 * ======================================================================== */

void test_create_goal(void) {
    ToolCall tc = make_tc("1", "goap_create_goal",
        "{\"name\":\"Build app\","
        "\"description\":\"Build a web application\","
        "\"goal_state\":{\"app_functional\":true,\"tests_passing\":true}}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_create_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(resp);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "success")));
    TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(resp, "goal_id"));
    TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(resp, "queue_name"));
    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_create_goal_with_queue_name(void) {
    ToolCall tc = make_tc("2", "goap_create_goal",
        "{\"name\":\"G\",\"description\":\"D\","
        "\"goal_state\":{\"x\":true},\"queue_name\":\"my-queue\"}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_create_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL_STRING("my-queue",
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "queue_name")));
    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_create_goal_persistent(void) {
    ToolCall tc = make_tc("2p", "goap_create_goal",
        "{\"name\":\"Persist\",\"description\":\"A persistent goal\","
        "\"goal_state\":{\"done\":true},\"persistent\":true}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_create_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(resp);
    TEST_ASSERT_EQUAL_STRING("active",
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "status")));

    /* Verify in store */
    const char *gid = cJSON_GetStringValue(cJSON_GetObjectItem(resp, "goal_id"));
    Goal *goal = goal_store_get(gs, gid);
    TEST_ASSERT_NOT_NULL(goal);
    TEST_ASSERT_EQUAL(GOAL_STATUS_ACTIVE, goal->status);
    goal_free(goal);

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_create_goal_not_persistent(void) {
    ToolCall tc = make_tc("2q", "goap_create_goal",
        "{\"name\":\"Normal\",\"description\":\"A normal goal\","
        "\"goal_state\":{\"x\":true}}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_create_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL_STRING("planning",
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "status")));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_create_goal_missing_params(void) {
    ToolCall tc = make_tc("3", "goap_create_goal",
        "{\"name\":\"G\"}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_create_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);
    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * goap_get_goal
 * ======================================================================== */

void test_get_goal(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("4", "goap_get_goal", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_get_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL_STRING("Test goal",
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "name")));
    TEST_ASSERT_EQUAL_STRING("Build something",
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "description")));
    TEST_ASSERT_EQUAL_STRING("planning",
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "status")));

    cJSON *goal_state = cJSON_GetObjectItem(resp, "goal_state");
    TEST_ASSERT_NOT_NULL(goal_state);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(goal_state, "done")));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(goal_state, "tested")));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_get_goal_not_found(void) {
    ToolCall tc = make_tc("5", "goap_get_goal",
        "{\"goal_id\":\"nonexistent\"}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_get_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);
    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * goap_create_actions
 * ======================================================================== */

void test_create_actions(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char args[1024];
    snprintf(args, sizeof(args),
        "{\"goal_id\":\"%s\",\"actions\":["
        "{\"description\":\"Set up infra\",\"is_compound\":true,"
        "\"preconditions\":[],\"effects\":[\"infra_ready\"]},"
        "{\"description\":\"Build backend\",\"is_compound\":false,"
        "\"preconditions\":[\"infra_ready\"],\"effects\":[\"done\"],"
        "\"role\":\"implementation\"}"
        "]}", goal_id);

    ToolCall tc = make_tc("6", "goap_create_actions", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_create_actions(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL(2, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "created")));

    cJSON *ids = cJSON_GetObjectItem(resp, "action_ids");
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(ids));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_create_actions_all_fail(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    /* Actions missing required "description" field should all fail */
    char args[512];
    snprintf(args, sizeof(args),
        "{\"goal_id\":\"%s\",\"actions\":["
        "{\"effects\":[\"a\"],\"is_compound\":false,\"preconditions\":[]},"
        "{\"effects\":[\"b\"],\"is_compound\":false}"
        "]}", goal_id);

    ToolCall tc = make_tc("6b", "goap_create_actions", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_create_actions(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_FALSE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "success")));
    TEST_ASSERT_EQUAL(0, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "created")));
    TEST_ASSERT_EQUAL(2, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "failed")));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_create_actions_optional_effects(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    /* Actions without effects or preconditions should succeed with defaults */
    char args[512];
    snprintf(args, sizeof(args),
        "{\"goal_id\":\"%s\",\"actions\":["
        "{\"description\":\"Minimal action\"},"
        "{\"description\":\"With preconditions only\",\"preconditions\":[\"x\"]}"
        "]}", goal_id);

    ToolCall tc = make_tc("6c", "goap_create_actions", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_create_actions(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "success")));
    TEST_ASSERT_EQUAL(2, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "created")));

    /* Verify the first action was stored with default empty effects */
    cJSON *ids = cJSON_GetObjectItem(resp, "action_ids");
    const char *first_id = cJSON_GetStringValue(cJSON_GetArrayItem(ids, 0));
    Action *a = action_store_get(as, first_id);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_EQUAL_STRING("[]", a->effects);
    TEST_ASSERT_EQUAL_STRING("[]", a->preconditions);
    action_free(a);

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_create_actions_with_parent(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    /* Create parent compound action */
    char parent_id[40];
    action_store_insert(as, goal_id, NULL, "Phase 1",
                        "[]", "[\"phase1_done\"]", true, NULL, parent_id);

    /* Create children via tool */
    char args[1024];
    snprintf(args, sizeof(args),
        "{\"goal_id\":\"%s\",\"actions\":["
        "{\"description\":\"Child 1\",\"is_compound\":false,"
        "\"preconditions\":[],\"effects\":[\"c1\"],"
        "\"parent_action_id\":\"%s\"},"
        "{\"description\":\"Child 2\",\"is_compound\":false,"
        "\"preconditions\":[\"c1\"],\"effects\":[\"phase1_done\"],"
        "\"parent_action_id\":\"%s\"}"
        "]}", goal_id, parent_id, parent_id);

    ToolCall tc = make_tc("7", "goap_create_actions", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_create_actions(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL(2, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "created")));

    /* Verify children are linked via list_children */
    size_t child_count = 0;
    Action **children = action_store_list_children(as, parent_id, &child_count);
    TEST_ASSERT_EQUAL(2, (int)child_count);
    action_free_list(children, child_count);

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

/* A batch that includes a description already in the store must insert 0 for
 * that action and return a "duplicates" array naming the offenders. */
void test_create_actions_rejects_duplicate_description(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    /* Pre-insert an action */
    char existing_id[40];
    action_store_insert(as, goal_id, NULL, "Set up infra",
                        "[]", "[]", false, NULL, existing_id);

    /* Batch: one duplicate, one new */
    char args[1024];
    snprintf(args, sizeof(args),
        "{\"goal_id\":\"%s\",\"actions\":["
        "{\"description\":\"Set up infra\",\"is_compound\":false}"
        ",{\"description\":\"Build backend\",\"is_compound\":false}"
        "]}", goal_id);

    ToolCall tc = make_tc("dup1", "goap_create_actions", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_create_actions(&tc, &tr));

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(resp);

    /* 1 new action created, 1 duplicate skipped */
    TEST_ASSERT_EQUAL(1, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "created")));

    /* duplicates array must name the offending description */
    cJSON *dups = cJSON_GetObjectItem(resp, "duplicates");
    TEST_ASSERT_NOT_NULL(dups);
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(dups));
    TEST_ASSERT_EQUAL_STRING("Set up infra",
        cJSON_GetStringValue(cJSON_GetArrayItem(dups, 0)));

    /* Tool still reports a warning/error so the agent sees it */
    cJSON *warn = cJSON_GetObjectItem(resp, "warning");
    TEST_ASSERT_NOT_NULL(warn);
    /* Warning must include the count */
    TEST_ASSERT_NOT_NULL(strstr(cJSON_GetStringValue(warn), "1"));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

/* When every action in the batch is a duplicate the tool evaluates all of
 * them (no early break), reports created=0, and lists all duplicates. */
void test_create_actions_all_duplicates_no_early_break(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    /* Pre-insert two actions */
    char id1[40], id2[40];
    action_store_insert(as, goal_id, NULL, "Alpha", "[]", "[]", false, NULL, id1);
    action_store_insert(as, goal_id, NULL, "Beta",  "[]", "[]", false, NULL, id2);

    /* Batch: both are duplicates */
    char args[512];
    snprintf(args, sizeof(args),
        "{\"goal_id\":\"%s\",\"actions\":["
        "{\"description\":\"Alpha\",\"is_compound\":false}"
        ",{\"description\":\"Beta\",\"is_compound\":false}"
        "]}", goal_id);

    ToolCall tc = make_tc("dup_all", "goap_create_actions", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_create_actions(&tc, &tr));

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(resp);

    /* 0 new actions created, both duplicates reported */
    TEST_ASSERT_EQUAL(0, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "created")));

    cJSON *dups = cJSON_GetObjectItem(resp, "duplicates");
    TEST_ASSERT_NOT_NULL(dups);
    /* Both duplicates must be listed — not just the first (no early break) */
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(dups));

    /* Warning must report the count */
    cJSON *warn = cJSON_GetObjectItem(resp, "warning");
    TEST_ASSERT_NOT_NULL(warn);
    TEST_ASSERT_NOT_NULL(strstr(cJSON_GetStringValue(warn), "2"));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * goap_list_actions
 * ======================================================================== */

void test_list_actions(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char _id1[40], _id2[40];
    action_store_insert(as, goal_id, NULL, "Action 1",
                        "[]", "[\"a\"]", false, "implementation", _id1);
    action_store_insert(as, goal_id, NULL, "Action 2",
                        "[\"a\"]", "[\"b\"]", false, "testing", _id2);

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("8", "goap_list_actions", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_list_actions(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL(2, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "count")));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_list_actions_filter_status(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char id1[40], id2[40];
    action_store_insert(as, goal_id, NULL, "Pending",
                        "[]", "[\"a\"]", false, NULL, id1);
    action_store_insert(as, goal_id, NULL, "Completed",
                        "[]", "[\"b\"]", false, NULL, id2);
    action_store_update_status(as, id2, ACTION_STATUS_COMPLETED, "done");

    char args[256];
    snprintf(args, sizeof(args),
             "{\"goal_id\":\"%s\",\"status\":\"completed\"}", goal_id);
    ToolCall tc = make_tc("9", "goap_list_actions", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_list_actions(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL(1, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "count")));

    cJSON *actions = cJSON_GetObjectItem(resp, "actions");
    cJSON *first = cJSON_GetArrayItem(actions, 0);
    TEST_ASSERT_EQUAL_STRING("Completed",
        cJSON_GetStringValue(cJSON_GetObjectItem(first, "description")));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_list_actions_invalid_status(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char args[256];
    snprintf(args, sizeof(args),
             "{\"goal_id\":\"%s\",\"status\":\"in_progress\"}", goal_id);
    ToolCall tc = make_tc("9b", "goap_list_actions", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_list_actions(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);
    free_tc(&tc);
    free_tr(&tr);
}

void test_list_actions_by_parent(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char parent_id[40];
    action_store_insert(as, goal_id, NULL, "Parent",
                        "[]", "[\"x\"]", true, NULL, parent_id);
    char _ca[40], _cb[40], _cu[40];
    action_store_insert(as, goal_id, parent_id, "Child A",
                        "[]", "[\"a\"]", false, NULL, _ca);
    action_store_insert(as, goal_id, parent_id, "Child B",
                        "[]", "[\"b\"]", false, NULL, _cb);
    action_store_insert(as, goal_id, NULL, "Unrelated",
                        "[]", "[\"c\"]", false, NULL, _cu);

    char args[256];
    snprintf(args, sizeof(args),
             "{\"goal_id\":\"%s\",\"parent_action_id\":\"%s\"}",
             goal_id, parent_id);
    ToolCall tc = make_tc("10", "goap_list_actions", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_list_actions(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL(2, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "count")));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * goap_update_action
 * ======================================================================== */

void test_update_action(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char action_id[40];
    action_store_insert(as, goal_id, NULL, "Do work",
                        "[]", "[\"x\"]", false, NULL, action_id);

    char args[256];
    snprintf(args, sizeof(args),
             "{\"action_id\":\"%s\",\"status\":\"completed\","
             "\"result\":\"Built the thing\"}", action_id);
    ToolCall tc = make_tc("11", "goap_update_action", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_update_action(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    /* Verify in store */
    Action *a = action_store_get(as, action_id);
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_EQUAL(ACTION_STATUS_COMPLETED, a->status);
    TEST_ASSERT_EQUAL_STRING("Built the thing", a->result);
    action_free(a);

    free_tc(&tc);
    free_tr(&tr);
}

void test_update_action_missing_params(void) {
    ToolCall tc = make_tc("12", "goap_update_action",
        "{\"action_id\":\"abc\"}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_update_action(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);
    free_tc(&tc);
    free_tr(&tr);
}

void test_update_action_invalid_status(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char action_id[40];
    action_store_insert(as, goal_id, NULL, "Work",
                        "[]", "[\"x\"]", false, NULL, action_id);

    char args[256];
    snprintf(args, sizeof(args),
             "{\"action_id\":\"%s\",\"status\":\"in_progress\"}", action_id);
    ToolCall tc = make_tc("12b", "goap_update_action", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_update_action(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(strstr(
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "error")),
        "Invalid status"));
    cJSON_Delete(resp);

    /* Verify action was not modified */
    Action *a = action_store_get(as, action_id);
    TEST_ASSERT_EQUAL(ACTION_STATUS_PENDING, a->status);
    action_free(a);

    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * goap_dispatch_action (validation paths only — no fork/exec)
 * ======================================================================== */

void test_dispatch_compound_rejected(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char action_id[40];
    action_store_insert(as, goal_id, NULL, "Compound thing",
                        "[]", "[\"x\"]", true, NULL, action_id);

    char args[128];
    snprintf(args, sizeof(args), "{\"action_id\":\"%s\"}", action_id);
    ToolCall tc = make_tc("d1", "goap_dispatch_action", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_dispatch_action(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(strstr(
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "error")),
        "compound"));
    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_dispatch_non_pending_rejected(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char action_id[40];
    action_store_insert(as, goal_id, NULL, "Already done",
                        "[]", "[\"x\"]", false, NULL, action_id);
    action_store_update_status(as, action_id, ACTION_STATUS_COMPLETED, "done");

    char args[128];
    snprintf(args, sizeof(args), "{\"action_id\":\"%s\"}", action_id);
    ToolCall tc = make_tc("d2", "goap_dispatch_action", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_dispatch_action(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(strstr(
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "error")),
        "not pending"));
    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_dispatch_not_found(void) {
    ToolCall tc = make_tc("d3", "goap_dispatch_action",
        "{\"action_id\":\"nonexistent\"}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_dispatch_action(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);
    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * goap_update_world_state
 * ======================================================================== */

void test_update_world_state(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char args[256];
    snprintf(args, sizeof(args),
        "{\"goal_id\":\"%s\",\"assertions\":{\"infra_ready\":true}}", goal_id);
    ToolCall tc = make_tc("13", "goap_update_world_state", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_update_world_state(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    cJSON *ws = cJSON_GetObjectItem(resp, "world_state");
    TEST_ASSERT_NOT_NULL(ws);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(ws, "infra_ready")));
    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_update_world_state_merge(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    /* First update */
    char args1[256];
    snprintf(args1, sizeof(args1),
        "{\"goal_id\":\"%s\",\"assertions\":{\"a\":true}}", goal_id);
    ToolCall tc1 = make_tc("14a", "goap_update_world_state", args1);
    ToolResult tr1 = {0};
    execute_goap_update_world_state(&tc1, &tr1);
    free_tc(&tc1);
    free_tr(&tr1);

    /* Second update — should merge, not replace */
    char args2[256];
    snprintf(args2, sizeof(args2),
        "{\"goal_id\":\"%s\",\"assertions\":{\"b\":true}}", goal_id);
    ToolCall tc2 = make_tc("14b", "goap_update_world_state", args2);
    ToolResult tr2 = {0};
    execute_goap_update_world_state(&tc2, &tr2);

    cJSON *resp = parse_result(&tr2);
    cJSON *ws = cJSON_GetObjectItem(resp, "world_state");
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(ws, "a")));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(ws, "b")));
    cJSON_Delete(resp);
    free_tc(&tc2);
    free_tr(&tr2);
}

void test_update_world_state_with_summary(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char args[256];
    snprintf(args, sizeof(args),
        "{\"goal_id\":\"%s\",\"assertions\":{\"a\":true},"
        "\"summary\":\"Made progress on infra\"}", goal_id);
    ToolCall tc = make_tc("14c", "goap_update_world_state", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_update_world_state(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    /* Verify summary persisted */
    Goal *goal = goal_store_get(gs, goal_id);
    TEST_ASSERT_NOT_NULL(goal);
    TEST_ASSERT_EQUAL_STRING("Made progress on infra", goal->summary);
    goal_free(goal);

    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * goap_check_complete
 * ======================================================================== */

void test_check_complete_incomplete(void) {
    char goal_id[40];
    create_test_goal(goal_id);
    /* Goal state: {done: true, tested: true}, world state: {} */

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("15", "goap_check_complete", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_check_complete(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_FALSE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "complete")));
    TEST_ASSERT_EQUAL(0, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "satisfied")));
    TEST_ASSERT_EQUAL(2, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "total")));

    cJSON *missing = cJSON_GetObjectItem(resp, "missing");
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(missing));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_check_complete_partial(void) {
    char goal_id[40];
    create_test_goal(goal_id);
    goal_store_update_world_state(gs, goal_id, "{\"done\":true}");

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("16", "goap_check_complete", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_check_complete(&tc, &tr));

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_FALSE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "complete")));
    TEST_ASSERT_EQUAL(1, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "satisfied")));

    cJSON *missing = cJSON_GetObjectItem(resp, "missing");
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(missing));
    TEST_ASSERT_EQUAL_STRING("tested",
        cJSON_GetStringValue(cJSON_GetArrayItem(missing, 0)));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_check_complete_done(void) {
    char goal_id[40];
    create_test_goal(goal_id);
    goal_store_update_world_state(gs, goal_id,
        "{\"done\":true,\"tested\":true}");

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("17", "goap_check_complete", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_check_complete(&tc, &tr));

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "complete")));
    TEST_ASSERT_EQUAL(2, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "satisfied")));
    /* No "missing" key when complete */
    TEST_ASSERT_NULL(cJSON_GetObjectItem(resp, "missing"));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * goap_get_action_results
 * ======================================================================== */

void test_get_action_results(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char id1[40], id2[40], id3[40];
    action_store_insert(as, goal_id, NULL, "Completed action",
                        "[]", "[\"a\"]", false, "implementation", id1);
    action_store_insert(as, goal_id, NULL, "Also completed",
                        "[]", "[\"b\"]", false, "testing", id2);
    action_store_insert(as, goal_id, NULL, "Still pending",
                        "[]", "[\"c\"]", false, NULL, id3);

    action_store_update_status(as, id1, ACTION_STATUS_COMPLETED, "Result one");
    action_store_update_status(as, id2, ACTION_STATUS_COMPLETED, "Result two");

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("18", "goap_get_action_results", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_get_action_results(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL(2, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "count")));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_get_action_results_with_filter(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char id1[40], id2[40];
    action_store_insert(as, goal_id, NULL, "Action A",
                        "[]", "[\"a\"]", false, NULL, id1);
    action_store_insert(as, goal_id, NULL, "Action B",
                        "[]", "[\"b\"]", false, NULL, id2);
    action_store_update_status(as, id1, ACTION_STATUS_COMPLETED, "R1");
    action_store_update_status(as, id2, ACTION_STATUS_COMPLETED, "R2");

    /* Filter to only id1 */
    char args[256];
    snprintf(args, sizeof(args),
             "{\"goal_id\":\"%s\",\"action_ids\":[\"%s\"]}",
             goal_id, id1);
    ToolCall tc = make_tc("19", "goap_get_action_results", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_get_action_results(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL(1, (int)cJSON_GetNumberValue(
        cJSON_GetObjectItem(resp, "count")));

    cJSON *results = cJSON_GetObjectItem(resp, "results");
    cJSON *first = cJSON_GetArrayItem(results, 0);
    TEST_ASSERT_EQUAL_STRING(id1,
        cJSON_GetStringValue(cJSON_GetObjectItem(first, "action_id")));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

void test_get_action_results_truncation(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char id1[40];
    action_store_insert(as, goal_id, NULL, "Big result",
                        "[]", "[\"x\"]", false, NULL, id1);

    /* Create a result > MAX_RESULT_PREVIEW (4000) chars */
    size_t big_len = 5000;
    char *big_result = malloc(big_len + 1);
    memset(big_result, 'A', big_len);
    big_result[big_len] = '\0';
    action_store_update_status(as, id1, ACTION_STATUS_COMPLETED, big_result);
    free(big_result);

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("20", "goap_get_action_results", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_get_action_results(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    cJSON *results = cJSON_GetObjectItem(resp, "results");
    cJSON *first = cJSON_GetArrayItem(results, 0);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(first, "truncated")));

    const char *r = cJSON_GetStringValue(cJSON_GetObjectItem(first, "result"));
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_TRUE(strlen(r) < 5000);
    TEST_ASSERT_NOT_NULL(strstr(r, "...[truncated]"));

    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * goap_save_plan_document
 * ======================================================================== */

void test_save_plan_document(void) {
    char goal_id[40];
    create_test_goal(goal_id);

    char args[512];
    snprintf(args, sizeof(args),
        "{\"goal_id\":\"%s\",\"plan_document\":\"## Plan\\n1. Do X\\n2. Do Y\"}",
        goal_id);
    ToolCall tc = make_tc("pd1", "goap_save_plan_document", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_save_plan_document(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "success")));
    TEST_ASSERT_EQUAL_STRING(goal_id,
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "goal_id")));
    cJSON_Delete(resp);

    /* Verify persisted in store — cJSON converts \n escapes to real newlines */
    Goal *goal = goal_store_get(gs, goal_id);
    TEST_ASSERT_NOT_NULL(goal);
    TEST_ASSERT_NOT_NULL(goal->plan_document);
    TEST_ASSERT_EQUAL_STRING("## Plan\n1. Do X\n2. Do Y", goal->plan_document);
    goal_free(goal);

    free_tc(&tc);
    free_tr(&tr);
}

void test_save_plan_document_missing_params(void) {
    ToolCall tc = make_tc("pd2", "goap_save_plan_document",
        "{\"goal_id\":\"some-id\"}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_save_plan_document(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);
    free_tc(&tc);
    free_tr(&tr);
}

void test_save_plan_document_nonexistent_goal(void) {
    ToolCall tc = make_tc("pd3", "goap_save_plan_document",
        "{\"goal_id\":\"nonexistent\",\"plan_document\":\"some plan\"}");
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_save_plan_document(&tc, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);
    free_tc(&tc);
    free_tr(&tr);
}

void test_get_goal_includes_plan_document(void) {
    char goal_id[40];
    create_test_goal(goal_id);
    goal_store_update_plan_document(gs, goal_id, "My detailed plan");

    char args[128];
    snprintf(args, sizeof(args), "{\"goal_id\":\"%s\"}", goal_id);
    ToolCall tc = make_tc("pd4", "goap_get_goal", args);
    ToolResult tr = {0};

    TEST_ASSERT_EQUAL(0, execute_goap_get_goal(&tc, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);

    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_EQUAL_STRING("My detailed plan",
        cJSON_GetStringValue(cJSON_GetObjectItem(resp, "plan_document")));
    cJSON_Delete(resp);
    free_tc(&tc);
    free_tr(&tr);
}

/* ========================================================================
 * Runner
 * ======================================================================== */

/* ========================================================================
 * Checked assertions
 * ======================================================================== */

static char g_marker[64];

static void make_marker_path(void) {
    snprintf(g_marker, sizeof(g_marker), "/tmp/test_goap_marker_%d", (int)getpid());
}

static void touch_marker(void) {
    FILE *f = fopen(g_marker, "w");
    TEST_ASSERT_NOT_NULL(f);
    fclose(f);
}

/* A goal whose "built" key is checked by the marker file existing. */
static void create_checked_goal(char *out_id, const char *extra_unchecked) {
    make_marker_path();
    char goal_state[512];
    snprintf(goal_state, sizeof(goal_state),
             "{%s%s\"built\":{\"check\":\"test -f %s\"}}",
             extra_unchecked ? extra_unchecked : "", extra_unchecked ? "," : "", g_marker);
    TEST_ASSERT_EQUAL(0, goal_store_insert(gs, "Checked", "Has a check", goal_state, "q", out_id));
}

static ToolResult run_op(const char *args) {
    ToolCall tc = make_tc("c", "goap", args);
    ToolResult tr = {0};
    TEST_ASSERT_EQUAL(0, execute_goap_dispatch(&tc, &tr));
    free_tc(&tc);
    return tr;
}

static ToolResult check_complete(const char *goal_id) {
    char args[128];
    snprintf(args, sizeof(args), "{\"operation\":\"check_complete\",\"goal_id\":\"%s\"}", goal_id);
    return run_op(args);
}

static void assert_create_goal_rejected(const char *goal_state_arg) {
    char args[512];
    snprintf(args, sizeof(args), "{\"name\":\"n\",\"description\":\"d\",\"goal_state\":%s}", goal_state_arg);
    ToolCall tc = make_tc("1", "goap_create_goal", args);
    ToolResult tr = {0};
    TEST_ASSERT_EQUAL(0, execute_goap_create_goal(&tc, &tr));
    TEST_ASSERT_EQUAL_MESSAGE(0, tr.success, goal_state_arg);
    free_tc(&tc);
    free_tr(&tr);
}

void test_create_goal_rejects_malformed_goal_state(void) {
    assert_create_goal_rejected("[true]");
    assert_create_goal_rejected("{\"a\":false}");
    assert_create_goal_rejected("{\"a\":{\"check\":\"\"}}");
    assert_create_goal_rejected("{\"a\":{\"check\":\"x\",\"timeout\":5}}");
    assert_create_goal_rejected("{\"a\":true,\"a\":true}");
    assert_create_goal_rejected("\"{\\\"a\\\":false}\"");
    assert_create_goal_rejected("\"not json\"");
}

void test_create_goal_accepts_checks_as_object_and_string(void) {
    const char *forms[] = {
        "{\"t\":{\"check\":\"make test\"},\"a\":true}",
        "\"{\\\"t\\\":{\\\"check\\\":\\\"make test\\\"},\\\"a\\\":true}\"",
    };
    for (int i = 0; i < 2; i++) {
        char args[512];
        snprintf(args, sizeof(args), "{\"name\":\"n\",\"description\":\"d\",\"goal_state\":%s}", forms[i]);
        ToolCall tc = make_tc("1", "goap_create_goal", args);
        ToolResult tr = {0};
        TEST_ASSERT_EQUAL(0, execute_goap_create_goal(&tc, &tr));
        TEST_ASSERT_EQUAL(1, tr.success);
        cJSON *resp = parse_result(&tr);
        Goal *goal = goal_store_get(gs, cJSON_GetObjectItem(resp, "goal_id")->valuestring);
        TEST_ASSERT_TRUE(goap_goal_has_checks(goal->goal_state));
        goal_free(goal);
        cJSON_Delete(resp);
        free_tc(&tc);
        free_tr(&tr);
    }
}

void test_update_world_state_rejects_checked_key(void) {
    char goal_id[40];
    create_checked_goal(goal_id, "\"a\":true");
    const char *calls[] = { "{\"built\":true}", "{\"a\":true,\"built\":true}" };
    for (int i = 0; i < 2; i++) {
        char args[256];
        snprintf(args, sizeof(args),
                 "{\"operation\":\"update_world_state\",\"goal_id\":\"%s\",\"assertions\":%s}",
                 goal_id, calls[i]);
        ToolResult tr = run_op(args);
        TEST_ASSERT_EQUAL(0, tr.success);
        TEST_ASSERT_NOT_NULL(strstr(tr.result, "built"));
        free_tr(&tr);

        Goal *goal = goal_store_get(gs, goal_id);
        TEST_ASSERT_EQUAL_STRING("{}", goal->world_state);
        goal_free(goal);
    }

    char args[256];
    snprintf(args, sizeof(args),
             "{\"operation\":\"update_world_state\",\"goal_id\":\"%s\",\"assertions\":{\"a\":true}}",
             goal_id);
    ToolResult tr = run_op(args);
    TEST_ASSERT_EQUAL(1, tr.success);
    free_tr(&tr);
    Goal *goal = goal_store_get(gs, goal_id);
    TEST_ASSERT_EQUAL_STRING("{\"a\":true}", goal->world_state);
    goal_free(goal);
}

void test_case_variant_key_does_not_satisfy_checked_key(void) {
    char goal_id[40];
    create_checked_goal(goal_id, NULL);
    char args[256];
    snprintf(args, sizeof(args),
             "{\"operation\":\"update_world_state\",\"goal_id\":\"%s\",\"assertions\":{\"BUILT\":true}}",
             goal_id);
    ToolResult tr = run_op(args);
    free_tr(&tr);

    Goal *goal = goal_store_get(gs, goal_id);
    GoapProgress p = check_runner_progress(gs, goal);
    TEST_ASSERT_EQUAL(0, p.satisfied);
    TEST_ASSERT_FALSE(p.complete);
    goal_free(goal);
}

void test_goal_state_unchanged_by_operations(void) {
    char goal_id[40];
    create_checked_goal(goal_id, "\"a\":true");
    Goal *before = goal_store_get(gs, goal_id);

    const char *ops[] = {
        "{\"operation\":\"get_goal\",\"goal_id\":\"%s\"}",
        "{\"operation\":\"list_actions\",\"goal_id\":\"%s\"}",
        "{\"operation\":\"create_actions\",\"goal_id\":\"%s\",\"actions\":[{\"description\":\"x\",\"preconditions\":[],\"effects\":[\"a\"]}]}",
        "{\"operation\":\"update_world_state\",\"goal_id\":\"%s\",\"assertions\":{\"a\":true}}",
        "{\"operation\":\"update_world_state\",\"goal_id\":\"%s\",\"assertions\":{\"built\":true}}",
        "{\"operation\":\"check_complete\",\"goal_id\":\"%s\"}",
        "{\"operation\":\"get_action_results\",\"goal_id\":\"%s\"}",
        "{\"operation\":\"save_plan_document\",\"goal_id\":\"%s\",\"plan_document\":\"p\"}",
    };
    for (size_t i = 0; i < sizeof(ops) / sizeof(ops[0]); i++) {
        char args[512];
        snprintf(args, sizeof(args), ops[i], goal_id);
        ToolResult tr = run_op(args);
        free_tr(&tr);
        Goal *after = goal_store_get(gs, goal_id);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(before->goal_state, after->goal_state, ops[i]);
        goal_free(after);
    }
    goal_free(before);
}

void test_check_complete_completes_goal_when_checks_pass(void) {
    char goal_id[40];
    create_checked_goal(goal_id, NULL);
    touch_marker();

    ToolResult tr = check_complete(goal_id);
    TEST_ASSERT_EQUAL(1, tr.success);
    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "complete")));
    TEST_ASSERT_EQUAL_STRING("completed", cJSON_GetObjectItem(resp, "status")->valuestring);
    cJSON *entry = cJSON_GetArrayItem(cJSON_GetObjectItem(resp, "checks"), 0);
    TEST_ASSERT_EQUAL_STRING("built", cJSON_GetObjectItem(entry, "key")->valuestring);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(entry, "passed")));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(entry, "output_tail"));
    cJSON_Delete(resp);
    free_tr(&tr);

    Goal *goal = goal_store_get(gs, goal_id);
    TEST_ASSERT_EQUAL(GOAL_STATUS_COMPLETED, goal->status);
    goal_free(goal);
    unlink(g_marker);
}

void test_check_complete_does_not_use_earlier_pass(void) {
    char goal_id[40];
    create_checked_goal(goal_id, NULL);
    GoalCheckRun earlier = { .goal_id = goal_id, .key = "built", .command = "x", .exit_status = 0,
                             .started_at = time(NULL), .finished_at = time(NULL),
                             .tree_dirty = -1, .output_tail = "" };
    TEST_ASSERT_EQUAL(0, goal_store_record_check(gs, &earlier));
    unlink(g_marker);

    ToolResult tr = check_complete(goal_id);
    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_FALSE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "complete")));
    cJSON *entry = cJSON_GetArrayItem(cJSON_GetObjectItem(resp, "checks"), 0);
    TEST_ASSERT_FALSE(cJSON_IsTrue(cJSON_GetObjectItem(entry, "passed")));
    TEST_ASSERT_EQUAL(1, cJSON_GetObjectItem(entry, "exit_status")->valueint);
    TEST_ASSERT_NOT_NULL(cJSON_GetObjectItem(entry, "output_tail"));
    cJSON_Delete(resp);
    free_tr(&tr);

    Goal *goal = goal_store_get(gs, goal_id);
    TEST_ASSERT_NOT_EQUAL(GOAL_STATUS_COMPLETED, goal->status);
    goal_free(goal);
}

void test_check_complete_requires_unchecked_keys(void) {
    char goal_id[40];
    create_checked_goal(goal_id, "\"docs\":true");
    touch_marker();

    ToolResult tr = check_complete(goal_id);
    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_FALSE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "complete")));
    TEST_ASSERT_EQUAL(1, cJSON_GetObjectItem(resp, "satisfied")->valueint);
    TEST_ASSERT_EQUAL(2, cJSON_GetObjectItem(resp, "total")->valueint);
    cJSON *missing = cJSON_GetObjectItem(resp, "missing");
    TEST_ASSERT_EQUAL(1, cJSON_GetArraySize(missing));
    TEST_ASSERT_EQUAL_STRING("docs", cJSON_GetArrayItem(missing, 0)->valuestring);
    cJSON_Delete(resp);
    free_tr(&tr);

    Goal *goal = goal_store_get(gs, goal_id);
    TEST_ASSERT_NOT_EQUAL(GOAL_STATUS_COMPLETED, goal->status);
    goal_free(goal);
    unlink(g_marker);
}

void test_check_complete_response_fits_cap(void) {
    char goal_state[4096] = "{";
    for (int i = 0; i < 10; i++) {
        char entry[160];
        snprintf(entry, sizeof(entry), "%s\"k%d\":{\"check\":\"head -c 8192 /dev/zero | tr -c x x; exit 1\"}",
                 i ? "," : "", i);
        strcat(goal_state, entry);
    }
    strcat(goal_state, "}");
    char goal_id[40];
    TEST_ASSERT_EQUAL(0, goal_store_insert(gs, "big", "d", goal_state, "q", goal_id));

    ToolResult tr = check_complete(goal_id);
    TEST_ASSERT_EQUAL(1, tr.success);
    TEST_ASSERT_TRUE(strlen(tr.result) < 32768);
    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(resp);
    cJSON *checks = cJSON_GetObjectItem(resp, "checks");
    TEST_ASSERT_EQUAL(10, cJSON_GetArraySize(checks));
    for (int i = 0; i < 10; i++) {
        cJSON *entry = cJSON_GetArrayItem(checks, i);
        TEST_ASSERT_EQUAL(1, cJSON_GetObjectItem(entry, "exit_status")->valueint);
        const char *tail = cJSON_GetObjectItem(entry, "output_tail")->valuestring;
        TEST_ASSERT_TRUE(strlen(tail) > 0);
        TEST_ASSERT_TRUE(strlen(tail) < 8192);
    }
    cJSON_Delete(resp);
    free_tr(&tr);
}

void test_check_complete_falls_back_to_summary_when_keys_overflow_cap(void) {
    char name[601];
    memset(name, 'k', 596);
    name[600] = '\0';
    size_t size = 70 * 700 + 16;
    char *goal_state = malloc(size);
    TEST_ASSERT_NOT_NULL(goal_state);
    strcpy(goal_state, "{");
    for (int i = 0; i < 70; i++) {
        snprintf(name + 596, 5, "%04d", i);
        char entry[700];
        snprintf(entry, sizeof(entry), "%s\"%s\":{\"check\":\"false\"}", i ? "," : "", name);
        strcat(goal_state, entry);
    }
    strcat(goal_state, "}");
    char goal_id[40];
    TEST_ASSERT_EQUAL(0, goal_store_insert(gs, "wide", "d", goal_state, "q", goal_id));
    free(goal_state);

    ToolResult tr = check_complete(goal_id);
    TEST_ASSERT_EQUAL(1, tr.success);
    TEST_ASSERT_TRUE(strlen(tr.result) < 32768);
    cJSON *resp = parse_result(&tr);
    TEST_ASSERT_NOT_NULL(resp);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "truncated")));
    TEST_ASSERT_FALSE(cJSON_IsTrue(cJSON_GetObjectItem(resp, "complete")));
    TEST_ASSERT_EQUAL(0, cJSON_GetObjectItem(resp, "satisfied")->valueint);
    TEST_ASSERT_EQUAL(70, cJSON_GetObjectItem(resp, "total")->valueint);
    cJSON_Delete(resp);
    free_tr(&tr);
}

void test_get_goal_includes_check_results(void) {
    char goal_id[40];
    create_checked_goal(goal_id, NULL);
    char args[128];
    snprintf(args, sizeof(args), "{\"operation\":\"get_goal\",\"goal_id\":\"%s\"}", goal_id);
    ToolResult tr = run_op(args);
    cJSON *resp = parse_result(&tr);
    cJSON *built = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItem(resp, "checks"), "built");
    TEST_ASSERT_NOT_NULL(built);
    TEST_ASSERT_FALSE(cJSON_IsTrue(cJSON_GetObjectItem(built, "run")));
    cJSON_Delete(resp);
    free_tr(&tr);
}

void test_goal_state_param_documents_checks(void) {
    ToolRegistry registry;
    init_tool_registry(&registry);
    TEST_ASSERT_EQUAL(0, register_goap_tools(&registry));
    const char *description = NULL;
    for (size_t i = 0; i < registry.functions.count; i++) {
        ToolFunction *fn = &registry.functions.data[i];
        if (strcmp(fn->name, "goap") != 0) continue;
        for (int j = 0; j < fn->parameter_count; j++) {
            if (strcmp(fn->parameters[j].name, "goal_state") == 0) {
                description = fn->parameters[j].description;
            }
        }
    }
    TEST_ASSERT_NOT_NULL(description);
    TEST_ASSERT_NOT_NULL(strstr(description, "{\"check\":"));
    TEST_ASSERT_NOT_NULL(strstr(description, "true"));
    cleanup_tool_registry(&registry);
}

int main(int argc, char **argv) {
    (void)argv;
    /* Spawned agents exec this test binary with agent flags; exit as a failed launch. */
    if (argc > 1) {
        return 127;
    }
    UNITY_BEGIN();

    /* goap_create_goal */
    RUN_TEST(test_create_goal);
    RUN_TEST(test_create_goal_with_queue_name);
    RUN_TEST(test_create_goal_persistent);
    RUN_TEST(test_create_goal_not_persistent);
    RUN_TEST(test_create_goal_missing_params);

    /* goap_get_goal */
    RUN_TEST(test_get_goal);
    RUN_TEST(test_get_goal_not_found);

    /* goap_create_actions */
    RUN_TEST(test_create_actions);
    RUN_TEST(test_create_actions_all_fail);
    RUN_TEST(test_create_actions_optional_effects);
    RUN_TEST(test_create_actions_with_parent);
    RUN_TEST(test_create_actions_rejects_duplicate_description);
    RUN_TEST(test_create_actions_all_duplicates_no_early_break);

    /* goap_list_actions */
    RUN_TEST(test_list_actions);
    RUN_TEST(test_list_actions_filter_status);
    RUN_TEST(test_list_actions_invalid_status);
    RUN_TEST(test_list_actions_by_parent);

    /* goap_update_action */
    RUN_TEST(test_update_action);
    RUN_TEST(test_update_action_missing_params);
    RUN_TEST(test_update_action_invalid_status);

    /* goap_dispatch_action (validation only) */
    RUN_TEST(test_dispatch_compound_rejected);
    RUN_TEST(test_dispatch_non_pending_rejected);
    RUN_TEST(test_dispatch_not_found);

    /* goap_update_world_state */
    RUN_TEST(test_update_world_state);
    RUN_TEST(test_update_world_state_merge);
    RUN_TEST(test_update_world_state_with_summary);

    /* goap_check_complete */
    RUN_TEST(test_check_complete_incomplete);
    RUN_TEST(test_check_complete_partial);
    RUN_TEST(test_check_complete_done);

    /* goap_get_action_results */
    RUN_TEST(test_get_action_results);
    RUN_TEST(test_get_action_results_with_filter);
    RUN_TEST(test_get_action_results_truncation);

    /* goap_save_plan_document */
    RUN_TEST(test_save_plan_document);
    RUN_TEST(test_save_plan_document_missing_params);
    RUN_TEST(test_save_plan_document_nonexistent_goal);
    RUN_TEST(test_get_goal_includes_plan_document);
    RUN_TEST(test_create_goal_rejects_malformed_goal_state);
    RUN_TEST(test_create_goal_accepts_checks_as_object_and_string);
    RUN_TEST(test_update_world_state_rejects_checked_key);
    RUN_TEST(test_case_variant_key_does_not_satisfy_checked_key);
    RUN_TEST(test_goal_state_unchanged_by_operations);
    RUN_TEST(test_check_complete_completes_goal_when_checks_pass);
    RUN_TEST(test_check_complete_does_not_use_earlier_pass);
    RUN_TEST(test_check_complete_requires_unchecked_keys);
    RUN_TEST(test_check_complete_response_fits_cap);
    RUN_TEST(test_check_complete_falls_back_to_summary_when_keys_overflow_cap);
    RUN_TEST(test_get_goal_includes_check_results);
    RUN_TEST(test_goal_state_param_documents_checks);

    return UNITY_END();
}
