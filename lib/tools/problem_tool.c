#include "problem_tool.h"
#include "tool_param_dsl.h"
#include "tool_result_builder.h"
#include "../session/conversation_tracker.h"
#include "../ui/tui/app/ui.h"
#include "../util/app_home.h"
#include "../util/common_utils.h"
#include <cJSON.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PROBLEMS_FILE "problems.jsonl"

static void finish(tool_result_builder_t* builder, ToolResult* result) {
    ToolResult* tmp = tool_result_builder_finalize(builder);
    if (tmp) { *result = *tmp; free(tmp); }
}

static char* build_line(const char* problem, const char* details) {
    cJSON* obj = cJSON_CreateObject();
    if (obj == NULL) return NULL;

    char timestamp[32];
    time_t now = time(NULL);
    struct tm tm_utc;
    gmtime_r(&now, &tm_utc);
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%dT%H:%M:%SZ", &tm_utc);
    cJSON_AddStringToObject(obj, "timestamp", timestamp);

    const char* session_id = conversation_tracker_session_id();
    if (session_id != NULL) cJSON_AddStringToObject(obj, "session_id", session_id);

    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd)) != NULL) cJSON_AddStringToObject(obj, "cwd", cwd);

    cJSON_AddStringToObject(obj, "problem", problem);
    if (details != NULL) cJSON_AddStringToObject(obj, "details", details);

    char* line = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    return line;
}

/* Tool calls run concurrently. The mutex keeps lines from interleaving within
 * this process; one O_APPEND write per line keeps other processes (workers,
 * subagents) from splitting a line. */
static pthread_mutex_t g_append_mutex;
static pthread_once_t g_append_mutex_once = PTHREAD_ONCE_INIT;

static void init_append_mutex(void) {
    pthread_mutex_init(&g_append_mutex, NULL);
}

static int append_line(const char* path, const char* line) {
    size_t len = strlen(line);
    char* buf = malloc(len + 1);
    if (buf == NULL) return -1;
    memcpy(buf, line, len);
    buf[len] = '\n';

    pthread_once(&g_append_mutex_once, init_append_mutex);
    pthread_mutex_lock(&g_append_mutex);
    int rc = -1;
    int fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0) {
        ssize_t n;
        do {
            n = write(fd, buf, len + 1);
        } while (n < 0 && errno == EINTR);
        rc = (n == (ssize_t)(len + 1)) ? 0 : -1;
        if (close(fd) != 0) rc = -1;
    }
    pthread_mutex_unlock(&g_append_mutex);

    free(buf);
    return rc;
}

int execute_report_problem_tool_call(const ToolCall* tool_call, ToolResult* result) {
    if (tool_call == NULL || result == NULL) return -1;

    tool_result_builder_t* builder = tool_result_builder_create(tool_call->id);
    if (builder == NULL) return -1;

    char* problem = extract_string_param(tool_call->arguments, "problem");
    if (problem == NULL || problem[0] == '\0') {
        free(problem);
        tool_result_builder_set_error(builder, "Missing required parameter: problem");
        finish(builder, result);
        return 0;
    }
    char* details = extract_string_param(tool_call->arguments, "details");

    char* path = app_home_path(PROBLEMS_FILE);
    char* line = build_line(problem, details);
    if (path == NULL || line == NULL) {
        tool_result_builder_set_error(builder, "Could not record problem: out of memory");
    } else if (append_line(path, line) != 0) {
        tool_result_builder_set_error(builder, "Could not record problem: cannot write %s", path);
    } else {
        ui_notice(UI_WARN, "Problem reported: %s", problem);
        cJSON* out = cJSON_CreateObject();
        cJSON_AddBoolToObject(out, "recorded", 1);
        cJSON_AddStringToObject(out, "path", path);
        char* json = cJSON_PrintUnformatted(out);
        cJSON_Delete(out);
        if (json != NULL) {
            tool_result_builder_set_success_json(builder, json);
            free(json);
        } else {
            tool_result_builder_set_success(builder, "Problem recorded in %s", path);
        }
    }

    free(line);
    free(path);
    free(details);
    free(problem);
    finish(builder, result);
    return 0;
}

static const ParamDef REPORT_PROBLEM_PARAMS[] = {
    {
        .name = "problem",
        .type = "string",
        .description = "One-line summary of what is wrong",
        .required = 1,
    },
    {
        .name = "details",
        .type = "string",
        .description = "What you tried, what happened, and anything the user needs to fix it",
        .required = 0,
    },
};

static const ToolDef REPORT_PROBLEM_DEF = {
    .name = "report_problem",
    .description = "Record a problem with your task or environment that the user should know "
                   "about: a missing file, a credential that doesn't work, a tool that fails "
                   "without an error, or instructions that contradict each other. Reports are "
                   "saved for the user to review; carry on with whatever work you still can.",
    .params = REPORT_PROBLEM_PARAMS,
    .param_count = 2,
    .execute = execute_report_problem_tool_call,
};

int register_problem_tool(ToolRegistry* registry) {
    if (registry == NULL) return -1;
    return register_tool_from_def(registry, &REPORT_PROBLEM_DEF);
}
