#include "goap_state.h"
#include <string.h>

bool goap_preconditions_met(const char *preconditions_json, const char *world_state_json) {
    if (preconditions_json == NULL || strcmp(preconditions_json, "[]") == 0) {
        return true;
    }

    cJSON *preconditions = cJSON_Parse(preconditions_json);
    if (preconditions == NULL) return true;
    if (!cJSON_IsArray(preconditions)) { cJSON_Delete(preconditions); return true; }
    if (cJSON_GetArraySize(preconditions) == 0) { cJSON_Delete(preconditions); return true; }

    cJSON *world_state = cJSON_Parse(world_state_json);
    if (world_state == NULL) { cJSON_Delete(preconditions); return false; }

    bool satisfied = true;
    cJSON *item = NULL;
    cJSON_ArrayForEach(item, preconditions) {
        if (!cJSON_IsString(item)) continue;
        cJSON *val = cJSON_GetObjectItemCaseSensitive(world_state, item->valuestring);
        if (val == NULL || !cJSON_IsTrue(val)) {
            satisfied = false;
            break;
        }
    }

    cJSON_Delete(preconditions);
    cJSON_Delete(world_state);
    return satisfied;
}

static const char *check_command(const cJSON *value) {
    if (!cJSON_IsObject(value)) return NULL;
    const cJSON *cmd = cJSON_GetObjectItemCaseSensitive(value, "check");
    if (!cJSON_IsString(cmd) || cmd->valuestring[0] == '\0') return NULL;
    return cmd->valuestring;
}

const char *goap_key_check(const cJSON *goal_state, const char *key) {
    if (goal_state == NULL || key == NULL) return NULL;
    return check_command(cJSON_GetObjectItemCaseSensitive(goal_state, key));
}

bool goap_goal_has_checks(const char *goal_state_json) {
    if (goal_state_json == NULL) return false;
    cJSON *goal_state = cJSON_Parse(goal_state_json);
    if (!cJSON_IsObject(goal_state)) { cJSON_Delete(goal_state); return false; }

    bool found = false;
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, goal_state) {
        if (check_command(item) != NULL) { found = true; break; }
    }
    cJSON_Delete(goal_state);
    return found;
}

static bool key_satisfied(const cJSON *goal_value, const char *key,
                          const cJSON *world_state, const cJSON *checks) {
    if (check_command(goal_value) != NULL) {
        const cJSON *latest = cJSON_GetObjectItemCaseSensitive(checks, key);
        return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(latest, "passed"));
    }
    return cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(world_state, key));
}

GoapProgress goap_check_progress(const char *goal_state_json, const char *world_state_json,
                                 const char *checks_json) {
    GoapProgress progress = { .complete = false, .satisfied = 0, .total = 0 };

    cJSON *goal_state = goal_state_json ? cJSON_Parse(goal_state_json) : NULL;
    if (goal_state == NULL || !cJSON_IsObject(goal_state)) {
        cJSON_Delete(goal_state);
        return progress;
    }

    cJSON *world_state = world_state_json ? cJSON_Parse(world_state_json) : NULL;
    cJSON *checks = checks_json ? cJSON_Parse(checks_json) : NULL;

    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, goal_state) {
        progress.total++;
        if (key_satisfied(item, item->string, world_state, checks)) {
            progress.satisfied++;
        }
    }

    progress.complete = (progress.total > 0 && progress.satisfied == progress.total);

    cJSON_Delete(goal_state);
    cJSON_Delete(world_state);
    cJSON_Delete(checks);
    return progress;
}

static const char *validate_value(const cJSON *value) {
    if (cJSON_IsTrue(value)) return NULL;
    if (!cJSON_IsObject(value)) {
        return "goal_state values must be true or {\"check\": \"<command>\"}";
    }
    if (check_command(value) == NULL) {
        return "a check must be {\"check\": \"<command>\"} with a non-empty command";
    }
    if (cJSON_GetArraySize(value) != 1) {
        return "a check object must have only the \"check\" member";
    }
    return NULL;
}

const char *goap_validate_goal_state(const cJSON *goal_state) {
    if (!cJSON_IsObject(goal_state)) return "goal_state must be an object";

    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, goal_state) {
        const char *err = validate_value(item);
        if (err != NULL) return err;
        for (const cJSON *prev = goal_state->child; prev != item; prev = prev->next) {
            if (strcmp(prev->string, item->string) == 0) {
                return "goal_state has a duplicate key";
            }
        }
    }
    return NULL;
}
