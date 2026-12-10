/*
 * mcp_oauth.h - OAuth for HTTP MCP servers
 *
 * Discovery (RFC 9728 protected-resource metadata, RFC 8414 / OIDC authorization
 * server metadata), dynamic client registration (RFC 7591), the authorization URL
 * with PKCE and the RFC 8707 resource parameter, and token use and storage on top
 * of oauth2_store.
 *
 * Storage in $SCAFFOLD_HOME/oauth2.db, both rows encrypted:
 *   provider "mcp-binding", account sha256(resource): the issuer, token endpoint and
 *     client (pre-registered or dynamically registered) used for that server;
 *   provider "mcp", account sha256(resource "\n" issuer): the access and refresh tokens.
 * Tokens are never logged or returned except into caller buffers.
 */

#ifndef MCP_OAUTH_H
#define MCP_OAUTH_H

#include "mcp_client.h"
#include "../db/oauth2_store.h"
#include <stddef.h>

typedef struct {
    char resource_metadata[512]; /* resource_metadata URL; empty when absent */
    char scope[256];
    char error[64];              /* e.g. "insufficient_scope" */
} MCPAuthChallenge;

typedef struct {
    char resource[512];          /* canonical server URI (RFC 8707) */
    char issuer[256];
    char authorization_endpoint[512];
    char token_endpoint[512];
    char registration_endpoint[512];
    char scope[256];             /* scope to request; may be empty */
    int iss_in_response;         /* authorization_response_iss_parameter_supported */
} MCPOAuthMeta;

/* A pre-registered or registered client. */
typedef struct {
    char client_id[256];
    char client_secret[512];
} MCPOAuthClient;

/* Reads the Bearer challenge from raw response headers (the WWW-Authenticate line).
 * Returns 0 when there is one. */
int mcp_oauth_parse_challenge(const char *raw_headers, MCPAuthChallenge *out);

/* Lowercases scheme and host, drops the fragment and a bare "/" path. */
int mcp_oauth_canonical_resource(const char *url, char *out, size_t out_size);

/* Finds the authorization server of the MCP server at `server_url`: protected-resource
 * metadata (the challenge's URL, else the well-known URLs), then the issuer's metadata.
 * `scope_override` (may be NULL) beats the challenge's scope, which beats the metadata's.
 * Returns 0, or -1 with a reason in err. */
int mcp_oauth_discover(const char *server_url, const MCPAuthChallenge *challenge,
                       const char *scope_override, MCPOAuthMeta *out, char *err, size_t err_size);

/* Registers a public native client at meta->registration_endpoint. */
int mcp_oauth_register_client(const MCPOAuthMeta *meta, const char *redirect_uri,
                              MCPOAuthClient *out, char *err, size_t err_size);

/* "a b" + "b c" -> "a b c". */
void mcp_oauth_scope_union(const char *a, const char *b, char *out, size_t out_size);

/* Opens the token store with the "mcp" provider registered. NULL on failure. */
oauth2_store_t *mcp_oauth_open_store(const char *redirect_uri);

/* The saved client and endpoints of `resource`; 0 when present. */
typedef struct {
    char issuer[256];
    char token_endpoint[512];
    MCPOAuthClient client;
    char scope[256];
    int registered;              /* 1 when the client came from dynamic registration */
} MCPOAuthBinding;

int mcp_oauth_binding_load(oauth2_store_t *store, const char *resource, MCPOAuthBinding *out);
int mcp_oauth_binding_save(oauth2_store_t *store, const char *resource, const MCPOAuthBinding *binding);
void mcp_oauth_token_account(const char *resource, const char *issuer, char *out, size_t out_size);

/* Authorization-code steps against `meta` and `client`. begin_auth yields the URL (with
 * response_type, client_id, redirect_uri, scope, state, S256 challenge and resource);
 * complete_auth exchanges the code (with resource) and stores the tokens. */
OAuth2Error mcp_oauth_begin_auth(oauth2_store_t *store, const MCPOAuthMeta *meta,
                                 const MCPOAuthClient *client, const char *scope,
                                 OAuth2AuthRequest *out);
OAuth2Error mcp_oauth_complete_auth(oauth2_store_t *store, const MCPOAuthMeta *meta,
                                    const MCPOAuthClient *client, const char *state,
                                    const char *code);

/* The access token stored for `config`'s server, refreshing it when it is about to
 * expire, or unconditionally when `force`. Returns 0 with the token in out; 1 when no
 * sign-in is stored for the server (oauth2.db is not created for the check); -1 when the
 * stored token cannot be used (the refresh failed). */
int mcp_oauth_access_token(const MCPServerConfig *config, int force, char *out, size_t out_size);

int mcp_oauth_has_tokens(const MCPServerConfig *config);

/* Deletes the stored tokens and binding. Returns 0. */
int mcp_oauth_sign_out(const MCPServerConfig *config);

/* The callback page with {{STATUS}}, {{SERVER}} and {{MESSAGE}} filled (values are
 * HTML-escaped). Caller frees. */
char *mcp_oauth_render_page(int ok, const char *server, const char *message);

#endif
