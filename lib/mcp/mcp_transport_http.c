/*
 * mcp_transport_http.c - HTTP Transport Implementation
 *
 * Streamable HTTP: each request is one POST whose reply is a JSON body or a
 * text/event-stream. A server speaking the 2025-03-26..2025-11-25 revisions
 * issues an Mcp-Session-Id header that is echoed on later requests.
 *
 * Deprecated HTTP+SSE (2024-11-05): open_legacy_sse() GETs the server URL on a
 * background thread, learns the message endpoint from its "endpoint" event,
 * and takes every response from the event stream while requests are POSTed to
 * that endpoint.
 */

#define LOG_MODULE     LOG_MOD_MCP
#define LOG_MODULE_STR "mcp"
#include "../util/log.h"
#include "mcp_transport.h"
#include "mcp_sse_parser.h"
#include "mcp_oauth.h"
#include "network/http_client.h"
#include <cJSON.h>
#include <curl/curl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define SSE_ENDPOINT_WAIT_SECONDS 10
#define SSE_RESPONSE_WAIT_SECONDS 60
#define SSE_MAX_QUEUED 64

struct McpSseStream {
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t cond;
    int stop;
    int ended;
    char *url;
    struct curl_slist *headers;
    McpSseParser parser;
    char *endpoint;
    char **messages;
    size_t message_count;
    size_t message_cap;
};

static void free_headers(HttpTransportData *data) {
    if (!data || !data->headers) {
        return;
    }

    for (size_t i = 0; i < data->header_count; i++) {
        free(data->headers[i]);
    }
    free(data->headers);
    data->headers = NULL;
    data->header_count = 0;
}

static int build_headers(HttpTransportData *data, const MCPServerConfig *config) {
    if (!data || !config) {
        return -1;
    }

    free_headers(data);

    size_t header_count = config->headers.count;
    if (header_count == 0) {
        return 0;
    }

    data->headers = malloc(header_count * sizeof(char *));
    if (!data->headers) {
        return -1;
    }

    for (size_t i = 0; i < header_count; i++) {
        KeyValue *kv = &config->headers.data[i];
        size_t header_len = strlen(kv->key) + strlen(kv->value) + 3;
        data->headers[i] = malloc(header_len);
        if (!data->headers[i]) {
            /* Clean up partial allocation */
            for (size_t j = 0; j < i; j++) {
                free(data->headers[j]);
            }
            free(data->headers);
            data->headers = NULL;
            return -1;
        }
        snprintf(data->headers[i], header_len, "%s: %s", kv->key, kv->value);
    }

    data->header_count = header_count;
    return 0;
}

static int user_set_header(const HttpTransportData *data, const char *name) {
    size_t len = strlen(name);
    for (size_t i = 0; i < data->header_count; i++) {
        if (strncasecmp(data->headers[i], name, len) == 0 && data->headers[i][len] == ':') {
            return 1;
        }
    }
    return 0;
}

/* Loads the stored bearer token unless the configuration sets its own Authorization.
 * Returns 1 with the token in `out`, else 0. */
static int stored_bearer(MCPTransport *transport, HttpTransportData *data, char *out, size_t size) {
    if (!transport->auth_token || data->no_oauth || user_set_header(data, "Authorization")) {
        return 0;
    }
    int rc = transport->auth_token(transport->config, 0, out, size);
    if (rc > 0) {
        data->no_oauth = 1;
    }
    return rc == 0;
}

static int is_plain_ascii(const char *s) {
    for (; *s; s++) {
        if ((unsigned char)*s < 0x20 || (unsigned char)*s > 0x7e) {
            return 0;
        }
    }
    return 1;
}

/*
 * Builds the NULL-terminated header list for one POST: the configured headers
 * plus the MCP request headers the configuration did not set itself. The
 * generated strings live in `scratch`; the returned array is owned by the caller.
 */
typedef struct {
    char accept[64];
    char version[48];
    char method[128];
    char name[300];
    char session[1100];
    char authorization[OAUTH2_MAX_TOKEN_LEN + 32];
} GeneratedHeaders;

