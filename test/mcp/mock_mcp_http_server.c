#include "mock_mcp_http_server.h"
#include <arpa/inet.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define MAX_CAPTURES 32
#define TOOLS_JSON "{\"tools\":[{\"name\":\"echo\",\"description\":\"d\"," \
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\"}},\"required\":[\"text\"]}}]}"

typedef struct { char headers[2048]; char body[4096]; } Capture;

static int g_listen_fd = -1;
static volatile int g_stop;
static MockMcpMode g_mode;
static pthread_t g_accept_thread;
static pthread_mutex_t g_lock;
static Capture g_captures[MAX_CAPTURES];
static int g_capture_count;
static int g_sse_fd = -1;
static char g_valid_token[64] = "access-1";
static int g_refresh_enabled = 1;
static int g_forbidden;
static int g_port;
static struct { char path[64]; int count; } g_hits[16];

static void send_all(int fd, const char *s) {
    size_t len = strlen(s);
    while (len > 0) {
        ssize_t n = send(fd, s, len, 0);
        if (n <= 0) return;
        s += n;
        len -= (size_t)n;
    }
}

static void respond(int fd, const char *status, const char *extra_headers, const char *ctype, const char *body) {
    char head[512];
    snprintf(head, sizeof(head), "HTTP/1.1 %s\r\nContent-Type: %s\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n",
             status, ctype, extra_headers, strlen(body));
    send_all(fd, head);
    send_all(fd, body);
}

static int request_id(const char *body) {
    const char *p = strstr(body, "\"id\":");
    return p ? atoi(p + 5) : -1;
}

static void result_json(char *out, size_t n, int id, const char *method) {
    if (strstr(method, "initialize")) {
        snprintf(out, n, "{\"jsonrpc\":\"2.0\",\"id\":%d,\"result\":{\"protocolVersion\":\"2025-03-26\"}}", id);
    } else if (strstr(method, "tools/call")) {
        snprintf(out, n, "{\"jsonrpc\":\"2.0\",\"id\":%d,\"result\":{\"content\":[{\"type\":\"text\",\"text\":\"pong\"}]}}", id);
    } else {
        snprintf(out, n, "{\"jsonrpc\":\"2.0\",\"id\":%d,\"result\":%s}", id, TOOLS_JSON);
    }
}

static void handle_sse_get(int fd) {
    pthread_mutex_lock(&g_lock);
    g_sse_fd = fd;
    pthread_mutex_unlock(&g_lock);
    send_all(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n"
                 "event: endpoint\ndata: /messages?sid=1\n\n");
    char c;
    while (!g_stop && recv(fd, &c, 1, MSG_PEEK | MSG_DONTWAIT) != 0) usleep(20000);
    pthread_mutex_lock(&g_lock);
    if (g_sse_fd == fd) g_sse_fd = -1;
    pthread_mutex_unlock(&g_lock);
}

static void count_hit(const char *path) {
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < 16; i++) {
        if (g_hits[i].path[0] == '\0') snprintf(g_hits[i].path, sizeof(g_hits[i].path), "%s", path);
        if (strcmp(g_hits[i].path, path) == 0) { g_hits[i].count++; break; }
    }
    pthread_mutex_unlock(&g_lock);
}

int mock_mcp_oauth_hits(const char *path) {
    int n = 0;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < 16; i++) if (strcmp(g_hits[i].path, path) == 0) n = g_hits[i].count;
    pthread_mutex_unlock(&g_lock);
    return n;
}

void mock_mcp_oauth_set_valid_token(const char *token) { snprintf(g_valid_token, sizeof(g_valid_token), "%s", token); }
void mock_mcp_oauth_set_refresh_enabled(int enabled) { g_refresh_enabled = enabled; }
void mock_mcp_oauth_set_forbidden(int on) { g_forbidden = on; }

