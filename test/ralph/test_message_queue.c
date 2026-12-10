#include "unity/unity.h"
#include "../../lib/agent/message_queue.h"
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

void test_create_returns_non_null(void) {
    message_queue_t* queue = message_queue_create();
    TEST_ASSERT_NOT_NULL(queue);
    message_queue_destroy(queue);
}

void test_new_queue_is_empty(void) {
    message_queue_t* queue = message_queue_create();
    TEST_ASSERT_EQUAL(0, message_queue_count(queue));
    message_queue_destroy(queue);
}

void test_count_null_queue_is_zero(void) {
    TEST_ASSERT_EQUAL(0, message_queue_count(NULL));
}

void test_pop_empty_queue_returns_null(void) {
    message_queue_t* queue = message_queue_create();
    char* result = message_queue_pop(queue);
    TEST_ASSERT_NULL(result);
    message_queue_destroy(queue);
}

void test_pop_null_queue_returns_null(void) {
    TEST_ASSERT_NULL(message_queue_pop(NULL));
}

void test_push_null_message_returns_error(void) {
    message_queue_t* queue = message_queue_create();
    TEST_ASSERT_EQUAL(-1, message_queue_push(queue, NULL));
    message_queue_destroy(queue);
}

void test_push_null_queue_returns_error(void) {
    TEST_ASSERT_EQUAL(-1, message_queue_push(NULL, "hello"));
}

void test_push_increments_count(void) {
    message_queue_t* queue = message_queue_create();
    message_queue_push(queue, "first");
    TEST_ASSERT_EQUAL(1, message_queue_count(queue));
    message_queue_push(queue, "second");
    TEST_ASSERT_EQUAL(2, message_queue_count(queue));
    message_queue_destroy(queue);
}

void test_push_then_pop_returns_copy(void) {
    message_queue_t* queue = message_queue_create();
    char original[] = "hello world";
    message_queue_push(queue, original);
    original[0] = 'X'; /* mutate source to prove push copied it */

    char* popped = message_queue_pop(queue);
    TEST_ASSERT_NOT_NULL(popped);
    TEST_ASSERT_EQUAL_STRING("hello world", popped);
    free(popped);
    message_queue_destroy(queue);
}

void test_fifo_order(void) {
    message_queue_t* queue = message_queue_create();
    message_queue_push(queue, "one");
    message_queue_push(queue, "two");
    message_queue_push(queue, "three");

    char* a = message_queue_pop(queue);
    char* b = message_queue_pop(queue);
    char* c = message_queue_pop(queue);

    TEST_ASSERT_EQUAL_STRING("one", a);
    TEST_ASSERT_EQUAL_STRING("two", b);
    TEST_ASSERT_EQUAL_STRING("three", c);

    free(a);
    free(b);
    free(c);
    message_queue_destroy(queue);
}

void test_pop_decrements_count(void) {
    message_queue_t* queue = message_queue_create();
    message_queue_push(queue, "one");
    message_queue_push(queue, "two");
    char* popped = message_queue_pop(queue);
    TEST_ASSERT_EQUAL(1, message_queue_count(queue));
    free(popped);
    message_queue_destroy(queue);
}

void test_pop_until_empty_then_null(void) {
    message_queue_t* queue = message_queue_create();
    message_queue_push(queue, "only");
    char* popped = message_queue_pop(queue);
    TEST_ASSERT_NOT_NULL(popped);
    free(popped);

    TEST_ASSERT_NULL(message_queue_pop(queue));
    TEST_ASSERT_EQUAL(0, message_queue_count(queue));
    message_queue_destroy(queue);
}

void test_destroy_frees_unpopped_messages(void) {
    /* Not directly observable, but exercises the free path under a leak
     * checker (valgrind / asan) without crashing. */
    message_queue_t* queue = message_queue_create();
    message_queue_push(queue, "leftover one");
    message_queue_push(queue, "leftover two");
    message_queue_destroy(queue);
    TEST_PASS();
}

