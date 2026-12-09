/*
 * mcp_config_discovery.h - Layered MCP server configuration discovery
 *
 * Sources, lowest precedence first; a server name defined by a later source
 * replaces the earlier definition entirely:
 *   1. $SCAFFOLD_HOME/config.json                (mcpServers)
 *   2. ~/.claude.json                            (top-level mcpServers, then
 *                                                 projects.<root>.mcpServers,
 *                                                 then projects.<cwd>.mcpServers)
 *   3. scaffold.config.json in the project       (mcpServers)
 *   4. .mcp.json in the project
 * The project is found by walking up from the working directory to its git root.
 *
 * Sources 3 and 4 are committed to repositories and can name commands to run,
 * so they are used only once the user has trusted the project (the answer is
 * stored per git root in $SCAFFOLD_HOME/mcp_trust.json).
 *
 * ~/.claude.json is only read, and only its mcpServers objects are looked at.
 */

#ifndef MCP_CONFIG_DISCOVERY_H
#define MCP_CONFIG_DISCOVERY_H

#include "mcp_client.h"

/* Asks whether the servers named in a project's files may run. Returns 1 to trust
 * the project, 0 to refuse; the answer is stored. */
typedef int (*MCPTrustPrompt)(const char* project_root, const MCPServerConfigArray* servers, void* ctx);

typedef struct {
    const char* cwd;              /* NULL: the process working directory */
    const char* claude_json_path; /* NULL: $HOME/.claude.json */
    MCPTrustPrompt trust_prompt;  /* NULL: never ask; project servers without a stored answer are skipped */
    void* trust_ctx;
} MCPDiscoveryOptions;

/* Loads the layered configuration into `client`. Missing or malformed sources are
 * skipped. Returns 0, or -1 on invalid arguments. */
int mcp_client_discover_config(MCPClient* client, const MCPDiscoveryOptions* options);

#endif /* MCP_CONFIG_DISCOVERY_H */
