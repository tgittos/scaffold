#ifndef OAUTH_LOCAL_H
#define OAUTH_LOCAL_H

#include "../db/oauth2_store.h"

/* Opens the encrypted token store at db_path (created 0600) with the per-user key.
 * redirect_uri is the store's default redirect for authorization requests. */
oauth2_store_t *oauth_local_store_open(const char *db_path, const char *redirect_uri);

/* 1 in SSH, Codespaces, dev-container and display-less Linux sessions. */
int oauth_local_is_headless(void);

/* Asks the desktop to open url in a browser; returns at once. */
void oauth_local_open_browser(const char *url);

#endif
