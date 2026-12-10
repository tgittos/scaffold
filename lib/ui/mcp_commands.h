#ifndef MCP_COMMANDS_H
#define MCP_COMMANDS_H

#include "../mcp/mcp_client.h"
#include <stddef.h>

typedef struct AgentSession AgentSession;

/* /mcp: with the terminal UI, a panel listing the servers (status, reason, source) where
 * choosing one offers sign in, sign out and reconnect; otherwise one block per server with
 * its status, reason, source and log path. */
int process_mcp_command(const char *args, AgentSession *session);

/* Values of the actions the panel offers for a server, in menu order, ending with "back":
 * "signin", "signout", "reconnect". `signed_in` is 1 when tokens are stored for it. Returns
 * how many were written to `out` (at most 4). */
int mcp_panel_actions(const MCPServerInfo *info, int signed_in, const char *out[4]);

/* The panel's row for a server: `label` is "<name>  <status>", `hint` the reason and source. */
void mcp_panel_row(const MCPServerInfo *info, char *label, size_t label_size, char *hint, size_t hint_size);

#endif /* MCP_COMMANDS_H */
