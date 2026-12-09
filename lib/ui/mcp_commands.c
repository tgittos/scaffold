#include "mcp_commands.h"
#include "terminal.h"
#include "../agent/session.h"
#include "../mcp/mcp_client.h"
#include "tui/app/ui.h"
#include <stdlib.h>

int process_mcp_command(const char *args, AgentSession *session) {
    (void)args;
    if (session == NULL || !session->mcp_client.initialized) {
        ui_printf(UI_OUT, "  No session available\n");
        return 0;
    }

    size_t count = 0;
    MCPServerInfo *infos = mcp_client_snapshot(&session->mcp_client, &count);

    ui_printf(UI_OUT, "\n" TERM_BOLD "MCP servers" TERM_RESET "\n");
    ui_printf(UI_OUT, TERM_SEP_LIGHT_40 "\n");
    if (count == 0) {
        ui_printf(UI_OUT, "  No MCP servers configured\n\n");
        free(infos);
        return 0;
    }

    for (size_t i = 0; i < count; i++) {
        const MCPServerInfo *s = &infos[i];
        ui_printf(UI_OUT, "  " TERM_BOLD "%s" TERM_RESET "  %s", s->name, mcp_status_label(s->status));
        if (s->status == MCP_STATUS_CONNECTED) {
            ui_printf(UI_OUT, " (%zu tools)", s->tool_count);
        }
        ui_printf(UI_OUT, "\n");
        if (s->source[0]) {
            ui_printf(UI_OUT, "    Source: %s\n", s->source);
        }
        if (s->reason[0]) {
            ui_printf(UI_OUT, "    Reason: %s\n", s->reason);
        }
        if (s->log_path[0]) {
            ui_printf(UI_OUT, "    Log: %s\n", s->log_path);
        }
    }
    ui_printf(UI_OUT, "\n");
    free(infos);
    return 0;
}
