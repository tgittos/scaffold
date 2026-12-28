/* herdr-state plugin driven over stdio against a mock herdr Unix-socket server. */
#include "unity/unity.h"
#include <cJSON.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PLUGIN_PATH "out/plugins/herdr-state"
#define MAX_RECORDS 32

void setUp(void) {}
void tearDown(void) {}

/* --- Mock herdr server --- */

typedef struct {
    int listen_fd;
    char path[100];
    pthread_t thread;
    atomic_int stop;
    atomic_int hold;        /* while set, connections are read but not answered */
    atomic_int drop_first;  /* close the first connection without replying */
    pthread_mutex_t mu;
    char *records[MAX_RECORDS];
    int count;
} Server;

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int read_line(int fd, char *buf, size_t size, int timeout_ms) {
    size_t used = 0;
    long deadline = now_ms() + timeout_ms;
    while (used + 1 < size) {
        long left = deadline - now_ms();
        if (left <= 0) return -1;
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (poll(&p, 1, (int)left) <= 0) return -1;
        char c;
        ssize_t n = read(fd, &c, 1);
        if (n <= 0) return -1;
        if (c == '\n') {
            buf[used] = '\0';
            return (int)used;
        }
        buf[used++] = c;
    }
    return -1;
}

static void *server_main(void *arg) {
    Server *s = arg;
    int seen = 0;
    while (!atomic_load(&s->stop)) {
        struct pollfd p = { .fd = s->listen_fd, .events = POLLIN };
        if (poll(&p, 1, 20) <= 0) continue;
        int fd = accept(s->listen_fd, NULL, NULL);
        if (fd < 0) continue;
        char line[2048];
        if (read_line(fd, line, sizeof(line), 2000) >= 0) {
            pthread_mutex_lock(&s->mu);
            if (s->count < MAX_RECORDS) s->records[s->count++] = strdup(line);
            pthread_mutex_unlock(&s->mu);
            int drop = seen++ == 0 && atomic_load(&s->drop_first);
            while (atomic_load(&s->hold) && !atomic_load(&s->stop)) usleep(10000);
            if (!drop) {
                ssize_t w = write(fd, "{\"ok\":true}\n", 12);
                (void)w;
            }
        }
        close(fd);
    }
    return NULL;
}

static void server_start(Server *s) {
    memset(s, 0, sizeof(*s));
    pthread_mutex_init(&s->mu, NULL);
    snprintf(s->path, sizeof(s->path), "/tmp/herdr_state_%d.sock", (int)getpid());
    unlink(s->path);
    s->listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    TEST_ASSERT_TRUE(s->listen_fd >= 0);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", s->path);
    TEST_ASSERT_EQUAL(0, bind(s->listen_fd, (struct sockaddr *)&addr, sizeof(addr)));
    TEST_ASSERT_EQUAL(0, listen(s->listen_fd, 8));
    TEST_ASSERT_EQUAL(0, pthread_create(&s->thread, NULL, server_main, s));
}

static void server_stop(Server *s) {
    atomic_store(&s->stop, 1);
    pthread_join(s->thread, NULL);
    close(s->listen_fd);
    unlink(s->path);
    for (int i = 0; i < s->count; i++) free(s->records[i]);
    pthread_mutex_destroy(&s->mu);
}

static int server_count(Server *s) {
    pthread_mutex_lock(&s->mu);
    int n = s->count;
    pthread_mutex_unlock(&s->mu);
    return n;
}

static int wait_for_count(Server *s, int want, int timeout_ms) {
    long deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        if (server_count(s) >= want) return 1;
        usleep(5000);
    }
    return server_count(s) >= want;
}

/* Parsed record i; caller deletes. */
static cJSON *record(Server *s, int i) {
    pthread_mutex_lock(&s->mu);
    cJSON *j = i < s->count ? cJSON_Parse(s->records[i]) : NULL;
    pthread_mutex_unlock(&s->mu);
    TEST_ASSERT_NOT_NULL(j);
    return j;
}

/* --- Plugin process --- */

