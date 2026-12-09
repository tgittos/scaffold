#include "../unity/unity.h"
#include "network/http_client.h"
#include "network/api_error.h"
#include "../mock_api_server.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define TEST_PORT 9880

static MockAPIServer g_server;
static MockAPIResponse g_responses[2];

static size_t noop_stream_callback(const char *data, size_t size, void *user_data)
{
    (void)data;
    (void)user_data;
    return size;
}

void setUp(void)
{
    clear_last_api_error();
    memset(g_responses, 0, sizeof(g_responses));
    memset(&g_server, 0, sizeof(g_server));
}

void tearDown(void)
{
    if (g_server.is_running) {
        mock_api_server_stop(&g_server);
    }
}

/*
 * test_streaming_404_reports_model
 *
 * The mock server returns a 404 with a provider-style JSON error body.
 * After the streaming call fails, api_error_user_message() should include
 * the HTTP status code and the provider's error.message field.
 */
void test_streaming_404_reports_model(void)
{
    g_responses[0] = (MockAPIResponse){
        .endpoint = "/v1/chat/completions",
        .method   = "POST",
        .response_code  = 404,
        .response_body  = "{\"error\":{\"message\":\"No endpoints found for nonexistent/model\"}}",
    };
    g_server = (MockAPIServer){
        .port           = TEST_PORT,
        .responses      = g_responses,
        .response_count = 1,
    };
    mock_api_server_start(&g_server);
    mock_api_server_wait_ready(&g_server, 2000);

    struct StreamingHTTPConfig cfg = DEFAULT_STREAMING_HTTP_CONFIG;
    cfg.stream_callback = noop_stream_callback;

    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/v1/chat/completions", TEST_PORT);

    int rc = http_post_streaming(url, "{}", NULL, &cfg);
    TEST_ASSERT_NOT_EQUAL(0, rc);

    APIError err;
    get_last_api_error(&err);

    const char *msg = api_error_user_message(&err);
    TEST_ASSERT_NOT_NULL(msg);
    TEST_ASSERT_TRUE(strstr(msg, "404") != NULL);
    TEST_ASSERT_TRUE(strstr(msg, "No endpoints found") != NULL);
}

/*
 * test_streaming_302_is_failure
 *
 * A 302 redirect from an LLM endpoint is a configuration error — the
 * streaming code must NOT treat it as success.
 */
void test_streaming_302_is_failure(void)
{
    g_responses[0] = (MockAPIResponse){
        .endpoint = "/v1/chat/completions",
        .method   = "POST",
        .response_code  = 302,
        .response_body  = "",
    };
    g_server = (MockAPIServer){
        .port           = TEST_PORT + 1,  /* 9881 — avoids collisions with oauth tests (9878/9879) and test_http_form_post (9877) */
        .responses      = g_responses,
        .response_count = 1,
    };
    mock_api_server_start(&g_server);
    mock_api_server_wait_ready(&g_server, 2000);

    struct StreamingHTTPConfig cfg = DEFAULT_STREAMING_HTTP_CONFIG;
    cfg.stream_callback = noop_stream_callback;

    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/v1/chat/completions", TEST_PORT + 1);

    int rc = http_post_streaming(url, "{}", NULL, &cfg);
    TEST_ASSERT_NOT_EQUAL(0, rc);

    APIError err;
    get_last_api_error(&err);
    TEST_ASSERT_EQUAL(302, err.http_status);

    const char *msg = api_error_user_message(&err);
    TEST_ASSERT_NOT_NULL(msg);
    TEST_ASSERT_TRUE(strstr(msg, "302") != NULL);
    TEST_ASSERT_TRUE(strstr(msg, "redirect") != NULL);
}

/* Serves one request: headers and one SSE event, then holds the connection
 * open without sending for STALL_HOLD_SECONDS. */
#define STALL_PORT (TEST_PORT + 2)
#define STALL_HOLD_SECONDS 5

static int g_stall_listener = -1;

static void* stall_server(void* arg)
{
    (void)arg;
    int fd = accept(g_stall_listener, NULL, NULL);
    if (fd < 0) return NULL;
    char buf[4096];
    (void)!read(fd, buf, sizeof(buf));
    const char* reply =
        "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n\r\n"
        "data: {\"choices\":[]}\n\n";
    (void)!write(fd, reply, strlen(reply));
    sleep(STALL_HOLD_SECONDS);
    close(fd);
    return NULL;
}

static double now_seconds(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/*
 * test_streaming_waits_for_slow_first_byte
 *
 * A local server processing a long prompt sends nothing until the first
 * token. Silence before the first byte must not count as a stall.
 */
void test_streaming_waits_for_slow_first_byte(void)
{
    g_responses[0] = (MockAPIResponse){
        .endpoint = "/v1/chat/completions",
        .method   = "POST",
        .response_code  = 200,
        .response_body  = "data: [DONE]\n\n",
        .delay_ms = 2500,
    };
    g_server = (MockAPIServer){
        .port           = TEST_PORT + 3,
        .responses      = g_responses,
        .response_count = 1,
    };
    mock_api_server_start(&g_server);
    mock_api_server_wait_ready(&g_server, 2000);

    struct StreamingHTTPConfig cfg = DEFAULT_STREAMING_HTTP_CONFIG;
    cfg.stream_callback = noop_stream_callback;
    cfg.stall_timeout_seconds = 1;

    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/v1/chat/completions", TEST_PORT + 3);

    TEST_ASSERT_EQUAL_INT(0, http_post_streaming(url, "{}", NULL, &cfg));
}

/*
 * test_streaming_stall_after_first_byte_times_out
 *
 * Once data is flowing, silence longer than the stall timeout ends the
 * request as a timeout, well before the server would close it.
 */
void test_streaming_stall_after_first_byte_times_out(void)
{
    g_stall_listener = socket(AF_INET, SOCK_STREAM, 0);
    TEST_ASSERT_TRUE(g_stall_listener >= 0);
    int one = 1;
    setsockopt(g_stall_listener, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(STALL_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    TEST_ASSERT_EQUAL_INT(0, bind(g_stall_listener, (struct sockaddr*)&addr, sizeof(addr)));
    TEST_ASSERT_EQUAL_INT(0, listen(g_stall_listener, 1));
    pthread_t server;
    TEST_ASSERT_EQUAL_INT(0, pthread_create(&server, NULL, stall_server, NULL));

    struct StreamingHTTPConfig cfg = DEFAULT_STREAMING_HTTP_CONFIG;
    cfg.stream_callback = noop_stream_callback;
    cfg.stall_timeout_seconds = 1;

    char url[128];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/v1/chat/completions", STALL_PORT);

    const double start = now_seconds();
    int rc = http_post_streaming(url, "{}", NULL, &cfg);
    const double elapsed = now_seconds() - start;

    pthread_join(server, NULL);
    close(g_stall_listener);
    g_stall_listener = -1;

    TEST_ASSERT_NOT_EQUAL(0, rc);
    TEST_ASSERT_TRUE_MESSAGE(elapsed < STALL_HOLD_SECONDS - 1, "stall not detected before the server closed");

    APIError err;
    get_last_api_error(&err);
    TEST_ASSERT_EQUAL(CURLE_OPERATION_TIMEDOUT, err.curl_code);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_streaming_404_reports_model);
    RUN_TEST(test_streaming_302_is_failure);
    RUN_TEST(test_streaming_waits_for_slow_first_byte);
    RUN_TEST(test_streaming_stall_after_first_byte_times_out);
    return UNITY_END();
}
