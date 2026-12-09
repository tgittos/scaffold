#ifndef MCP_COMMANDS_H
#define MCP_COMMANDS_H

typedef struct AgentSession AgentSession;

/* /mcp: one block per configured MCP server with its status, reason, source and log path. */
int process_mcp_command(const char *args, AgentSession *session);

#endif /* MCP_COMMANDS_H */
