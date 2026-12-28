#include "unity.h"
#include "orchestrator/check_runner.h"
#include "db/goal_store.h"
#include "util/app_home.h"
#include "../test_fs_utils.h"
#include <cJSON.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char db_path[256];
static goal_store_t *store = NULL;
static char start_dir[4096];

void setUp(void) {
    app_home_init(NULL);
    snprintf(db_path, sizeof(db_path), "/tmp/test_check_runner_%d.db", getpid());
    unlink_sqlite_db(db_path);
    store = goal_store_create(db_path);
    TEST_ASSERT_NOT_NULL(getcwd(start_dir, sizeof(start_dir)));
}

void tearDown(void) {
    TEST_ASSERT_EQUAL(0, chdir(start_dir));
    goal_store_destroy(store);
    store = NULL;
    unlink_sqlite_db(db_path);
    app_home_cleanup();
}

/* Reads the single goal_checks row for key into the out parameters. */
static void read_row(const char *key, char *commit, size_t commit_size,
                     int *commit_null, int *dirty, int *dirty_null,
                     int *exit_status, char *tail, size_t tail_size) {
    sqlite3 *db = NULL;
    TEST_ASSERT_EQUAL(SQLITE_OK, sqlite3_open(db_path, &db));
    sqlite3_stmt *stmt = NULL;
    TEST_ASSERT_EQUAL(SQLITE_OK, sqlite3_prepare_v2(db,
        "SELECT commit_sha, tree_dirty, exit_status, output_tail, started_at, finished_at, command "
        "FROM goal_checks WHERE key = ?;", -1, &stmt, NULL));
    sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
    TEST_ASSERT_EQUAL(SQLITE_ROW, sqlite3_step(stmt));

    *commit_null = sqlite3_column_type(stmt, 0) == SQLITE_NULL;
    const char *c = (const char *)sqlite3_column_text(stmt, 0);
    snprintf(commit, commit_size, "%s", c ? c : "");
    *dirty_null = sqlite3_column_type(stmt, 1) == SQLITE_NULL;
    *dirty = sqlite3_column_int(stmt, 1);
    *exit_status = sqlite3_column_int(stmt, 2);
    const char *t = (const char *)sqlite3_column_text(stmt, 3);
    snprintf(tail, tail_size, "%s", t ? t : "");
    TEST_ASSERT_TRUE(sqlite3_column_int64(stmt, 4) > 0);
    TEST_ASSERT_TRUE(sqlite3_column_int64(stmt, 5) >= sqlite3_column_int64(stmt, 4));
    TEST_ASSERT_NOT_NULL(sqlite3_column_text(stmt, 6));

    TEST_ASSERT_EQUAL(SQLITE_DONE, sqlite3_step(stmt));
    sqlite3_finalize(stmt);
    sqlite3_close(db);
}

void test_runs_each_checked_key_and_records_one_row(void) {
    bool all_passed = true;
    cJSON *results = check_runner_run_goal(store, "g1",
        "{\"manual\":true,\"ok\":{\"check\":\"echo fine\"},\"bad\":{\"check\":\"echo broken; exit 4\"}}",
        &all_passed);
    TEST_ASSERT_NOT_NULL(results);
    TEST_ASSERT_FALSE(all_passed);
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(results));

    cJSON *ok = cJSON_GetArrayItem(results, 0);
    TEST_ASSERT_EQUAL_STRING("ok", cJSON_GetObjectItem(ok, "key")->valuestring);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(ok, "passed")));
    cJSON *bad = cJSON_GetArrayItem(results, 1);
    TEST_ASSERT_EQUAL_STRING("bad", cJSON_GetObjectItem(bad, "key")->valuestring);
    TEST_ASSERT_FALSE(cJSON_IsTrue(cJSON_GetObjectItem(bad, "passed")));
    TEST_ASSERT_EQUAL(4, cJSON_GetObjectItem(bad, "exit_status")->valueint);
    TEST_ASSERT_NOT_NULL(strstr(cJSON_GetObjectItem(bad, "output_tail")->valuestring, "broken"));
    cJSON_Delete(results);

    char commit[64], tail[256];
    int commit_null, dirty, dirty_null, exit_status;
    read_row("bad", commit, sizeof(commit), &commit_null, &dirty, &dirty_null,
             &exit_status, tail, sizeof(tail));
    TEST_ASSERT_EQUAL(4, exit_status);
    TEST_ASSERT_NOT_NULL(strstr(tail, "broken"));
}

void test_all_passed_when_every_check_passes(void) {
    bool all_passed = false;
    cJSON *results = check_runner_run_goal(store, "g1",
        "{\"a\":{\"check\":\"true\"},\"b\":{\"check\":\"exit 0\"}}", &all_passed);
    TEST_ASSERT_TRUE(all_passed);
    cJSON_Delete(results);
}