static const char **build_post_headers(const MCPTransport *transport, const HttpTransportData *data,
                                       const McpRequestInfo *info, const char *bearer,
                                       GeneratedHeaders *scratch) {
    const char **list = calloc(data->header_count + 7, sizeof(char *));
    if (!list) {
        return NULL;
    }

    size_t n = 0;
    for (size_t i = 0; i < data->header_count; i++) {
        list[n++] = data->headers[i];
    }

    if (!user_set_header(data, "Accept")) {
        snprintf(scratch->accept, sizeof(scratch->accept), "Accept: application/json, text/event-stream");
        list[n++] = scratch->accept;
    }
    if (transport->protocol_version[0] && strcmp(info->method, "initialize") != 0 &&
        !user_set_header(data, "MCP-Protocol-Version")) {
        snprintf(scratch->version, sizeof(scratch->version), "MCP-Protocol-Version: %s",
                 transport->protocol_version);
        list[n++] = scratch->version;
    }
    if (info->method[0] && !data->post_url && !user_set_header(data, "Mcp-Method")) {
        snprintf(scratch->method, sizeof(scratch->method), "Mcp-Method: %s", info->method);
        list[n++] = scratch->method;
    }
    if (info->name[0] && is_plain_ascii(info->name) && !data->post_url &&
        (strcmp(info->method, "tools/call") == 0 || strcmp(info->method, "prompts/get") == 0 ||
         strcmp(info->method, "resources/read") == 0) &&
        !user_set_header(data, "Mcp-Name")) {
        snprintf(scratch->name, sizeof(scratch->name), "Mcp-Name: %s", info->name);
        list[n++] = scratch->name;
    }
    if (bearer && !user_set_header(data, "Authorization")) {
        snprintf(scratch->authorization, sizeof(scratch->authorization), "Authorization: Bearer %s", bearer);
        list[n++] = scratch->authorization;
    }
    if (data->session_id && !user_set_header(data, "Mcp-Session-Id")) {
        snprintf(scratch->session, sizeof(scratch->session), "Mcp-Session-Id: %s", data->session_id);
        list[n++] = scratch->session;
    }
    list[n] = NULL;
    return list;
}

static char *header_value(const char *raw_headers, const char *name) {
    if (!raw_headers) {
        return NULL;
    }
    size_t name_len = strlen(name);
    const char *line = raw_headers;
    while (*line) {
        const char *eol = strpbrk(line, "\r\n");
        size_t line_len = eol ? (size_t)(eol - line) : strlen(line);
        if (line_len > name_len && strncasecmp(line, name, name_len) == 0 && line[name_len] == ':') {
            const char *value = line + name_len + 1;
            const char *end = line + line_len;
            while (value < end && (*value == ' ' || *value == '\t')) {
                value++;
            }
            return strndup(value, (size_t)(end - value));
        }
        if (!eol) {
            break;
        }
        line = eol + 1;
        while (*line == '\r' || *line == '\n') {
            line++;
        }
    }
    return NULL;
}

static int http_connect(MCPTransport *transport, const MCPServerConfig *config) {
    if (!transport || !config) {
        return -1;
    }

    if (config->type != MCP_SERVER_HTTP && config->type != MCP_SERVER_SSE) {
        LOG_ERROR("HTTP transport: wrong server type");
        return -1;
    }

    if (!config->url) {
        LOG_ERROR("HTTP transport: no URL specified");
        return -1;
    }

    HttpTransportData *data = transport->data;
    if (!data) {
        return -1;
    }

    /* Pre-build headers for reuse across requests */
    if (build_headers(data, config) != 0) {
        LOG_ERROR("HTTP transport: failed to build headers");
        return -1;
    }

    transport->config = config;
    transport->connected = 1;

    LOG_INFO("HTTP transport: initialized for %s", config->name);
    return 0;
}

/* ---- HTTP+SSE event stream ---- */

/* Only JSON-RPC responses are queued; notifications and junk are dropped on arrival. */
static int is_response_message(const char *data) {
    cJSON *json = cJSON_Parse(data);
    cJSON *id = json ? cJSON_GetObjectItem(json, "id") : NULL;
    int ok = cJSON_IsNumber(id) &&
             (cJSON_GetObjectItem(json, "result") || cJSON_GetObjectItem(json, "error"));
    cJSON_Delete(json);
    return ok;
}

