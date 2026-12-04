#include "spinner.h"

#include <stdlib.h>

#include "output_formatter.h"
#include "tui/app/ui.h"

/* The spinner is the running-tool row of the terminal UI; one tool row at a
 * time, so it has a fixed id. */
#define SPINNER_ID "spinner"

void spinner_start(const char *tool_name, const char *arguments) {
    if (get_json_output_mode()) {
        return;
    }
    char *summary = extract_arg_summary(tool_name, arguments);
    ui_tool_start(SPINNER_ID, tool_name, summary);
    free(summary);
}

void spinner_set_detail(const char *line) { ui_tool_progress(line); }

void spinner_stop(void) { ui_tool_stop(SPINNER_ID); }
