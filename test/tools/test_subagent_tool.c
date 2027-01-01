#include "../../test/unity/unity.h"
#include "lib/tools/subagent_tool.h"
#include "lib/tools/subagent_process.h"
#include "lib/ui/output_formatter.h"
#include "lib/tools/messaging_tool.h"
#include "lib/ipc/message_store.h"
#include "lib/util/interrupt.h"
#include "services/services.h"
#include "util/config.h"
#include "util/app_home.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

static message_store_t* g_store = NULL;

/**
 * Helper: Create a mock subagent that exits quickly without real LLM calls.
 * Forks a child that writes mock output to a pipe and exits with given status.
 * Returns 0 on success, -1 on failure.
 */
static int spawn_mock_subagent(SubagentManager *manager, const char *mock_output,
                                int exit_code, int delay_ms, char *id_out) {
    if (manager == NULL || id_out == NULL) return -1;
    if (manager->subagents.count >= (size_t)manager->max_subagents) return -1;

    // Create pipe for output
    int pipefd[2];
    if (pipe(pipefd) == -1) return -1;

    // Generate a simple ID
    snprintf(id_out, SUBAGENT_ID_LENGTH + 1, "%016lx", (unsigned long)time(NULL) ^ (unsigned long)getpid());

    pid_t pid = fork();
    if (pid == -1) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }

    if (pid == 0) {
        // Child process - mock subagent
        close(pipefd[0]);  // Close read end

        if (delay_ms > 0) {
            usleep(delay_ms * 1000);
        }

        if (mock_output != NULL) {
            write(pipefd[1], mock_output, strlen(mock_output));
        }

        close(pipefd[1]);
        _exit(exit_code);
    }

    // Parent
    close(pipefd[1]);  // Close write end

    // Create subagent entry
    Subagent sub;
    memset(&sub, 0, sizeof(sub));
    strncpy(sub.id, id_out, SUBAGENT_ID_LENGTH);
    sub.id[SUBAGENT_ID_LENGTH] = '\0';
    sub.pid = pid;
    sub.status = SUBAGENT_STATUS_RUNNING;
    sub.stdout_pipe[0] = pipefd[0];
    sub.stdout_pipe[1] = -1;
    sub.task = strdup("mock task");
    sub.timeout_seconds = manager->timeout_seconds;
    sub.start_time = time(NULL);

    SubagentArray_push(&manager->subagents, sub);
    return 0;
}

void setUp(void) {
    // Initialize config for each test
    config_init();
    app_home_init(NULL);
    g_store = message_store_create(NULL);
}

void tearDown(void) {
    // Clean up config after each test
    config_cleanup();
    messaging_tool_cleanup();
    if (g_store) {
        message_store_destroy(g_store);
        g_store = NULL;
    }
    app_home_cleanup();
}

void test_subagent_manager_init_defaults(void) {
    SubagentManager manager;
    memset(&manager, 0xFF, sizeof(manager));  // Fill with garbage

    int result = subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);

    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_INT(0, (int)manager.subagents.count);
    TEST_ASSERT_EQUAL_INT(0, manager.subagents.count);
    TEST_ASSERT_EQUAL_INT(5, manager.max_subagents);  // Default
    TEST_ASSERT_EQUAL_INT(3600, manager.timeout_seconds);  // Default: 60 minutes
    TEST_ASSERT_EQUAL_INT(0, manager.is_subagent_process);

    subagent_manager_cleanup(&manager);
}

void test_subagent_manager_init_with_config(void) {
    SubagentManager manager;

    int result = subagent_manager_init_with_config(&manager, 10, 600);

    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_INT(0, (int)manager.subagents.count);
    TEST_ASSERT_EQUAL_INT(0, manager.subagents.count);
    TEST_ASSERT_EQUAL_INT(10, manager.max_subagents);
    TEST_ASSERT_EQUAL_INT(600, manager.timeout_seconds);
    TEST_ASSERT_EQUAL_INT(0, manager.is_subagent_process);

    subagent_manager_cleanup(&manager);
}

void test_subagent_timeout_from_config(void) {
    agent_config_t *cfg = config_get();
    TEST_ASSERT_NOT_NULL(cfg);
    int saved = cfg->subagent_timeout;

    cfg->subagent_timeout = 3600;
    TEST_ASSERT_EQUAL_INT(3600, subagent_timeout_from_config());

    SubagentManager manager;
    TEST_ASSERT_EQUAL_INT(0, subagent_manager_init_with_config(
        &manager, SUBAGENT_MAX_DEFAULT, subagent_timeout_from_config()));
    TEST_ASSERT_EQUAL_INT(3600, manager.timeout_seconds);
    subagent_manager_cleanup(&manager);

    /* 0 disables the timeout for every subagent. */
    cfg->subagent_timeout = 0;
    TEST_ASSERT_EQUAL_INT(0, subagent_timeout_from_config());

    /* Long runs are accepted: no upper cap on the configured timeout. */
    cfg->subagent_timeout = 86400;
    TEST_ASSERT_EQUAL_INT(86400, subagent_timeout_from_config());

    /* Negative config values fall back to the compiled-in default. */
    cfg->subagent_timeout = -1;
    TEST_ASSERT_EQUAL_INT(SUBAGENT_TIMEOUT_DEFAULT, subagent_timeout_from_config());

    cfg->subagent_timeout = saved;
}

void test_subagent_default_timeout_is_one_hour(void) {
    TEST_ASSERT_EQUAL_INT(3600, SUBAGENT_TIMEOUT_DEFAULT);
}

void test_subagent_config_set_timeout_zero_is_no_timeout(void) {
    agent_config_t *cfg = config_get();
    TEST_ASSERT_NOT_NULL(cfg);
    int saved = cfg->subagent_timeout;

    TEST_ASSERT_EQUAL_INT(0, config_set("subagent_timeout", "0"));
    TEST_ASSERT_EQUAL_INT(0, config_get_int("subagent_timeout", -1));

    TEST_ASSERT_EQUAL_INT(0, config_set("subagent_timeout", "7200"));
    TEST_ASSERT_EQUAL_INT(7200, config_get_int("subagent_timeout", -1));

    /* Negative values are ignored; the current value stays. */
    TEST_ASSERT_EQUAL_INT(0, config_set("subagent_timeout", "-5"));
    TEST_ASSERT_EQUAL_INT(7200, config_get_int("subagent_timeout", -1));

    /* Fractions, garbage and out-of-range values are ignored too, not
     * truncated to 0 (which would silently disable the timeout). */
    TEST_ASSERT_EQUAL_INT(0, config_set("subagent_timeout", "1.5"));
    TEST_ASSERT_EQUAL_INT(7200, config_get_int("subagent_timeout", -1));
    TEST_ASSERT_EQUAL_INT(0, config_set("subagent_timeout", "abc"));
    TEST_ASSERT_EQUAL_INT(7200, config_get_int("subagent_timeout", -1));
    TEST_ASSERT_EQUAL_INT(0, config_set("subagent_timeout", "2147483648"));
    TEST_ASSERT_EQUAL_INT(7200, config_get_int("subagent_timeout", -1));

    cfg->subagent_timeout = saved;
}

