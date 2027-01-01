#include "tools_python.h"
#include "python_tool.h"
#include "lib/agent/tool_batch_executor.h"
#include "util/interrupt.h"
#include <Python.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

static AgentSession *volatile g_session = NULL;
static unsigned long g_call_seq = 0;

/* Script threads may call tools concurrently; tools not marked thread_safe
 * run one at a time. Recursive because a tool may itself call tools. */
static pthread_mutex_t g_serial_lock;
static pthread_once_t g_serial_once = PTHREAD_ONCE_INIT;

static void init_serial_lock(void) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_serial_lock, &attr);
    pthread_mutexattr_destroy(&attr);
}

void tools_python_set_session(AgentSession *session) {
    g_session = session;
}

static const ToolFunction *find_tool(const AgentSession *session, const char *name) {
    for (size_t i = 0; i < session->tools.functions.count; i++) {
        if (strcmp(session->tools.functions.data[i].name, name) == 0) {
            return &session->tools.functions.data[i];
        }
    }
    return NULL;
}

static PyObject *failure(const char *message) {
    return Py_BuildValue("(Os)", Py_False, message);
}

/**
 * _scaffold_tools.call(name, arguments_json) -> (success, result_text)
 *
 * Raises KeyboardInterrupt once the user cancels or the script times out,
 * so a script stops between tool calls.
 */
static PyObject *py_call(PyObject *self, PyObject *args) {
    (void)self;

    const char *name = NULL;
    const char *arguments = NULL;
    if (!PyArg_ParseTuple(args, "ss", &name, &arguments)) {
        return NULL;
    }

    if (interrupt_requested() || python_execution_timed_out()) {
        PyErr_SetString(PyExc_KeyboardInterrupt, "Cancelled by user");
        return NULL;
    }

    AgentSession *session = g_session;
    if (session == NULL) {
        return failure("tools are only available inside a python tool call");
    }
    if (strcmp(name, "python") == 0) {
        return failure("the python tool cannot be called from a python script");
    }
    const ToolFunction *tool = find_tool(session, name);
    if (tool == NULL) {
        PyObject *msg = PyUnicode_FromFormat("Unknown tool: %s", name);
        PyObject *ret = msg ? Py_BuildValue("(ON)", Py_False, msg) : NULL;
        return ret;
    }

    char id[48];
    snprintf(id, sizeof(id), "script-%lu", ++g_call_seq);
    ToolCall call = { .id = id, .name = strdup(name), .arguments = strdup(arguments) };
    if (call.name == NULL || call.arguments == NULL) {
        free(call.name);
        free(call.arguments);
        return PyErr_NoMemory();
    }
    int serialize = !tool->thread_safe;
    ToolResult result = {0};

    pthread_once(&g_serial_once, init_serial_lock);
    Py_BEGIN_ALLOW_THREADS
    if (serialize) pthread_mutex_lock(&g_serial_lock);
    tool_batch_dispatch(session, &call, &result);
    if (serialize) pthread_mutex_unlock(&g_serial_lock);
    Py_END_ALLOW_THREADS

    const char *text = result.result ? result.result : "";
    PyObject *text_obj = PyUnicode_DecodeUTF8(text, (Py_ssize_t)strlen(text), "replace");
    PyObject *ret = text_obj
        ? Py_BuildValue("(ON)", result.success ? Py_True : Py_False, text_obj)
        : NULL;

    free(call.name);
    free(call.arguments);
    free(result.tool_call_id);
    free(result.result);
    return ret;
}

/**
 * _scaffold_tools.list() -> [(name, description), ...]
 *
 * Every tool the session can call except python itself.
 */
static PyObject *py_list(PyObject *self, PyObject *args) {
    (void)self;
    (void)args;

    PyObject *list = PyList_New(0);
    AgentSession *session = g_session;
    if (list == NULL || session == NULL) {
        return list;
    }
    for (size_t i = 0; i < session->tools.functions.count; i++) {
        const ToolFunction *tool = &session->tools.functions.data[i];
        if (strcmp(tool->name, "python") == 0) continue;
        PyObject *entry = Py_BuildValue("(ss)", tool->name,
                                        tool->description ? tool->description : "");
        if (entry == NULL || PyList_Append(list, entry) != 0) {
            Py_XDECREF(entry);
            Py_DECREF(list);
            return NULL;
        }
        Py_DECREF(entry);
    }
    return list;
}

static PyMethodDef ToolsMethods[] = {
    {"call", py_call, METH_VARARGS,
     "Execute a tool: call(name, arguments_json) -> (success, result_text)."},
    {"list", py_list, METH_NOARGS,
     "List callable tools as (name, description) pairs."},
    {NULL, NULL, 0, NULL}
};

static struct PyModuleDef tools_module = {
    PyModuleDef_HEAD_INIT,
    "_scaffold_tools",
    "Call scaffold tools from python tool scripts.",
    -1,
    ToolsMethods,
    NULL,
    NULL,
    NULL,
    NULL
};

PyMODINIT_FUNC PyInit__scaffold_tools(void) {
    return PyModule_Create(&tools_module);
}

int tools_python_init(void) {
    return PyImport_AppendInittab("_scaffold_tools", PyInit__scaffold_tools) == -1 ? -1 : 0;
}

static const char TOOLS_GLUE[] =
    "import _scaffold_tools\n"
    "class ToolError(Exception):\n"
    "    \"\"\"A tool call failed. .result holds the parsed result.\"\"\"\n"
    "    def __init__(self, name, result):\n"
    "        super().__init__(f'{name}: {result}')\n"
    "        self.tool = name\n"
    "        self.result = result\n"
    "class _Tools:\n"
    "    \"\"\"tools.<name>(**kwargs) calls a scaffold tool.\"\"\"\n"
    "    def call(self, name, **kwargs):\n"
    "        import json\n"
    "        ok, text = _scaffold_tools.call(name, json.dumps(kwargs))\n"
    "        try:\n"
    "            value = json.loads(text)\n"
    "        except ValueError:\n"
    "            value = text\n"
    "        if not ok:\n"
    "            raise ToolError(name, value)\n"
    "        return value\n"
    "    def list(self):\n"
    "        return [{'name': n, 'description': d} for n, d in _scaffold_tools.list()]\n"
    "    def __getattr__(self, attr):\n"
    "        if attr.startswith('__'):\n"
    "            raise AttributeError(attr)\n"
    "        import re\n"
    "        names = {re.sub(r'\\W', '_', n): n for n, _ in _scaffold_tools.list()}\n"
    "        name = names.get(attr, attr)\n"
    "        return lambda **kwargs: self.call(name, **kwargs)\n"
    "    def __dir__(self):\n"
    "        import re\n"
    "        return ['call', 'list'] + [re.sub(r'\\W', '_', n) for n, _ in _scaffold_tools.list()]\n"
    "tools = _Tools()\n"
    "del _Tools\n";

int tools_python_install(void) {
    PyObject *main_module = PyImport_AddModule("__main__");
    if (main_module == NULL) {
        PyErr_Clear();
        return -1;
    }
    PyObject *globals = PyModule_GetDict(main_module);
    PyObject *ret = PyRun_String(TOOLS_GLUE, Py_file_input, globals, globals);
    if (ret == NULL) {
        PyErr_Clear();
        return -1;
    }
    Py_DECREF(ret);
    return 0;
}