void test_destroy_null_is_safe(void) {
    message_queue_destroy(NULL);
    TEST_PASS();
}

void test_take_all_joins_oldest_first_and_empties(void) {
    message_queue_t* q = message_queue_create();
    message_queue_push(q, "a");
    message_queue_push(q, "b");
    char* all = message_queue_take_all(q, "\n\n");
    TEST_ASSERT_EQUAL_STRING("a\n\nb", all);
    free(all);
    TEST_ASSERT_EQUAL(0, message_queue_count(q));
    TEST_ASSERT_NULL(message_queue_take_all(q, "\n"));
    TEST_ASSERT_NULL(message_queue_take_all(NULL, "\n"));
    message_queue_destroy(q);
}

typedef struct {
    int calls;
    size_t last_count;
    char first[32];
} Observed;

static void record(const char* const* messages, size_t count, void* ctx) {
    Observed* o = ctx;
    o->calls++;
    o->last_count = count;
    o->first[0] = '\0';
    if (count > 0) strncpy(o->first, messages[0], sizeof(o->first) - 1);
}

void test_observer_sees_every_change(void) {
    message_queue_t* q = message_queue_create();
    Observed o = {0};
    message_queue_observe(q, record, &o);
    message_queue_push(q, "a");
    message_queue_push(q, "b");
    TEST_ASSERT_EQUAL(2, o.calls);
    TEST_ASSERT_EQUAL(2, o.last_count);
    TEST_ASSERT_EQUAL_STRING("a", o.first);
    free(message_queue_pop(q));
    TEST_ASSERT_EQUAL(3, o.calls);
    TEST_ASSERT_EQUAL_STRING("b", o.first);
    free(message_queue_take_all(q, ""));
    TEST_ASSERT_EQUAL(4, o.calls);
    TEST_ASSERT_EQUAL(0, o.last_count);
    TEST_ASSERT_NULL(message_queue_pop(q));
    TEST_ASSERT_EQUAL(4, o.calls);
    message_queue_destroy(q);
}

#define PRODUCED 2000

static void* produce(void* arg) {
    message_queue_t* q = arg;
    char buf[16];
    for (int i = 0; i < PRODUCED; i++) {
        snprintf(buf, sizeof(buf), "%d", i);
        message_queue_push(q, buf);
    }
    return NULL;
}

void test_concurrent_push_and_pop_keep_order(void) {
    message_queue_t* q = message_queue_create();
    pthread_t producer;
    TEST_ASSERT_EQUAL(0, pthread_create(&producer, NULL, produce, q));
    int next = 0;
    while (next < PRODUCED) {
        char* m = message_queue_pop(q);
        if (m == NULL) {
            sched_yield();
            continue;
        }
        TEST_ASSERT_EQUAL(next, atoi(m));
        free(m);
        next++;
    }
    pthread_join(producer, NULL);
    TEST_ASSERT_EQUAL(0, message_queue_count(q));
    message_queue_destroy(q);
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_create_returns_non_null);
    RUN_TEST(test_new_queue_is_empty);
    RUN_TEST(test_count_null_queue_is_zero);
    RUN_TEST(test_pop_empty_queue_returns_null);
    RUN_TEST(test_pop_null_queue_returns_null);
    RUN_TEST(test_push_null_message_returns_error);
    RUN_TEST(test_push_null_queue_returns_error);
    RUN_TEST(test_push_increments_count);
    RUN_TEST(test_push_then_pop_returns_copy);
    RUN_TEST(test_fifo_order);
    RUN_TEST(test_pop_decrements_count);
    RUN_TEST(test_pop_until_empty_then_null);
    RUN_TEST(test_destroy_frees_unpopped_messages);
    RUN_TEST(test_destroy_null_is_safe);
    RUN_TEST(test_take_all_joins_oldest_first_and_empties);
    RUN_TEST(test_observer_sees_every_change);
    RUN_TEST(test_concurrent_push_and_pop_keep_order);

    return UNITY_END();
}
