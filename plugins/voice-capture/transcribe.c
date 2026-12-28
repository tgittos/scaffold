#include "transcribe.h"

#include "../../lib/network/embedded_cacert.h"

#include <curl/curl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_BODY (1024 * 1024)

typedef struct {
    char *data;
    size_t len;
} Body;

static size_t body_write(char *p, size_t size, size_t nmemb, void *ud) {
    Body *b = ud;
    size_t n = size * nmemb;
    if (b->len + n > MAX_BODY) return 0;
    char *grown = realloc(b->data, b->len + n + 1);
    if (!grown) return 0;
    b->data = grown;
    memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = '\0';
    return n;
}

int voice_transcribe(const VoiceConfig *c, const char *wav_path, int cancel_fd, long timeout_ms,
                     char **json_out, char *err, size_t err_len) {
    *json_out = NULL;
    curl_global_init(CURL_GLOBAL_DEFAULT);
    CURL *curl = curl_easy_init();
    if (!curl) {
        snprintf(err, err_len, "curl init failed");
        return -1;
    }

    Body body = {0};
    struct curl_blob blob = {
        .data = (void *)embedded_cacert_data,
        .len = embedded_cacert_size,
        .flags = CURL_BLOB_NOCOPY,
    };
    struct curl_slist *headers = NULL;
    if (c->api_key[0]) {
        char auth[600];
        snprintf(auth, sizeof(auth), "Authorization: Bearer %s", c->api_key);
        headers = curl_slist_append(headers, auth);
    }

    curl_mime *mime = curl_mime_init(curl);
    curl_mimepart *part = curl_mime_addpart(mime);
    curl_mime_name(part, "model");
    curl_mime_data(part, c->model, CURL_ZERO_TERMINATED);
    part = curl_mime_addpart(mime);
    curl_mime_name(part, "file");
    curl_mime_filedata(part, wav_path);
    curl_mime_filename(part, "audio.wav");
    curl_mime_type(part, "audio/wav");

    curl_easy_setopt(curl, CURLOPT_URL, c->endpoint);
    curl_easy_setopt(curl, CURLOPT_MIMEPOST, mime);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_ms);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_CAINFO_BLOB, &blob);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, body_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);

    /* The multi interface wakes on cancel_fd at once; a progress callback only
     * runs about once a second while the server is silent. */
    CURLM *multi = curl_multi_init();
    curl_multi_add_handle(multi, curl);
    CURLcode rc = CURLE_OK;
    int abandoned = 0, running = 1;
    while (running && !abandoned) {
        curl_multi_perform(multi, &running);
        if (!running) break;
        struct curl_waitfd wfd = { .fd = cancel_fd, .events = CURL_WAIT_POLLIN };
        curl_multi_poll(multi, &wfd, 1, 1000, NULL);
        abandoned = (wfd.revents & (CURL_WAIT_POLLIN | CURL_WAIT_POLLPRI)) != 0;
        if (!abandoned) {
            struct pollfd p = { .fd = cancel_fd, .events = POLLIN };
            abandoned = poll(&p, 1, 0) > 0 && (p.revents & (POLLIN | POLLHUP | POLLERR));
        }
    }
    if (!abandoned) {
        int left;
        CURLMsg *m = curl_multi_info_read(multi, &left);
        rc = m ? m->data.result : CURLE_RECV_ERROR;
    }
    curl_multi_remove_handle(multi, curl);
    curl_multi_cleanup(multi);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);

    int ret;
    if (abandoned) {
        snprintf(err, err_len, "record abandoned");
        ret = -2;
    } else if (rc != CURLE_OK) {
        snprintf(err, err_len, "%s", curl_easy_strerror(rc));
        ret = -1;
    } else if (status < 200 || status >= 300) {
        snprintf(err, err_len, "HTTP %ld: %.200s", status, body.data ? body.data : "");
        ret = -1;
    } else {
        *json_out = body.data ? body.data : strdup("");
        body.data = NULL;
        ret = *json_out ? 0 : -1;
        if (ret) snprintf(err, err_len, "out of memory");
    }

    free(body.data);
    curl_mime_free(mime);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return ret;
}