typedef struct {
    pid_t pid;
    int in_fd;
    int out_fd;
    int next_id;
} Plugin;

static void plugin_start(Plugin *p, const char *socket_path, const char *herdr_env) {
    int in_pipe[2], out_pipe[2];
    TEST_ASSERT_EQUAL(0, pipe(in_pipe));
    TEST_ASSERT_EQUAL(0, pipe(out_pipe));
    pid_t pid = fork();
    TEST_ASSERT_TRUE(pid >= 0);
    if (pid == 0) {
        dup2(in_pipe[0], STDIN_FILENO);
        dup2(out_pipe[1], STDOUT_FILENO);
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        if (herdr_env) setenv("HERDR_ENV", herdr_env, 1); else unsetenv("HERDR_ENV");
        if (socket_path) setenv("HERDR_SOCKET_PATH", socket_path, 1);
        else unsetenv("HERDR_SOCKET_PATH");
        setenv("HERDR_PANE_ID", "w1:p1", 1);
        execl(PLUGIN_PATH, PLUGIN_PATH, (char *)NULL);
        _exit(127);
    }
    close(in_pipe[0]);
    close(out_pipe[1]);
    p->pid = pid;
    p->in_fd = in_pipe[1];
    p->out_fd = out_pipe[0];
    p->next_id = 1;
}

/* Sends one request and returns the parsed reply; fails if it takes over max_ms. */
static cJSON *plugin_call(Plugin *p, const char *method, const char *params, int max_ms) {
    char req[512];
    int n = snprintf(req, sizeof(req),
                     "{\"jsonrpc\":\"2.0\",\"method\":\"%s\",\"params\":%s,\"id\":%d}\n",
                     method, params, p->next_id++);
    TEST_ASSERT_EQUAL(n, write(p->in_fd, req, (size_t)n));
    char reply[1024];
    TEST_ASSERT_TRUE_MESSAGE(read_line(p->out_fd, reply, sizeof(reply), max_ms) >= 0,
                             "plugin did not reply in time");
    cJSON *j = cJSON_Parse(reply);
    TEST_ASSERT_NOT_NULL(j);
    return j;
}

static void plugin_init(Plugin *p, const char *mode) {
    char params[128];
    if (mode)
        snprintf(params, sizeof(params),
                 "{\"protocol_version\":1,\"mode\":\"%s\",\"session_id\":\"sess-1\"}", mode);
    else
        snprintf(params, sizeof(params), "{\"protocol_version\":1}");
    cJSON *r = plugin_call(p, "initialize", params, 1000);
    cJSON *result = cJSON_GetObjectItem(r, "result");
    TEST_ASSERT_EQUAL_STRING("herdr-state", cJSON_GetObjectItem(result, "name")->valuestring);
    cJSON_Delete(r);
}

static void plugin_hook(Plugin *p, const char *hook) {
    cJSON *r = plugin_call(p, hook, "{\"message\":\"hi\",\"status\":\"completed\"}", 300);
    cJSON *result = cJSON_GetObjectItem(r, "result");
    TEST_ASSERT_EQUAL_STRING("continue", cJSON_GetObjectItem(result, "action")->valuestring);
    TEST_ASSERT_NULL(cJSON_GetObjectItem(result, "message"));
    cJSON_Delete(r);
}

static void plugin_stop(Plugin *p) {
    cJSON *r = plugin_call(p, "shutdown", "{}", 1000);
    cJSON_Delete(r);
    close(p->in_fd);
    close(p->out_fd);
    int status = 0;
    waitpid(p->pid, &status, 0);
}

