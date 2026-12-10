/*
 * mcp_oauth.c - OAuth for HTTP MCP servers (see mcp_oauth.h)
 */

#define LOG_MODULE     LOG_MOD_MCP
#define LOG_MODULE_STR "mcp"
#include "../util/log.h"
#include "mcp_oauth.h"
#include "../auth/oauth_local.h"
#include "../auth/openai_oauth_provider.h"
#include "../network/http_client.h"
#include "../network/http_form_post.h"
#include "../util/app_home.h"
#include <cJSON.h>
#include <ctype.h>
#include <curl/curl.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <oauth_callback_page.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define BINDING_PROVIDER "mcp-binding"
#define TOKEN_PROVIDER   "mcp"
#define BINDING_FOREVER  4102444800LL /* 2100-01-01; bindings never expire */
#define FETCH_TIMEOUT_S  15

/* ---- Challenge parsing ---- */

/* Copies the value of auth-param `name` out of `params`. */
static int auth_param(const char *params, const char *name, char *out, size_t out_size) {
    size_t name_len = strlen(name);
    for (const char *p = params; *p; p++) {
        int boundary = p == params || p[-1] == ' ' || p[-1] == ',' || p[-1] == '\t';
        if (!boundary || strncasecmp(p, name, name_len) != 0 || p[name_len] != '=') {
            continue;
        }
        const char *v = p + name_len + 1;
        const char *end;
        if (*v == '"') {
            v++;
            end = strchr(v, '"');
            if (!end) {
                return -1;
            }
        } else {
            end = v + strcspn(v, ", \t\r\n");
        }
        size_t len = (size_t)(end - v);
        if (len >= out_size) {
            return -1;
        }
        memcpy(out, v, len);
        out[len] = '\0';
        return 0;
    }
    return -1;
}

int mcp_oauth_parse_challenge(const char *raw_headers, MCPAuthChallenge *out) {
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (!raw_headers) {
        return -1;
    }
    static const char name[] = "WWW-Authenticate:";
    for (const char *line = raw_headers; *line;) {
        const char *eol = line + strcspn(line, "\r\n");
        if (strncasecmp(line, name, sizeof(name) - 1) == 0) {
            char value[1536];
            const char *v = line + sizeof(name) - 1;
            while (v < eol && (*v == ' ' || *v == '\t')) {
                v++;
            }
            size_t len = (size_t)(eol - v);
            if (len >= sizeof(value)) {
                len = sizeof(value) - 1;
            }
            memcpy(value, v, len);
            value[len] = '\0';
            if (strncasecmp(value, "Bearer", 6) == 0) {
                auth_param(value, "resource_metadata", out->resource_metadata, sizeof(out->resource_metadata));
                auth_param(value, "scope", out->scope, sizeof(out->scope));
                auth_param(value, "error", out->error, sizeof(out->error));
                return 0;
            }
        }
        line = eol + strspn(eol, "\r\n");
    }
    return -1;
}

/* ---- URLs ---- */

typedef struct {
    char scheme[8];
    char host[256];   /* host, with ":port" when not the default */
    char path[512];   /* without a trailing slash; "" for the root */
} UrlParts;

static int url_parts(const char *url, UrlParts *out) {
    CURLU *u = curl_url();
    char *scheme = NULL, *host = NULL, *port = NULL, *path = NULL;
    int rc = -1;
    if (u && curl_url_set(u, CURLUPART_URL, url, 0) == CURLUE_OK &&
        curl_url_get(u, CURLUPART_SCHEME, &scheme, 0) == CURLUE_OK &&
        curl_url_get(u, CURLUPART_HOST, &host, 0) == CURLUE_OK &&
        curl_url_get(u, CURLUPART_PATH, &path, 0) == CURLUE_OK) {
        curl_url_get(u, CURLUPART_PORT, &port, 0);
        if (strlen(scheme) < sizeof(out->scheme)) {
            for (size_t i = 0; scheme[i]; i++) {
                scheme[i] = (char)tolower((unsigned char)scheme[i]);
            }
            for (size_t i = 0; host[i]; i++) {
                host[i] = (char)tolower((unsigned char)host[i]);
            }
            int n = port ? snprintf(out->host, sizeof(out->host), "%s:%s", host, port)
                         : snprintf(out->host, sizeof(out->host), "%s", host);
            size_t plen = strlen(path);
            while (plen > 0 && path[plen - 1] == '/') {
                path[--plen] = '\0';
            }
            if (n > 0 && (size_t)n < sizeof(out->host) && plen < sizeof(out->path)) {
                snprintf(out->scheme, sizeof(out->scheme), "%s", scheme);
                snprintf(out->path, sizeof(out->path), "%s", path);
                rc = 0;
            }
        }
    }
    curl_free(scheme);
    curl_free(host);
    curl_free(port);
    curl_free(path);
    curl_url_cleanup(u);
    return rc;
}

