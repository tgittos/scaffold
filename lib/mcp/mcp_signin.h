/*
 * mcp_signin.h - Interactive OAuth sign-in to one HTTP MCP server
 *
 * Runs on its own thread: discovers the authorization server, picks a client
 * (configured, saved, or dynamically registered), listens on 127.0.0.1 on a
 * random port, hands the authorization URL to the caller (and to the browser),
 * verifies the redirect (state, issuer), exchanges the code and stores the tokens.
 * The loopback page it answers with names the server and the outcome.
 */

#ifndef MCP_SIGNIN_H
#define MCP_SIGNIN_H

#include "mcp_client.h"

typedef struct McpSignIn McpSignIn;

typedef struct {
    /* The authorization URL is ready (worker thread). */
    void (*on_url)(const char *url, void *ctx);
    /* Opens a browser; NULL never opens one (worker thread). */
    void (*open_browser)(const char *url, void *ctx);
    /* Exactly once, on the worker thread, when the attempt ends. `ok` is 1 when tokens
     * were stored; `cancelled` is 1 after mcp_signin_cancel(). `message` explains a failure. */
    void (*on_done)(int ok, int cancelled, const char *message, void *ctx);
    void *ctx;
    int timeout_s;               /* 0: 300 */
    const char *extra_scope;     /* scope that must be included besides the server's (may be NULL) */
} McpSignInHooks;

/* Copies what it needs from `config`. NULL when the thread cannot start. */
McpSignIn *mcp_signin_start(const MCPServerConfig *config, const McpSignInHooks *hooks);

/* Makes the attempt end promptly and close its listener. */
void mcp_signin_cancel(McpSignIn *signin);

/* Cancels, joins and frees. */
void mcp_signin_free(McpSignIn *signin);

/* 1 once on_done has returned. */
int mcp_signin_finished(const McpSignIn *signin);

/* A McpSignInHooks.open_browser body: opens the desktop browser unless the session is headless. */
void mcp_signin_open_browser(const char *url, void *ctx);

#endif
