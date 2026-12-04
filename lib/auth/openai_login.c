#include "openai_login.h"
#include "openai_oauth_provider.h"
#include "oauth_callback_server.h"
#include "jwt_decode.h"
#include "../util/app_home.h"
#include "../util/process_spawn.h"
#include "../ui/tui/app/ui.h"
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <pthread.h>

#define CALLBACK_TIMEOUT 300
#define ENCRYPTION_SALT  "scaffold-oauth2-v1"
#define ENCRYPTION_KEY_LEN 32
#define ACCOUNT_ID_KEY   "https://api.openai.com/auth"
#define ACCOUNT_ID_FIELD "chatgpt_account_id"

/* Derive a per-user encryption key from UID + hostname + salt.
 *
 * Threat model: the key contains no secret material; file permissions
 * (0600, enforced by create_store) are the primary security boundary.
 * The key exists to ensure tokens encrypted on one user/machine cannot be
 * decrypted by another, and to deter casual hex-editor snooping.
 *
 * A proper OS keychain (macOS Keychain, libsecret, Windows DPAPI) would
 * be stronger, but Cosmopolitan's single-binary portability model makes
 * linking platform-specific keychain libraries infeasible.  If keychain
 * integration becomes possible, replace this derivation with a keychain-
 * stored random key and re-encrypt existing tokens on first use. */
static void derive_encryption_key(unsigned char out[ENCRYPTION_KEY_LEN]) {
    char material[512];
    char hostname[256] = {0};
    gethostname(hostname, sizeof(hostname) - 1);
    snprintf(material, sizeof(material), "%s:%u:%s", ENCRYPTION_SALT, (unsigned)getuid(), hostname);
    mbedtls_sha256((const unsigned char *)material, strlen(material), out, 0);
    mbedtls_platform_zeroize(material, sizeof(material));
}

/* Wildcard account_id for providers like OpenAI where account is
 * embedded in the JWT rather than known before auth completes. */
#define DEFAULT_ACCOUNT  "default"

/* Module-level persistent store — reused across calls for the same db_path */
static oauth2_store_t *g_store = NULL;
static char *g_store_db_path = NULL;
static pthread_mutex_t g_store_mutex;
static pthread_once_t g_store_mutex_once = PTHREAD_ONCE_INIT;

static void init_store_mutex(void) {
    pthread_mutex_init(&g_store_mutex, NULL);
}

static void ensure_store_mutex(void) {
    pthread_once(&g_store_mutex_once, init_store_mutex);
}

static oauth2_store_t *get_or_create_store(const char *db_path);

void openai_auth_cleanup(void) {
    ensure_store_mutex();
    pthread_mutex_lock(&g_store_mutex);
    if (g_store) {
        oauth2_store_destroy(g_store);
        g_store = NULL;
    }
    free(g_store_db_path);
    g_store_db_path = NULL;
    pthread_mutex_unlock(&g_store_mutex);
}