void test_subagent_manager_init_null_pointer(void) {
    int result = subagent_manager_init_with_config(NULL, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    TEST_ASSERT_EQUAL_INT(-1, result);

    result = subagent_manager_init_with_config(NULL, 5, 300);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

void test_subagent_manager_init_clamps_values(void) {
    SubagentManager manager;

    // Test clamping max_subagents (too low)
    int result = subagent_manager_init_with_config(&manager, 0, 300);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_INT(5, manager.max_subagents);  // Should be clamped to default
    subagent_manager_cleanup(&manager);

    // Test clamping max_subagents (too high)
    result = subagent_manager_init_with_config(&manager, 100, 300);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_INT(20, manager.max_subagents);  // Should be clamped to 20
    subagent_manager_cleanup(&manager);

    // 0 means no timeout
    result = subagent_manager_init_with_config(&manager, 5, 0);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_INT(0, manager.timeout_seconds);
    subagent_manager_cleanup(&manager);

    // A negative timeout falls back to the default
    result = subagent_manager_init_with_config(&manager, 5, -10);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_INT(SUBAGENT_TIMEOUT_DEFAULT, manager.timeout_seconds);
    subagent_manager_cleanup(&manager);

    // No upper clamp on an explicit timeout
    result = subagent_manager_init_with_config(&manager, 5, 7200);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_INT(7200, manager.timeout_seconds);
    subagent_manager_cleanup(&manager);
}

void test_subagent_manager_cleanup_null(void) {
    // Should not crash
    subagent_manager_cleanup(NULL);
}

void test_subagent_manager_cleanup_empty(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);

    // Should handle empty manager gracefully
    subagent_manager_cleanup(&manager);

    TEST_ASSERT_EQUAL_INT(0, (int)manager.subagents.count);
    TEST_ASSERT_EQUAL_INT(0, manager.subagents.count);
}

void test_generate_subagent_id(void) {
    char id1[SUBAGENT_ID_LENGTH + 1];
    char id2[SUBAGENT_ID_LENGTH + 1];

    generate_subagent_id(id1);
    generate_subagent_id(id2);

    // Check length
    TEST_ASSERT_EQUAL_INT(SUBAGENT_ID_LENGTH, strlen(id1));
    TEST_ASSERT_EQUAL_INT(SUBAGENT_ID_LENGTH, strlen(id2));

    // Check that IDs are hex characters only
    for (int i = 0; i < SUBAGENT_ID_LENGTH; i++) {
        TEST_ASSERT_TRUE((id1[i] >= '0' && id1[i] <= '9') ||
                         (id1[i] >= 'a' && id1[i] <= 'f'));
        TEST_ASSERT_TRUE((id2[i] >= '0' && id2[i] <= '9') ||
                         (id2[i] >= 'a' && id2[i] <= 'f'));
    }

    // Check that IDs are different (extremely unlikely to be the same)
    TEST_ASSERT_TRUE(strcmp(id1, id2) != 0);
}

void test_generate_subagent_id_uniqueness(void) {
    // Generate 100 IDs and check they're all unique
    char ids[100][SUBAGENT_ID_LENGTH + 1];

    for (int i = 0; i < 100; i++) {
        generate_subagent_id(ids[i]);
    }

    // Check all pairs are unique
    for (int i = 0; i < 100; i++) {
        for (int j = i + 1; j < 100; j++) {
            TEST_ASSERT_TRUE(strcmp(ids[i], ids[j]) != 0);
        }
    }
}

void test_subagent_status_to_string(void) {
    TEST_ASSERT_EQUAL_STRING("pending", subagent_status_to_string(SUBAGENT_STATUS_PENDING));
    TEST_ASSERT_EQUAL_STRING("running", subagent_status_to_string(SUBAGENT_STATUS_RUNNING));
    TEST_ASSERT_EQUAL_STRING("completed", subagent_status_to_string(SUBAGENT_STATUS_COMPLETED));
    TEST_ASSERT_EQUAL_STRING("failed", subagent_status_to_string(SUBAGENT_STATUS_FAILED));
    TEST_ASSERT_EQUAL_STRING("timeout", subagent_status_to_string(SUBAGENT_STATUS_TIMEOUT));
    TEST_ASSERT_EQUAL_STRING("unknown", subagent_status_to_string((SubagentStatus)99));
}

void test_cleanup_subagent_null(void) {
    // Should not crash
    cleanup_subagent(NULL, NULL);
}

void test_cleanup_subagent_empty(void) {
    Subagent sub;
    memset(&sub, 0, sizeof(sub));
    sub.stdout_pipe[0] = -1;
    sub.stdout_pipe[1] = -1;

    // Should handle empty subagent gracefully
    cleanup_subagent(&sub, NULL);

    TEST_ASSERT_NULL(sub.task);
    TEST_ASSERT_NULL(sub.context);
    TEST_ASSERT_NULL(sub.output);
    TEST_ASSERT_NULL(sub.result);
    TEST_ASSERT_NULL(sub.error);
}

void test_cleanup_subagent_with_data(void) {
    Subagent sub;
    memset(&sub, 0, sizeof(sub));
    sub.stdout_pipe[0] = -1;
    sub.stdout_pipe[1] = -1;

    // Allocate some data
    sub.task = strdup("test task");
    sub.context = strdup("test context");
    sub.output = strdup("test output");
    sub.output_len = strlen(sub.output);
    sub.result = strdup("test result");
    sub.error = strdup("test error");

    // Clean up
    cleanup_subagent(&sub, NULL);

    TEST_ASSERT_NULL(sub.task);
    TEST_ASSERT_NULL(sub.context);
    TEST_ASSERT_NULL(sub.output);
    TEST_ASSERT_NULL(sub.result);
    TEST_ASSERT_NULL(sub.error);
    TEST_ASSERT_EQUAL_INT(0, sub.output_len);
}

void test_subagent_find_by_id_empty(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);

    Subagent *found = subagent_find_by_id(&manager, "abc123");
    TEST_ASSERT_NULL(found);

    subagent_manager_cleanup(&manager);
}

void test_subagent_find_by_id_null_params(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);

    TEST_ASSERT_NULL(subagent_find_by_id(NULL, "abc123"));
    TEST_ASSERT_NULL(subagent_find_by_id(&manager, NULL));

    subagent_manager_cleanup(&manager);
}

void test_subagent_poll_all_empty(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);

    int changed = subagent_poll_all(&manager);
    TEST_ASSERT_EQUAL_INT(0, changed);

    subagent_manager_cleanup(&manager);
}

void test_subagent_poll_all_null(void) {
    int changed = subagent_poll_all(NULL);
    TEST_ASSERT_EQUAL_INT(-1, changed);
}

void test_read_subagent_output_nonblocking_null(void) {
    int result = read_subagent_output_nonblocking(NULL);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

void test_read_subagent_output_null(void) {
    int result = read_subagent_output(NULL);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

void test_read_subagent_output_invalid_pipe(void) {
    Subagent sub;
    memset(&sub, 0, sizeof(sub));
    sub.stdout_pipe[0] = -1;

    int result = read_subagent_output_nonblocking(&sub);
    TEST_ASSERT_EQUAL_INT(-1, result);

    result = read_subagent_output(&sub);
    TEST_ASSERT_EQUAL_INT(-1, result);
}

void test_read_subagent_output_from_pipe(void) {
    int pipefd[2];
    TEST_ASSERT_EQUAL_INT(0, pipe(pipefd));

    Subagent sub;
    memset(&sub, 0, sizeof(sub));
    sub.stdout_pipe[0] = pipefd[0];
    sub.stdout_pipe[1] = pipefd[1];

    // Write some data to the pipe
    const char *test_data = "Hello, subagent!";
    write(pipefd[1], test_data, strlen(test_data));
    close(pipefd[1]);  // Close write end to signal EOF

    // Read the data
    int result = read_subagent_output(&sub);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_NOT_NULL(sub.output);
    TEST_ASSERT_EQUAL_STRING(test_data, sub.output);
    TEST_ASSERT_EQUAL_INT(strlen(test_data), sub.output_len);

    cleanup_subagent(&sub, NULL);
}

// =========================================================================
// subagent_spawn() tests
// =========================================================================

void test_subagent_spawn_null_params(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    char id[SUBAGENT_ID_LENGTH + 1];

    // Null manager
    TEST_ASSERT_EQUAL_INT(-1, subagent_spawn(NULL, "task", NULL, NULL, NULL, id));

    // Null task
    TEST_ASSERT_EQUAL_INT(-1, subagent_spawn(&manager, NULL, NULL, NULL, NULL, id));

    // Null id output
    TEST_ASSERT_EQUAL_INT(-1, subagent_spawn(&manager, "task", NULL, NULL, NULL, NULL));

    subagent_manager_cleanup(&manager);
}

void test_subagent_spawn_prevents_nesting(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    char id[SUBAGENT_ID_LENGTH + 1];

    // Set the is_subagent_process flag
    manager.is_subagent_process = 1;

    // Should fail because we're already in a subagent
    int result = subagent_spawn(&manager, "test task", NULL, NULL, NULL, id);
    TEST_ASSERT_EQUAL_INT(-1, result);
    TEST_ASSERT_EQUAL_INT(0, manager.subagents.count);

    subagent_manager_cleanup(&manager);
}

void test_subagent_spawn_respects_max_limit(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, 2, 300);  // Max 2 subagents
    char id[SUBAGENT_ID_LENGTH + 1];

    // Manually create two "subagents" in the array to simulate being at limit
    Subagent dummy1 = {0};
    Subagent dummy2 = {0};
    SubagentArray_push(&manager.subagents, dummy1);
    SubagentArray_push(&manager.subagents, dummy2);

    // Try to spawn - should fail
    int result = subagent_spawn(&manager, "test task", NULL, NULL, NULL, id);
    TEST_ASSERT_EQUAL_INT(-1, result);
    TEST_ASSERT_EQUAL_INT(2, (int)manager.subagents.count);  // Count unchanged

    // Clean up
    SubagentArray_destroy(&manager.subagents);
}

void test_subagent_spawn_ignores_completed(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, 2, 300);  // Max 2 concurrent
    char id[SUBAGENT_ID_LENGTH + 1];

    // Two finished subagents retained for status lookups must not
    // consume the concurrent-spawn budget.
    Subagent done1 = {0};
    Subagent done2 = {0};
    done1.status = SUBAGENT_STATUS_COMPLETED;
    done2.status = SUBAGENT_STATUS_FAILED;
    SubagentArray_push(&manager.subagents, done1);
    SubagentArray_push(&manager.subagents, done2);

    int result = subagent_spawn(&manager, "test task", NULL, NULL, NULL, id);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_INT(3, (int)manager.subagents.count);
    TEST_ASSERT_EQUAL_INT(SUBAGENT_STATUS_RUNNING, manager.subagents.data[2].status);

    subagent_manager_cleanup(&manager);
}

