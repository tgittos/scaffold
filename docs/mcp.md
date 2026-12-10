# MCP Servers

Scaffold supports the [Model Context Protocol (MCP)](https://modelcontextprotocol.io/) for connecting external tool servers. This lets you extend scaffold with tools from any MCP-compatible server.

## Configuration

Scaffold reads `mcpServers` from four places. When several define the same server name, the later one in this list replaces the earlier definition entirely (fields are not merged):

1. `~/.local/scaffold/config.json` (`$SCAFFOLD_HOME/config.json`)
2. `~/.claude.json` (Claude Code's user config): the top-level `mcpServers`, then `projects.<project root>.mcpServers`, then `projects.<working directory>.mcpServers`. Scaffold only reads this file, only looks at those `mcpServers` objects, and never writes it. Servers named in `disabledMcpServers` (top level or per project) are not loaded
3. `scaffold.config.json` in the project (only its `mcpServers` key is read for MCP)
4. `.mcp.json` in the project

The project is the nearest git root at or above the working directory (or the working directory itself outside a repository). `scaffold.config.json` and `.mcp.json` are looked up from the working directory upward to that root; the nearest of each is used.

```json
{
  "mcpServers": {
    "my-server": {
      "command": "/path/to/server",
      "args": ["--flag", "value"],
      "env": {
        "API_KEY": "${MY_API_KEY}"
      }
    }
  }
}
```

### Project trust

`scaffold.config.json` and `.mcp.json` come from the repository and can name commands to run and URLs to contact, so their servers are connected only after you trust the project. In an interactive session scaffold lists the project's servers (name, command or URL, arguments, and the names of their env vars and headers; control characters are shown as `?`) and asks once. The answer, yes or no, is stored per git root in `~/.local/scaffold/mcp_trust.json` (`{"<git root>": {"trusted": true, "hash": "..."}}`) together with a hash of the project's effective server set (names, types, commands, args, URLs, and env and header keys and values). If that set changes, or the entry is in an older format, the answer no longer applies: interactive sessions ask again, and non-interactive runs skip the project servers with a warning that the config changed. Delete the entry to be asked again. One-shot runs, `--json`, subagents, workers and supervisors never ask: a project with no stored answer has its servers skipped with a warning, and servers from the user-level sources still connect.

### Server types

`type` is optional. A server with `command` is stdio, a server with `url` is HTTP, and `"type": "sse"` selects the deprecated HTTP+SSE transport. `"http"` (or `"streamable-http"`) and `"stdio"` are accepted. An entry with neither `command` nor `url` is skipped.

#### STDIO (local process)

The most common type. Scaffold spawns the server as a child process and communicates over stdin/stdout:

```json
{
  "mcpServers": {
    "filesystem": {
      "command": "npx",
      "args": ["-y", "@modelcontextprotocol/server-filesystem", "/path/to/directory"]
    }
  }
}
```

#### HTTP (remote server)

Connect to a remote MCP server over HTTP:

```json
{
  "mcpServers": {
    "remote-tools": {
      "url": "https://mcp.example.com/api"
    }
  }
}
```

#### SSE (deprecated HTTP+SSE transport)

For servers that only implement the 2024-11-05 HTTP+SSE transport (a GET event stream plus a POST endpoint):

```json
{
  "mcpServers": {
    "streaming-server": {
      "url": "https://mcp.example.com/sse"
    }
  }
}
```

### OAuth sign-in (HTTP servers)

An HTTP server that answers 401 can be signed in to from the `/mcp` panel (see [Signing in](#signing-in)). Nothing needs configuring for servers that support dynamic client registration. Three optional keys under `oauth` cover the rest:

```json
{
  "mcpServers": {
    "remote-tools": {
      "url": "https://mcp.example.com/mcp",
      "oauth": {
        "clientId": "my-registered-client",
        "clientSecret": "${REMOTE_TOOLS_SECRET}",
        "scope": "mcp.read mcp.write"
      }
    }
  }
}
```

| Key | Meaning |
|-----|---------|
| `oauth.clientId` | A client you registered with the authorization server. Without it Scaffold registers one itself (RFC 7591) |
| `oauth.clientSecret` | The secret of that client; omit for a public client. `${VAR}` is expanded |
| `oauth.scope` | Scope to request instead of the one the server advertises |

Servers that run their own OAuth flow, such as `npx mcp-remote`, are stdio servers and are left alone.

## Environment variables

Environment variables are expanded in `command`, `args`, `url`, and the values of `env` and `headers`, in every source:

```json
{
  "env": {
    "API_KEY": "${MY_API_KEY}",
    "ENDPOINT": "${MCP_ENDPOINT:-https://default.example.com}"
  }
}
```

Syntax:
- `${VAR}` -- Expands to the value of `VAR`
- `${VAR:-default}` -- Expands to `VAR` if set, otherwise uses `default`

## Tool namespacing

MCP tools are registered with a namespace to avoid conflicts with built-in tools:

```
mcp_{servername}_{toolname}
```

For example, a tool named `search` from a server named `docs` becomes `mcp_docs_search`. Server names may contain underscores; a call is routed to the longest configured server name that prefixes it.

## How it works

1. On startup, scaffold discovers the configuration above. In an interactive session the prompt appears at once and the servers connect on background threads, one per server; one-shot, `--json`, subagent, worker and supervisor runs connect them before the first request.
2. Each server's tools are fetched with the JSON-RPC `tools/list` method when it connects.
3. Tools are registered in scaffold's tool registry with their namespaced names before the next request is built, so a server that connects mid-session is usable from its next round on.
4. When the LLM calls an MCP tool, scaffold routes the call to the appropriate server via JSON-RPC `tools/call`

## Protocol compatibility

Scaffold detects which protocol revision each server speaks when it connects:

1. It sends `server/discover`. A result (or an unsupported-version error naming `2026-07-28`) means the modern protocol: every request carries `_meta` with the protocol version, client info and client capabilities, and there is no handshake.
2. Any other answer means a legacy server (2024-11-05 through 2025-11-25). Scaffold sends `initialize` and `notifications/initialized` over the same transport. Over HTTP, an `Mcp-Session-Id` returned by the server is echoed on later requests. A stdio server whose process exited while handling `server/discover` is restarted once before `initialize`; a process that is still running is never restarted.
3. An HTTP server that rejects the `initialize` POST is retried as the deprecated HTTP+SSE transport: Scaffold opens a GET event stream on the server URL, reads the `endpoint` event, POSTs to that endpoint (same host only) and reads responses from the stream.

`"type": "sse"` skips steps 1 and 2 and uses the HTTP+SSE transport directly.

HTTP requests send `Accept: application/json, text/event-stream`, `MCP-Protocol-Version`, `Mcp-Method` and, for `tools/call`, `Mcp-Name`. A reply may be a JSON body or an event stream; the event carrying the response to the request is used and other events are ignored. Headers set in the server's `headers` object replace the generated header of the same name.

HTTP requests are sent once (no retries) and redirects are not followed, so configured headers and the session id never go to another host.

## Signing in

### Panel

In an interactive session `/mcp` opens a panel listing every server with its status, the reason and the config file it came from. Enter opens the actions for a server:

| Action | Offered when | Effect |
|--------|--------------|--------|
| Sign in | the server needs sign-in | Starts the browser flow below |
| Sign out | tokens are stored for the server | Deletes them and disconnects, leaving the server needing sign-in |
| Reconnect | the server is connected, failed or needs sign-in | Disconnects and connects again |

Esc closes the panel. Without the terminal UI `/mcp` prints the plain listing.

### Flow

1. Scaffold sends the server an unauthenticated request and reads the `WWW-Authenticate` challenge. The `resource_metadata` URL it names (else `/.well-known/oauth-protected-resource` for the server's URL, then for its origin) gives the authorization server (RFC 9728). That server's metadata is read from `/.well-known/oauth-authorization-server` or `/.well-known/openid-configuration` (RFC 8414, OIDC). Metadata that names another resource or issuer, lacks the authorization or token endpoint, or lists PKCE methods without `S256` is refused, as are endpoints that are not `https` (loopback `http` is allowed).
2. The client is `oauth.clientId` if configured, else the client saved for this server and issuer, else a new public native client registered at the server's `registration_endpoint`. Without a registration endpoint the panel asks for `oauth.clientId`.
3. Scaffold listens on `127.0.0.1` on a random port and opens the authorization URL in the browser (not in SSH, Codespaces or display-less sessions). The URL is also shown in the panel. It carries PKCE (`S256`), `state`, the `redirect_uri` `http://127.0.0.1:<port>/callback`, the scope (`oauth.scope`, else the challenge's `scope`, else the metadata's `scopes_supported`) and `resource=<server URL>` (RFC 8707, lowercase scheme and host, no fragment).
4. The redirect must carry the same `state`, and the issuer in `iss` when present (required when the server advertises `authorization_response_iss_parameter_supported`). A redirect that fails the check gets the error page and sign-in keeps waiting. An `error` parameter ends the sign-in.
5. The code is exchanged at the token endpoint (with `code_verifier` and `resource`), the tokens are stored, and the server reconnects. Its tools are registered before the next request, with no restart.

The page the browser shows is `data/oauth/callback.html`, embedded at build time; the status, server name and message are HTML-escaped. Choosing Cancel or pressing Esc in the panel closes the listener; a sign-in nobody completes ends after five minutes.

### Token storage

Tokens, the registered client and its secret live in `$SCAFFOLD_HOME/oauth2.db` (mode 0600, AES-256-GCM, the store OpenAI login uses). Two rows per server:

- provider `mcp-binding`, account `sha256(<canonical server URL>)`: the issuer, token endpoint and client used for that server. A client from dynamic registration is reused while the issuer is unchanged.
- provider `mcp`, account `sha256(<canonical server URL> "\n" <issuer>)`: the access and refresh tokens.

Subagents, workers and supervisors read the same file, so a sign-in made in the interactive session applies to them. Tokens, client secrets and authorization codes are never logged or printed.

### Using tokens

A stored token is sent as `Authorization: Bearer` on every request to its server (unless the server's `headers` set `Authorization`). A token within 60 seconds of expiry is refreshed first. A 401 to a token that was sent refreshes it once and retries once; if there is no refresh token or the refresh fails, the server needs sign-in. A 403 `insufficient_scope` is never retried: the server becomes "needs additional permissions" and signing in again requests the union of the scopes.

A server that starts refusing during a session (for example a revoked token) returns to needing sign-in and its tool calls fail with `needs authorization ... sign in with /mcp` until you sign in again.

### Non-interactive runs

One-shot, `--json`, subagent, worker and supervisor runs never open a browser or listen for a callback. They use stored tokens, refreshing silently. A server with no usable token is skipped with the status `needs sign-in (run scaffold and use /mcp)`; run `scaffold` interactively and sign in from `/mcp`.

stdio servers are started with `execvp`, so `command` may be a bare name such as `npx`. Requests and responses are single-line JSON; lines that are not the response to the pending request are discarded. A request waits up to 30 seconds.

## Startup status

Each server is connecting, connected (N tools), needs sign-in, failed (with a short reason) or skipped (a project server that is not trusted). Nothing is printed per server. When every server has settled, scaffold prints one line, omitting zero counts and printing nothing when no servers are configured:

```
MCP: 3 connected, 4 need sign-in, 1 failed — /mcp for details
```

Non-interactive runs print the same line without the hint on stderr; with `--json` it is a `{"type":"system","subtype":"mcp",...}` event on stdout. Failure reasons go to the scaffold log. Quitting aborts connects still in flight. In interactive mode `/mcp` opens the server panel (see [Signing in](#signing-in)).

### Server stderr

A stdio server's stderr is appended to `$SCAFFOLD_HOME/logs/mcp-<server>.log` (characters outside `A-Za-z0-9._-` in the name become `_`), each start preceded by a `--- <UTC timestamp> starting <command>` line. Nothing a server writes reaches the terminal.

## Graceful degradation

MCP is optional. If no servers are configured, or if a server fails to connect, scaffold continues operating with its built-in tools. Connection failures never block startup.
