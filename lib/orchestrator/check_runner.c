#include "check_runner.h"
#include "goap_state.h"
#include "util/config.h"
#include "util/process_spawn.h"
#include "util/project_scope.h"
#include <defaults.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

int check_runner_project_dir(char *out, size_t out_size) {
    if (out == NULL || out_size == 0) return -1;
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd)) == NULL) return -1;
    if (project_scope_git_root(cwd, out, out_size) == 0) return 0;
    size_t len = strlen(cwd);
    if (len >= out_size) return -1;
    memcpy(out, cwd, len + 1);
    return 0;
}

typedef struct {
    char commit_sha[64];
    bool in_git;
    int tree_dirty;
} GitState;

/* A SHA-1 or SHA-256 object id, as git rev-parse prints a resolved commit. */
static bool is_object_id(const char *s) {
    size_t len = strspn(s, "0123456789abcdef");
    return s[len] == '\0' && (len == 40 || len == 64);
}

/* A repository with no commits records NULL, like a directory outside git. */
static GitState read_git_state(const char *dir) {
    GitState state = { .commit_sha = "", .in_git = false, .tree_dirty = -1 };
    char root[PATH_MAX];
    if (project_scope_git_root(dir, root, sizeof(root)) != 0) return state;

    char *rev_args[] = { "git", "-C", (char *)dir, "rev-parse", "--verify", "-q", "HEAD", NULL };
    int n = process_spawn_capture(rev_args, state.commit_sha, sizeof(state.commit_sha));
    if (n <= 0) {
        state.commit_sha[0] = '\0';
        return state;
    }
    state.commit_sha[strcspn(state.commit_sha, "\r\n")] = '\0';
    if (!is_object_id(state.commit_sha)) {
        state.commit_sha[0] = '\0';
        return state;
    }
    state.in_git = true;

    char porcelain[2];
    char *status_args[] = { "git", "-C", (char *)dir, "status", "--porcelain", NULL };
    int m = process_spawn_capture(status_args, porcelain, sizeof(porcelain));
    state.tree_dirty = (m < 0) ? -1 : (m > 0);
    return state;
}

static cJSON *run_one(goal_store_t *store, const char *goal_id, const char *dir,
                      const char *key, const char *command, int timeout, size_t tail_size) {
    char *tail = malloc(tail_size);
    if (tail == NULL) return NULL;

    GitState git = read_git_state(dir);
    time_t started = time(NULL);
    int exit_status = PROCESS_CHECK_FAILED_TO_START;
    if (process_spawn_check(command, dir, timeout, &exit_status, tail, tail_size) != 0) {
        tail[0] = '\0';
        exit_status = PROCESS_CHECK_FAILED_TO_START;
    }

    GoalCheckRun run = {
        .goal_id = goal_id, .key = key, .command = command,
        .exit_status = exit_status, .started_at = started, .finished_at = time(NULL),
        .commit_sha = git.in_git ? git.commit_sha : NULL,
        .tree_dirty = git.in_git ? git.tree_dirty : -1,
        .output_tail = tail,
    };
    int recorded = goal_store_record_check(store, &run);

    cJSON *entry = cJSON_CreateObject();
    if (entry != NULL) {
        cJSON_AddStringToObject(entry, "key", key);
        /* An unrecorded run must not count as a pass. */
        cJSON_AddBoolToObject(entry, "passed", exit_status == 0 && recorded == 0);
        cJSON_AddNumberToObject(entry, "exit_status", exit_status);
        cJSON_AddStringToObject(entry, "output_tail", tail);
    }
    free(tail);
    return entry;
}