void test_subagent_spawn_basic(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    char id[SUBAGENT_ID_LENGTH + 1];
    memset(id, 0, sizeof(id));

    // Spawn a subagent
    // Note: This will fork a process that tries to run scaffold --subagent
    // The process will likely fail/exit quickly since --subagent isn't fully implemented
    int result = subagent_spawn(&manager, "test task", NULL, NULL, NULL, id);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Verify the subagent was created
    TEST_ASSERT_EQUAL_INT(1, manager.subagents.count);
    TEST_ASSERT_NOT_NULL(manager.subagents.data);

    // Verify the ID was returned
    TEST_ASSERT_EQUAL_INT(SUBAGENT_ID_LENGTH, strlen(id));

    // Verify subagent fields
    Subagent *sub = &manager.subagents.data[0];
    TEST_ASSERT_EQUAL_STRING(id, sub->id);
    TEST_ASSERT_TRUE(sub->pid > 0);
    TEST_ASSERT_EQUAL_INT(SUBAGENT_STATUS_RUNNING, sub->status);
    TEST_ASSERT_TRUE(sub->stdout_pipe[0] > 0);
    TEST_ASSERT_EQUAL_STRING("test task", sub->task);
    TEST_ASSERT_NULL(sub->context);
    TEST_ASSERT_TRUE(sub->start_time > 0);
    TEST_ASSERT_EQUAL_INT(SUBAGENT_TIMEOUT_DEFAULT, sub->timeout_seconds);  // Inherits manager

    // Let the process complete (it will fail since --subagent isn't handled)
    usleep(100000);  // 100ms

    subagent_manager_cleanup(&manager);
}

void test_subagent_spawn_with_context(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    char id[SUBAGENT_ID_LENGTH + 1];
    memset(id, 0, sizeof(id));

    // Spawn a subagent with context
    int result = subagent_spawn(&manager, "test task", "some context", NULL, NULL, id);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Verify the subagent was created with context
    TEST_ASSERT_EQUAL_INT(1, manager.subagents.count);
    Subagent *sub = &manager.subagents.data[0];
    TEST_ASSERT_EQUAL_STRING("test task", sub->task);
    TEST_ASSERT_EQUAL_STRING("some context", sub->context);

    usleep(100000);  // 100ms
    subagent_manager_cleanup(&manager);
}

void test_subagent_spawn_empty_context_treated_as_null(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    char id[SUBAGENT_ID_LENGTH + 1];
    memset(id, 0, sizeof(id));

    // Spawn with empty context (should be treated as NULL)
    int result = subagent_spawn(&manager, "test task", "", NULL, NULL, id);
    TEST_ASSERT_EQUAL_INT(0, result);

    Subagent *sub = &manager.subagents.data[0];
    TEST_ASSERT_NULL(sub->context);  // Empty string treated as NULL

    usleep(100000);  // 100ms
    subagent_manager_cleanup(&manager);
}

void test_subagent_spawn_multiple(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, 5, 300);
    char id1[SUBAGENT_ID_LENGTH + 1];
    char id2[SUBAGENT_ID_LENGTH + 1];
    char id3[SUBAGENT_ID_LENGTH + 1];

    // Spawn multiple subagents
    TEST_ASSERT_EQUAL_INT(0, subagent_spawn(&manager, "task 1", NULL, NULL, NULL, id1));
    TEST_ASSERT_EQUAL_INT(0, subagent_spawn(&manager, "task 2", "ctx 2", NULL, NULL, id2));
    TEST_ASSERT_EQUAL_INT(0, subagent_spawn(&manager, "task 3", NULL, NULL, NULL, id3));

    TEST_ASSERT_EQUAL_INT(3, manager.subagents.count);

    // Verify all IDs are different
    TEST_ASSERT_TRUE(strcmp(id1, id2) != 0);
    TEST_ASSERT_TRUE(strcmp(id2, id3) != 0);
    TEST_ASSERT_TRUE(strcmp(id1, id3) != 0);

    // Verify we can find each subagent
    TEST_ASSERT_NOT_NULL(subagent_find_by_id(&manager, id1));
    TEST_ASSERT_NOT_NULL(subagent_find_by_id(&manager, id2));
    TEST_ASSERT_NOT_NULL(subagent_find_by_id(&manager, id3));

    usleep(100000);  // 100ms
    subagent_manager_cleanup(&manager);
}

void test_subagent_spawn_and_poll(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    char id[SUBAGENT_ID_LENGTH + 1];

    // Spawn a subagent
    int result = subagent_spawn(&manager, "test task", NULL, NULL, NULL, id);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Initial status should be running
    Subagent *sub = subagent_find_by_id(&manager, id);
    TEST_ASSERT_NOT_NULL(sub);
    TEST_ASSERT_EQUAL_INT(SUBAGENT_STATUS_RUNNING, sub->status);

    // Wait for process to complete (it will fail since --subagent isn't handled)
    usleep(200000);  // 200ms

    // Poll should detect the status change
    int changed = subagent_poll_all(&manager);
    TEST_ASSERT_TRUE(changed >= 0);  // May or may not have changed depending on timing

    // Give it more time and poll again
    usleep(200000);  // 200ms
    subagent_poll_all(&manager);

    // After polling, status should be either FAILED or COMPLETED
    // (FAILED is expected since --subagent isn't fully implemented)
    TEST_ASSERT_TRUE(sub->status == SUBAGENT_STATUS_FAILED ||
                     sub->status == SUBAGENT_STATUS_COMPLETED ||
                     sub->status == SUBAGENT_STATUS_RUNNING);

    subagent_manager_cleanup(&manager);
}

void test_subagent_spawn_with_timeout_override(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, 1800);
    char id[SUBAGENT_ID_LENGTH + 1];

    /* Negative override inherits the manager's timeout. */
    TEST_ASSERT_EQUAL_INT(0, subagent_spawn_with_timeout(
        &manager, "task inherit", NULL, NULL, NULL, -1, id));
    TEST_ASSERT_EQUAL_INT(1800, manager.subagents.data[0].timeout_seconds);

    /* 0 removes the timeout for that subagent only. */
    TEST_ASSERT_EQUAL_INT(0, subagent_spawn_with_timeout(
        &manager, "task forever", NULL, NULL, NULL, 0, id));
    TEST_ASSERT_EQUAL_INT(0, manager.subagents.data[1].timeout_seconds);

    /* Any positive value is accepted, including past the old 1-hour cap. */
    TEST_ASSERT_EQUAL_INT(0, subagent_spawn_with_timeout(
        &manager, "task long", NULL, NULL, NULL, 7200, id));
    TEST_ASSERT_EQUAL_INT(7200, manager.subagents.data[2].timeout_seconds);
    TEST_ASSERT_EQUAL_INT(1800, manager.timeout_seconds);  // Manager default unchanged

    usleep(200000);  // Let spawned processes complete
    subagent_manager_cleanup(&manager);
}

void test_subagent_poll_uses_per_subagent_timeout(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, 5, 1);  // Manager timeout: 1s
    char id[SUBAGENT_ID_LENGTH + 1];

    // Mock subagent still running 5s from now
    TEST_ASSERT_EQUAL_INT(0, spawn_mock_subagent(&manager, "still working", 0, 5000, id));
    Subagent *sub = subagent_find_by_id(&manager, id);
    TEST_ASSERT_NOT_NULL(sub);

    // timeout 0 = no timeout: not killed even long past the manager's timeout
    sub->timeout_seconds = 0;
    sub->start_time = time(NULL) - 3600;
    TEST_ASSERT_EQUAL_INT(0, subagent_poll_all(&manager));
    TEST_ASSERT_EQUAL_INT(SUBAGENT_STATUS_RUNNING, sub->status);

    // Its own timeout is honoured regardless of the manager's
    sub->timeout_seconds = 60;
    TEST_ASSERT_EQUAL_INT(1, subagent_poll_all(&manager));
    TEST_ASSERT_EQUAL_INT(SUBAGENT_STATUS_TIMEOUT, sub->status);

    subagent_manager_cleanup(&manager);
}