static void stream_on_event(const char *event, const char *data, void *user_data) {
    McpSseStream *stream = user_data;

    pthread_mutex_lock(&stream->mutex);
    if (strcmp(event, "endpoint") == 0) {
        if (!stream->endpoint) {
            stream->endpoint = strdup(data);
        }
    } else if (strcmp(event, "message") == 0 && is_response_message(data) &&
               stream->message_count < SSE_MAX_QUEUED) {
        if (stream->message_count == stream->message_cap) {
            size_t cap = stream->message_cap ? stream->message_cap * 2 : 8;
            char **grown = realloc(stream->messages, cap * sizeof(char *));
            if (grown) {
                stream->messages = grown;
                stream->message_cap = cap;
            }
        }
        if (stream->message_count < stream->message_cap) {
            char *copy = strdup(data);
            if (copy) {
                stream->messages[stream->message_count++] = copy;
            }
        }
    }
    pthread_cond_broadcast(&stream->cond);
    pthread_mutex_unlock(&stream->mutex);
}

static size_t stream_write_cb(char *contents, size_t size, size_t nmemb, void *userp) {
    McpSseStream *stream = userp;
    size_t len = size * nmemb;
    if (mcp_sse_parser_feed(&stream->parser, contents, len, stream_on_event, stream) != 0) {
        return 0;
    }
    return len;
}

static int stream_progress_cb(void *clientp, curl_off_t dltotal, curl_off_t dlnow,
                              curl_off_t ultotal, curl_off_t ulnow) {
    (void)dltotal; (void)dlnow; (void)ultotal; (void)ulnow;
    McpSseStream *stream = clientp;
    pthread_mutex_lock(&stream->mutex);
    int stop = stream->stop;
    pthread_mutex_unlock(&stream->mutex);
    return stop ? 1 : 0;
}

static void *stream_thread(void *arg) {
    McpSseStream *stream = arg;

    CURL *curl = curl_easy_init();
    if (curl) {
        http_configure_ssl(curl);
        curl_easy_setopt(curl, CURLOPT_URL, stream->url);
        curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, stream->headers);
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, stream_write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, stream);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, stream_progress_cb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, stream);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
        curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
        CURLcode rc = curl_easy_perform(curl);
        if (rc != CURLE_OK && rc != CURLE_ABORTED_BY_CALLBACK) {
            LOG_ERROR("HTTP transport: event stream ended: %s", curl_easy_strerror(rc));
        }
        curl_easy_cleanup(curl);
    }

    pthread_mutex_lock(&stream->mutex);
    stream->ended = 1;
    pthread_cond_broadcast(&stream->cond);
    pthread_mutex_unlock(&stream->mutex);
    return NULL;
}

static void stream_destroy(McpSseStream *stream) {
    if (!stream) {
        return;
    }

    pthread_mutex_lock(&stream->mutex);
    stream->stop = 1;
    pthread_mutex_unlock(&stream->mutex);
    pthread_join(stream->thread, NULL);

    for (size_t i = 0; i < stream->message_count; i++) {
        free(stream->messages[i]);
    }
    free(stream->messages);
    free(stream->endpoint);
    free(stream->url);
    curl_slist_free_all(stream->headers);
    mcp_sse_parser_free(&stream->parser);
    pthread_mutex_destroy(&stream->mutex);
    pthread_cond_destroy(&stream->cond);
    free(stream);
}

static struct timespec deadline_in(int seconds) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += seconds;
    return ts;
}

/* Waits on the stream's condition until `deadline`, waking every 100 ms to notice
 * cancellation. Returns non-zero on timeout or cancellation; 0 means re-check the
 * condition. Caller holds stream->mutex. */