int mcp_oauth_canonical_resource(const char *url, char *out, size_t out_size) {
    UrlParts p;
    if (!url || !out || url_parts(url, &p) != 0) {
        return -1;
    }
    return snprintf(out, out_size, "%s://%s%s", p.scheme, p.host, p.path) < (int)out_size ? 0 : -1;
}

/* True when `host_port` is `name` with an optional port. */
static int host_is(const char *host_port, const char *name) {
    size_t n = strlen(name);
    return strncmp(host_port, name, n) == 0 && (host_port[n] == '\0' || host_port[n] == ':');
}

/* https, or plain http to the local machine (for local servers and tests). */
static int endpoint_allowed(const char *url) {
    UrlParts p;
    if (url_parts(url, &p) != 0) {
        return 0;
    }
    if (strcmp(p.scheme, "https") == 0) {
        return 1;
    }
    return strcmp(p.scheme, "http") == 0 &&
           (host_is(p.host, "127.0.0.1") || host_is(p.host, "localhost") || host_is(p.host, "[::1]"));
}

/* ---- Fetching ---- */

static cJSON *fetch_json(const char *url) {
    if (!endpoint_allowed(url)) {
        return NULL;
    }
    struct HTTPConfig config = DEFAULT_HTTP_CONFIG;
    config.timeout_seconds = FETCH_TIMEOUT_S;
    config.connect_timeout_seconds = FETCH_TIMEOUT_S;
    config.follow_redirects = 0; /* endpoint_allowed only vets the URL given */
    const char *headers[] = { "Accept: application/json", NULL };
    struct HTTPResponse resp = {0};
    cJSON *json = NULL;
    if (http_get_with_config(url, headers, &config, &resp) == 0 && resp.http_status == 200 && resp.data) {
        json = cJSON_Parse(resp.data);
        if (json && !cJSON_IsObject(json)) {
            cJSON_Delete(json);
            json = NULL;
        }
    }
    cleanup_response(&resp);
    return json;
}

static const char *json_str(const cJSON *obj, const char *key) {
    const cJSON *v = cJSON_GetObjectItem(obj, key);
    return cJSON_IsString(v) && v->valuestring[0] ? v->valuestring : NULL;
}

static void set_err(char *err, size_t n, const char *msg) {
    if (err && n) {
        snprintf(err, n, "%s", msg);
    }
}

/* Well-known URL for `base_url` per RFC 8615: the suffix goes between host and path. */
static int well_known(const UrlParts *p, const char *suffix, int with_path, char *out, size_t n) {
    return snprintf(out, n, "%s://%s/.well-known/%s%s", p->scheme, p->host, suffix,
                    with_path ? p->path : "") < (int)n ? 0 : -1;
}

static void join_scopes(const cJSON *list, char *out, size_t n) {
    out[0] = '\0';
    const cJSON *s;
    cJSON_ArrayForEach(s, list) {
        if (cJSON_IsString(s) && strlen(out) + strlen(s->valuestring) + 2 < n) {
            if (out[0]) {
                strcat(out, " ");
            }
            strcat(out, s->valuestring);
        }
    }
}

static int same_resource(const char *a, const char *b) {
    char ca[512], cb[512];
    return mcp_oauth_canonical_resource(a, ca, sizeof(ca)) == 0 &&
           mcp_oauth_canonical_resource(b, cb, sizeof(cb)) == 0 && strcmp(ca, cb) == 0;
}

