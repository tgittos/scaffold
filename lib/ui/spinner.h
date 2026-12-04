#ifndef SPINNER_H
#define SPINNER_H

/* The running-tool indicator: one terminal UI tool row per running tool,
 * keyed by the tool call id. `id` must stay valid until spinner_stop. */
void spinner_start(const char *id, const char *tool_name, const char *arguments);
/* Latest progress line, shown truncated on the row of the tool this thread is running. */
void spinner_set_detail(const char *line);
void spinner_stop(const char *id);

#endif /* SPINNER_H */