static int stream_wait(McpSseStream *stream, const struct timespec *deadline,
                       const MCPTransport *transport) {
    if (mcp_transport_cancelled(transport)) {
        return -1;
    }
    struct timespec slice;
    clock_gettime(CLOCK_REALTIME, &slice);
    slice.tv_nsec += 100000000L;
    if (slice.tv_nsec >= 1000000000L) {
        slice.tv_sec++;
        slice.tv_nsec -= 1000000000L;
    }
    if (slice.tv_sec > deadline->tv_sec ||
        (slice.tv_sec == deadline->tv_sec && slice.tv_nsec > deadline->tv_nsec)) {
        slice = *deadline;
    }
    if (pthread_cond_timedwait(&stream->cond, &stream->mutex, &slice) != 0) {
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        return (now.tv_sec > deadline->tv_sec ||
                (now.tv_sec == deadline->tv_sec && now.tv_nsec >= deadline->tv_nsec)) ? -1 : 0;
    }
    return 0;
}

/* Resolves `endpoint` against `base` and requires the result to share the
 * base's origin, so a server cannot redirect requests (and the configured
 * headers) to another host. Returns a malloc'd URL or NULL. */
static char *resolve_endpoint(const char *base, const char *endpoint) {
    CURLU *resolved = curl_url();
    CURLU *origin = curl_url();
    char *url = NULL;
    char *parts[6] = {0};

    if (resolved && origin &&
        curl_url_set(resolved, CURLUPART_URL, base, 0) == CURLUE_OK &&
        curl_url_set(origin, CURLUPART_URL, base, 0) == CURLUE_OK &&
        curl_url_set(resolved, CURLUPART_URL, endpoint, 0) == CURLUE_OK) {
        CURLUPart fields[3] = { CURLUPART_SCHEME, CURLUPART_HOST, CURLUPART_PORT };
        int same = 1;
        for (int i = 0; i < 3 && same; i++) {
            curl_url_get(resolved, fields[i], &parts[i], CURLU_DEFAULT_PORT);
            curl_url_get(origin, fields[i], &parts[3 + i], CURLU_DEFAULT_PORT);
            same = parts[i] && parts[3 + i] && strcmp(parts[i], parts[3 + i]) == 0;
        }
        char *full = NULL;
        if (same && curl_url_get(resolved, CURLUPART_URL, &full, 0) == CURLUE_OK && full) {
            url = strdup(full);
        }
        curl_free(full);
    }

    for (int i = 0; i < 6; i++) {
        curl_free(parts[i]);
    }
    curl_url_cleanup(resolved);
    curl_url_cleanup(origin);
    return url;
}

static int http_open_legacy_sse(MCPTransport *transport) {
    if (!transport || !transport->connected || !transport->config) {
        return -1;
    }
    HttpTransportData *data = transport->data;
    if (!data || data->stream) {
        return -1;
    }

    McpSseStream *stream = calloc(1, sizeof(McpSseStream));
    if (!stream) {
        return -1;
    }
    pthread_mutex_init(&stream->mutex, NULL);
    pthread_cond_init(&stream->cond, NULL);
    mcp_sse_parser_init(&stream->parser);
    stream->url = strdup(transport->config->url);
    stream->headers = curl_slist_append(NULL, "Accept: text/event-stream");
    for (size_t i = 0; stream->headers && i < data->header_count; i++) {
        struct curl_slist *next = curl_slist_append(stream->headers, data->headers[i]);
        if (!next) {
            curl_slist_free_all(stream->headers);
            stream->headers = NULL;
            break;
        }
        stream->headers = next;
    }
    char token[OAUTH2_MAX_TOKEN_LEN] = "";
    if (stream->headers && stored_bearer(transport, data, token, sizeof(token))) {
        char line[OAUTH2_MAX_TOKEN_LEN + 32];
        snprintf(line, sizeof(line), "Authorization: Bearer %s", token);
        struct curl_slist *next = curl_slist_append(stream->headers, line);
        if (next) {
            stream->headers = next;
        } else {
            curl_slist_free_all(stream->headers);
            stream->headers = NULL;
        }
        memset(line, 0, sizeof(line));
    }
    memset(token, 0, sizeof(token));
    if (!stream->url || !stream->headers ||
        pthread_create(&stream->thread, NULL, stream_thread, stream) != 0) {
        free(stream->url);
        curl_slist_free_all(stream->headers);
        pthread_mutex_destroy(&stream->mutex);
        pthread_cond_destroy(&stream->cond);
        free(stream);
        return -1;
    }

    struct timespec deadline = deadline_in(SSE_ENDPOINT_WAIT_SECONDS);
    pthread_mutex_lock(&stream->mutex);
    while (!stream->endpoint && !stream->ended) {
        if (stream_wait(stream, &deadline, transport) != 0) {
            break;
        }
    }
    char *endpoint = stream->endpoint ? strdup(stream->endpoint) : NULL;
    pthread_mutex_unlock(&stream->mutex);

    char *post_url = endpoint ? resolve_endpoint(transport->config->url, endpoint) : NULL;
    free(endpoint);
    if (!post_url) {
        LOG_ERROR("HTTP transport: no usable endpoint event from %s", transport->config->name);
        stream_destroy(stream);
        return -1;
    }

    data->stream = stream;
    data->post_url = post_url;
    LOG_INFO("HTTP transport: legacy HTTP+SSE endpoint for %s", transport->config->name);
    return 0;
}