/* Fetches the protected-resource metadata; returns the issuer and PRM scopes. */
static int fetch_prm(const char *server_url, const UrlParts *res, const MCPAuthChallenge *challenge,
                     char *issuer, size_t issuer_size, char *prm_scope, size_t scope_size,
                     char *err, size_t err_size) {
    char urls[3][640];
    int n = 0;
    if (challenge && challenge->resource_metadata[0]) {
        snprintf(urls[n++], sizeof(urls[0]), "%s", challenge->resource_metadata);
    }
    if (res->path[0] && well_known(res, "oauth-protected-resource", 1, urls[n], sizeof(urls[0])) == 0) {
        n++;
    }
    if (well_known(res, "oauth-protected-resource", 0, urls[n], sizeof(urls[0])) == 0) {
        n++;
    }
    for (int i = 0; i < n; i++) {
        cJSON *prm = fetch_json(urls[i]);
        if (!prm) {
            continue;
        }
        const char *declared = json_str(prm, "resource");
        const cJSON *servers = cJSON_GetObjectItem(prm, "authorization_servers");
        const cJSON *first = cJSON_IsArray(servers) ? cJSON_GetArrayItem(servers, 0) : NULL;
        if (declared && !same_resource(declared, server_url)) {
            cJSON_Delete(prm);
            set_err(err, err_size, "protected-resource metadata names a different resource");
            return -1;
        }
        if (!cJSON_IsString(first) || strlen(first->valuestring) >= issuer_size) {
            cJSON_Delete(prm);
            continue;
        }
        snprintf(issuer, issuer_size, "%s", first->valuestring);
        join_scopes(cJSON_GetObjectItem(prm, "scopes_supported"), prm_scope, scope_size);
        cJSON_Delete(prm);
        return 0;
    }
    set_err(err, err_size, "server publishes no OAuth protected-resource metadata");
    return -1;
}

static int fetch_as_metadata(const char *issuer, MCPOAuthMeta *out, char *err, size_t err_size) {
    UrlParts p;
    if (url_parts(issuer, &p) != 0 || !endpoint_allowed(issuer)) {
        set_err(err, err_size, "authorization server URL is not usable");
        return -1;
    }
    char urls[3][640];
    int n = 0;
    if (well_known(&p, "oauth-authorization-server", 1, urls[n], sizeof(urls[0])) == 0) n++;
    if (well_known(&p, "openid-configuration", 1, urls[n], sizeof(urls[0])) == 0) n++;
    if (p.path[0] && snprintf(urls[n], sizeof(urls[0]), "%s://%s%s/.well-known/openid-configuration",
                              p.scheme, p.host, p.path) < (int)sizeof(urls[0])) n++;

    char want[512];
    mcp_oauth_canonical_resource(issuer, want, sizeof(want));
    for (int i = 0; i < n; i++) {
        cJSON *md = fetch_json(urls[i]);
        if (!md) {
            continue;
        }
        const char *got = json_str(md, "issuer");
        const char *auth = json_str(md, "authorization_endpoint");
        const char *token = json_str(md, "token_endpoint");
        const char *reg = json_str(md, "registration_endpoint");
        const cJSON *methods = cJSON_GetObjectItem(md, "code_challenge_methods_supported");
        int s256 = !cJSON_IsArray(methods);
        const cJSON *m;
        cJSON_ArrayForEach(m, methods) {
            if (cJSON_IsString(m) && strcmp(m->valuestring, "S256") == 0) {
                s256 = 1;
            }
        }
        char got_canon[512] = "";
        if (got) {
            mcp_oauth_canonical_resource(got, got_canon, sizeof(got_canon));
        }
        int ok = got && strcmp(got_canon, want) == 0 && auth && token && s256 &&
                 endpoint_allowed(auth) && endpoint_allowed(token) && (!reg || endpoint_allowed(reg)) &&
                 strlen(got) < sizeof(out->issuer) && strlen(auth) < sizeof(out->authorization_endpoint) &&
                 strlen(token) < sizeof(out->token_endpoint) &&
                 (!reg || strlen(reg) < sizeof(out->registration_endpoint));
        if (ok) {
            snprintf(out->issuer, sizeof(out->issuer), "%s", got);
            snprintf(out->authorization_endpoint, sizeof(out->authorization_endpoint), "%s", auth);
            snprintf(out->token_endpoint, sizeof(out->token_endpoint), "%s", token);
            snprintf(out->registration_endpoint, sizeof(out->registration_endpoint), "%s", reg ? reg : "");
            const cJSON *iss = cJSON_GetObjectItem(md, "authorization_response_iss_parameter_supported");
            out->iss_in_response = cJSON_IsTrue(iss);
        }
        cJSON_Delete(md);
        if (ok) {
            return 0;
        }
    }
    set_err(err, err_size, "authorization server metadata is missing or unusable (S256 PKCE required)");
    return -1;
}

