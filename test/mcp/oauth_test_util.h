#ifndef OAUTH_TEST_UTIL_H
#define OAUTH_TEST_UTIL_H

/* Shared by the MCP OAuth tests: a throwaway SCAFFOLD_HOME and a stand-in for the browser
 * that follows the authorization URL straight to the loopback redirect. */

#include "../unity/unity.h"
#include "mcp/mcp_signin.h"
#include "util/app_home.h"
#include <curl/curl.h>
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char g_oauth_home[64];

static inline void oauth_test_home_setup(const char *tag) {
    snprintf(g_oauth_home, sizeof(g_oauth_home), "/tmp/%s_XXXXXX", tag);
    TEST_ASSERT_NOT_NULL(mkdtemp(g_oauth_home));
    app_home_set_app_name("scaffold");
    TEST_ASSERT_EQUAL(0, app_home_init(g_oauth_home));
}

static inline void oauth_test_home_teardown(void) {
    app_home_cleanup();
    DIR *d = opendir(g_oauth_home);
    for (struct dirent *e; d && (e = readdir(d));) {
        char path[320];
        snprintf(path, sizeof(path), "%s/%s", g_oauth_home, e->d_name);
        unlink(path);
    }
    if (d) closedir(d);
    rmdir(g_oauth_home);
}

/* Value of query parameter `name` in `url`, percent-decoded; "" when absent. */
static inline void oauth_test_param(const char *url, const char *name, char *out, size_t n) {
    out[0] = '\0';
    char key[64];
    snprintf(key, sizeof(key), "%s=", name);
    const char *p = strchr(url, '?');
    while (p) {
        p++;
        if (strncmp(p, key, strlen(key)) == 0) {
            const char *v = p + strlen(key);
            size_t len = strcspn(v, "&");
            char *raw = strndup(v, len);
            CURL *c = curl_easy_init();
            char *dec = curl_easy_unescape(c, raw, 0, NULL);
            snprintf(out, n, "%s", dec ? dec : "");
            curl_free(dec);
            curl_easy_cleanup(c);
            free(raw);
            return;
        }
        p = strchr(p, '&');
    }
}

typedef struct {
    char url[2048];       /* authorization URL handed to the browser */
    char callback_query[512]; /* appended to the redirect URI; %STATE% is replaced by the real state */
    char page[16384];     /* what the loopback server answered */
    long status;
    pthread_t thread;
    int started;
    int open_count;
    int done_ok, done_cancelled, done_count;
    char done_message[256];
} FakeBrowser;

static size_t fake_browser_write(char *p, size_t s, size_t n, void *u) {
    FakeBrowser *b = u;
    size_t have = strlen(b->page);
    size_t take = s * n < sizeof(b->page) - 1 - have ? s * n : sizeof(b->page) - 1 - have;
    memcpy(b->page + have, p, take);
    return s * n;
}

static void *fake_browser_thread(void *arg) {
    FakeBrowser *b = arg;
    char redirect[256], state[128], target[1024], query[512];
    oauth_test_param(b->url, "redirect_uri", redirect, sizeof(redirect));
    oauth_test_param(b->url, "state", state, sizeof(state));
    const char *pct = strstr(b->callback_query, "%STATE%");
    if (pct) {
        snprintf(query, sizeof(query), "%.*s%s%s", (int)(pct - b->callback_query), b->callback_query,
                 state, pct + 7);
    } else {
        snprintf(query, sizeof(query), "%s", b->callback_query);
    }
    snprintf(target, sizeof(target), "%s?%s", redirect, query);
    CURL *c = curl_easy_init();
    curl_easy_setopt(c, CURLOPT_URL, target);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, fake_browser_write);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, b);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 10L);
    curl_easy_perform(c);
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &b->status);
    curl_easy_cleanup(c);
    return NULL;
}

static inline void fake_browser_on_url(const char *url, void *ctx) {
    FakeBrowser *b = ctx;
    snprintf(b->url, sizeof(b->url), "%s", url);
}

/* Starts following the redirect on another thread: the sign-in thread is the one that must answer it. */
static inline void fake_browser_open(const char *url, void *ctx) {
    FakeBrowser *b = ctx;
    b->open_count++;
    snprintf(b->url, sizeof(b->url), "%s", url);
    if (b->callback_query[0] && pthread_create(&b->thread, NULL, fake_browser_thread, b) == 0) {
        b->started = 1;
    }
}

static inline void fake_browser_on_done(int ok, int cancelled, const char *message, void *ctx) {
    FakeBrowser *b = ctx;
    b->done_ok = ok;
    b->done_cancelled = cancelled;
    b->done_count++;
    snprintf(b->done_message, sizeof(b->done_message), "%s", message);
}

/* Runs a sign-in to completion; returns 1 when it stored tokens. */
static inline int oauth_test_signin(const MCPServerConfig *config, FakeBrowser *b, int timeout_s) {
    McpSignInHooks hooks = {
        .on_url = fake_browser_on_url, .open_browser = fake_browser_open,
        .on_done = fake_browser_on_done, .ctx = b, .timeout_s = timeout_s,
    };
    McpSignIn *s = mcp_signin_start(config, &hooks);
    TEST_ASSERT_NOT_NULL(s);
    for (int i = 0; i < 1000 && !mcp_signin_finished(s); i++) {
        usleep(10000);
    }
    TEST_ASSERT_TRUE(mcp_signin_finished(s));
    mcp_signin_free(s);
    if (b->started) {
        pthread_join(b->thread, NULL);
        b->started = 0;
    }
    return b->done_ok;
}

#endif