static int stream_wait_response(McpSseStream *stream, const MCPTransport *transport, double id,
                               char **response) {
    struct timespec deadline = deadline_in(SSE_RESPONSE_WAIT_SECONDS);
    int rc = -1;

    pthread_mutex_lock(&stream->mutex);
    for (;;) {
        for (size_t i = 0; i < stream->message_count; i++) {
            char *message = stream->messages[i];
            cJSON *json = cJSON_Parse(message);
            cJSON *msg_id = json ? cJSON_GetObjectItem(json, "id") : NULL;
            int match = cJSON_IsNumber(msg_id) && msg_id->valuedouble == id &&
                        (cJSON_GetObjectItem(json, "result") || cJSON_GetObjectItem(json, "error"));
            cJSON_Delete(json);
            if (match) {
                *response = message;
                memmove(&stream->messages[i], &stream->messages[i + 1],
                        (stream->message_count - i - 1) * sizeof(char *));
                stream->message_count--;
                rc = 0;
                goto done;
            }
        }
        if (stream->ended || stream_wait(stream, &deadline, transport) != 0) {
            break;
        }
    }
done:
    pthread_mutex_unlock(&stream->mutex);
    return rc;
}

/* ---- Request / response ---- */

static int http_disconnect(MCPTransport *transport) {
    if (!transport) {
        return 0;
    }

    HttpTransportData *data = transport->data;
    if (data) {
        stream_destroy(data->stream);
        data->stream = NULL;
        free(data->post_url);
        data->post_url = NULL;
        free(data->session_id);
        data->session_id = NULL;
        free_headers(data);
    }

    transport->connected = 0;

    LOG_INFO("HTTP transport: disconnected");
    return 0;
}

/* Turns a finished POST into the transport-level result. */
static int finish_post(MCPTransport *transport, HttpTransportData *data,
                       const McpRequestInfo *info, struct HTTPResponse *http, int post_rc,
                       char **response) {
    long status = http->http_status;
    const char *name = transport->config->name;

    if (post_rc != 0 && status == 0) {
        return -1;
    }

    char *session_id = header_value(http->raw_headers, "Mcp-Session-Id");
    if (session_id) {
        free(data->session_id);
        data->session_id = session_id;
    }

    if (status == 401 || status == 403) {
        MCPAuthChallenge challenge;
        transport->auth_scope[0] = '\0';
        int has_challenge = mcp_oauth_parse_challenge(http->raw_headers, &challenge) == 0;
        if (has_challenge) {
            snprintf(transport->auth_scope, sizeof(transport->auth_scope), "%s", challenge.scope);
        }
        int more_scope = has_challenge && strcmp(challenge.error, "insufficient_scope") == 0;
        char message[256];
        snprintf(message, sizeof(message), "MCP server '%s' needs authorization (HTTP %ld%s); sign in with /mcp",
                 name, status, more_scope ? ", insufficient_scope" : "");
        *response = mcp_make_error_response(MCP_RPC_AUTH_REQUIRED, message, status);
        return *response ? 0 : -1;
    }

    if (status >= 300) {
        cJSON *body = http->data ? cJSON_Parse(http->data) : NULL;
        int is_rpc_error = cJSON_IsObject(body) && cJSON_GetObjectItem(body, "error");
        cJSON_Delete(body);
        if (is_rpc_error) {
            *response = strdup(http->data);
        } else {
            char message[64];
            snprintf(message, sizeof(message), "HTTP %ld", status);
            *response = mcp_make_error_response(MCP_RPC_HTTP_ERROR, message, status);
        }
        return *response ? 0 : -1;
    }

    /* HTTP+SSE: the POST reply is only an ack; the response follows on the stream. */
    if (!info->has_id || data->stream) {
        return 0;
    }

    if (!http->data || http->size == 0) {
        LOG_ERROR("HTTP transport: empty response");
        return -1;
    }

    if (http->content_type && strncasecmp(http->content_type, "text/event-stream", 17) == 0) {
        *response = mcp_sse_find_response(http->data, http->size, info->id);
        if (!*response) {
            LOG_ERROR("HTTP transport: event stream held no response to request %.0f", info->id);
            return -1;
        }
        return 0;
    }

    *response = strdup(http->data);
    return *response ? 0 : -1;
}