static void check_record(Server *s, int i, const char *method, const char *state) {
    cJSON *r = record(s, i);
    TEST_ASSERT_EQUAL_STRING(method, cJSON_GetObjectItem(r, "method")->valuestring);
    cJSON *params = cJSON_GetObjectItem(r, "params");
    TEST_ASSERT_EQUAL_STRING("w1:p1", cJSON_GetObjectItem(params, "pane_id")->valuestring);
    TEST_ASSERT_EQUAL_STRING("herdr:scaffold", cJSON_GetObjectItem(params, "source")->valuestring);
    TEST_ASSERT_EQUAL_STRING("scaffold", cJSON_GetObjectItem(params, "agent")->valuestring);
    TEST_ASSERT_EQUAL_STRING("sess-1", cJSON_GetObjectItem(params, "agent_session_id")->valuestring);
    TEST_ASSERT_TRUE(cJSON_IsNumber(cJSON_GetObjectItem(params, "seq")));
    if (state) {
        TEST_ASSERT_EQUAL_STRING(state, cJSON_GetObjectItem(params, "state")->valuestring);
    } else {
        TEST_ASSERT_NULL(cJSON_GetObjectItem(params, "state"));
    }
    cJSON_Delete(r);
}

static double seq_of(Server *s, int i) {
    cJSON *r = record(s, i);
    double v = cJSON_GetObjectItem(cJSON_GetObjectItem(r, "params"), "seq")->valuedouble;
    cJSON_Delete(r);
    return v;
}

/* --- Tests --- */

static void test_cancel_notification_gets_no_reply(void) {
    Plugin p;
    plugin_start(&p, NULL, NULL);
    plugin_init(&p, "repl");

    const char *note = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/cancelled\","
                       "\"params\":{\"requestId\":1,\"reason\":\"cancelled\"}}\n";
    TEST_ASSERT_EQUAL((ssize_t)strlen(note), write(p.in_fd, note, strlen(note)));
    const int id = p.next_id;
    cJSON *r = plugin_call(&p, "hook/turn_end", "{\"status\":\"completed\"}", 1000);
    TEST_ASSERT_EQUAL(id, cJSON_GetObjectItem(r, "id")->valueint);
    cJSON_Delete(r);

    plugin_stop(&p);
}

static void test_repl_reports_session_then_idle(void) {
    Server s;
    server_start(&s);
    Plugin p;
    plugin_start(&p, s.path, "1");
    plugin_init(&p, "repl");

    TEST_ASSERT_TRUE(wait_for_count(&s, 2, 2000));
    check_record(&s, 0, "pane.report_agent_session", NULL);
    check_record(&s, 1, "pane.report_agent", "idle");
    TEST_ASSERT_TRUE(seq_of(&s, 1) > seq_of(&s, 0));

    plugin_stop(&p);
    server_stop(&s);
}

static void test_working_on_model_request_idle_on_turn_end(void) {
    Server s;
    server_start(&s);
    Plugin p;
    plugin_start(&p, s.path, "1");
    plugin_init(&p, "repl");
    TEST_ASSERT_TRUE(wait_for_count(&s, 2, 2000));

    plugin_hook(&p, "hook/pre_llm_send");
    TEST_ASSERT_TRUE(wait_for_count(&s, 3, 2000));
    check_record(&s, 2, "pane.report_agent", "working");

    plugin_hook(&p, "hook/pre_llm_send");   /* a later round of the same turn */
    usleep(300000);
    TEST_ASSERT_EQUAL(3, server_count(&s));

    plugin_hook(&p, "hook/turn_end");
    TEST_ASSERT_TRUE(wait_for_count(&s, 4, 2000));
    check_record(&s, 3, "pane.report_agent", "idle");
    TEST_ASSERT_TRUE(seq_of(&s, 3) > seq_of(&s, 2));

    plugin_stop(&p);
    server_stop(&s);
}

static void test_repeated_state_is_not_resent(void) {
    Server s;
    server_start(&s);
    Plugin p;
    plugin_start(&p, s.path, "1");
    plugin_init(&p, "repl");
    TEST_ASSERT_TRUE(wait_for_count(&s, 2, 2000));

    plugin_hook(&p, "hook/turn_end");
    usleep(300000);
    TEST_ASSERT_EQUAL(2, server_count(&s));

    plugin_stop(&p);
    server_stop(&s);
}

