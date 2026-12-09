#ifndef OAUTH_CALLBACK_SERVER_H
#define OAUTH_CALLBACK_SERVER_H

typedef struct {
    char code[2048];
    char state[128];
    char error[256];
    char error_description[256];
    char iss[256];
    int success;
} OAuthCallbackResult;

/*
 * Wait for a single OAuth callback on localhost.
 * Listens on 127.0.0.1:port, accepts one connection, parses
 * GET /auth/callback?code=...&state=... and returns the result.
 * Responds with an HTML success/error page, then closes the socket.
 *
 * @param port      Port to listen on (e.g. 1455)
 * @param timeout_s Seconds to wait before giving up (0 = no timeout)
 * @param result    Output: extracted code, state, and success flag
 * @return 0 on success, -1 on error/timeout
 */
int oauth_callback_server_wait(int port, int timeout_s, OAuthCallbackResult *result);

/*
 * Listener variant for flows that must answer after acting on the request:
 * binds 127.0.0.1 (port 0 picks a free one), then hands out requests for
 * /callback one at a time. The connection stays open until
 * oauth_callback_respond().
 */
typedef struct OAuthCallbackListener OAuthCallbackListener;

OAuthCallbackListener *oauth_callback_listen(int port, int *bound_port);

/* Waits up to timeout_ms for a request to /callback and parses code, state, iss
 * and error into result. Requests for other paths get a 404 and are skipped.
 * Returns 1 for a request, 0 on timeout, -1 when *cancel became non-zero or on error. */
int oauth_callback_next(OAuthCallbackListener *l, int timeout_ms, const int *cancel,
                        OAuthCallbackResult *result);

/* Answers the request returned by oauth_callback_next with an HTML page and closes it. */
void oauth_callback_respond(OAuthCallbackListener *l, int http_status, const char *html);

void oauth_callback_close(OAuthCallbackListener *l);

#endif /* OAUTH_CALLBACK_SERVER_H */