static int http_cancelled(void *ctx) {
    return mcp_transport_cancelled(ctx);
}

static int http_send_request(MCPTransport *transport, const char *request, char **response) {
    if (!transport || !transport->connected || !request || !response) {
        return -1;
    }

    if (!transport->config || !transport->config->url) {
        LOG_ERROR("HTTP transport: not configured");
        return -1;
    }

    HttpTransportData *data = transport->data;
    if (!data) {
        return -1;
    }

    *response = NULL;

    McpRequestInfo info;
    if (mcp_request_info_parse(request, &info) != 0) {
        LOG_ERROR("HTTP transport: request is not a JSON object");
        return -1;
    }

    /* Redirects would carry the configured headers and session id to another host,
     * and a retried tools/call could run twice. */
    struct HTTPConfig config = DEFAULT_HTTP_CONFIG;
    config.capture_response_headers = 1;
    config.follow_redirects = 0;
    config.no_retries = 1;
    config.should_abort = http_cancelled;
    config.abort_ctx = transport;

    /* A stored token is sent unless the configuration sets its own Authorization. A 401 to
     * a token that was sent refreshes it and retries once; further 401s are final. */
    char token[OAUTH2_MAX_TOKEN_LEN] = "";
    int bearer = stored_bearer(transport, data, token, sizeof(token));

    const char *url = data->post_url ? data->post_url : transport->config->url;
    struct HTTPResponse http = {0};
    int post_rc = -1;
    for (int attempt = 0; attempt < 2; attempt++) {
        GeneratedHeaders scratch;
        const char **headers = build_post_headers(transport, data, &info, bearer ? token : NULL, &scratch);
        if (!headers) {
            memset(token, 0, sizeof(token));
            return -1;
        }
        post_rc = http_post_with_config(url, request, headers, &config, &http);
        free(headers);
        memset(scratch.authorization, 0, sizeof(scratch.authorization));
        if (http.http_status != 401 || !bearer || attempt > 0 ||
            transport->auth_token(transport->config, 1, token, sizeof(token)) != 0) {
            break;
        }
        cleanup_response(&http);
        memset(&http, 0, sizeof(http));
    }
    memset(token, 0, sizeof(token));

    int rc = finish_post(transport, data, &info, &http, post_rc, response);
    if (post_rc != 0 && http.http_status == 0) {
        LOG_ERROR("HTTP transport: POST request failed");
    }
    cleanup_response(&http);

    if (rc == 0 && data->stream && info.has_id && !*response) {
        rc = stream_wait_response(data->stream, transport, info.id, response);
    }
    return rc;
}

static void http_destroy(MCPTransport *transport) {
    if (!transport) {
        return;
    }

    http_disconnect(transport);
    free(transport->data);
    free(transport);
}

const MCPTransportOps mcp_transport_http_ops = {
    .connect = http_connect,
    .disconnect = http_disconnect,
    .send_request = http_send_request,
    .open_legacy_sse = http_open_legacy_sse,
    .destroy = http_destroy
};