void test_subagent_get_status_nowait_uses_per_subagent_timeout(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, 5, 1);  // Manager timeout: 1s
    char id[SUBAGENT_ID_LENGTH + 1];

    TEST_ASSERT_EQUAL_INT(0, spawn_mock_subagent(&manager, "still working", 0, 5000, id));
    Subagent *sub = subagent_find_by_id(&manager, id);
    TEST_ASSERT_NOT_NULL(sub);

    sub->timeout_seconds = 0;
    sub->start_time = time(NULL) - 3600;

    SubagentStatus status;
    char *result_str = NULL;
    char *error_str = NULL;
    TEST_ASSERT_EQUAL_INT(0, subagent_get_status(&manager, id, 0, &status,
                                                 &result_str, &error_str));
    TEST_ASSERT_EQUAL_INT(SUBAGENT_STATUS_RUNNING, status);
    free(result_str);
    free(error_str);
    result_str = NULL;
    error_str = NULL;

    sub->timeout_seconds = 60;
    TEST_ASSERT_EQUAL_INT(0, subagent_get_status(&manager, id, 0, &status,
                                                 &result_str, &error_str));
    TEST_ASSERT_EQUAL_INT(SUBAGENT_STATUS_TIMEOUT, status);
    free(result_str);
    free(error_str);

    subagent_manager_cleanup(&manager);
}

/* Ctrl+C: running subagents are killed, marked failed and not notified. */
void test_subagent_cancel_all_kills_running_without_notifying(void) {
    messaging_tool_set_agent_id("parent-cancel");
    Services* svc = services_create_empty();
    TEST_ASSERT_NOT_NULL(svc);
    svc->message_store = g_store;
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, 5, 60);
    manager.services = svc;
    char id1[SUBAGENT_ID_LENGTH + 1];
    char id2[SUBAGENT_ID_LENGTH + 1];
    TEST_ASSERT_EQUAL_INT(0, spawn_mock_subagent(&manager, "late", 0, 30000, id1));
    TEST_ASSERT_EQUAL_INT(0, spawn_mock_subagent(&manager, "late", 0, 30000, id2));
    const pid_t pid1 = manager.subagents.data[0].pid;
    const pid_t pid2 = manager.subagents.data[1].pid;

    TEST_ASSERT_EQUAL_INT(2, subagent_cancel_all(&manager));

    for (size_t i = 0; i < manager.subagents.count; i++) {
        TEST_ASSERT_EQUAL_INT(SUBAGENT_STATUS_FAILED, manager.subagents.data[i].status);
        TEST_ASSERT_NOT_NULL(manager.subagents.data[i].error);
        TEST_ASSERT_NOT_NULL(strstr(manager.subagents.data[i].error, "Interrupted by user"));
    }
    int st = 0;
    errno = 0;
    TEST_ASSERT_EQUAL_INT(-1, waitpid(pid1, &st, WNOHANG));
    TEST_ASSERT_EQUAL_INT(ECHILD, errno);
    errno = 0;
    TEST_ASSERT_EQUAL_INT(-1, waitpid(pid2, &st, WNOHANG));
    TEST_ASSERT_EQUAL_INT(ECHILD, errno);
    TEST_ASSERT_EQUAL_INT(0, subagent_poll_all(&manager));
    size_t msg_count = 0;
    DirectMessage** msgs = message_receive_direct(g_store, "parent-cancel", 10, &msg_count);
    TEST_ASSERT_EQUAL_size_t(0, msg_count);
    direct_message_free_list(msgs, msg_count);

    subagent_manager_cleanup(&manager);
    svc->message_store = NULL;
    services_destroy(svc);
}

/* A waiting subagent_status(wait=true) returns as soon as the interrupt is
 * raised, killing the subagent instead of waiting for it to finish. */
void test_subagent_get_status_wait_returns_on_interrupt(void) {
    messaging_tool_set_agent_id("parent-wait-interrupt");
    Services* svc = services_create_empty();
    TEST_ASSERT_NOT_NULL(svc);
    svc->message_store = g_store;
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, 5, 60);
    manager.services = svc;
    char id[SUBAGENT_ID_LENGTH + 1];
    TEST_ASSERT_EQUAL_INT(0, spawn_mock_subagent(&manager, "late", 0, 30000, id));
    interrupt_clear();
    interrupt_handler_trigger();

    SubagentStatus status = SUBAGENT_STATUS_RUNNING;
    char* result_str = NULL;
    char* error_str = NULL;
    TEST_ASSERT_EQUAL_INT(0, subagent_get_status(&manager, id, 1, &status,
                                                 &result_str, &error_str));
    TEST_ASSERT_EQUAL_INT(SUBAGENT_STATUS_FAILED, status);
    TEST_ASSERT_NOT_NULL(error_str);
    TEST_ASSERT_NOT_NULL(strstr(error_str, "Interrupted by user"));
    free(result_str);
    free(error_str);
    interrupt_clear();
    /* A cancelled wait must not send the parent a completion notice. */
    size_t msg_count = 0;
    DirectMessage** msgs = message_receive_direct(g_store, "parent-wait-interrupt", 10, &msg_count);
    TEST_ASSERT_EQUAL_size_t(0, msg_count);
    direct_message_free_list(msgs, msg_count);

    subagent_manager_cleanup(&manager);
    svc->message_store = NULL;
    services_destroy(svc);
}

void test_subagent_get_status_wait_uses_per_subagent_timeout(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, 5, 1);  // Manager timeout: 1s
    char id[SUBAGENT_ID_LENGTH + 1];

    // Mock subagent finishes after 100ms, well inside the wait loop
    TEST_ASSERT_EQUAL_INT(0, spawn_mock_subagent(&manager, "done", 0, 100, id));
    Subagent *sub = subagent_find_by_id(&manager, id);
    TEST_ASSERT_NOT_NULL(sub);

    // No timeout for this subagent; a 1s manager timeout would otherwise kill it
    sub->timeout_seconds = 0;
    sub->start_time = time(NULL) - 3600;

    SubagentStatus status;
    char *result_str = NULL;
    char *error_str = NULL;
    TEST_ASSERT_EQUAL_INT(0, subagent_get_status(&manager, id, 1, &status,
                                                 &result_str, &error_str));
    TEST_ASSERT_EQUAL_INT(SUBAGENT_STATUS_COMPLETED, status);
    free(result_str);
    free(error_str);

    subagent_manager_cleanup(&manager);
}

// =========================================================================
// subagent_get_status() tests
// =========================================================================

void test_subagent_get_status_null_params(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    SubagentStatus status;
    char *result_str = NULL;
    char *error_str = NULL;

    // Null manager
    TEST_ASSERT_EQUAL_INT(-1, subagent_get_status(NULL, "abc123", 0, &status, &result_str, &error_str));

    // Null subagent_id
    TEST_ASSERT_EQUAL_INT(-1, subagent_get_status(&manager, NULL, 0, &status, &result_str, &error_str));

    // Null status
    TEST_ASSERT_EQUAL_INT(-1, subagent_get_status(&manager, "abc123", 0, NULL, &result_str, &error_str));

    subagent_manager_cleanup(&manager);
}

void test_subagent_get_status_not_found(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    SubagentStatus status;
    char *result_str = NULL;
    char *error_str = NULL;

    // Query non-existent subagent
    int result = subagent_get_status(&manager, "nonexistent1234", 0, &status, &result_str, &error_str);
    TEST_ASSERT_EQUAL_INT(-1, result);
    TEST_ASSERT_EQUAL_INT(SUBAGENT_STATUS_FAILED, status);
    TEST_ASSERT_NULL(result_str);
    TEST_ASSERT_NOT_NULL(error_str);
    TEST_ASSERT_TRUE(strstr(error_str, "not found") != NULL);

    free(error_str);
    subagent_manager_cleanup(&manager);
}

void test_subagent_get_status_running_nowait(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    char id[SUBAGENT_ID_LENGTH + 1];
    SubagentStatus status;
    char *result_str = NULL;
    char *error_str = NULL;

    // Spawn a subagent
    int result = subagent_spawn(&manager, "test task", NULL, NULL, NULL, id);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Query immediately - should be running
    result = subagent_get_status(&manager, id, 0, &status, &result_str, &error_str);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Status should be running (or possibly already failed if the process died very quickly)
    TEST_ASSERT_TRUE(status == SUBAGENT_STATUS_RUNNING ||
                     status == SUBAGENT_STATUS_FAILED);

    if (result_str) free(result_str);
    if (error_str) free(error_str);

    usleep(200000);  // Let process complete
    subagent_manager_cleanup(&manager);
}

