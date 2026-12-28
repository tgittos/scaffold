#include "unity/unity.h"
#include "../../lib/agent/async_executor.h"
#include "util/interrupt.h"
#include <unistd.h>
#include <fcntl.h>
#include <stdlib.h>
#include <pthread.h>
#include <stdatomic.h>

void setUp(void) {
    interrupt_cleanup();
}

void tearDown(void) {
    interrupt_cleanup();
}

void test_async_executor_create_null_session_returns_null(void) {
    async_executor_t* executor = async_executor_create(NULL);
    TEST_ASSERT_NULL(executor);
}

void test_async_executor_create_returns_valid_executor(void) {
    AgentSession session = {0};
    async_executor_t* executor = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(executor);
    async_executor_destroy(executor);
}

void test_async_executor_destroy_null_is_safe(void) {
    async_executor_destroy(NULL);
    TEST_PASS();
}

void test_async_executor_get_notify_fd_returns_valid_fd(void) {
    AgentSession session = {0};
    async_executor_t* executor = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(executor);

    int fd = async_executor_get_notify_fd(executor);
    TEST_ASSERT_GREATER_OR_EQUAL(0, fd);

    int flags = fcntl(fd, F_GETFL);
    TEST_ASSERT_NOT_EQUAL(-1, flags);
    TEST_ASSERT_TRUE(flags & O_NONBLOCK);

    async_executor_destroy(executor);
}

void test_async_executor_get_notify_fd_null_returns_neg_one(void) {
    int fd = async_executor_get_notify_fd(NULL);
    TEST_ASSERT_EQUAL(-1, fd);
}

void test_async_executor_is_running_initially_false(void) {
    AgentSession session = {0};
    async_executor_t* executor = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(executor);

    TEST_ASSERT_EQUAL(0, async_executor_is_running(executor));

    async_executor_destroy(executor);
}

void test_async_executor_is_running_null_returns_false(void) {
    TEST_ASSERT_EQUAL(0, async_executor_is_running(NULL));
}

void test_async_executor_start_null_executor_returns_error(void) {
    int result = async_executor_start(NULL, "test message");
    TEST_ASSERT_EQUAL(-1, result);
}

void test_async_executor_start_null_message_returns_error(void) {
    AgentSession session = {0};
    async_executor_t* executor = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(executor);

    int result = async_executor_start(executor, NULL);
    TEST_ASSERT_EQUAL(-1, result);

    async_executor_destroy(executor);
}

void test_async_executor_cancel_null_is_safe(void) {
    async_executor_cancel(NULL);
    TEST_PASS();
}

void test_async_executor_cancel_when_not_running_is_safe(void) {
    AgentSession session = {0};
    async_executor_t* executor = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(executor);

    async_executor_cancel(executor);
    TEST_PASS();

    async_executor_destroy(executor);
}

void test_async_executor_wait_null_returns_error(void) {
    int result = async_executor_wait(NULL);
    TEST_ASSERT_EQUAL(-1, result);
}

void test_async_executor_get_error_null_returns_null(void) {
    const char* error = async_executor_get_error(NULL);
    TEST_ASSERT_NULL(error);
}

void test_async_executor_get_result_null_returns_error(void) {
    int result = async_executor_get_result(NULL);
    TEST_ASSERT_EQUAL(-1, result);
}

void test_async_executor_get_result_initial_is_zero(void) {
    AgentSession session = {0};
    async_executor_t* executor = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(executor);

    int result = async_executor_get_result(executor);
    TEST_ASSERT_EQUAL(0, result);

    async_executor_destroy(executor);
}

void test_async_executor_process_events_null_returns_error(void) {
    int result = async_executor_process_events(NULL);
    TEST_ASSERT_EQUAL(-1, result);
}

void test_async_executor_process_events_no_pending_returns_zero(void) {
    AgentSession session = {0};
    async_executor_t* executor = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(executor);

    int result = async_executor_process_events(executor);
    TEST_ASSERT_EQUAL(0, result);

    async_executor_destroy(executor);
}

void test_interrupt_handler_trigger_sets_flag(void) {
    interrupt_init();
    TEST_ASSERT_EQUAL(0, interrupt_pending());

    interrupt_handler_trigger();
    TEST_ASSERT_EQUAL(1, interrupt_pending());
}

void test_async_executor_get_active_null_before_creation(void) {
    /* Get active should return NULL when no executor exists */
    async_executor_t* active = async_executor_get_active();
    TEST_ASSERT_NULL(active);
}

void test_async_executor_get_active_returns_executor_after_creation(void) {
    AgentSession session = {0};
    async_executor_t* executor = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(executor);

    async_executor_t* active = async_executor_get_active();
    TEST_ASSERT_EQUAL_PTR(executor, active);

    async_executor_destroy(executor);
}

void test_async_executor_get_active_null_after_destruction(void) {
    AgentSession session = {0};
    async_executor_t* executor = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(executor);

    async_executor_destroy(executor);

    async_executor_t* active = async_executor_get_active();
    TEST_ASSERT_NULL(active);
}