void test_no_checked_keys_is_not_all_passed(void) {
    bool all_passed = true;
    cJSON *results = check_runner_run_goal(store, "g1", "{\"a\":true}", &all_passed);
    TEST_ASSERT_NOT_NULL(results);
    TEST_ASSERT_EQUAL(0, cJSON_GetArraySize(results));
    TEST_ASSERT_FALSE(all_passed);
    cJSON_Delete(results);
}

static void make_git_repo(char *dir) {
    TEST_ASSERT_NOT_NULL(mkdtemp(dir));
    char cmd[1024];
    snprintf(cmd, sizeof(cmd),
        "git -C '%s' init -q && git -C '%s' -c user.email=t@example.com -c user.name=t "
        "-c commit.gpgsign=false commit -q --allow-empty -m init", dir, dir);
    TEST_ASSERT_EQUAL(0, system(cmd));
}

void test_records_commit_inside_git_repository(void) {
    char dir[] = "/tmp/test_check_runner_git_XXXXXX";
    make_git_repo(dir);
    TEST_ASSERT_EQUAL(0, chdir(dir));

    bool all_passed = false;
    cJSON *results = check_runner_run_goal(store, "g1", "{\"t\":{\"check\":\"true\"}}", &all_passed);
    cJSON_Delete(results);

    char commit[64], tail[64];
    int commit_null, dirty, dirty_null, exit_status;
    read_row("t", commit, sizeof(commit), &commit_null, &dirty, &dirty_null,
             &exit_status, tail, sizeof(tail));
    TEST_ASSERT_FALSE(commit_null);
    TEST_ASSERT_EQUAL(40, strlen(commit));
    TEST_ASSERT_FALSE(dirty_null);
    TEST_ASSERT_EQUAL(0, dirty);

    TEST_ASSERT_EQUAL(0, chdir(start_dir));
    rmdir_recursive(dir);
}

void test_records_dirty_tree(void) {
    char dir[] = "/tmp/test_check_runner_git_XXXXXX";
    make_git_repo(dir);
    TEST_ASSERT_EQUAL(0, chdir(dir));
    FILE *f = fopen("untracked.txt", "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("x\n", f);
    fclose(f);

    bool all_passed = false;
    cJSON *results = check_runner_run_goal(store, "g1", "{\"t\":{\"check\":\"true\"}}", &all_passed);
    cJSON_Delete(results);

    char commit[64], tail[64];
    int commit_null, dirty, dirty_null, exit_status;
    read_row("t", commit, sizeof(commit), &commit_null, &dirty, &dirty_null,
             &exit_status, tail, sizeof(tail));
    TEST_ASSERT_FALSE(dirty_null);
    TEST_ASSERT_EQUAL(1, dirty);

    TEST_ASSERT_EQUAL(0, chdir(start_dir));
    rmdir_recursive(dir);
}

void test_records_null_commit_in_repository_without_commits(void) {
    char dir[] = "/tmp/test_check_runner_git_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(dir));
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "git -C '%s' init -q", dir);
    TEST_ASSERT_EQUAL(0, system(cmd));
    TEST_ASSERT_EQUAL(0, chdir(dir));

    bool all_passed = false;
    cJSON_Delete(check_runner_run_goal(store, "g1", "{\"t\":{\"check\":\"true\"}}", &all_passed));

    char commit[64], tail[64];
    int commit_null, dirty, dirty_null, exit_status;
    read_row("t", commit, sizeof(commit), &commit_null, &dirty, &dirty_null,
             &exit_status, tail, sizeof(tail));
    TEST_ASSERT_TRUE(commit_null);
    TEST_ASSERT_TRUE(dirty_null);

    TEST_ASSERT_EQUAL(0, chdir(start_dir));
    rmdir_recursive(dir);
}

void test_records_null_commit_outside_git_repository(void) {
    char dir[] = "/tmp/test_check_runner_XXXXXX";
    TEST_ASSERT_NOT_NULL(mkdtemp(dir));
    TEST_ASSERT_EQUAL(0, chdir(dir));

    bool all_passed = false;
    cJSON *results = check_runner_run_goal(store, "g1", "{\"t\":{\"check\":\"pwd\"}}", &all_passed);
    TEST_ASSERT_TRUE(all_passed);
    cJSON_Delete(results);

    char commit[64], tail[256];
    int commit_null, dirty, dirty_null, exit_status;
    read_row("t", commit, sizeof(commit), &commit_null, &dirty, &dirty_null,
             &exit_status, tail, sizeof(tail));
    TEST_ASSERT_TRUE(commit_null);
    TEST_ASSERT_TRUE(dirty_null);
    TEST_ASSERT_NOT_NULL(strstr(tail, "test_check_runner_"));

    TEST_ASSERT_EQUAL(0, chdir(start_dir));
    rmdir_recursive(dir);
}

