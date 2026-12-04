#include "spinner.h"

#include <stdlib.h>

#include "output_formatter.h"
#include "tui/app/ui.h"

/* Tools in a batch run on their own threads, and a tool reports progress from
 * the thread running it. */
static _Thread_local const char *t_running_id = NULL;

void spinner_start(const char *id, const char *tool_name, const char *arguments) {
    if (get_json_output_mode()) {
        return;
    }
    t_running_id = id;
    char *summary = extract_arg_summary(tool_name, arguments);
    ui_tool_start(id, tool_name, summary);
    free(summary);
}

void spinner_set_detail(const char *line) {
    if (t_running_id) ui_tool_progress(t_running_id, line);
}

void spinner_stop(const char *id) {
    if (t_running_id == id) t_running_id = NULL;
    ui_tool_stop(id);
}
