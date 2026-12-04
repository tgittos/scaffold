#include "recap_command.h"
#include "../agent/session.h"
#include "tui/app/ui.h"

int process_recap_command(const char *args, AgentSession *session) {
    (void)args;
    if (!session) {
        ui_notice(UI_ERROR, "No active session for /recap");
        return -1;
    }
    /* -2 (cancelled) passes through so the turn ends as cancelled. */
    int result = session_generate_recap(session, 0);
    if (result == -1) {
        ui_notice(UI_ERROR, "Failed to generate recap");
    }
    return result;
}