static int is_headless_env(void) {
    if (getenv("SSH_CLIENT") || getenv("SSH_TTY")) return 1;
    if (getenv("CODESPACES") || getenv("REMOTE_CONTAINERS")) return 1;
#ifdef __linux__
    if (!getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY")) return 1;
#endif
    return 0;
}

static void open_browser(const char *url) {
    pid_t pid;
#ifdef __APPLE__
    char *args[] = { "open", (char *)url, NULL };
#else
    char *args[] = { "xdg-open", (char *)url, NULL };
#endif
    process_spawn_devnull(args, &pid);
}

static oauth2_store_t *create_store(const char *db_path) {
    unsigned char key[ENCRYPTION_KEY_LEN];
    derive_encryption_key(key);

    /* Set restrictive umask before creating the DB file to prevent a window
     * where the file exists with default permissions (TOCTOU). */
    mode_t old_mask = umask(0077);

    OAuth2Config cfg = {
        .db_path = db_path,
        .redirect_uri = OPENAI_REDIRECT_URI,
        .encryption_key = key,
        .encryption_key_len = ENCRYPTION_KEY_LEN,
    };
    oauth2_store_t *store = oauth2_store_create(&cfg);
    umask(old_mask);
    mbedtls_platform_zeroize(key, sizeof(key));
    if (!store) return NULL;

    /* Belt-and-suspenders: also chmod in case the file pre-existed */
    chmod(db_path, 0600);

    if (oauth2_store_register_provider(store, openai_oauth_provider_ops()) != 0) {
        oauth2_store_destroy(store);
        return NULL;
    }
    return store;
}

static oauth2_store_t *get_or_create_store(const char *db_path) {
    ensure_store_mutex();
    pthread_mutex_lock(&g_store_mutex);
    if (g_store && g_store_db_path && strcmp(g_store_db_path, db_path) == 0) {
        pthread_mutex_unlock(&g_store_mutex);
        return g_store;
    }

    /* Tear down inline (not via openai_auth_cleanup which re-locks) */
    if (g_store) {
        oauth2_store_destroy(g_store);
        g_store = NULL;
    }
    free(g_store_db_path);
    g_store_db_path = NULL;

    g_store = create_store(db_path);
    if (g_store)
        g_store_db_path = strdup(db_path);
    oauth2_store_t *ret = g_store;
    pthread_mutex_unlock(&g_store_mutex);
    return ret;
}

int openai_login(const char *db_path) {
    if (!db_path) return -1;

    oauth2_store_t *store = get_or_create_store(db_path);
    if (!store) {
        ui_printf(UI_ERR, "Error: Failed to initialize OAuth2 store\n");
        return -1;
    }

    /* Begin PKCE auth flow */
    OAuth2AuthRequest auth = {0};
    OAuth2Error err = oauth2_store_begin_auth(store, OPENAI_PROVIDER_NAME,
                                               OPENAI_CLIENT_ID, OPENAI_SCOPE, &auth);
    if (err != OAUTH2_OK) {
        ui_printf(UI_ERR, "Error: Failed to begin OAuth2 authorization\n");
        return -1;
    }

    if (!is_headless_env()) {
        open_browser(auth.auth_url);
        ui_printf(UI_OUT, "Opening browser for authentication...\n");
    }

    ui_printf(UI_OUT, "\nIf the browser doesn't open, visit this URL:\n\n  %s\n\n", auth.auth_url);
    ui_printf(UI_OUT, "Waiting for authentication...\n");

    /* Wait for OAuth callback */
    OAuthCallbackResult callback = {0};
    int rc = oauth_callback_server_wait(OAUTH_CALLBACK_PORT, CALLBACK_TIMEOUT, &callback);

    if (rc != 0 || !callback.success) {
        if (callback.error[0]) {
            ui_printf(UI_ERR, "Authentication error: %s\n", callback.error);
        } else {
            ui_printf(UI_ERR, "Authentication timed out or failed.\n");
        }
        return -1;
    }

    /* Verify the round-tripped state matches what we sent (CSRF protection) */
    if (strcmp(auth.state, callback.state) != 0) {
        ui_printf(UI_ERR, "Error: OAuth state mismatch (possible CSRF attack)\n");
        return -1;
    }

    /* Complete auth: exchange code for tokens */
    err = oauth2_store_complete_auth(store, callback.state, callback.code,
                                      OPENAI_CLIENT_ID, "", DEFAULT_ACCOUNT);
    if (err != OAUTH2_OK) {
        ui_printf(UI_ERR, "Error: Failed to exchange authorization code\n");
        return -1;
    }

    /* Verify we can get credentials */
    OAuth2TokenResult token = {0};
    err = oauth2_store_get_access_token(store, OPENAI_PROVIDER_NAME,
                                         DEFAULT_ACCOUNT, OPENAI_CLIENT_ID,
                                         "", &token);

    if (err == OAUTH2_OK) {
        char acct_id[OAUTH2_MAX_ACCOUNT_ID_LEN] = {0};
        if (jwt_extract_nested_claim(token.access_token, ACCOUNT_ID_KEY,
                                      ACCOUNT_ID_FIELD, acct_id, sizeof(acct_id)) == 0) {
            ui_printf(UI_OUT, "Logged in successfully (account: %s)\n", acct_id);
        } else {
            ui_printf(UI_OUT, "Logged in successfully.\n");
        }
        mbedtls_platform_zeroize(token.access_token, sizeof(token.access_token));
    } else {
        ui_printf(UI_ERR, "Login completed but token verification failed: %s\n",
                oauth2_error_string(err));
        return -1;
    }

    return 0;
}

int openai_is_logged_in(const char *db_path) {
    if (!db_path) return 0;

    oauth2_store_t *store = get_or_create_store(db_path);
    if (!store) return 0;

    return oauth2_store_has_token(store, OPENAI_PROVIDER_NAME, DEFAULT_ACCOUNT);
}

int openai_logout(const char *db_path) {
    if (!db_path) return -1;

    oauth2_store_t *store = get_or_create_store(db_path);
    if (!store) return -1;

    OAuth2Error err = oauth2_store_revoke_token(store, OPENAI_PROVIDER_NAME, DEFAULT_ACCOUNT);
    openai_auth_cleanup();

    if (err == OAUTH2_OK) {
        ui_printf(UI_OUT, "Logged out of OpenAI.\n");
        return 0;
    }
    return -1;
}

int openai_refresh_credential(char *key_buf, size_t key_buf_len, void *user_data) {
    const char *db_path = (const char *)user_data;
    if (!db_path || !key_buf || !key_buf_len) return -1;

    oauth2_store_t *store = get_or_create_store(db_path);
    if (!store) return -1;

    OAuth2TokenResult token = {0};
    OAuth2Error err = oauth2_store_get_access_token(store, OPENAI_PROVIDER_NAME,
                                                     DEFAULT_ACCOUNT, OPENAI_CLIENT_ID,
                                                     "", &token);
    if (err != OAUTH2_OK) return -1;

    size_t tok_len = strlen(token.access_token);
    if (tok_len + 1 > key_buf_len) {
        mbedtls_platform_zeroize(token.access_token, sizeof(token.access_token));
        return -1;
    }
    memcpy(key_buf, token.access_token, tok_len + 1);
    mbedtls_platform_zeroize(token.access_token, sizeof(token.access_token));
    return 0;
}

int openai_get_codex_credentials(const char *db_path,
                                  char *access_token, size_t at_len,
                                  char *account_id, size_t aid_len) {
    if (!db_path || !access_token || !at_len || !account_id || !aid_len)
        return -1;

    oauth2_store_t *store = get_or_create_store(db_path);
    if (!store) return -1;

    OAuth2TokenResult token = {0};
    OAuth2Error err = oauth2_store_get_access_token(store, OPENAI_PROVIDER_NAME,
                                                     DEFAULT_ACCOUNT, OPENAI_CLIENT_ID,
                                                     "", &token);
    if (err != OAUTH2_OK) return -1;

    /* Extract account ID from JWT */
    if (jwt_extract_nested_claim(token.access_token, ACCOUNT_ID_KEY,
                                  ACCOUNT_ID_FIELD, account_id, aid_len) != 0) {
        mbedtls_platform_zeroize(token.access_token, sizeof(token.access_token));
        return -1;
    }

    size_t tok_len = strlen(token.access_token);
    if (tok_len + 1 > at_len) {
        mbedtls_platform_zeroize(token.access_token, sizeof(token.access_token));
        return -1;
    }
    memcpy(access_token, token.access_token, tok_len + 1);
    mbedtls_platform_zeroize(token.access_token, sizeof(token.access_token));
    return 0;
}
