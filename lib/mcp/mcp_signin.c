/*
 * mcp_signin.c - Interactive OAuth sign-in to one HTTP MCP server (see mcp_signin.h)
 */

#define LOG_MODULE     LOG_MOD_MCP
#define LOG_MODULE_STR "mcp"
#include "../util/log.h"
#include "mcp_signin.h"
#include "mcp_oauth.h"
#include "../auth/oauth_callback_server.h"
#include "../auth/oauth_local.h"
#include "../network/http_client.h"
#include <mbedtls/platform_util.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DEFAULT_TIMEOUT_S 300

struct McpSignIn {
    pthread_t thread;
    int started;
    int cancel;
    int finished;
    McpSignInHooks hooks;
    char name[128];
    char url[512];
    char client_id[256];
    char client_secret[512];
    char scope[256];
    char extra_scope[256];
    char message[256];
};

static void set_message(McpSignIn *s, const char *msg) {
    snprintf(s->message, sizeof(s->message), "%.*s", (int)sizeof(s->message) - 1, msg);
}

/* The redirect's state and issuer must match what this attempt started. */
static const char *check_redirect(const OAuthCallbackResult *cb, const OAuth2AuthRequest *req,
                                  const MCPOAuthMeta *meta) {
    if (strcmp(cb->state, req->state) != 0) {
        return "state mismatch";
    }
    if (cb->iss[0] && strcmp(cb->iss, meta->issuer) != 0) {
        return "issuer mismatch";
    }
    if (!cb->iss[0] && meta->iss_in_response) {
        return "issuer missing from the redirect";
    }
    return NULL;
}

/* Probes the server unauthenticated for its 401 challenge. */
static int probe_challenge(const char *url, MCPAuthChallenge *challenge, char *err, size_t err_size) {
    const char *headers[] = { "Content-Type: application/json", "Accept: application/json, text/event-stream", NULL };
    struct HTTPConfig config = DEFAULT_HTTP_CONFIG;
    config.capture_response_headers = 1;
    config.follow_redirects = 0;
    config.no_retries = 1;
    config.timeout_seconds = 20;
    struct HTTPResponse resp = {0};
    http_post_with_config(url, "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}", headers, &config, &resp);
    int rc = -1;
    if (resp.http_status == 401 || resp.http_status == 403) {
        mcp_oauth_parse_challenge(resp.raw_headers, challenge);
        rc = 0;
    } else if (resp.http_status == 0) {
        snprintf(err, err_size, "cannot reach the server");
    } else {
        snprintf(err, err_size, "server did not ask for sign-in (HTTP %ld)", resp.http_status);
    }
    cleanup_response(&resp);
    return rc;
}

/* The client to authorize as: configured, else saved for this issuer, else newly registered. */
static int choose_client(McpSignIn *s, oauth2_store_t *store, const MCPOAuthMeta *meta,
                         const char *redirect_uri, MCPOAuthClient *client, MCPOAuthBinding *binding) {
    int have_binding = mcp_oauth_binding_load(store, meta->resource, binding) == 0 &&
                       strcmp(binding->issuer, meta->issuer) == 0;
    if (!have_binding) {
        memset(binding, 0, sizeof(*binding));
    }
    memset(client, 0, sizeof(*client));
    if (s->client_id[0]) {
        snprintf(client->client_id, sizeof(client->client_id), "%s", s->client_id);
        snprintf(client->client_secret, sizeof(client->client_secret), "%s", s->client_secret);
        binding->registered = 0;
        return 0;
    }
    if (have_binding && binding->registered) {
        *client = binding->client;
        return 0;
    }
    char err[512] = "";
    if (mcp_oauth_register_client(meta, redirect_uri, client, err, sizeof(err)) != 0) {
        set_message(s, err);
        return -1;
    }
    binding->registered = 1;
    return 0;
}

static void respond(OAuthCallbackListener *l, int ok, const char *server, const char *message) {
    char *page = mcp_oauth_render_page(ok, server, message);
    oauth_callback_respond(l, ok ? 200 : 400, page ? page : "");
    free(page);
}