int mcp_oauth_discover(const char *server_url, const MCPAuthChallenge *challenge,
                       const char *scope_override, MCPOAuthMeta *out, char *err, size_t err_size) {
    if (!server_url || !out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    UrlParts res;
    if (mcp_oauth_canonical_resource(server_url, out->resource, sizeof(out->resource)) != 0 ||
        url_parts(server_url, &res) != 0) {
        set_err(err, err_size, "server URL is not usable");
        return -1;
    }
    char issuer[256], prm_scope[256] = "";
    if (fetch_prm(server_url, &res, challenge, issuer, sizeof(issuer), prm_scope, sizeof(prm_scope),
                  err, err_size) != 0 ||
        fetch_as_metadata(issuer, out, err, err_size) != 0) {
        return -1;
    }
    const char *scope = scope_override && scope_override[0] ? scope_override
                        : challenge && challenge->scope[0] ? challenge->scope : prm_scope;
    snprintf(out->scope, sizeof(out->scope), "%s", scope);
    return 0;
}

/* ---- Client registration ---- */

int mcp_oauth_register_client(const MCPOAuthMeta *meta, const char *redirect_uri,
                              MCPOAuthClient *out, char *err, size_t err_size) {
    if (!meta || !redirect_uri || !out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    if (!meta->registration_endpoint[0]) {
        set_err(err, err_size,
                "no dynamic client registration; set oauth.clientId in the server config");
        return -1;
    }
    cJSON *body = cJSON_CreateObject();
    cJSON *uris = cJSON_AddArrayToObject(body, "redirect_uris");
    cJSON *grants = cJSON_AddArrayToObject(body, "grant_types");
    cJSON *types = cJSON_AddArrayToObject(body, "response_types");
    if (!body || !uris || !grants || !types) {
        cJSON_Delete(body);
        return -1;
    }
    cJSON_AddItemToArray(uris, cJSON_CreateString(redirect_uri));
    cJSON_AddItemToArray(grants, cJSON_CreateString("authorization_code"));
    cJSON_AddItemToArray(grants, cJSON_CreateString("refresh_token"));
    cJSON_AddItemToArray(types, cJSON_CreateString("code"));
    cJSON_AddStringToObject(body, "client_name", "Scaffold");
    cJSON_AddStringToObject(body, "token_endpoint_auth_method", "none");
    cJSON_AddStringToObject(body, "application_type", "native");
    char *payload = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!payload) {
        return -1;
    }

    const char *headers[] = { "Content-Type: application/json", "Accept: application/json", NULL };
    struct HTTPConfig config = DEFAULT_HTTP_CONFIG;
    config.timeout_seconds = FETCH_TIMEOUT_S;
    config.no_retries = 1;
    struct HTTPResponse resp = {0};
    int rc = -1;
    http_post_with_config(meta->registration_endpoint, payload, headers, &config, &resp);
    free(payload);
    cJSON *reply = resp.data && (resp.http_status == 200 || resp.http_status == 201)
                       ? cJSON_Parse(resp.data) : NULL;
    const char *id = reply ? json_str(reply, "client_id") : NULL;
    const char *secret = reply ? json_str(reply, "client_secret") : NULL;
    if (id && strlen(id) < sizeof(out->client_id) && (!secret || strlen(secret) < sizeof(out->client_secret))) {
        snprintf(out->client_id, sizeof(out->client_id), "%s", id);
        snprintf(out->client_secret, sizeof(out->client_secret), "%s", secret ? secret : "");
        rc = 0;
    } else {
        set_err(err, err_size, "client registration was rejected");
    }
    if (reply) {
        mbedtls_platform_zeroize(resp.data, resp.size);
    }
    cJSON_Delete(reply);
    cleanup_response(&resp);
    return rc;
}

void mcp_oauth_scope_union(const char *a, const char *b, char *out_buf, size_t out_size) {
    char result[1024];
    char *out = result;
    out[0] = '\0';
    if (out_size > sizeof(result)) {
        out_size = sizeof(result);
    }
    const char *lists[2] = { a ? a : "", b ? b : "" };
    for (int i = 0; i < 2; i++) {
        const char *p = lists[i];
        while (*p) {
            p += strspn(p, " ");
            size_t len = strcspn(p, " ");
            if (len == 0) {
                break;
            }
            char word[128];
            snprintf(word, sizeof(word), "%.*s", (int)len, p);
            char padded[sizeof(word) + 2], haystack[1024];
            snprintf(padded, sizeof(padded), " %s ", word);
            snprintf(haystack, sizeof(haystack), " %s ", out);
            if (len < sizeof(word) && !strstr(haystack, padded) &&
                strlen(out) + len + 2 < out_size) {
                if (out[0]) {
                    strcat(out, " ");
                }
                strcat(out, word);
            }
            p += len;
        }
    }
    snprintf(out_buf, out_size, "%s", result);
}

/* ---- Provider ---- */

/* The oauth2_store vtable carries no per-instance state, so the endpoints and resource of
 * the server being signed in to travel in this thread-local for the duration of one
 * synchronous store call. */
typedef struct {
    const char *authorization_endpoint;
    const char *token_endpoint;
    const char *resource;
} ProviderCall;

static __thread const ProviderCall *t_call;

static char *build_auth_url(const char *client_id, const char *redirect_uri, const char *scope,
                            const char *state, const char *code_challenge) {
    if (!t_call) {
        return NULL;
    }
    CURL *curl = curl_easy_init();
    if (!curl) {
        return NULL;
    }
    const char *vals[] = { client_id, redirect_uri, scope ? scope : "", state, code_challenge, t_call->resource };
    char *esc[6] = {0};
    int ok = 1;
    size_t total = strlen(t_call->authorization_endpoint) + 160;
    for (int i = 0; i < 6; i++) {
        esc[i] = curl_easy_escape(curl, vals[i], 0);
        ok = ok && esc[i];
        total += esc[i] ? strlen(esc[i]) : 0;
    }
    char *url = ok ? malloc(total) : NULL;
    if (url) {
        int n = snprintf(url, total, "%s%cresponse_type=code&client_id=%s&redirect_uri=%s",
                         t_call->authorization_endpoint,
                         strchr(t_call->authorization_endpoint, '?') ? '&' : '?', esc[0], esc[1]);
        if (scope && scope[0]) {
            n += snprintf(url + n, total - (size_t)n, "&scope=%s", esc[2]);
        }
        snprintf(url + n, total - (size_t)n,
                 "&state=%s&code_challenge=%s&code_challenge_method=S256&resource=%s",
                 esc[3], esc[4], esc[5]);
    }
    for (int i = 0; i < 6; i++) {
        curl_free(esc[i]);
    }
    curl_easy_cleanup(curl);
    return url;
}

static OAuth2Error token_request(FormField *fields, int count, char *access_token, size_t at_len,
                                 char *refresh_token, size_t rt_len, int64_t *expires_in) {
    struct HTTPResponse resp = {0};
    if (http_form_post(t_call->token_endpoint, fields, count, &resp) != 0) {
        cleanup_response(&resp);
        return OAUTH2_ERROR_NETWORK;
    }
    OAuth2Error err = oauth_parse_token_response(resp.data, resp.http_status, access_token, at_len,
                                                 refresh_token, rt_len, expires_in);
    if (resp.data) {
        mbedtls_platform_zeroize(resp.data, resp.size);
    }
    cleanup_response(&resp);
    return err;
}

static OAuth2Error exchange_code(const char *client_id, const char *client_secret,
                                 const char *redirect_uri, const char *code, const char *code_verifier,
                                 char *access_token, size_t at_len, char *refresh_token, size_t rt_len,
                                 int64_t *expires_in) {
    if (!t_call) {
        return OAUTH2_ERROR_INVALID;
    }
    FormField fields[7] = {
        {"grant_type", "authorization_code"}, {"client_id", client_id}, {"code", code},
        {"code_verifier", code_verifier}, {"redirect_uri", redirect_uri},
        {"resource", t_call->resource},
    };
    int n = 6;
    if (client_secret && client_secret[0]) {
        fields[n++] = (FormField){"client_secret", client_secret};
    }
    return token_request(fields, n, access_token, at_len, refresh_token, rt_len, expires_in);
}

static OAuth2Error refresh_token_op(const char *client_id, const char *client_secret,
                                    const char *refresh_token_in, char *access_token, size_t at_len,
                                    char *new_refresh_token, size_t rt_len, int64_t *expires_in) {
    if (!t_call) {
        return OAUTH2_ERROR_INVALID;
    }
    FormField fields[5] = {
        {"grant_type", "refresh_token"}, {"client_id", client_id},
        {"refresh_token", refresh_token_in}, {"resource", t_call->resource},
    };
    int n = 4;
    if (client_secret && client_secret[0]) {
        fields[n++] = (FormField){"client_secret", client_secret};
    }
    return token_request(fields, n, access_token, at_len, new_refresh_token, rt_len, expires_in);
}

static const OAuth2ProviderOps mcp_ops = {
    .name = TOKEN_PROVIDER,
    .build_auth_url = build_auth_url,
    .exchange_code = exchange_code,
    .refresh_token = refresh_token_op,
    .revoke_token = NULL,
};

oauth2_store_t *mcp_oauth_open_store(const char *redirect_uri) {
    char *db = app_home_path("oauth2.db");
    if (!db) {
        return NULL;
    }
    oauth2_store_t *store = oauth_local_store_open(db, redirect_uri);
    free(db);
    if (store && oauth2_store_register_provider(store, &mcp_ops) != 0) {
        oauth2_store_destroy(store);
        return NULL;
    }
    return store;
}

/* ---- Keys and bindings ---- */

static void sha256_hex(const char *a, const char *b, char *out, size_t out_size) {
    unsigned char digest[32];
    char material[1100];
    snprintf(material, sizeof(material), "%s\n%s", a, b ? b : "");
    mbedtls_sha256((const unsigned char *)material, strlen(material), digest, 0);
    for (size_t i = 0; i < 32 && 2 * i + 2 < out_size; i++) {
        snprintf(out + 2 * i, 3, "%02x", digest[i]);
    }
}

void mcp_oauth_token_account(const char *resource, const char *issuer, char *out, size_t out_size) {
    sha256_hex(resource, issuer, out, out_size);
}

int mcp_oauth_binding_load(oauth2_store_t *store, const char *resource, MCPOAuthBinding *out) {
    char account[80];
    sha256_hex(resource, "", account, sizeof(account));
    OAuth2TokenResult r;
    memset(out, 0, sizeof(*out));
    if (oauth2_store_get_access_token(store, BINDING_PROVIDER, account, "", "", &r) != OAUTH2_OK) {
        return -1;
    }
    cJSON *j = cJSON_Parse(r.access_token);
    mbedtls_platform_zeroize(&r, sizeof(r));
    const char *issuer = j ? json_str(j, "issuer") : NULL;
    const char *token = j ? json_str(j, "token_endpoint") : NULL;
    const char *id = j ? json_str(j, "client_id") : NULL;
    const char *secret = j ? json_str(j, "client_secret") : NULL;
    const char *scope = j ? json_str(j, "scope") : NULL;
    int rc = -1;
    if (issuer && token && id && strlen(issuer) < sizeof(out->issuer) &&
        strlen(token) < sizeof(out->token_endpoint) && strlen(id) < sizeof(out->client.client_id) &&
        (!secret || strlen(secret) < sizeof(out->client.client_secret)) &&
        (!scope || strlen(scope) < sizeof(out->scope))) {
        snprintf(out->issuer, sizeof(out->issuer), "%s", issuer);
        snprintf(out->token_endpoint, sizeof(out->token_endpoint), "%s", token);
        snprintf(out->client.client_id, sizeof(out->client.client_id), "%s", id);
        snprintf(out->client.client_secret, sizeof(out->client.client_secret), "%s", secret ? secret : "");
        snprintf(out->scope, sizeof(out->scope), "%s", scope ? scope : "");
        out->registered = cJSON_IsTrue(cJSON_GetObjectItem(j, "registered"));
        rc = 0;
    }
    cJSON_Delete(j);
    return rc;
}

int mcp_oauth_binding_save(oauth2_store_t *store, const char *resource, const MCPOAuthBinding *b) {
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "issuer", b->issuer);
    cJSON_AddStringToObject(j, "token_endpoint", b->token_endpoint);
    cJSON_AddStringToObject(j, "client_id", b->client.client_id);
    cJSON_AddStringToObject(j, "client_secret", b->client.client_secret);
    cJSON_AddStringToObject(j, "scope", b->scope);
    cJSON_AddBoolToObject(j, "registered", b->registered);
    char *text = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    if (!text) {
        return -1;
    }
    char account[80];
    sha256_hex(resource, "", account, sizeof(account));
    int rc = strlen(text) < OAUTH2_MAX_TOKEN_LEN &&
             oauth2_store_put_token(store, BINDING_PROVIDER, account, text, "", BINDING_FOREVER) == OAUTH2_OK
                 ? 0 : -1;
    mbedtls_platform_zeroize(text, strlen(text));
    free(text);
    return rc;
}

