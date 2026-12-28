#ifndef CHECK_RUNNER_H
#define CHECK_RUNNER_H

#include <stdbool.h>
#include <stddef.h>
#include <cJSON.h>
#include "db/goal_store.h"
#include "goap_state.h"

/**
 * The directory checks run in: the nearest git root of the working
 * directory, or the working directory itself outside a git repository.
 * Returns 0 on success, -1 when the working directory cannot be resolved.
 */
int check_runner_project_dir(char *out, size_t out_size);

/**
 * Run every checked key of goal_state_json in order, one at a time, and
 * record each run with goal_store_record_check().
 *
 * Returns a JSON array of {"key", "passed", "exit_status", "output_tail"},
 * one per checked key, or NULL on error. *all_passed is true when there is
 * at least one checked key and every run in this call passed.
 */
cJSON *check_runner_run_goal(goal_store_t *store, const char *goal_id,
                             const char *goal_state_json, bool *all_passed);

/**
 * Progress of goal, reading checked keys from the ledger and unchecked keys
 * from world_state (see goap_check_progress()).
 */
GoapProgress check_runner_progress(goal_store_t *store, const Goal *goal);

/**
 * The latest result of each checked key of goal, in goal_state order:
 * {"<key>": {"passed", "exit_status", "finished_at"}} for a key that has run,
 * {"<key>": {"passed": false, "run": false}} for one that has not.
 * With include_failing_tails, a failing key also has "output_tail".
 * Returns an empty object for a goal without checks, NULL on error.
 */
cJSON *check_runner_latest_results(goal_store_t *store, const Goal *goal,
                                   bool include_failing_tails);

#endif /* CHECK_RUNNER_H */
