#ifndef OPENAI_OAUTH_PROVIDER_H
#define OPENAI_OAUTH_PROVIDER_H

#include "../db/oauth2_store.h"

/* Keep in sync with OPENAI_REDIRECT_URI below */
#define OAUTH_CALLBACK_PORT  1455

#define OPENAI_AUTH_URL      "https://auth.openai.com/oauth/authorize"
#define OPENAI_TOKEN_URL     "https://auth.openai.com/oauth/token"
#define OPENAI_CLIENT_ID     "app_EMoamEEZ73f0CkXaXp7hrann"
#define OPENAI_REDIRECT_URI  "http://localhost:1455/auth/callback"
#define OPENAI_SCOPE         "openid profile email offline_access"
#define OPENAI_PROVIDER_NAME "openai"

/* Parses an OAuth token endpoint reply (access_token, refresh_token, expires_in; 3600 when absent).
 * OAUTH2_ERROR_PROVIDER for an error reply or one without an access token. */
OAuth2Error oauth_parse_token_response(const char *json_data, long http_status,
                                       char *access_token, size_t at_len,
                                       char *refresh_token, size_t rt_len,
                                       int64_t *expires_in);

const OAuth2ProviderOps *openai_oauth_provider_ops(void);

#endif /* OPENAI_OAUTH_PROVIDER_H */