OAuth2Error mcp_oauth_begin_auth(oauth2_store_t *store, const MCPOAuthMeta *meta,
                                 const MCPOAuthClient *client, const char *scope,
                                 OAuth2AuthRequest *out) {
    ProviderCall call = { meta->authorization_endpoint, meta->token_endpoint, meta->resource };
    t_call = &call;
    OAuth2Error err = oauth2_store_begin_auth(store, TOKEN_PROVIDER, client->client_id, scope, out);
    t_call = NULL;
    return err;
}

OAuth2Error mcp_oauth_complete_auth(oauth2_store_t *store, const MCPOAuthMeta *meta,
                                    const MCPOAuthClient *client, const char *state, const char *code) {
    char account[80];
    mcp_oauth_token_account(meta->resource, meta->issuer, account, sizeof(account));
    ProviderCall call = { meta->authorization_endpoint, meta->token_endpoint, meta->resource };
    t_call = &call;
    OAuth2Error err = oauth2_store_complete_auth(store, state, code, client->client_id,
                                                 client->client_secret, account);
    t_call = NULL;
    return err;
}

/* ---- Token use ---- */

int mcp_oauth_access_token(const MCPServerConfig *config, int force, char *out, size_t out_size) {
    char resource[512];
    if (!config || !config->url || !out || mcp_oauth_canonical_resource(config->url, resource, sizeof(resource)) != 0) {
        return -1;
    }
    char *db = app_home_path("oauth2.db");
    int have_db = db && access(db, F_OK) == 0;
    free(db);
    if (!have_db) {
        return 1;
    }
    oauth2_store_t *store = mcp_oauth_open_store(NULL);
    if (!store) {
        return -1;
    }
    int rc = 1;
    MCPOAuthBinding b;
    if (mcp_oauth_binding_load(store, resource, &b) == 0) {
        rc = -1;
        char account[80];
        mcp_oauth_token_account(resource, b.issuer, account, sizeof(account));
        ProviderCall call = { NULL, b.token_endpoint, resource };
        OAuth2TokenResult token;
        t_call = &call;
        OAuth2Error err = force
            ? oauth2_store_refresh_access_token(store, TOKEN_PROVIDER, account, b.client.client_id,
                                                b.client.client_secret, &token)
            : oauth2_store_get_access_token(store, TOKEN_PROVIDER, account, b.client.client_id,
                                            b.client.client_secret, &token);
        t_call = NULL;
        if (err == OAUTH2_OK && strlen(token.access_token) < out_size) {
            snprintf(out, out_size, "%s", token.access_token);
            rc = 0;
        } else if (err != OAUTH2_ERROR_NOT_FOUND) {
            LOG_INFO("MCP server %s: no usable stored token (%s)", config->name, oauth2_error_string(err));
        }
        mbedtls_platform_zeroize(&token, sizeof(token));
    }
    mbedtls_platform_zeroize(&b, sizeof(b));
    oauth2_store_destroy(store);
    return rc;
}

