/**
 * Python Extension for Calling Tools from Scripts
 *
 * Exposes the session's tools to code run by the python tool, so one
 * script can batch, parallelize and filter tool calls.
 *
 * Python Usage:
 *   r = tools.read_file(path="README.md")   # parsed JSON, or str
 *   r = tools.call("mcp_dev-radius_search", q="x")
 *   names = [t["name"] for t in tools.list()]
 *   # failures raise ToolError; e.result holds the parsed result
 */

#ifndef TOOLS_PYTHON_H
#define TOOLS_PYTHON_H

#include "lib/agent/session.h"

/**
 * Register the _scaffold_tools module. Must be called before Py_Initialize().
 *
 * @return 0 on success, -1 on failure
 */
int tools_python_init(void);

/**
 * Define `tools` and `ToolError` in __main__. Caller holds the GIL.
 *
 * @return 0 on success, -1 on failure
 */
int tools_python_install(void);

/**
 * Set the session whose tools scripts call; NULL makes every call fail.
 * The python tool sets it for the duration of a script.
 */
void tools_python_set_session(AgentSession *session);

#endif /* TOOLS_PYTHON_H */