void test_runs_in_git_root_from_subdirectory(void) {
    char dir[] = "/tmp/test_check_runner_git_XXXXXX";
    make_git_repo(dir);
    char sub[256];
    snprintf(sub, sizeof(sub), "%s/sub", dir);
    TEST_ASSERT_EQUAL(0, mkdir(sub, 0700));
    TEST_ASSERT_EQUAL(0, chdir(sub));

    char root[4096];
    TEST_ASSERT_EQUAL(0, check_runner_project_dir(root, sizeof(root)));
    TEST_ASSERT_NULL(strstr(root, "/sub"));

    bool all_passed = false;
    cJSON *results = check_runner_run_goal(store, "g1",
        "{\"t\":{\"check\":\"test -d sub\"}}", &all_passed);
    TEST_ASSERT_TRUE(all_passed);
    cJSON_Delete(results);

    TEST_ASSERT_EQUAL(0, chdir(start_dir));
    rmdir_recursive(dir);
}

static void insert_goal(const char *goal_state, char *id) {
    TEST_ASSERT_EQUAL(0, goal_store_insert(store, "g", "d", goal_state, "q", id));
}

void test_progress_reads_ledger_for_checked_keys(void) {
    char id[40];
    insert_goal("{\"a\":true,\"t\":{\"check\":\"true\"}}", id);
    TEST_ASSERT_EQUAL(0, goal_store_update_world_state(store, id, "{\"a\":true,\"t\":true}"));

    Goal *goal = goal_store_get(store, id);
    GoapProgress p = check_runner_progress(store, goal);
    TEST_ASSERT_EQUAL(1, p.satisfied);
    TEST_ASSERT_EQUAL(2, p.total);

    bool all_passed = false;
    cJSON_Delete(check_runner_run_goal(store, id, goal->goal_state, &all_passed));
    p = check_runner_progress(store, goal);
    TEST_ASSERT_TRUE(p.complete);
    goal_free(goal);
}

void test_latest_results_cover_every_checked_key(void) {
    char id[40];
    insert_goal("{\"a\":true,\"ok\":{\"check\":\"true\"},\"bad\":{\"check\":\"echo nope; false\"},"
                "\"later\":{\"check\":\"true\"}}", id);
    GoalCheckRun ok = { .goal_id = id, .key = "ok", .command = "true", .exit_status = 0,
                        .started_at = 10, .finished_at = 11, .tree_dirty = -1, .output_tail = "" };
    GoalCheckRun bad = { .goal_id = id, .key = "bad", .command = "x", .exit_status = 1,
                         .started_at = 10, .finished_at = 12, .tree_dirty = -1, .output_tail = "nope" };
    TEST_ASSERT_EQUAL(0, goal_store_record_check(store, &ok));
    TEST_ASSERT_EQUAL(0, goal_store_record_check(store, &bad));

    Goal *goal = goal_store_get(store, id);
    cJSON *results = check_runner_latest_results(store, goal, true);
    TEST_ASSERT_EQUAL(3, cJSON_GetArraySize(results));
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(results, "a"));

    cJSON *r_ok = cJSON_GetObjectItemCaseSensitive(results, "ok");
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r_ok, "passed")));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(r_ok, "output_tail"));
    cJSON *r_bad = cJSON_GetObjectItemCaseSensitive(results, "bad");
    TEST_ASSERT_EQUAL(1, cJSON_GetObjectItem(r_bad, "exit_status")->valueint);
    TEST_ASSERT_EQUAL(12, cJSON_GetObjectItem(r_bad, "finished_at")->valueint);
    TEST_ASSERT_EQUAL_STRING("nope", cJSON_GetObjectItem(r_bad, "output_tail")->valuestring);
    cJSON *r_later = cJSON_GetObjectItemCaseSensitive(results, "later");
    TEST_ASSERT_FALSE(cJSON_IsTrue(cJSON_GetObjectItem(r_later, "run")));
    TEST_ASSERT_FALSE(cJSON_IsTrue(cJSON_GetObjectItem(r_later, "passed")));
    cJSON_Delete(results);

    results = check_runner_latest_results(store, goal, false);
    TEST_ASSERT_NULL(cJSON_GetObjectItem(cJSON_GetObjectItemCaseSensitive(results, "bad"), "output_tail"));
    cJSON_Delete(results);
    goal_free(goal);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_runs_each_checked_key_and_records_one_row);
    RUN_TEST(test_all_passed_when_every_check_passes);
    RUN_TEST(test_no_checked_keys_is_not_all_passed);
    RUN_TEST(test_records_commit_inside_git_repository);
    RUN_TEST(test_records_dirty_tree);
    RUN_TEST(test_records_null_commit_in_repository_without_commits);
    RUN_TEST(test_records_null_commit_outside_git_repository);
    RUN_TEST(test_runs_in_git_root_from_subdirectory);
    RUN_TEST(test_progress_reads_ledger_for_checked_keys);
    RUN_TEST(test_latest_results_cover_every_checked_key);
    return UNITY_END();
}