void test_subagent_get_status_after_completion(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    char id[SUBAGENT_ID_LENGTH + 1];
    SubagentStatus status;
    char *result_str = NULL;
    char *error_str = NULL;

    // Spawn a mock subagent that exits quickly (no real LLM calls)
    int result = spawn_mock_subagent(&manager, "mock output", 0, 50, id);
    TEST_ASSERT_EQUAL_INT(0, result);

    // First, wait for completion using blocking mode
    result = subagent_get_status(&manager, id, 1, &status, &result_str, &error_str);
    TEST_ASSERT_EQUAL_INT(0, result);
    if (result_str) { free(result_str); result_str = NULL; }
    if (error_str) { free(error_str); error_str = NULL; }

    // Now query again non-blocking - should return cached terminal state
    result = subagent_get_status(&manager, id, 0, &status, &result_str, &error_str);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_TRUE(status == SUBAGENT_STATUS_COMPLETED ||
                     status == SUBAGENT_STATUS_FAILED ||
                     status == SUBAGENT_STATUS_TIMEOUT);

    if (result_str) free(result_str);
    if (error_str) free(error_str);

    subagent_manager_cleanup(&manager);
}

void test_subagent_get_status_wait(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    char id[SUBAGENT_ID_LENGTH + 1];
    SubagentStatus status;
    char *result_str = NULL;
    char *error_str = NULL;

    // Spawn a mock subagent that exits quickly (no real LLM calls)
    int result = spawn_mock_subagent(&manager, "mock output", 0, 100, id);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Query with wait=1 - should block until completion
    result = subagent_get_status(&manager, id, 1, &status, &result_str, &error_str);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Should be completed or failed (not running)
    TEST_ASSERT_TRUE(status == SUBAGENT_STATUS_COMPLETED ||
                     status == SUBAGENT_STATUS_FAILED ||
                     status == SUBAGENT_STATUS_TIMEOUT);

    if (result_str) free(result_str);
    if (error_str) free(error_str);

    subagent_manager_cleanup(&manager);
}

void test_subagent_get_status_cached_result(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    char id[SUBAGENT_ID_LENGTH + 1];
    SubagentStatus status1, status2;
    char *result_str1 = NULL, *result_str2 = NULL;
    char *error_str1 = NULL, *error_str2 = NULL;

    // Spawn a mock subagent that exits quickly (no real LLM calls)
    int result = spawn_mock_subagent(&manager, "mock output", 0, 50, id);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Wait for completion using blocking mode
    result = subagent_get_status(&manager, id, 1, &status1, &result_str1, &error_str1);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Query again - should return cached result
    result = subagent_get_status(&manager, id, 0, &status2, &result_str2, &error_str2);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Both queries should return the same terminal status
    TEST_ASSERT_EQUAL_INT(status1, status2);

    if (result_str1) free(result_str1);
    if (result_str2) free(result_str2);
    if (error_str1) free(error_str1);
    if (error_str2) free(error_str2);

    subagent_manager_cleanup(&manager);
}

void test_subagent_get_status_null_optional_params(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    char id[SUBAGENT_ID_LENGTH + 1];
    SubagentStatus status;

    // Spawn a mock subagent that exits quickly (no real LLM calls)
    int result = spawn_mock_subagent(&manager, "mock output", 0, 50, id);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Wait for completion using blocking mode with NULL optional params
    result = subagent_get_status(&manager, id, 1, &status, NULL, NULL);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_TRUE(status == SUBAGENT_STATUS_COMPLETED ||
                     status == SUBAGENT_STATUS_FAILED ||
                     status == SUBAGENT_STATUS_TIMEOUT);

    subagent_manager_cleanup(&manager);
}

// Note: Subagent execution is handled by SCAFFOLD_AGENT_MODE_BACKGROUND in lib/agent/agent.c.
// The spawned processes execute scaffold --subagent which uses this mode.
// Direct unit testing would require linking against the full scaffold infrastructure.

// =========================================================================
// Tool registration tests
// =========================================================================