/* Returns 1 on success, 0 on failure or cancellation (message set for failures). */
static int run(McpSignIn *s) {
    MCPAuthChallenge challenge;
    MCPOAuthMeta meta;
    MCPOAuthClient client;
    MCPOAuthBinding binding;
    OAuth2AuthRequest req;
    OAuthCallbackResult cb;
    oauth2_store_t *store = NULL;
    OAuthCallbackListener *listener = NULL;
    int ok = 0;
    char err[512] = "";
    memset(&client, 0, sizeof(client));
    memset(&binding, 0, sizeof(binding));
    memset(&req, 0, sizeof(req));
    memset(&cb, 0, sizeof(cb));

    if (probe_challenge(s->url, &challenge, err, sizeof(err)) != 0 ||
        mcp_oauth_discover(s->url, &challenge, s->scope, &meta, err, sizeof(err)) != 0) {
        set_message(s, err);
        goto done;
    }

    int port = 0;
    listener = oauth_callback_listen(0, &port);
    if (!listener) {
        set_message(s, "cannot listen on 127.0.0.1");
        goto done;
    }
    char redirect_uri[64];
    snprintf(redirect_uri, sizeof(redirect_uri), "http://127.0.0.1:%d/callback", port);

    store = mcp_oauth_open_store(redirect_uri);
    if (!store) {
        set_message(s, "cannot open the token store");
        goto done;
    }
    if (choose_client(s, store, &meta, redirect_uri, &client, &binding) != 0) {
        goto done;
    }

    char scope[256];
    mcp_oauth_scope_union(meta.scope, s->extra_scope, scope, sizeof(scope));
    mcp_oauth_scope_union(scope, binding.scope, scope, sizeof(scope));
    if (mcp_oauth_begin_auth(store, &meta, &client, scope, &req) != OAUTH2_OK) {
        set_message(s, "cannot build the authorization URL");
        goto done;
    }

    if (s->hooks.on_url && !__atomic_load_n(&s->cancel, __ATOMIC_ACQUIRE)) {
        s->hooks.on_url(req.auth_url, s->hooks.ctx);
    }
    if (s->hooks.open_browser) {
        s->hooks.open_browser(req.auth_url, s->hooks.ctx);
    }

    int timeout_ms = (s->hooks.timeout_s > 0 ? s->hooks.timeout_s : DEFAULT_TIMEOUT_S) * 1000;
    while (!ok) {
        int got = oauth_callback_next(listener, timeout_ms, &s->cancel, &cb);
        if (got == 0) {
            set_message(s, "timed out waiting for the browser");
            break;
        }
        if (got < 0) {
            set_message(s, "cancelled");
            break;
        }
        if (cb.error[0] && !cb.state[0]) {
            snprintf(err, sizeof(err), "%.200s%s%.250s", cb.error, cb.error_description[0] ? ": " : "",
                     cb.error_description);
            respond(listener, 0, s->name, err);
            set_message(s, err);
            break;
        }
        const char *bad = check_redirect(&cb, &req, &meta);
        if (bad) {
            /* A stray request must not end a sign-in the user is still completing. */
            respond(listener, 0, s->name, bad);
            continue;
        }
        if (cb.error[0]) {
            snprintf(err, sizeof(err), "%.200s%s%.250s", cb.error, cb.error_description[0] ? ": " : "",
                 cb.error_description);
            respond(listener, 0, s->name, err);
            set_message(s, err);
            break;
        }
        if (!cb.code[0]) {
            respond(listener, 0, s->name, "the redirect carried no authorization code");
            continue;
        }
        if (mcp_oauth_complete_auth(store, &meta, &client, cb.state, cb.code) != OAUTH2_OK) {
            respond(listener, 0, s->name, "the authorization server rejected the code");
            set_message(s, "the authorization server rejected the code");
            break;
        }
        snprintf(binding.issuer, sizeof(binding.issuer), "%s", meta.issuer);
        snprintf(binding.token_endpoint, sizeof(binding.token_endpoint), "%s", meta.token_endpoint);
        binding.client = client;
        snprintf(binding.scope, sizeof(binding.scope), "%s", scope);
        if (mcp_oauth_binding_save(store, meta.resource, &binding) != 0) {
            respond(listener, 0, s->name, "cannot save the sign-in");
            set_message(s, "cannot save the sign-in");
            break;
        }
        respond(listener, 1, s->name, "");
        ok = 1;
    }

done:
    oauth_callback_close(listener);
    oauth2_store_destroy(store);
    mbedtls_platform_zeroize(&client, sizeof(client));
    mbedtls_platform_zeroize(&binding, sizeof(binding));
    mbedtls_platform_zeroize(&cb, sizeof(cb));
    return ok;
}

static void *signin_thread(void *arg) {
    McpSignIn *s = arg;
    int ok = run(s);
    int cancelled = __atomic_load_n(&s->cancel, __ATOMIC_ACQUIRE);
    if (s->hooks.on_done) {
        s->hooks.on_done(ok, cancelled && !ok, s->message, s->hooks.ctx);
    }
    __atomic_store_n(&s->finished, 1, __ATOMIC_RELEASE);
    return NULL;
}

McpSignIn *mcp_signin_start(const MCPServerConfig *config, const McpSignInHooks *hooks) {
    if (!config || !config->name || !config->url || !hooks) {
        return NULL;
    }
    McpSignIn *s = calloc(1, sizeof(*s));
    if (!s) {
        return NULL;
    }
    s->hooks = *hooks;
    snprintf(s->name, sizeof(s->name), "%s", config->name);
    snprintf(s->url, sizeof(s->url), "%s", config->url);
    snprintf(s->client_id, sizeof(s->client_id), "%s", config->oauth_client_id ? config->oauth_client_id : "");
    snprintf(s->client_secret, sizeof(s->client_secret), "%s",
             config->oauth_client_secret ? config->oauth_client_secret : "");
    snprintf(s->scope, sizeof(s->scope), "%s", config->oauth_scope ? config->oauth_scope : "");
    snprintf(s->extra_scope, sizeof(s->extra_scope), "%s", hooks->extra_scope ? hooks->extra_scope : "");
    s->hooks.extra_scope = s->extra_scope;
    if (pthread_create(&s->thread, NULL, signin_thread, s) != 0) {
        free(s);
        return NULL;
    }
    s->started = 1;
    return s;
}

void mcp_signin_cancel(McpSignIn *s) {
    if (s) {
        __atomic_store_n(&s->cancel, 1, __ATOMIC_RELEASE);
    }
}

int mcp_signin_finished(const McpSignIn *s) {
    return s && __atomic_load_n(&s->finished, __ATOMIC_ACQUIRE);
}

void mcp_signin_free(McpSignIn *s) {
    if (!s) {
        return;
    }
    mcp_signin_cancel(s);
    if (s->started) {
        pthread_join(s->thread, NULL);
    }
    mbedtls_platform_zeroize(s->client_secret, sizeof(s->client_secret));
    free(s);
}

void mcp_signin_open_browser(const char *url, void *ctx) {
    (void)ctx;
    if (!oauth_local_is_headless()) {
        oauth_local_open_browser(url);
    }
}
