#ifndef GOAP_STATE_H
#define GOAP_STATE_H

#include <stdbool.h>
#include <cJSON.h>

typedef struct {
    bool complete;
    int satisfied;
    int total;
} GoapProgress;

/**
 * Check if all preconditions (JSON array of string keys) are satisfied
 * in the world state (JSON object with boolean values).
 *
 * Returns true if preconditions is NULL, empty, or all keys are true in world_state.
 */
bool goap_preconditions_met(const char *preconditions_json, const char *world_state_json);

/**
 * Check progress of a goal against its goal_state assertions.
 *
 * A goal_state value of {"check": "<command>"} makes the key checked: it is
 * satisfied when checks_json (from goal_store_latest_checks()) maps it to an
 * object whose "passed" is true. world_state is never read for a checked key.
 * Any other value makes the key unchecked: it is satisfied when world_state
 * maps it to true. All key lookups are case-sensitive.
 *
 * complete is true when goal_state has at least one key and every key is
 * satisfied. checks_json may be NULL.
 */
GoapProgress goap_check_progress(const char *goal_state_json, const char *world_state_json,
                                 const char *checks_json);

/**
 * The check command for key, or NULL when key is absent or unchecked.
 * The returned string is owned by goal_state.
 */
const char *goap_key_check(const cJSON *goal_state, const char *key);

/** True when goal_state_json parses and has at least one checked key. */
bool goap_goal_has_checks(const char *goal_state_json);

/**
 * Validate a goal_state submitted to create_goal: an object whose values are
 * each true or {"check": <non-empty string>}, with no duplicate keys.
 * Returns NULL when valid, otherwise a static error message.
 */
const char *goap_validate_goal_state(const cJSON *goal_state);

#endif /* GOAP_STATE_H */
