#include "oauth_local.h"
#include "../util/process_spawn.h"
#include <mbedtls/platform_util.h>
#include <mbedtls/sha256.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ENCRYPTION_SALT    "scaffold-oauth2-v1"
#define ENCRYPTION_KEY_LEN 32

/* Derive a per-user encryption key from UID + hostname + salt.
 *
 * Threat model: the key contains no secret material; file permissions
 * (0600, enforced by oauth_local_store_open) are the primary security boundary.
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

oauth2_store_t *oauth_local_store_open(const char *db_path, const char *redirect_uri) {
    if (!db_path) return NULL;
    unsigned char key[ENCRYPTION_KEY_LEN];
    derive_encryption_key(key);

    /* Set restrictive umask before creating the DB file to prevent a window
     * where the file exists with default permissions (TOCTOU). */
    mode_t old_mask = umask(0077);

    OAuth2Config cfg = {
        .db_path = db_path,
        .redirect_uri = redirect_uri,
        .encryption_key = key,
        .encryption_key_len = ENCRYPTION_KEY_LEN,
    };
    oauth2_store_t *store = oauth2_store_create(&cfg);
    umask(old_mask);
    mbedtls_platform_zeroize(key, sizeof(key));
    if (!store) return NULL;

    /* Belt-and-suspenders: also chmod in case the file pre-existed */
    chmod(db_path, 0600);
    return store;
}

int oauth_local_is_headless(void) {
    if (getenv("SSH_CLIENT") || getenv("SSH_TTY")) return 1;
    if (getenv("CODESPACES") || getenv("REMOTE_CONTAINERS")) return 1;
#ifdef __linux__
    if (!getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY")) return 1;
#endif
    return 0;
}

void oauth_local_open_browser(const char *url) {
    pid_t pid;
#ifdef __APPLE__
    char *args[] = { "open", (char *)url, NULL };
#else
    char *args[] = { "xdg-open", (char *)url, NULL };
#endif
    process_spawn_devnull(args, &pid);
}