void test_async_executor_continue_null_returns_error(void) {
    int result = async_executor_continue(NULL);
    TEST_ASSERT_EQUAL(-1, result);
}

void test_async_executor_continue_completes_successfully(void) {
    AgentSession session = {0};
    async_executor_t* executor = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(executor);

    int rc = async_executor_continue(executor);
    TEST_ASSERT_EQUAL(0, rc);

    /* Note: do NOT assert is_running==1 here. The stub returns instantly,
     * so the thread may complete before we can check. */

    TEST_ASSERT_EQUAL(0, async_executor_wait(executor));
    TEST_ASSERT_EQUAL(0, async_executor_is_running(executor));
    TEST_ASSERT_EQUAL(0, async_executor_get_result(executor));

    int event = async_executor_process_events(executor);
    TEST_ASSERT_EQUAL(ASYNC_EVENT_COMPLETE, event);

    async_executor_destroy(executor);
}

static int g_freed = 0;
static void count_free(void *arg) { g_freed++; free(arg); }
static int turn_returns(AgentSession *session, void *arg) { (void)session; return *(int *)arg; }

static int run_turn_with(int rc) {
    AgentSession session = {0};
    async_executor_t *executor = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(executor);
    int *arg = malloc(sizeof(int));
    *arg = rc;
    TEST_ASSERT_EQUAL(0, async_executor_run(executor, turn_returns, arg, count_free));
    async_executor_wait(executor);
    const int event = async_executor_process_events(executor);
    async_executor_destroy(executor);
    return event;
}

void test_async_executor_run_reports_outcome(void) {
    g_freed = 0;
    TEST_ASSERT_EQUAL(ASYNC_EVENT_COMPLETE, run_turn_with(0));
    TEST_ASSERT_EQUAL(ASYNC_EVENT_INTERRUPTED, run_turn_with(-2));
    TEST_ASSERT_EQUAL(ASYNC_EVENT_ERROR, run_turn_with(-1));
    TEST_ASSERT_EQUAL(3, g_freed);
}

static atomic_int g_cancelling;

static void *cancel_forever(void *arg) {
    while (atomic_load(&g_cancelling)) async_executor_cancel((async_executor_t *)arg);
    return NULL;
}

/* A Ctrl+C landing while a turn settles may cut it short, but once the turn
 * has settled it must never leave the interrupt raised for the next turn. */
void test_cancel_racing_settle_never_leaks_interrupt(void) {
    AgentSession session = {0};
    async_executor_t *executor = async_executor_create(&session);
    TEST_ASSERT_NOT_NULL(executor);
    int rc = 0;
    pthread_t thread;
    atomic_store(&g_cancelling, 1);
    TEST_ASSERT_EQUAL(0, pthread_create(&thread, NULL, cancel_forever, executor));
    int leaked = 0;
    for (int i = 0; i < 2000; i++) {
        TEST_ASSERT_EQUAL(0, async_executor_run(executor, turn_returns, &rc, NULL));
        async_executor_wait(executor);
        TEST_ASSERT_NOT_EQUAL(0, async_executor_process_events(executor));
        if (interrupt_pending()) {
            leaked++;
            interrupt_clear();
        }
    }
    atomic_store(&g_cancelling, 0);
    pthread_join(thread, NULL);
    async_executor_destroy(executor);
    TEST_ASSERT_EQUAL(0, leaked);
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_async_executor_create_null_session_returns_null);
    RUN_TEST(test_async_executor_create_returns_valid_executor);
    RUN_TEST(test_async_executor_destroy_null_is_safe);
    RUN_TEST(test_async_executor_get_notify_fd_returns_valid_fd);
    RUN_TEST(test_async_executor_get_notify_fd_null_returns_neg_one);
    RUN_TEST(test_async_executor_is_running_initially_false);
    RUN_TEST(test_async_executor_is_running_null_returns_false);
    RUN_TEST(test_async_executor_start_null_executor_returns_error);
    RUN_TEST(test_async_executor_start_null_message_returns_error);
    RUN_TEST(test_async_executor_cancel_null_is_safe);
    RUN_TEST(test_async_executor_cancel_when_not_running_is_safe);
    RUN_TEST(test_async_executor_wait_null_returns_error);
    RUN_TEST(test_async_executor_get_error_null_returns_null);
    RUN_TEST(test_async_executor_get_result_null_returns_error);
    RUN_TEST(test_async_executor_get_result_initial_is_zero);
    RUN_TEST(test_async_executor_process_events_null_returns_error);
    RUN_TEST(test_async_executor_process_events_no_pending_returns_zero);
    RUN_TEST(test_interrupt_handler_trigger_sets_flag);
    RUN_TEST(test_cancel_racing_settle_never_leaks_interrupt);
    RUN_TEST(test_async_executor_get_active_null_before_creation);
    RUN_TEST(test_async_executor_get_active_returns_executor_after_creation);
    RUN_TEST(test_async_executor_get_active_null_after_destruction);
    RUN_TEST(test_async_executor_continue_null_returns_error);
    RUN_TEST(test_async_executor_continue_completes_successfully);
    RUN_TEST(test_async_executor_run_reports_outcome);

    return UNITY_END();
}