static void handle_oauth_post(int fd, const char *path, const char *headers, const char *body, MockMcpMode *mode) {
    char json[1024];
    if (strcmp(path, "/register") == 0) {
        respond(fd, "201 Created", "", "application/json", "{\"client_id\":\"dcr-client\",\"client_secret\":\"dcr-secret\"}");
    } else if (strcmp(path, "/token") == 0) {
        if (strstr(body, "grant_type=authorization_code")) {
            respond(fd, "200 OK", "", "application/json", "{\"access_token\":\"access-1\",\"refresh_token\":\"refresh-1\",\"expires_in\":3600}");
        } else if (g_refresh_enabled && strstr(body, "refresh_token=refresh-1")) {
            respond(fd, "200 OK", "", "application/json", "{\"access_token\":\"access-2\",\"refresh_token\":\"refresh-2\",\"expires_in\":3600}");
        } else {
            respond(fd, "400 Bad Request", "", "application/json", "{\"error\":\"invalid_grant\"}");
        }
    } else {
        char want[96];
        snprintf(want, sizeof(want), "Authorization: Bearer %s", g_valid_token);
        if (!strstr(headers, want)) {
            snprintf(json, sizeof(json), "WWW-Authenticate: Bearer resource_metadata=\"http://127.0.0.1:%d/.well-known/oauth-protected-resource\", scope=\"mcp.read\"\r\n", g_port);
            respond(fd, "401 Unauthorized", json, "text/plain", "no");
            return;
        }
        if (g_forbidden) {
            respond(fd, "403 Forbidden", "WWW-Authenticate: Bearer error=\"insufficient_scope\", scope=\"mcp.write\"\r\n", "text/plain", "no");
            return;
        }
        *mode = MOCK_MCP_MODERN;
    }
}

static void handle_oauth_get(int fd, const char *path) {
    char json[1024];
    if (strncmp(path, "/.well-known/oauth-protected-resource", 37) == 0) {
        snprintf(json, sizeof(json), "{\"resource\":\"http://127.0.0.1:%d/mcp\",\"authorization_servers\":[\"http://127.0.0.1:%d\"],\"scopes_supported\":[\"mcp.read\",\"mcp.write\"]}", g_port, g_port);
    } else if (strncmp(path, "/.well-known/oauth-authorization-server", 39) == 0) {
        snprintf(json, sizeof(json), "{\"issuer\":\"http://127.0.0.1:%d\",\"authorization_endpoint\":\"http://127.0.0.1:%d/authorize\",\"token_endpoint\":\"http://127.0.0.1:%d/token\",\"registration_endpoint\":\"http://127.0.0.1:%d/register\",\"code_challenge_methods_supported\":[\"S256\"]}", g_port, g_port, g_port, g_port);
    } else {
        respond(fd, "404 Not Found", "", "text/plain", "no");
        return;
    }
    respond(fd, "200 OK", "", "application/json", json);
}

static void handle_post(int fd, const char *path, const char *headers, const char *body) {
    char json[1024];
    int id = request_id(body);
    MockMcpMode mode = g_mode;

    if (mode == MOCK_MCP_OAUTH) {
        count_hit(path);
        handle_oauth_post(fd, path, headers, body, &mode);
        if (mode == MOCK_MCP_OAUTH) return;
        if (strcmp(path, "/register") == 0 || strcmp(path, "/token") == 0) return;
    }

    if (mode == MOCK_MCP_AUTH) {
        respond(fd, "401 Unauthorized", "WWW-Authenticate: Bearer\r\n", "text/plain", "no");
        return;
    }
    if (mode == MOCK_MCP_LEGACY_SSE) {
        if (strncmp(path, "/messages", 9) != 0) {
            respond(fd, "405 Method Not Allowed", "", "text/plain", "no");
            return;
        }
        respond(fd, "202 Accepted", "", "text/plain", "");
        if (id >= 0 && !strstr(body, "notifications/")) {
            result_json(json, sizeof(json), id, body);
            char event[1200];
            snprintf(event, sizeof(event), "event: message\ndata: %s\n\n", json);
            pthread_mutex_lock(&g_lock);
            if (g_sse_fd >= 0) send_all(g_sse_fd, event);
            pthread_mutex_unlock(&g_lock);
        }
        return;
    }
    if (strstr(body, "notifications/")) {
        respond(fd, "202 Accepted", "", "text/plain", "");
        return;
    }
    if (mode == MOCK_MCP_MODERN) {
        if (strstr(body, "server/discover")) {
            snprintf(json, sizeof(json), "{\"jsonrpc\":\"2.0\",\"id\":%d,\"result\":{\"supportedVersions\":[\"2026-07-28\"]}}", id);
            respond(fd, "200 OK", "", "application/json", json);
        } else if (strstr(body, "tools/list")) {
            result_json(json, sizeof(json), id, "tools/list");
            char sse[1400];
            snprintf(sse, sizeof(sse), "event: message\ndata: {\"jsonrpc\":\"2.0\",\"method\":\"notifications/progress\"}\n\n"
                                       "event: message\ndata: %s\n\n", json);
            respond(fd, "200 OK", "", "text/event-stream", sse);
        } else {
            result_json(json, sizeof(json), id, body);
            respond(fd, "200 OK", "", "application/json", json);
        }
        return;
    }
    /* legacy streamable HTTP */
    if (strstr(body, "server/discover")) {
        respond(fd, "400 Bad Request", "", "text/plain", "unknown method");
    } else if (strstr(body, "\"initialize\"")) {
        result_json(json, sizeof(json), id, "initialize");
        respond(fd, "200 OK", "Mcp-Session-Id: sess-42\r\n", "application/json", json);
    } else if (!strstr(headers, "Mcp-Session-Id: sess-42")) {
        respond(fd, "400 Bad Request", "", "text/plain", "missing session");
    } else {
        result_json(json, sizeof(json), id, body);
        respond(fd, "200 OK", "", "application/json", json);
    }
}