cJSON *check_runner_run_goal(goal_store_t *store, const char *goal_id,
                             const char *goal_state_json, bool *all_passed) {
    if (all_passed) *all_passed = false;
    if (store == NULL || goal_id == NULL || goal_state_json == NULL || all_passed == NULL) {
        return NULL;
    }

    cJSON *goal_state = cJSON_Parse(goal_state_json);
    if (!cJSON_IsObject(goal_state)) {
        cJSON_Delete(goal_state);
        return NULL;
    }

    char dir[PATH_MAX];
    if (check_runner_project_dir(dir, sizeof(dir)) != 0) {
        cJSON_Delete(goal_state);
        return NULL;
    }

    int timeout = config_get_int("check_timeout", DEFAULT_SHELL_MAX_TIMEOUT);
    int tail_bytes = config_get_int("check_output_tail_bytes", DEFAULT_CHECK_OUTPUT_TAIL_BYTES);
    if (timeout <= 0) timeout = DEFAULT_SHELL_MAX_TIMEOUT;
    if (tail_bytes <= 0) tail_bytes = DEFAULT_CHECK_OUTPUT_TAIL_BYTES;

    cJSON *results = cJSON_CreateArray();
    int checked = 0;
    bool passed = true;

    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, goal_state) {
        const char *command = goap_key_check(goal_state, item->string);
        if (command == NULL) continue;
        checked++;
        cJSON *entry = run_one(store, goal_id, dir, item->string, command,
                               timeout, (size_t)tail_bytes + 1);
        if (entry == NULL) { passed = false; continue; }
        if (!cJSON_IsTrue(cJSON_GetObjectItem(entry, "passed"))) passed = false;
        cJSON_AddItemToArray(results, entry);
    }

    cJSON_Delete(goal_state);
    *all_passed = checked > 0 && passed;
    return results;
}

GoapProgress check_runner_progress(goal_store_t *store, const Goal *goal) {
    GoapProgress none = { .complete = false, .satisfied = 0, .total = 0 };
    if (goal == NULL) return none;
    char *latest = (store != NULL && goap_goal_has_checks(goal->goal_state))
        ? goal_store_latest_checks(store, goal->id) : NULL;
    GoapProgress progress = goap_check_progress(goal->goal_state, goal->world_state, latest);
    free(latest);
    return progress;
}

cJSON *check_runner_latest_results(goal_store_t *store, const Goal *goal,
                                   bool include_failing_tails) {
    if (store == NULL || goal == NULL) return NULL;
    cJSON *results = cJSON_CreateObject();
    if (results == NULL) return NULL;
    if (!goap_goal_has_checks(goal->goal_state)) return results;

    cJSON *goal_state = cJSON_Parse(goal->goal_state);
    char *latest_json = goal_store_latest_checks(store, goal->id);
    cJSON *latest = latest_json ? cJSON_Parse(latest_json) : NULL;
    free(latest_json);

    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, goal_state) {
        if (goap_key_check(goal_state, item->string) == NULL) continue;
        const cJSON *run = cJSON_GetObjectItemCaseSensitive(latest, item->string);
        cJSON *entry = cJSON_CreateObject();
        if (entry == NULL) continue;
        if (run == NULL) {
            cJSON_AddBoolToObject(entry, "passed", 0);
            cJSON_AddBoolToObject(entry, "run", 0);
        } else {
            bool passed = cJSON_IsTrue(cJSON_GetObjectItem(run, "passed"));
            cJSON_AddBoolToObject(entry, "passed", passed);
            cJSON_AddItemToObject(entry, "exit_status",
                cJSON_Duplicate(cJSON_GetObjectItem(run, "exit_status"), 1));
            cJSON_AddItemToObject(entry, "finished_at",
                cJSON_Duplicate(cJSON_GetObjectItem(run, "finished_at"), 1));
            if (include_failing_tails && !passed) {
                cJSON_AddItemToObject(entry, "output_tail",
                    cJSON_Duplicate(cJSON_GetObjectItem(run, "output_tail"), 1));
            }
        }
        cJSON_AddItemToObject(results, item->string, entry);
    }

    cJSON_Delete(goal_state);
    cJSON_Delete(latest);
    return results;
}
