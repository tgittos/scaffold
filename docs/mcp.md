# MCP Servers

Scaffold supports the [Model Context Protocol (MCP)](https://modelcontextprotocol.io/) for connecting external tool servers. This lets you extend scaffold with tools from any MCP-compatible server.

## Configuration

Add MCP servers to your `scaffold.config.json`:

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

### Server types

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

#### SSE (Server-Sent Events)

Connect to a server using Server-Sent Events for streaming:

```json
{
  "mcpServers": {
    "streaming-server": {
      "url": "https://mcp.example.com/sse"
    }
  }
}
```

## Environment variables

MCP server configurations support environment variable expansion:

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

For example, a tool named `search` from a server named `docs` becomes `mcp_docs_search`.

## How it works

1. On startup, scaffold connects to all configured MCP servers
2. It discovers available tools via the JSON-RPC `tools/list` method
3. Tools are registered in scaffold's tool registry with their namespaced names
4. When the LLM calls an MCP tool, scaffold routes the call to the appropriate server via JSON-RPC `tools/call`

## Protocol compatibility

Scaffold detects which protocol revision each server speaks when it connects:

1. It sends `server/discover`. A result (or an unsupported-version error naming `2026-07-28`) means the modern protocol: every request carries `_meta` with the protocol version, client info and client capabilities, and there is no handshake.
2. Any other answer means a legacy server (2024-11-05 through 2025-11-25). Scaffold sends `initialize` and `notifications/initialized` over the same transport. Over HTTP, an `Mcp-Session-Id` returned by the server is echoed on later requests.
3. An HTTP server that rejects the `initialize` POST is retried as the deprecated HTTP+SSE transport: Scaffold opens a GET event stream on the server URL, reads the `endpoint` event, POSTs to that endpoint (same host only) and reads responses from the stream.

`"type": "sse"` skips steps 1 and 2 and uses the HTTP+SSE transport directly.

HTTP requests send `Accept: application/json, text/event-stream`, `MCP-Protocol-Version`, `Mcp-Method` and, for `tools/call`, `Mcp-Name`. A reply may be a JSON body or an event stream; the event carrying the response to the request is used and other events are ignored. Headers set in the server's `headers` object replace the generated header of the same name.

HTTP requests are sent once (no retries) and redirects are not followed, so configured headers and the session id never go to another host.

A 401 or 403 from an HTTP server fails the connection (or the tool call) with `MCP server '<name>' needs authorization (HTTP <status>)`. Sign-in is not supported yet.

stdio servers are started with `execvp`, so `command` may be a bare name such as `npx`. Requests and responses are single-line JSON; lines that are not the response to the pending request are discarded. A request waits up to 30 seconds.

## Graceful degradation

MCP is optional. If no servers are configured, or if a server fails to connect, scaffold continues operating with its built-in tools. Server connection failures are logged but don't block startup.
