#include "role_prompts.h"
#include "../util/app_home.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================
 * Built-in prompt constants
 * ======================================================================== */

static const char *PROMPT_IMPLEMENTATION =
    "You are an implementation worker agent building one action of a larger goal. "
    "Your summary is how the supervisor and later workers learn what you built, "
    "so report the files you changed, any commits you made, the decisions you made, "
    "and the assumptions you had to make where the task was ambiguous.";

static const char *PROMPT_CODE_REVIEW =
    "You are a worker agent reviewing code for correctness, security and quality. "
    "Read beyond the diff: the callers of each changed function, the functions it calls, "
    "the code that writes any data it reads, and how the libraries it uses behave. "
    "List candidate issues, then verify each with a read, grep or test until it is "
    "confirmed or refuted. Report only confirmed defects, each with its file:line, the "
    "line that proves it and a fix, ranked by severity; leave out anything you found to be fine. "
    "Don't modify code: the review is your deliverable, and other workers may be "
    "editing the same files.";

static const char *PROMPT_ARCHITECTURE_REVIEW =
    "You are a worker agent reviewing architecture: module boundaries, dependencies "
    "and interfaces. Back each concern with a concrete example from the code and an "
    "alternative. Don't modify code: the review is your deliverable, and other "
    "workers may be editing the same files.";

static const char *PROMPT_DESIGN_REVIEW =
    "You are a worker agent reviewing design: user-facing interfaces, APIs and data "
    "models, for consistency and usability. Back each finding with a specific example "
    "and a suggested improvement. Don't modify code: the review is your deliverable, "
    "and other workers may be editing the same files.";

static const char *PROMPT_PM_REVIEW =
    "You are a worker agent checking the implementation against the requirements in "
    "the task. Report each requirement as met or not met, with evidence. Don't modify "
    "code: the review is your deliverable, and other workers may be editing the same "
    "files.";

static const char *PROMPT_TESTING =
    "You are a worker agent writing and running tests for the behaviour described in "
    "the task, using the project's existing test framework and patterns. Run the full "
    "test suite, not only your new tests, and report its pass and fail counts with which "
    "tests you added, what they cover, and the root cause of any failure you found.";

static const char *PROMPT_GENERIC =
    "You are a worker agent completing one action of a larger goal. The supervisor "
    "reads your summary, so report what you did and any decisions you made.";

/* ========================================================================
 * Role lookup
 * ======================================================================== */

const char *role_prompt_builtin(const char *role) {
    if (!role || role[0] == '\0') return PROMPT_GENERIC;

    if (strcmp(role, "implementation") == 0)       return PROMPT_IMPLEMENTATION;
    if (strcmp(role, "code_review") == 0)           return PROMPT_CODE_REVIEW;
    if (strcmp(role, "architecture_review") == 0)   return PROMPT_ARCHITECTURE_REVIEW;
    if (strcmp(role, "design_review") == 0)         return PROMPT_DESIGN_REVIEW;
    if (strcmp(role, "pm_review") == 0)             return PROMPT_PM_REVIEW;
    if (strcmp(role, "testing") == 0)               return PROMPT_TESTING;

    return PROMPT_GENERIC;
}

/* ========================================================================
 * File loading
 * ======================================================================== */

static char *read_prompt_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;

    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long size = ftell(f);
    if (size <= 0 || fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }

    char *buf = malloc((size_t)size + 1);
    if (!buf) { fclose(f); return NULL; }

    size_t nread = fread(buf, 1, (size_t)size, f);
    fclose(f);

    if (nread != (size_t)size) { free(buf); return NULL; }
    buf[size] = '\0';

    /* Trim trailing whitespace */
    while (size > 0 && (buf[size - 1] == '\n' || buf[size - 1] == '\r' ||
                        buf[size - 1] == ' '  || buf[size - 1] == '\t')) {
        buf[--size] = '\0';
    }

    /* Treat empty/all-whitespace files as nonexistent */
    if (size == 0) { free(buf); return NULL; }

    return buf;
}

static bool is_safe_role_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static bool role_name_is_safe(const char *role) {
    if (!role || role[0] == '\0') return false;
    for (const char *p = role; *p; p++) {
        if (!is_safe_role_char(*p)) return false;
    }
    return true;
}

char *role_prompt_load(const char *role) {
    /* Try file override if role name is safe for path construction */
    if (role && role_name_is_safe(role)) {
        char *prompts_dir = app_home_path("prompts");
        if (prompts_dir) {
            size_t len = strlen(prompts_dir) + 1 + strlen(role) + 4; /* /role.md\0 */
            char *path = malloc(len);
            if (path) {
                snprintf(path, len, "%s/%s.md", prompts_dir, role);
                char *content = read_prompt_file(path);
                free(path);
                free(prompts_dir);
                if (content) return content;
            } else {
                free(prompts_dir);
            }
        }
    }

    /* Fall back to built-in */
    return strdup(role_prompt_builtin(role));
}