void test_register_subagent_tool_null_params(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    ToolRegistry registry;
    init_tool_registry(&registry);

    // Null registry
    TEST_ASSERT_EQUAL_INT(-1, register_subagent_tool(NULL, &manager));

    // Null manager
    TEST_ASSERT_EQUAL_INT(-1, register_subagent_tool(&registry, NULL));

    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

void test_register_subagent_status_tool_null_params(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    ToolRegistry registry;
    init_tool_registry(&registry);

    // Null registry
    TEST_ASSERT_EQUAL_INT(-1, register_subagent_status_tool(NULL, &manager));

    // Null manager
    TEST_ASSERT_EQUAL_INT(-1, register_subagent_status_tool(&registry, NULL));

    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

void test_register_subagent_tools(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    ToolRegistry registry;
    init_tool_registry(&registry);

    // Register both tools
    TEST_ASSERT_EQUAL_INT(0, register_subagent_tool(&registry, &manager));
    TEST_ASSERT_EQUAL_INT(0, register_subagent_status_tool(&registry, &manager));

    // Verify tools are registered
    TEST_ASSERT_EQUAL_INT(2, registry.functions.count);

    // The subagent tool advertises the optional timeout parameter (seconds)
    ToolFunction *subagent_tool = NULL;
    for (size_t i = 0; i < registry.functions.count; i++) {
        if (strcmp(registry.functions.data[i].name, "subagent") == 0) {
            subagent_tool = &registry.functions.data[i];
        }
    }
    TEST_ASSERT_NOT_NULL(subagent_tool);
    TEST_ASSERT_EQUAL_INT(5, subagent_tool->parameter_count);
    int has_timeout = 0;
    for (int i = 0; i < subagent_tool->parameter_count; i++) {
        if (strcmp(subagent_tool->parameters[i].name, "timeout") == 0) {
            has_timeout = 1;
            TEST_ASSERT_EQUAL_STRING("number", subagent_tool->parameters[i].type);
            TEST_ASSERT_EQUAL_INT(0, subagent_tool->parameters[i].required);
            TEST_ASSERT_NOT_NULL(strstr(subagent_tool->parameters[i].description, "0"));
        }
    }
    TEST_ASSERT_TRUE(has_timeout);

    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

// =========================================================================
// execute_subagent_tool_call() tests
// =========================================================================

void test_execute_subagent_tool_call_null_params(void) {
    ToolCall tool_call = { .id = "tc1", .name = "subagent", .arguments = "{\"task\": \"test\"}" };
    ToolResult result = { 0 };

    // Null tool_call
    TEST_ASSERT_EQUAL_INT(-1, execute_subagent_tool_call(NULL, &result));

    // Null result
    TEST_ASSERT_EQUAL_INT(-1, execute_subagent_tool_call(&tool_call, NULL));
}

void test_execute_subagent_tool_call_no_manager(void) {
    // This test needs to ensure g_subagent_manager is NULL
    // We'll register with a manager, then we can test the execution
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    ToolRegistry registry;
    init_tool_registry(&registry);

    // Register tools to set up the global manager
    register_subagent_tool(&registry, &manager);

    ToolCall tool_call = { .id = "tc1", .name = "subagent", .arguments = "{\"task\": \"test\"}" };
    ToolResult result = { 0 };

    // Execute should work now that manager is registered
    int exec_result = execute_subagent_tool_call(&tool_call, &result);
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(result.tool_call_id);
    TEST_ASSERT_NOT_NULL(result.result);

    // Clean up result
    free(result.tool_call_id);
    free(result.result);

    usleep(200000);  // Let spawned process complete
    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

void test_execute_subagent_tool_call_unknown_mode(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    ToolRegistry registry;
    init_tool_registry(&registry);
    register_subagent_tool(&registry, &manager);

    ToolCall tool_call = { .id = "tc1", .name = "subagent",
                           .arguments = "{\"task\": \"test\", \"mode\": \"bogus\"}" };
    ToolResult result = { 0 };
    TEST_ASSERT_EQUAL_INT(0, execute_subagent_tool_call(&tool_call, &result));
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "Unknown mode"));
    TEST_ASSERT_EQUAL_INT(0, manager.subagents.count);

    free(result.tool_call_id);
    free(result.result);
    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

void test_execute_subagent_tool_call_missing_task(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    ToolRegistry registry;
    init_tool_registry(&registry);
    register_subagent_tool(&registry, &manager);

    ToolCall tool_call = { .id = "tc1", .name = "subagent", .arguments = "{}" };
    ToolResult result = { 0 };

    // Should return error because task is missing
    int exec_result = execute_subagent_tool_call(&tool_call, &result);
    TEST_ASSERT_EQUAL_INT(0, exec_result);  // Function returns success but result is error
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_TRUE(strstr(result.result, "required") != NULL);

    free(result.tool_call_id);
    free(result.result);

    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

void test_execute_subagent_tool_call_empty_task(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    ToolRegistry registry;
    init_tool_registry(&registry);
    register_subagent_tool(&registry, &manager);

    ToolCall tool_call = { .id = "tc1", .name = "subagent", .arguments = "{\"task\": \"\"}" };
    ToolResult result = { 0 };

    // Should return error because task is empty
    int exec_result = execute_subagent_tool_call(&tool_call, &result);
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_TRUE(strstr(result.result, "required") != NULL);

    free(result.tool_call_id);
    free(result.result);

    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

void test_execute_subagent_tool_call_success(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    ToolRegistry registry;
    init_tool_registry(&registry);
    register_subagent_tool(&registry, &manager);

    ToolCall tool_call = {
        .id = "tc1",
        .name = "subagent",
        .arguments = "{\"task\": \"test task\", \"context\": \"test context\"}"
    };
    ToolResult result = { 0 };

    int exec_result = execute_subagent_tool_call(&tool_call, &result);
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_TRUE(strstr(result.result, "subagent_id") != NULL);
    TEST_ASSERT_TRUE(strstr(result.result, "running") != NULL);

    free(result.tool_call_id);
    free(result.result);

    usleep(200000);  // Let spawned process complete
    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

void test_execute_subagent_tool_call_prevents_nesting(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    manager.is_subagent_process = 1;  // Simulate running as a subagent
    ToolRegistry registry;
    init_tool_registry(&registry);
    register_subagent_tool(&registry, &manager);

    ToolCall tool_call = { .id = "tc1", .name = "subagent", .arguments = "{\"task\": \"test\"}" };
    ToolResult result = { 0 };

    int exec_result = execute_subagent_tool_call(&tool_call, &result);
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_TRUE(strstr(result.result, "cannot spawn") != NULL);

    free(result.tool_call_id);
    free(result.result);

    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

void test_execute_subagent_tool_call_timeout_param(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, 10, 1800);
    ToolRegistry registry;
    init_tool_registry(&registry);
    register_subagent_tool(&registry, &manager);

    /* A positive value sets that subagent's timeout, past the old 1h cap too. */
    ToolCall tool_call = { .id = "tc1", .name = "subagent",
                           .arguments = "{\"task\": \"test\", \"timeout\": 7200}" };
    ToolResult result = { 0 };
    TEST_ASSERT_EQUAL_INT(0, execute_subagent_tool_call(&tool_call, &result));
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_EQUAL_INT(1, manager.subagents.count);
    TEST_ASSERT_EQUAL_INT(7200, manager.subagents.data[0].timeout_seconds);
    free(result.tool_call_id);
    free(result.result);

    /* 0 removes the timeout for that subagent. */
    tool_call.arguments = "{\"task\": \"test\", \"timeout\": 0}";
    memset(&result, 0, sizeof(result));
    TEST_ASSERT_EQUAL_INT(0, execute_subagent_tool_call(&tool_call, &result));
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_EQUAL_INT(2, manager.subagents.count);
    TEST_ASSERT_EQUAL_INT(0, manager.subagents.data[1].timeout_seconds);
    free(result.tool_call_id);
    free(result.result);

    /* Omitted inherits the manager's configured timeout. */
    tool_call.arguments = "{\"task\": \"test\"}";
    memset(&result, 0, sizeof(result));
    TEST_ASSERT_EQUAL_INT(0, execute_subagent_tool_call(&tool_call, &result));
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_EQUAL_INT(3, manager.subagents.count);
    TEST_ASSERT_EQUAL_INT(1800, manager.subagents.data[2].timeout_seconds);
    free(result.tool_call_id);
    free(result.result);

    /* Negative values are rejected before spawning. */
    tool_call.arguments = "{\"task\": \"test\", \"timeout\": -5}";
    memset(&result, 0, sizeof(result));
    TEST_ASSERT_EQUAL_INT(0, execute_subagent_tool_call(&tool_call, &result));
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "timeout"));
    TEST_ASSERT_EQUAL_INT(3, manager.subagents.count);
    free(result.tool_call_id);
    free(result.result);

    /* Non-numeric values are rejected before spawning. */
    tool_call.arguments = "{\"task\": \"test\", \"timeout\": \"soon\"}";
    memset(&result, 0, sizeof(result));
    TEST_ASSERT_EQUAL_INT(0, execute_subagent_tool_call(&tool_call, &result));
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "timeout"));
    TEST_ASSERT_EQUAL_INT(3, manager.subagents.count);
    free(result.tool_call_id);
    free(result.result);

    /* Fractions are rejected, not truncated: 0.5 would otherwise read as
     * "no timeout" and -0.5 as a valid 0. */
    tool_call.arguments = "{\"task\": \"test\", \"timeout\": 0.5}";
    memset(&result, 0, sizeof(result));
    TEST_ASSERT_EQUAL_INT(0, execute_subagent_tool_call(&tool_call, &result));
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "timeout"));
    TEST_ASSERT_EQUAL_INT(3, manager.subagents.count);
    free(result.tool_call_id);
    free(result.result);

    tool_call.arguments = "{\"task\": \"test\", \"timeout\": -0.5}";
    memset(&result, 0, sizeof(result));
    TEST_ASSERT_EQUAL_INT(0, execute_subagent_tool_call(&tool_call, &result));
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "timeout"));
    TEST_ASSERT_EQUAL_INT(3, manager.subagents.count);
    free(result.tool_call_id);
    free(result.result);

    /* Values past INT_MAX are rejected, not overflowed. */
    tool_call.arguments = "{\"task\": \"test\", \"timeout\": 2147483648}";
    memset(&result, 0, sizeof(result));
    TEST_ASSERT_EQUAL_INT(0, execute_subagent_tool_call(&tool_call, &result));
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "timeout"));
    TEST_ASSERT_EQUAL_INT(3, manager.subagents.count);
    free(result.tool_call_id);
    free(result.result);

    /* Booleans are not accepted as a timeout. */
    tool_call.arguments = "{\"task\": \"test\", \"timeout\": true}";
    memset(&result, 0, sizeof(result));
    TEST_ASSERT_EQUAL_INT(0, execute_subagent_tool_call(&tool_call, &result));
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "timeout"));
    TEST_ASSERT_EQUAL_INT(3, manager.subagents.count);
    free(result.tool_call_id);
    free(result.result);

    /* JSON null is an absent optional parameter, like the sibling extractors. */
    tool_call.arguments = "{\"task\": \"test\", \"timeout\": null}";
    memset(&result, 0, sizeof(result));
    TEST_ASSERT_EQUAL_INT(0, execute_subagent_tool_call(&tool_call, &result));
    TEST_ASSERT_EQUAL_INT(1, result.success);
    TEST_ASSERT_EQUAL_INT(4, manager.subagents.count);
    TEST_ASSERT_EQUAL_INT(1800, manager.subagents.data[3].timeout_seconds);
    free(result.tool_call_id);
    free(result.result);

    usleep(200000);  // Let spawned processes complete
    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

/* The child resolves a model_configs entry itself, so a `model` argument
 * must reach subagent_spawn() verbatim; resolving it in the parent would
 * hand the child a bare model ID and lose the entry's api_url and
 * context_window. Only an omitted argument falls back to the config model. */
void test_subagent_tool_model_for_spawn_passes_argument_verbatim(void) {
    const char *path = "test_subagent_model.json";
    const char *json =
        "{ \"model\": \"parent-model\", \"model_configs\": "
        "{ \"local-qwen\": { \"model\": \"qwen3-27b\", "
        "\"api_url\": \"http://localhost:11434/v1/chat/completions\", "
        "\"context_window\": 131072 } } }";
    FILE *out = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_EQUAL_INT((int)strlen(json), (int)fwrite(json, 1, strlen(json), out));
    fclose(out);
    TEST_ASSERT_EQUAL_INT(0, config_load_from_file(path));

    /* Sanity: resolving here would change the value, so verbatim is observable. */
    TEST_ASSERT_EQUAL_STRING("qwen3-27b", config_resolve_model("local-qwen"));

    char *raw = strdup("local-qwen");
    TEST_ASSERT_NOT_NULL(raw);
    TEST_ASSERT_TRUE(subagent_tool_model_for_spawn(raw) == raw);
    free(raw);
    TEST_ASSERT_EQUAL_STRING("raw-model-id", subagent_tool_model_for_spawn("raw-model-id"));
    TEST_ASSERT_EQUAL_STRING("parent-model", subagent_tool_model_for_spawn(NULL));
    TEST_ASSERT_EQUAL_STRING("parent-model", subagent_tool_model_for_spawn(""));
    TEST_ASSERT_TRUE(subagent_tool_model_for_spawn(NULL) == config_get_string("model"));

    remove(path);
}

// =========================================================================
// execute_subagent_status_tool_call() tests
// =========================================================================

void test_execute_subagent_status_tool_call_null_params(void) {
    ToolCall tool_call = { .id = "tc1", .name = "subagent_status", .arguments = "{\"subagent_id\": \"abc\"}" };
    ToolResult result = { 0 };

    // Null tool_call
    TEST_ASSERT_EQUAL_INT(-1, execute_subagent_status_tool_call(NULL, &result));

    // Null result
    TEST_ASSERT_EQUAL_INT(-1, execute_subagent_status_tool_call(&tool_call, NULL));
}

