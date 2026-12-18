/*
 * herdr-state plugin
 *
 * Reports the agent's state (working / idle) to herdr, the terminal workspace
 * manager, so the pane running scaffold shows live status.
 *
 * Active only in a REPL session started inside a herdr pane: the initialize
 * params must carry mode "repl", and HERDR_ENV=1, HERDR_SOCKET_PATH and
 * HERDR_PANE_ID must be set. Otherwise every hook is acknowledged and nothing
 * is sent.
 *
 * Hooks are answered before any socket I/O. Reports go out from a background
 * thread, one request per fresh connection; only the newest unsent state is
 * kept, so a slow herdr never builds a backlog.
 *
 * Build with: cosmocc -o herdr-state main.c cJSON.c -I.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <cJSON.h>

#define LINE_BUF_SIZE (10 * 1024 * 1024) /* 10 MB max message */
#define FIRST_ATTEMPT_MS 500
#define RETRY_ATTEMPT_MS 1500
#define AGENT_NAME "scaffold"
#define SOURCE_NAME "herdr:scaffold"

/* --- Configuration (written once during initialize, before the worker starts) --- */

static int active;
static const char *socket_path;
static const char *pane_id;
static char session_id[64];

/* --- Pending reports, shared with the worker thread --- */

typedef struct {
    int has_session;       /* session report not yet sent */
    uint64_t session_seq;
    int has_state;         /* state report not yet sent */
    const char *state;     /* "working" or "idle" */
    uint64_t state_seq;
} Pending;

static Pending pending;
static pthread_mutex_t lock;
static pthread_cond_t wake;
static uint64_t report_seq;
static const char *last_queued_state;

/* --- Socket delivery --- */

static long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int wait_fd(int fd, short events, long deadline) {
    long left = deadline - now_ms();
    if (left <= 0) return 0;
    struct pollfd p = { .fd = fd, .events = events };
    int rc;
    do {
        rc = poll(&p, 1, (int)left);
        if (rc < 0 && errno == EINTR) left = deadline - now_ms();
    } while (rc < 0 && errno == EINTR && left > 0);
    return rc > 0;
}

/* One request on a fresh connection; delivered once any reply byte arrives. */
static int send_attempt(const char *line, size_t len, int timeout_ms) {
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(socket_path) >= sizeof(addr.sun_path)) return 0;
    strcpy(addr.sun_path, socket_path);

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    long deadline = now_ms() + timeout_ms;
    int delivered = 0;

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) goto done;
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 &&
        errno != EINPROGRESS) goto done;

    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, line + off, len - off);
        if (n > 0) {
            off += (size_t)n;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) {
            if (!wait_fd(fd, POLLOUT, deadline)) goto done;
        } else {
            goto done;
        }
    }

    char reply[256];
    while (!delivered) {
        if (!wait_fd(fd, POLLIN, deadline)) break;
        ssize_t n = read(fd, reply, sizeof(reply));
        if (n > 0) delivered = 1;
        else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) break;
    }

done:
    close(fd);
    return delivered;
}

static void send_request(const char *line, size_t len) {
    if (send_attempt(line, len, FIRST_ATTEMPT_MS)) return;
    send_attempt(line, len, RETRY_ATTEMPT_MS);
}

/* --- Request construction --- */

static void add_seq(cJSON *params, uint64_t seq) {
    /* A double would print a 16-digit integer in exponent form. */
    char digits[32];
    snprintf(digits, sizeof(digits), "%llu", (unsigned long long)seq);
    cJSON_AddRawToObject(params, "seq", digits);
}

static char *build_request(const char *method, const char *state, uint64_t seq) {
    cJSON *root = cJSON_CreateObject();
    cJSON *params = cJSON_CreateObject();
    if (!root || !params) {
        cJSON_Delete(root);
        cJSON_Delete(params);
        return NULL;
    }
    char id[64];
    snprintf(id, sizeof(id), SOURCE_NAME ":%llu", (unsigned long long)seq);
    cJSON_AddStringToObject(root, "id", id);
    cJSON_AddStringToObject(root, "method", method);
    cJSON_AddStringToObject(params, "pane_id", pane_id);
    cJSON_AddStringToObject(params, "source", SOURCE_NAME);
    cJSON_AddStringToObject(params, "agent", AGENT_NAME);
    if (state) cJSON_AddStringToObject(params, "state", state);
    add_seq(params, seq);
    if (session_id[0]) cJSON_AddStringToObject(params, "agent_session_id", session_id);
    cJSON_AddItemToObject(root, "params", params);

    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) return NULL;
    size_t len = strlen(json);
    char *line = realloc(json, len + 2);
    if (!line) {
        free(json);
        return NULL;
    }
    line[len] = '\n';
    line[len + 1] = '\0';
    return line;
}

static void deliver(const char *method, const char *state, uint64_t seq) {
    char *line = build_request(method, state, seq);
    if (!line) return;
    send_request(line, strlen(line));
    free(line);
}

/* --- Worker thread --- */

/* A session report goes first; the state is read again afterwards so reports
 * that arrived during a slow send are not sent stale. */
static void *worker_main(void *arg) {
    (void)arg;
    pthread_mutex_lock(&lock);
    for (;;) {
        while (!pending.has_session && !pending.has_state)
            pthread_cond_wait(&wake, &lock);

        if (pending.has_session) {
            uint64_t seq = pending.session_seq;
            pending.has_session = 0;
            pthread_mutex_unlock(&lock);
            deliver("pane.report_agent_session", NULL, seq);
        } else {
            const char *state = pending.state;
            uint64_t seq = pending.state_seq;
            pending.has_state = 0;
            pthread_mutex_unlock(&lock);
            deliver("pane.report_agent", state, seq);
        }

        pthread_mutex_lock(&lock);
    }
    return NULL;
}

