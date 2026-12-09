/*
 * mcp_discover.h - MCP protocol era negotiation
 *
 * Servers speak one of two protocol eras: the modern one (2026-07-28), where
 * every request carries its version and capabilities in _meta, and the legacy
 * one (2024-11-05 through 2025-11-25), which opens with an initialize
 * handshake. negotiate resolves which one a connected transport speaks.
 */

#ifndef MCP_DISCOVER_H
#define MCP_DISCOVER_H

#include "mcp_client.h"

/*
 * Resolves the era of a server whose transport is already connected.
 *
 * Probes with server/discover. A result, or an UnsupportedProtocolVersion
 * error listing the modern version, selects the modern era. Any other
 * answer selects the legacy era: initialize and notifications/initialized
 * over the same transport, then, for an HTTP server that refuses that, over
 * the deprecated HTTP+SSE transport. A server configured with type "sse"
 * skips the probe and goes straight to HTTP+SSE.
 *
 * Sets server->era and server->protocol_version, and on failure a readable
 * reason in server->connect_error (including "needs authorization" for
 * HTTP 401/403).
 *
 * Returns: 0 on success, -1 on failure.
 */
int mcp_negotiate_protocol(MCPServerState *server);

#endif /* MCP_DISCOVER_H */