int mcp_oauth_has_tokens(const MCPServerConfig *config) {
    char resource[512];
    if (!config || !config->url || mcp_oauth_canonical_resource(config->url, resource, sizeof(resource)) != 0) {
        return 0;
    }
    oauth2_store_t *store = mcp_oauth_open_store(NULL);
    if (!store) {
        return 0;
    }
    MCPOAuthBinding b;
    int has = 0;
    if (mcp_oauth_binding_load(store, resource, &b) == 0) {
        char account[80];
        mcp_oauth_token_account(resource, b.issuer, account, sizeof(account));
        has = oauth2_store_has_token(store, TOKEN_PROVIDER, account);
    }
    mbedtls_platform_zeroize(&b, sizeof(b));
    oauth2_store_destroy(store);
    return has;
}

int mcp_oauth_sign_out(const MCPServerConfig *config) {
    char resource[512];
    if (!config || !config->url || mcp_oauth_canonical_resource(config->url, resource, sizeof(resource)) != 0) {
        return 0;
    }
    oauth2_store_t *store = mcp_oauth_open_store(NULL);
    if (!store) {
        return 0;
    }
    MCPOAuthBinding b;
    char account[80];
    if (mcp_oauth_binding_load(store, resource, &b) == 0) {
        mcp_oauth_token_account(resource, b.issuer, account, sizeof(account));
        oauth2_store_revoke_token(store, TOKEN_PROVIDER, account);
    }
    sha256_hex(resource, "", account, sizeof(account));
    oauth2_store_revoke_token(store, BINDING_PROVIDER, account);
    mbedtls_platform_zeroize(&b, sizeof(b));
    oauth2_store_destroy(store);
    return 0;
}

