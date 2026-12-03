#ifndef SPINNER_H
#define SPINNER_H

/* The running-tool indicator: forwards to the terminal UI's tool row. */
void spinner_start(const char *tool_name, const char *arguments);
void spinner_set_detail(const char *line); /* latest progress line, shown truncated */
void spinner_stop(void);

#endif /* SPINNER_H */