/* Queue a report; a newer state replaces one that has not been sent yet. */
static void queue_state(const char *state) {
    pthread_mutex_lock(&lock);
    if (!last_queued_state || strcmp(state, last_queued_state) != 0) {
        last_queued_state = state;
        pending.has_state = 1;
        pending.state = state;
        pending.state_seq = ++report_seq;
        pthread_cond_signal(&wake);
    }
    pthread_mutex_unlock(&lock);
}

static void queue_session(void) {
    pthread_mutex_lock(&lock);
    pending.has_session = 1;
    pending.session_seq = ++report_seq;
    pthread_cond_signal(&wake);
    pthread_mutex_unlock(&lock);
}

static void start_reporting(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    report_seq = (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000ULL;

    pthread_t thread;
    pthread_mutex_init(&lock, NULL);
    pthread_cond_init(&wake, NULL);
    if (pthread_create(&thread, NULL, worker_main, NULL) != 0) {
        active = 0;
        return;
    }
    pthread_detach(thread);

    if (session_id[0]) queue_session();
    queue_state("idle");
}

/* --- JSON-RPC --- */

static void send_json(cJSON *root) {
    char *str = cJSON_PrintUnformatted(root);
    if (str) {
        fprintf(stdout, "%s\n", str);
        fflush(stdout);
        free(str);
    }
    cJSON_Delete(root);
}

static cJSON *make_response(int id) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "jsonrpc", "2.0");
    cJSON_AddNumberToObject(root, "id", id);
    return root;
}

static void respond_continue(int id) {
    cJSON *root = make_response(id);
    cJSON *result = cJSON_CreateObject();
    cJSON_AddStringToObject(result, "action", "continue");
    cJSON_AddItemToObject(root, "result", result);
    send_json(root);
}

static void handle_initialize(int id, const cJSON *params) {
    const cJSON *mode = cJSON_GetObjectItem(params, "mode");
    const cJSON *sid = cJSON_GetObjectItem(params, "session_id");
    const char *env = getenv("HERDR_ENV");
    socket_path = getenv("HERDR_SOCKET_PATH");
    pane_id = getenv("HERDR_PANE_ID");

    active = cJSON_IsString(mode) && strcmp(mode->valuestring, "repl") == 0 &&
             env && strcmp(env, "1") == 0 &&
             socket_path && *socket_path && pane_id && *pane_id;

    /* Replying first keeps the handshake clear of any socket work. */
    cJSON *root = make_response(id);
    cJSON *result = cJSON_CreateObject();
    cJSON_AddStringToObject(result, "name", "herdr-state");
#ifdef PLUGIN_VERSION
    cJSON_AddStringToObject(result, "version", PLUGIN_VERSION);
#else
    cJSON_AddStringToObject(result, "version", "0.0.0");
#endif
    cJSON_AddStringToObject(result, "description", "Reports agent state to herdr");
    cJSON *hooks = cJSON_CreateArray();
    cJSON_AddItemToArray(hooks, cJSON_CreateString("pre_llm_send"));
    cJSON_AddItemToArray(hooks, cJSON_CreateString("turn_end"));
    cJSON_AddItemToObject(result, "hooks", hooks);
    cJSON_AddItemToObject(result, "tools", cJSON_CreateArray());
    cJSON_AddNumberToObject(result, "priority", 900);
    cJSON_AddItemToObject(root, "result", result);
    send_json(root);

    if (active) {
        if (cJSON_IsString(sid))
            snprintf(session_id, sizeof(session_id), "%s", sid->valuestring);
        start_reporting();
    }
}

static void handle_hook(int id, const char *state) {
    respond_continue(id);
    if (active) queue_state(state);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);

    char *line = malloc(LINE_BUF_SIZE);
    if (!line) return 1;

    while (fgets(line, LINE_BUF_SIZE, stdin)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        if (len == 0) continue;

        cJSON *request = cJSON_Parse(line);
        if (!request) continue;

        const cJSON *method_j = cJSON_GetObjectItem(request, "method");
        const cJSON *id_j = cJSON_GetObjectItem(request, "id");
        if (!id_j) { /* a notification: JSON-RPC forbids a reply */
            cJSON_Delete(request);
            continue;
        }
        const char *method = cJSON_IsString(method_j) ? method_j->valuestring : "";
        int id = cJSON_IsNumber(id_j) ? id_j->valueint : 0;

        if (strcmp(method, "initialize") == 0) {
            handle_initialize(id, cJSON_GetObjectItem(request, "params"));
        } else if (strcmp(method, "hook/pre_llm_send") == 0) {
            handle_hook(id, "working");
        } else if (strcmp(method, "hook/turn_end") == 0) {
            handle_hook(id, "idle");
        } else if (strcmp(method, "shutdown") == 0) {
            cJSON *root = make_response(id);
            cJSON *result = cJSON_CreateObject();
            cJSON_AddBoolToObject(result, "ok", 1);
            cJSON_AddItemToObject(root, "result", result);
            send_json(root);
            cJSON_Delete(request);
            break;
        } else {
            respond_continue(id);
        }

        cJSON_Delete(request);
    }

    free(line);
    return 0;
}