static void test_nothing_sent_outside_repl_mode(void) {
    const char *modes[] = { "oneshot", "json", "subagent", "worker", "supervisor", NULL };
    for (int i = 0; i < 6; i++) {
        Server s;
        server_start(&s);
        Plugin p;
        plugin_start(&p, s.path, "1");
        plugin_init(&p, modes[i]);   /* the last pass sends no mode at all */
        plugin_hook(&p, "hook/pre_llm_send");
        plugin_hook(&p, "hook/turn_end");
        usleep(200000);
        TEST_ASSERT_EQUAL(0, server_count(&s));
        plugin_stop(&p);
        server_stop(&s);
    }
}

static void test_nothing_sent_outside_herdr(void) {
    Server s;
    server_start(&s);
    Plugin p;
    plugin_start(&p, s.path, NULL);   /* HERDR_ENV unset */
    plugin_init(&p, "repl");
    plugin_hook(&p, "hook/pre_llm_send");
    usleep(200000);
    TEST_ASSERT_EQUAL(0, server_count(&s));
    plugin_stop(&p);
    server_stop(&s);

    server_start(&s);
    plugin_start(&p, s.path, "0");    /* HERDR_ENV not "1" */
    plugin_init(&p, "repl");
    plugin_hook(&p, "hook/pre_llm_send");
    usleep(200000);
    TEST_ASSERT_EQUAL(0, server_count(&s));
    plugin_stop(&p);
    server_stop(&s);
}

static void test_dead_socket_does_not_delay_replies(void) {
    Plugin p;
    plugin_start(&p, "/tmp/herdr_state_does_not_exist.sock", "1");
    plugin_init(&p, "repl");
    for (int i = 0; i < 5; i++) {
        plugin_hook(&p, "hook/pre_llm_send");
        plugin_hook(&p, "hook/turn_end");
    }
    plugin_stop(&p);
}

static void test_slow_socket_does_not_delay_replies_and_states_coalesce(void) {
    Server s;
    server_start(&s);
    atomic_store(&s.hold, 1);
    Plugin p;
    plugin_start(&p, s.path, "1");
    plugin_init(&p, "repl");
    TEST_ASSERT_TRUE(wait_for_count(&s, 1, 2000));   /* session report held mid-send */

    plugin_hook(&p, "hook/pre_llm_send");
    plugin_hook(&p, "hook/turn_end");
    plugin_hook(&p, "hook/pre_llm_send");

    atomic_store(&s.hold, 0);
    TEST_ASSERT_TRUE(wait_for_count(&s, 2, 2000));
    usleep(300000);
    TEST_ASSERT_EQUAL(2, server_count(&s));
    check_record(&s, 0, "pane.report_agent_session", NULL);
    check_record(&s, 1, "pane.report_agent", "working");

    plugin_stop(&p);
    server_stop(&s);
}

static void test_failed_delivery_is_retried_once(void) {
    Server s;
    server_start(&s);
    atomic_store(&s.drop_first, 1);
    Plugin p;
    plugin_start(&p, s.path, "1");
    plugin_init(&p, "repl");

    TEST_ASSERT_TRUE(wait_for_count(&s, 3, 3000));
    check_record(&s, 0, "pane.report_agent_session", NULL);
    check_record(&s, 1, "pane.report_agent_session", NULL);
    TEST_ASSERT_TRUE(seq_of(&s, 0) == seq_of(&s, 1));
    check_record(&s, 2, "pane.report_agent", "idle");

    plugin_stop(&p);
    server_stop(&s);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    UNITY_BEGIN();
    RUN_TEST(test_repl_reports_session_then_idle);
    RUN_TEST(test_working_on_model_request_idle_on_turn_end);
    RUN_TEST(test_repeated_state_is_not_resent);
    RUN_TEST(test_nothing_sent_outside_repl_mode);
    RUN_TEST(test_nothing_sent_outside_herdr);
    RUN_TEST(test_dead_socket_does_not_delay_replies);
    RUN_TEST(test_slow_socket_does_not_delay_replies_and_states_coalesce);
    RUN_TEST(test_failed_delivery_is_retried_once);
    RUN_TEST(test_cancel_notification_gets_no_reply);
    return UNITY_END();
}