static void *connection_thread(void *arg) {
    int fd = (int)(long)arg;
    char buf[8192] = "";
    size_t used = 0;
    char *end = NULL;

    while (used < sizeof(buf) - 1 && !(end = strstr(buf, "\r\n\r\n"))) {
        ssize_t n = recv(fd, buf + used, sizeof(buf) - 1 - used, 0);
        if (n <= 0) break;
        used += (size_t)n;
        buf[used] = '\0';
    }
    if (!end) { close(fd); return NULL; }

    size_t head_len = (size_t)(end - buf) + 4;
    const char *cl = strstr(buf, "Content-Length:");
    size_t want = cl ? (size_t)atoi(cl + 15) : 0;
    while (used - head_len < want) {
        ssize_t n = recv(fd, buf + used, sizeof(buf) - 1 - used, 0);
        if (n <= 0) break;
        used += (size_t)n;
    }
    buf[used] = '\0';

    char path[128] = "";
    sscanf(buf, "%*s %127s", path);
    char *body = buf + head_len;

    if (strncmp(buf, "GET", 3) == 0) {
        if (g_mode == MOCK_MCP_OAUTH) { count_hit(path); handle_oauth_get(fd, path); }
        else if (g_mode == MOCK_MCP_LEGACY_SSE) handle_sse_get(fd);
        else respond(fd, "405 Method Not Allowed", "", "text/plain", "no");
    } else {
        pthread_mutex_lock(&g_lock);
        if (g_capture_count < MAX_CAPTURES) {
            Capture *c = &g_captures[g_capture_count++];
            snprintf(c->headers, sizeof(c->headers), "%.*s", (int)head_len, buf);
            snprintf(c->body, sizeof(c->body), "%s", body);
        }
        pthread_mutex_unlock(&g_lock);
        handle_post(fd, path, buf, body);
    }
    close(fd);
    return NULL;
}

static void *accept_loop(void *arg) {
    (void)arg;
    while (!g_stop) {
        int fd = accept(g_listen_fd, NULL, NULL);
        if (fd < 0) break;
        pthread_t t;
        if (pthread_create(&t, NULL, connection_thread, (void *)(long)fd) == 0) pthread_detach(t);
        else close(fd);
    }
    return NULL;
}

int mock_mcp_http_start(MockMcpMode mode) {
    g_stop = 0;
    pthread_mutex_init(&g_lock, NULL);
    g_mode = mode;
    g_capture_count = 0;
    memset(g_hits, 0, sizeof(g_hits));
    snprintf(g_valid_token, sizeof(g_valid_token), "access-1");
    g_refresh_enabled = 1;
    g_forbidden = 0;
    g_listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen_fd < 0) return -1;
    int one = 1;
    setsockopt(g_listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = 0 };
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    socklen_t len = sizeof(addr);
    if (bind(g_listen_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(g_listen_fd, 16) != 0 ||
        getsockname(g_listen_fd, (struct sockaddr *)&addr, &len) != 0 ||
        pthread_create(&g_accept_thread, NULL, accept_loop, NULL) != 0) {
        close(g_listen_fd);
        return -1;
    }
    g_port = ntohs(addr.sin_port);
    return g_port;
}

void mock_mcp_http_set_mode(MockMcpMode mode) { g_mode = mode; }

void mock_mcp_http_stop(void) {
    g_stop = 1;
    shutdown(g_listen_fd, SHUT_RDWR);
    close(g_listen_fd);
    pthread_join(g_accept_thread, NULL);
}

static const Capture *find_capture(const char *needle) {
    const Capture *found = NULL;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < g_capture_count; i++) {
        if (strstr(g_captures[i].body, needle)) found = &g_captures[i];
    }
    pthread_mutex_unlock(&g_lock);
    return found;
}

const char *mock_mcp_http_last_headers(const char *needle) {
    const Capture *c = find_capture(needle);
    return c ? c->headers : NULL;
}

const char *mock_mcp_http_last_body(const char *needle) {
    const Capture *c = find_capture(needle);
    return c ? c->body : NULL;
}

void mock_mcp_http_clear_captures(void) {
    pthread_mutex_lock(&g_lock);
    g_capture_count = 0;
    pthread_mutex_unlock(&g_lock);
}