/* ---- Callback page ---- */

static const char *const PAGE_KEYS[3] = { "{{STATUS}}", "{{SERVER}}", "{{MESSAGE}}" };

/* Writes the page into `out`, or only measures it when `out` is NULL. */
static size_t render_page(char *out, const char *const vals[3]) {
    size_t len = 0;
    for (const char *r = OAUTH_CALLBACK_PAGE; *r;) {
        int hit = -1;
        for (int i = 0; i < 3; i++) {
            if (strncmp(r, PAGE_KEYS[i], strlen(PAGE_KEYS[i])) == 0) {
                hit = i;
                break;
            }
        }
        if (hit < 0) {
            if (out) out[len] = *r;
            len++;
            r++;
            continue;
        }
        for (const char *s = vals[hit]; *s; s++) {
            const char *rep = NULL;
            switch (*s) {
                case '&': rep = "&amp;"; break;
                case '<': rep = "&lt;"; break;
                case '>': rep = "&gt;"; break;
                case '"': rep = "&quot;"; break;
                case '\'': rep = "&#39;"; break;
                default: break;
            }
            size_t n = rep ? strlen(rep) : 1;
            if (out) memcpy(out + len, rep ? rep : s, n);
            len += n;
        }
        r += strlen(PAGE_KEYS[hit]);
    }
    return len;
}

char *mcp_oauth_render_page(int ok, const char *server, const char *message) {
    const char *vals[3] = { ok ? "success" : "error", server ? server : "", message ? message : "" };
    size_t len = render_page(NULL, vals);
    char *out = malloc(len + 1);
    if (!out) {
        return NULL;
    }
    render_page(out, vals);
    out[len] = '\0';
    return out;
}