void test_execute_subagent_status_tool_call_missing_id(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    ToolRegistry registry;
    init_tool_registry(&registry);
    register_subagent_status_tool(&registry, &manager);

    ToolCall tool_call = { .id = "tc1", .name = "subagent_status", .arguments = "{}" };
    ToolResult result = { 0 };

    int exec_result = execute_subagent_status_tool_call(&tool_call, &result);
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_TRUE(strstr(result.result, "required") != NULL);

    free(result.tool_call_id);
    free(result.result);

    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

void test_execute_subagent_status_tool_call_not_found(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    ToolRegistry registry;
    init_tool_registry(&registry);
    register_subagent_status_tool(&registry, &manager);

    ToolCall tool_call = {
        .id = "tc1",
        .name = "subagent_status",
        .arguments = "{\"subagent_id\": \"nonexistent123\"}"
    };
    ToolResult result = { 0 };

    int exec_result = execute_subagent_status_tool_call(&tool_call, &result);
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_EQUAL_INT(0, result.success);
    TEST_ASSERT_NOT_NULL(result.result);
    TEST_ASSERT_TRUE(strstr(result.result, "not found") != NULL || strstr(result.result, "error") != NULL);

    free(result.tool_call_id);
    free(result.result);

    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

void test_execute_subagent_status_tool_call_success(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    ToolRegistry registry;
    init_tool_registry(&registry);
    register_subagent_tool(&registry, &manager);
    register_subagent_status_tool(&registry, &manager);

    // First spawn a subagent
    ToolCall spawn_call = {
        .id = "tc1",
        .name = "subagent",
        .arguments = "{\"task\": \"test task\"}"
    };
    ToolResult spawn_result = { 0 };
    execute_subagent_tool_call(&spawn_call, &spawn_result);
    TEST_ASSERT_EQUAL_INT(1, spawn_result.success);

    // Extract subagent_id from result
    char *id_start = strstr(spawn_result.result, "\"subagent_id\": \"");
    TEST_ASSERT_NOT_NULL(id_start);
    id_start += strlen("\"subagent_id\": \"");
    char subagent_id[SUBAGENT_ID_LENGTH + 1];
    strncpy(subagent_id, id_start, SUBAGENT_ID_LENGTH);
    subagent_id[SUBAGENT_ID_LENGTH] = '\0';

    // Now query the status
    char status_args[256];
    snprintf(status_args, sizeof(status_args), "{\"subagent_id\": \"%s\"}", subagent_id);
    ToolCall status_call = {
        .id = "tc2",
        .name = "subagent_status",
        .arguments = status_args
    };
    ToolResult status_result = { 0 };

    int exec_result = execute_subagent_status_tool_call(&status_call, &status_result);
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(status_result.result);
    TEST_ASSERT_TRUE(strstr(status_result.result, "status") != NULL);

    free(spawn_result.tool_call_id);
    free(spawn_result.result);
    free(status_result.tool_call_id);
    free(status_result.result);

    usleep(200000);  // Let spawned process complete
    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

void test_execute_subagent_status_tool_call_with_wait(void) {
    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    ToolRegistry registry;
    init_tool_registry(&registry);
    register_subagent_tool(&registry, &manager);
    register_subagent_status_tool(&registry, &manager);

    // First spawn a subagent
    ToolCall spawn_call = {
        .id = "tc1",
        .name = "subagent",
        .arguments = "{\"task\": \"test task\"}"
    };
    ToolResult spawn_result = { 0 };
    execute_subagent_tool_call(&spawn_call, &spawn_result);

    // Extract subagent_id
    char *id_start = strstr(spawn_result.result, "\"subagent_id\": \"");
    TEST_ASSERT_NOT_NULL(id_start);
    id_start += strlen("\"subagent_id\": \"");
    char subagent_id[SUBAGENT_ID_LENGTH + 1];
    strncpy(subagent_id, id_start, SUBAGENT_ID_LENGTH);
    subagent_id[SUBAGENT_ID_LENGTH] = '\0';

    // Query status with wait=true
    char status_args[256];
    snprintf(status_args, sizeof(status_args), "{\"subagent_id\": \"%s\", \"wait\": true}", subagent_id);
    ToolCall status_call = {
        .id = "tc2",
        .name = "subagent_status",
        .arguments = status_args
    };
    ToolResult status_result = { 0 };

    int exec_result = execute_subagent_status_tool_call(&status_call, &status_result);
    TEST_ASSERT_EQUAL_INT(0, exec_result);
    TEST_ASSERT_NOT_NULL(status_result.result);
    // With wait=true, should not be "running" anymore
    TEST_ASSERT_TRUE(strstr(status_result.result, "completed") != NULL ||
                     strstr(status_result.result, "failed") != NULL ||
                     strstr(status_result.result, "timeout") != NULL);

    free(spawn_result.tool_call_id);
    free(spawn_result.result);
    free(status_result.tool_call_id);
    free(status_result.result);

    cleanup_tool_registry(&registry);
    subagent_manager_cleanup(&manager);
}

// =========================================================================
// Subagent completion notification tests
// =========================================================================

void test_subagent_completion_sends_message_to_parent(void) {
    // Set up message store and agent ID (parent agent)
    message_store_t* store = g_store;
    TEST_ASSERT_NOT_NULL(store);
    messaging_tool_set_agent_id("parent-agent-123");

    // Create services container with message store
    Services* svc = services_create_empty();
    TEST_ASSERT_NOT_NULL(svc);
    svc->message_store = g_store;

    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    manager.services = svc;
    char id[SUBAGENT_ID_LENGTH + 1];

    // Spawn a mock subagent that completes successfully
    int result = spawn_mock_subagent(&manager, "task completed successfully", 0, 50, id);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Wait for completion using blocking status check
    SubagentStatus status;
    char *result_str = NULL, *error_str = NULL;
    subagent_get_status(&manager, id, 1, &status, &result_str, &error_str);

    // Check that a message was sent to the parent
    size_t msg_count = 0;
    DirectMessage** msgs = message_receive_direct(store, "parent-agent-123", 10, &msg_count);

    TEST_ASSERT_EQUAL(1, msg_count);
    TEST_ASSERT_NOT_NULL(msgs);
    TEST_ASSERT_NOT_NULL(msgs[0]);
    TEST_ASSERT_NOT_NULL(msgs[0]->content);

    // Verify message contains expected fields
    TEST_ASSERT_NOT_NULL(strstr(msgs[0]->content, "subagent_completion"));
    TEST_ASSERT_NOT_NULL(strstr(msgs[0]->content, "subagent_id"));
    TEST_ASSERT_NOT_NULL(strstr(msgs[0]->content, id));

    direct_message_free_list(msgs, msg_count);
    if (result_str) free(result_str);
    if (error_str) free(error_str);

    subagent_manager_cleanup(&manager);
    svc->message_store = NULL;
    services_destroy(svc);
}

void test_subagent_failure_sends_message_to_parent(void) {
    // Set up message store and agent ID (parent agent)
    message_store_t* store = g_store;
    TEST_ASSERT_NOT_NULL(store);
    messaging_tool_set_agent_id("parent-agent-456");

    // Create services container with message store
    Services* svc = services_create_empty();
    TEST_ASSERT_NOT_NULL(svc);
    svc->message_store = g_store;

    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    manager.services = svc;
    char id[SUBAGENT_ID_LENGTH + 1];

    // Spawn a mock subagent that fails (non-zero exit code)
    int result = spawn_mock_subagent(&manager, "error occurred", 1, 50, id);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Wait for completion using blocking status check
    SubagentStatus status;
    char *result_str = NULL, *error_str = NULL;
    subagent_get_status(&manager, id, 1, &status, &result_str, &error_str);

    // Check that a message was sent to the parent
    size_t msg_count = 0;
    DirectMessage** msgs = message_receive_direct(store, "parent-agent-456", 10, &msg_count);

    TEST_ASSERT_EQUAL(1, msg_count);
    TEST_ASSERT_NOT_NULL(msgs);
    TEST_ASSERT_NOT_NULL(msgs[0]);
    TEST_ASSERT_NOT_NULL(msgs[0]->content);

    // Verify message indicates failure
    TEST_ASSERT_NOT_NULL(strstr(msgs[0]->content, "subagent_completion"));
    TEST_ASSERT_NOT_NULL(strstr(msgs[0]->content, "failed"));

    direct_message_free_list(msgs, msg_count);
    if (result_str) free(result_str);
    if (error_str) free(error_str);

    subagent_manager_cleanup(&manager);
    svc->message_store = NULL;
    services_destroy(svc);
}

void test_subagent_timeout_sends_message_to_parent(void) {
    // Set up message store and agent ID (parent agent)
    message_store_t* store = g_store;
    TEST_ASSERT_NOT_NULL(store);
    messaging_tool_set_agent_id("parent-agent-789");

    // Create services container with message store
    Services* svc = services_create_empty();
    TEST_ASSERT_NOT_NULL(svc);
    svc->message_store = g_store;

    SubagentManager manager;
    // Set a very short timeout (1 second) for testing
    subagent_manager_init_with_config(&manager, 5, 1);
    manager.services = svc;
    char id[SUBAGENT_ID_LENGTH + 1];

    // Spawn a mock subagent that takes longer than the timeout
    int result = spawn_mock_subagent(&manager, "still working", 0, 2000, id);  // 2 second delay
    TEST_ASSERT_EQUAL_INT(0, result);

    // Wait for timeout to occur
    sleep(2);

    // Poll to detect timeout and trigger notification
    int changed = subagent_poll_all(&manager);
    TEST_ASSERT_TRUE(changed > 0);

    // Check that a message was sent to the parent
    size_t msg_count = 0;
    DirectMessage** msgs = message_receive_direct(store, "parent-agent-789", 10, &msg_count);

    TEST_ASSERT_EQUAL(1, msg_count);
    TEST_ASSERT_NOT_NULL(msgs);
    TEST_ASSERT_NOT_NULL(msgs[0]);
    TEST_ASSERT_NOT_NULL(msgs[0]->content);

    // Verify message indicates timeout
    TEST_ASSERT_NOT_NULL(strstr(msgs[0]->content, "subagent_completion"));
    TEST_ASSERT_NOT_NULL(strstr(msgs[0]->content, "timeout"));

    direct_message_free_list(msgs, msg_count);

    subagent_manager_cleanup(&manager);
    svc->message_store = NULL;
    services_destroy(svc);
}

void test_subagent_no_notification_without_parent_id(void) {
    // Set up message store singleton but DON'T set agent ID (simulating no parent)
    message_store_t* store = g_store;
    TEST_ASSERT_NOT_NULL(store);
    messaging_tool_cleanup();  // Ensure no agent ID is set

    SubagentManager manager;
    subagent_manager_init_with_config(&manager, SUBAGENT_MAX_DEFAULT, SUBAGENT_TIMEOUT_DEFAULT);
    char id[SUBAGENT_ID_LENGTH + 1];

    // Spawn a mock subagent that completes
    int result = spawn_mock_subagent(&manager, "done", 0, 50, id);
    TEST_ASSERT_EQUAL_INT(0, result);

    // Wait for completion
    SubagentStatus status;
    subagent_get_status(&manager, id, 1, &status, NULL, NULL);

    // No message should be sent since there's no parent agent ID
    // We can't easily verify this without a recipient ID, but the test
    // ensures the code doesn't crash when parent ID is not set

    subagent_manager_cleanup(&manager);
}

/* A subagent child never starts the UI, so its streamed answer reaches the
 * parent through the facade's fallback as the plain text the model wrote. */
void test_subagent_answer_reaches_parent_as_plain_text(void) {
    Subagent sub;
    memset(&sub, 0, sizeof(sub));
    TEST_ASSERT_EQUAL_INT(0, pipe(sub.stdout_pipe));
    pid_t pid = fork();
    if (pid == 0) {
        close(sub.stdout_pipe[0]);
        dup2(sub.stdout_pipe[1], STDOUT_FILENO);
        display_streaming_init();
        display_streaming_text("Para one.\n\nPara ", 17);
        display_streaming_text("two.", 4);
        display_streaming_complete(10, 5);
        fflush(stdout);
        _exit(0);
    }
    close(sub.stdout_pipe[1]);
    sub.stdout_pipe[1] = -1;
    int status = 0;
    waitpid(pid, &status, 0);
    subagent_handle_process_exit(&sub, status);
    TEST_ASSERT_EQUAL_INT(SUBAGENT_STATUS_COMPLETED, sub.status);
    TEST_ASSERT_EQUAL_STRING("Para one.\n\nPara two.\n", sub.result);
    free(sub.result);
}

int main(int argc, char **argv) {
    (void)argv;
    /* Spawned agents exec this test binary with agent flags; exit as a failed launch. */
    if (argc > 1) {
        return 127;
    }
    UNITY_BEGIN();

    // Manager initialization tests
    RUN_TEST(test_subagent_manager_init_defaults);
    RUN_TEST(test_subagent_manager_init_with_config);
    RUN_TEST(test_subagent_timeout_from_config);
    RUN_TEST(test_subagent_default_timeout_is_one_hour);
    RUN_TEST(test_subagent_config_set_timeout_zero_is_no_timeout);
    RUN_TEST(test_subagent_manager_init_null_pointer);
    RUN_TEST(test_subagent_manager_init_clamps_values);

    // Manager cleanup tests
    RUN_TEST(test_subagent_manager_cleanup_null);
    RUN_TEST(test_subagent_manager_cleanup_empty);

    // ID generation tests
    RUN_TEST(test_generate_subagent_id);
    RUN_TEST(test_generate_subagent_id_uniqueness);

    // Status string tests
    RUN_TEST(test_subagent_status_to_string);

    // Single subagent cleanup tests
    RUN_TEST(test_cleanup_subagent_null);
    RUN_TEST(test_cleanup_subagent_empty);
    RUN_TEST(test_cleanup_subagent_with_data);

    // Find by ID tests
    RUN_TEST(test_subagent_find_by_id_empty);
    RUN_TEST(test_subagent_find_by_id_null_params);

    // Poll tests
    RUN_TEST(test_subagent_poll_all_empty);
    RUN_TEST(test_subagent_poll_all_null);

    // Output reading tests
    RUN_TEST(test_read_subagent_output_nonblocking_null);
    RUN_TEST(test_read_subagent_output_null);
    RUN_TEST(test_read_subagent_output_invalid_pipe);
    RUN_TEST(test_read_subagent_output_from_pipe);

    // Spawn tests
    RUN_TEST(test_subagent_spawn_null_params);
    RUN_TEST(test_subagent_spawn_prevents_nesting);
    RUN_TEST(test_subagent_spawn_respects_max_limit);
    RUN_TEST(test_subagent_spawn_ignores_completed);
    RUN_TEST(test_subagent_spawn_basic);
    RUN_TEST(test_subagent_spawn_with_context);
    RUN_TEST(test_subagent_spawn_empty_context_treated_as_null);
    RUN_TEST(test_subagent_spawn_multiple);
    RUN_TEST(test_subagent_spawn_and_poll);
    RUN_TEST(test_subagent_spawn_with_timeout_override);
    RUN_TEST(test_subagent_poll_uses_per_subagent_timeout);
    RUN_TEST(test_subagent_get_status_nowait_uses_per_subagent_timeout);
    RUN_TEST(test_subagent_get_status_wait_uses_per_subagent_timeout);

    // Get status tests
    RUN_TEST(test_subagent_get_status_null_params);
    RUN_TEST(test_subagent_get_status_not_found);
    RUN_TEST(test_subagent_get_status_running_nowait);
    RUN_TEST(test_subagent_get_status_after_completion);
    RUN_TEST(test_subagent_get_status_wait);
    RUN_TEST(test_subagent_get_status_cached_result);
    RUN_TEST(test_subagent_get_status_null_optional_params);

    // Tool registration tests
    RUN_TEST(test_register_subagent_tool_null_params);
    RUN_TEST(test_register_subagent_status_tool_null_params);
    RUN_TEST(test_register_subagent_tools);

    // execute_subagent_tool_call tests
    RUN_TEST(test_execute_subagent_tool_call_null_params);
    RUN_TEST(test_execute_subagent_tool_call_no_manager);
    RUN_TEST(test_execute_subagent_tool_call_unknown_mode);
    RUN_TEST(test_execute_subagent_tool_call_missing_task);
    RUN_TEST(test_execute_subagent_tool_call_empty_task);
    RUN_TEST(test_execute_subagent_tool_call_success);
    RUN_TEST(test_execute_subagent_tool_call_prevents_nesting);
    RUN_TEST(test_execute_subagent_tool_call_timeout_param);
    RUN_TEST(test_subagent_tool_model_for_spawn_passes_argument_verbatim);

    // execute_subagent_status_tool_call tests
    RUN_TEST(test_execute_subagent_status_tool_call_null_params);
    RUN_TEST(test_execute_subagent_status_tool_call_missing_id);
    RUN_TEST(test_execute_subagent_status_tool_call_not_found);
    RUN_TEST(test_execute_subagent_status_tool_call_success);
    RUN_TEST(test_execute_subagent_status_tool_call_with_wait);

    // Subagent completion notification tests
    RUN_TEST(test_subagent_completion_sends_message_to_parent);
    RUN_TEST(test_subagent_failure_sends_message_to_parent);
    RUN_TEST(test_subagent_timeout_sends_message_to_parent);
    RUN_TEST(test_subagent_no_notification_without_parent_id);
    RUN_TEST(test_subagent_answer_reaches_parent_as_plain_text);

    return UNITY_END();
}
