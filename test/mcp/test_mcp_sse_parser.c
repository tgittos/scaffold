#include "../unity/unity.h"
#include "mcp/mcp_sse_parser.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

typedef struct { char events[8][64]; char data[8][128]; int count; } Seen;

static void record(const char *event, const char *data, void *ud) {
    Seen *s = ud;
    if (s->count < 8) {
        snprintf(s->events[s->count], 64, "%s", event);
        snprintf(s->data[s->count], 128, "%s", data);
        s->count++;
    }
}

void test_parses_events_across_chunk_boundaries(void) {
    McpSseParser p;
    Seen seen = {0};
    mcp_sse_parser_init(&p);
    const char *stream = "event: endpoint\r\ndata: /m?s=1\r\n\r\n: comment\ndata: a\ndata: b\n\n";
    for (size_t i = 0; i < strlen(stream); i++) {
        TEST_ASSERT_EQUAL(0, mcp_sse_parser_feed(&p, stream + i, 1, record, &seen));
    }
    TEST_ASSERT_EQUAL(2, seen.count);
    TEST_ASSERT_EQUAL_STRING("endpoint", seen.events[0]);
    TEST_ASSERT_EQUAL_STRING("/m?s=1", seen.data[0]);
    TEST_ASSERT_EQUAL_STRING("message", seen.events[1]);
    TEST_ASSERT_EQUAL_STRING("a\nb", seen.data[1]);
    mcp_sse_parser_free(&p);
}

void test_finish_flushes_unterminated_event(void) {
    McpSseParser p;
    Seen seen = {0};
    mcp_sse_parser_init(&p);
    mcp_sse_parser_feed(&p, "data: tail", 10, record, &seen);
    TEST_ASSERT_EQUAL(0, seen.count);
    mcp_sse_parser_finish(&p, record, &seen);
    TEST_ASSERT_EQUAL(1, seen.count);
    TEST_ASSERT_EQUAL_STRING("tail", seen.data[0]);
    mcp_sse_parser_free(&p);
}

void test_find_response_skips_notifications_and_other_ids(void) {
    const char *body =
        "data: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/progress\"}\n\n"
        "data: {\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}\n\n"
        "data: {\"jsonrpc\":\"2.0\",\"id\":7,\"result\":{\"ok\":true}}\n\n";
    char *found = mcp_sse_find_response(body, strlen(body), 7);
    TEST_ASSERT_NOT_NULL(found);
    TEST_ASSERT_NOT_NULL(strstr(found, "\"ok\":true"));
    free(found);
    TEST_ASSERT_NULL(mcp_sse_find_response(body, strlen(body), 8));
}

void test_oversized_event_fails_the_stream(void) {
    McpSseParser p;
    mcp_sse_parser_init(&p);
    char *chunk = malloc(1 << 20);
    memset(chunk, 'a', 1 << 20);
    int rc = 0;
    for (int i = 0; i < 20 && rc == 0; i++) {
        rc = mcp_sse_parser_feed(&p, chunk, 1 << 20, record, NULL);
    }
    TEST_ASSERT_EQUAL(-1, rc);
    free(chunk);
    mcp_sse_parser_free(&p);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_oversized_event_fails_the_stream);
    RUN_TEST(test_parses_events_across_chunk_boundaries);
    RUN_TEST(test_finish_flushes_unterminated_event);
    RUN_TEST(test_find_response_skips_notifications_and_other_ids);
    return UNITY_END();
}
