#define LOG_MODULE     LOG_MOD_TOOL
#define LOG_MODULE_STR "tool"
#include "../../lib/util/log.h"
#include "python_tool_files.h"
#include "python_tool.h"
#include "lib/agent/tool_batch_executor.h"
#include "util/app_home.h"
#include "util/interrupt.h"
#include "ui/tui/app/ui.h"
#include <Python.h>
#include <cJSON.h>
#include <mbedtls/sha256.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <unistd.h>
#include <errno.h>
#include <pwd.h>

static PythonToolRegistry python_tool_registry = {0};
static int tool_files_initialized = 0;

static const char *DEFAULT_TOOL_NAMES[] = {
    "read_file",
    "write_file",
    "list_dir",
    "search_files",
    "apply_patch",
    "shell",
    "web_fetch",
    "pip",
    "search_history",
    "show_structure",
    NULL
};

static char* get_tools_dir_path(void) {
    return app_home_path(PYTHON_TOOLS_DIR_NAME);
}

static int mkdir_recursive(const char *path) {
    char *path_copy = strdup(path);
    if (path_copy == NULL) {
        return -1;
    }

    char *p = path_copy;
    if (*p == '/') p++;

    while (*p != '\0') {
        while (*p != '/' && *p != '\0') p++;
        char saved = *p;
        *p = '\0';

        if (mkdir(path_copy, 0755) != 0 && errno != EEXIST) {
            free(path_copy);
            return -1;
        }

        *p = saved;
        if (*p == '/') p++;
    }

    free(path_copy);
    return 0;
}

static int file_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static char* read_embedded_file(const char *filename) {
    char path[512];
    snprintf(path, sizeof(path), "/zip/python_defaults/%s", filename);

    FILE *f = fopen(path, "r");
    if (f == NULL) {
        return NULL;
    }

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (size <= 0 || size > 1024 * 1024) {  // 1MB limit
        fclose(f);
        return NULL;
    }

    char *content = malloc(size + 1);
    if (content == NULL) {
        fclose(f);
        return NULL;
    }

    size_t read = fread(content, 1, size, f);
    fclose(f);

    content[read] = '\0';
    return content;
}

static int write_file(const char *path, const char *content) {
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        return -1;
    }

    size_t len = strlen(content);
    size_t written = fwrite(content, 1, len, f);
    fclose(f);

    return (written == len) ? 0 : -1;
}

static int sha256_hex_of_file(const char *path, char out[65]) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) return -1;

    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    int rc = mbedtls_sha256_starts(&ctx, 0);
    unsigned char buf[4096];
    size_t n;
    while (rc == 0 && (n = fread(buf, 1, sizeof(buf), f)) > 0) {
        rc = mbedtls_sha256_update(&ctx, buf, n);
    }
    if (ferror(f)) rc = -1;
    unsigned char digest[32];
    if (rc == 0) rc = mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);
    fclose(f);
    if (rc != 0) return -1;

    for (int i = 0; i < 32; i++) {
        snprintf(out + i * 2, 3, "%02x", digest[i]);
    }
    return 0;
}

/* Default tools are extracted from the embedded zip into the tools
 * directory as real files, so users can edit and customize them. The
 * manifest records the SHA-256 of every file as last installed by us;
 * on startup a file whose hash still matches its manifest entry is
 * unmodified and is refreshed from the embedded version, as is a
 * file with no manifest entry at all (extracted before manifests
 * existed, or dropped by an older run). Only a file whose hash
 * differs from its recorded entry is a proven user edit and is left
 * alone. The manifest is a
 * dotfile, so the tool loader (which skips dotfiles) never sees it. */
#define TOOL_MANIFEST_FILENAME ".scaffold-manifest.json"
#define TOOL_MANIFEST_VERSION 1

static int sha256_hex_of_string(const char *content, char out[65]) {
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    int rc = mbedtls_sha256_starts(&ctx, 0);
    if (rc == 0) rc = mbedtls_sha256_update(&ctx, (const unsigned char *)content, strlen(content));
    unsigned char digest[32];
    if (rc == 0) rc = mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);
    if (rc != 0) return -1;
    for (int i = 0; i < 32; i++) {
        snprintf(out + i * 2, 3, "%02x", digest[i]);
    }
    return 0;
}

typedef enum { MANIFEST_ABSENT, MANIFEST_PRESENT, MANIFEST_CORRUPT } manifest_state_t;

static void manifest_path(const char *tools_dir, char *out, size_t out_size) {
    snprintf(out, out_size, "%s/%s", tools_dir, TOOL_MANIFEST_FILENAME);
}

static cJSON *manifest_new_empty(void) {
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) return NULL;
    cJSON_AddNumberToObject(root, "version", TOOL_MANIFEST_VERSION);
    cJSON_AddObjectToObject(root, "tools");
    return root;
}

/* Always returns a usable root (empty when absent or corrupt) so
 * callers can record into it; *state says whether what was loaded is
 * trustworthy. */
static manifest_state_t manifest_load(const char *tools_dir, cJSON **out) {
    char path[512];
    manifest_path(tools_dir, path, sizeof(path));
    *out = manifest_new_empty();
    if (*out == NULL) return MANIFEST_CORRUPT;
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        /* Only a missing manifest means "installed before manifests
         * existed"; one that exists but cannot be opened fails closed
         * like a corrupt one, so tools are not refreshed over. */
        return errno == ENOENT ? MANIFEST_ABSENT : MANIFEST_CORRUPT;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > 64 * 1024) {
        fclose(f);
        return MANIFEST_CORRUPT;
    }
    char *buf = malloc(size + 1);
    if (buf == NULL) {
        fclose(f);
        return MANIFEST_CORRUPT;
    }
    size_t read = fread(buf, 1, size, f);
    fclose(f);
    buf[read] = '\0';
    cJSON *parsed = cJSON_Parse(buf);
    free(buf);
    if (parsed == NULL) return MANIFEST_CORRUPT;
    if (!cJSON_IsObject(parsed)) {
        cJSON_Delete(parsed);
        return MANIFEST_CORRUPT;
    }
    cJSON *tools = cJSON_GetObjectItemCaseSensitive(parsed, "tools");
    if (!cJSON_IsObject(tools)) {
        cJSON_Delete(parsed);
        return MANIFEST_CORRUPT;
    }
    /* A non-string entry would read as "absent" via manifest_get and
     * refresh over a user edit, so a malformed entry fails closed
     * like any other corrupt manifest. */
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, tools) {
        if (!cJSON_IsString(entry)) {
            cJSON_Delete(parsed);
            return MANIFEST_CORRUPT;
        }
    }
    cJSON_Delete(*out);
    *out = parsed;
    return MANIFEST_PRESENT;
}

static const char *manifest_get(const cJSON *root, const char *filename) {
    cJSON *tools = cJSON_GetObjectItemCaseSensitive((cJSON *)root, "tools");
    cJSON *entry = cJSON_IsObject(tools) ? cJSON_GetObjectItemCaseSensitive(tools, filename) : NULL;
    return (entry != NULL && cJSON_IsString(entry)) ? entry->valuestring : NULL;
}

static void manifest_set(cJSON *root, const char *filename, const char *hash) {
    cJSON *tools = cJSON_GetObjectItemCaseSensitive(root, "tools");
    if (!cJSON_IsObject(tools)) {
        tools = cJSON_CreateObject();
        if (tools == NULL) return;
        cJSON_AddItemToObject(root, "tools", tools);
    }
    /* ReplaceItemInObject* returns false for a missing key instead of
     * adding it, so delete first and add fresh. */
    cJSON_DeleteItemFromObjectCaseSensitive(tools, filename);
    cJSON_AddItemToObject(tools, filename, cJSON_CreateString(hash));
}

static void manifest_remove(cJSON *root, const char *filename) {
    cJSON *tools = cJSON_GetObjectItemCaseSensitive(root, "tools");
    if (cJSON_IsObject(tools)) {
        cJSON_DeleteItemFromObjectCaseSensitive(tools, filename);
    }
}

static int manifest_save(const char *tools_dir, const cJSON *root) {
    char path[512], tmp[560];
    manifest_path(tools_dir, path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    char *text = cJSON_PrintUnformatted(root);
    if (text == NULL) return -1;
    size_t len = strlen(text);
    FILE *f = fopen(tmp, "w");
    if (f == NULL) {
        free(text);
        return -1;
    }
    size_t written = fwrite(text, 1, len, f);
    int rc = fclose(f);
    free(text);
    if (rc != 0 || written != len || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static bool is_default_tool_filename(const char *filename) {
    for (int i = 0; DEFAULT_TOOL_NAMES[i] != NULL; i++) {
        char name[256];
        snprintf(name, sizeof(name), "%s.py", DEFAULT_TOOL_NAMES[i]);
        if (strcmp(name, filename) == 0) return true;
    }
    return false;
}

/* Manifest entries for tools that are no longer shipped are retired:
 * the file is removed only when it still matches the hash we
 * installed, so a user edit is kept. */
static void remove_retired_tools(const char *tools_dir, cJSON *manifest, int *dirty) {
    cJSON *tools = cJSON_GetObjectItemCaseSensitive(manifest, "tools");
    if (!cJSON_IsObject(tools)) return;
    char *names[64];
    int count = 0;
    cJSON *entry = NULL;
    cJSON_ArrayForEach(entry, tools) {
        if (entry->string != NULL && count < 64 && !is_default_tool_filename(entry->string)) {
            names[count++] = strdup(entry->string);
        }
    }
    for (int i = 0; i < count; i++) {
        const char *recorded = manifest_get(manifest, names[i]);
        char path[512], hex[65];
        snprintf(path, sizeof(path), "%s/%s", tools_dir, names[i]);
        if (recorded != NULL && sha256_hex_of_file(path, hex) == 0 && strcmp(hex, recorded) == 0) {
            unlink(path);
            manifest_remove(manifest, names[i]);
            *dirty = 1;
        }
        free(names[i]);
    }
}

static int extract_default_tools(const char *tools_dir) {
    int extracted = 0;
    cJSON *manifest = NULL;
    manifest_state_t state = manifest_load(tools_dir, &manifest);
    if (manifest == NULL) return 0;
    if (state == MANIFEST_CORRUPT) {
        ui_printf(UI_ERR, "Warning: Tool manifest is corrupt or unreadable; preserving existing tool files\n");
    }
    int dirty = (state == MANIFEST_ABSENT);

    for (int i = 0; DEFAULT_TOOL_NAMES[i] != NULL; i++) {
        char embedded_name[256], dest_path[512];
        snprintf(embedded_name, sizeof(embedded_name), "%s.py", DEFAULT_TOOL_NAMES[i]);
        snprintf(dest_path, sizeof(dest_path), "%s/%s", tools_dir, embedded_name);
        char *content = read_embedded_file(embedded_name);
        if (content == NULL) {
            ui_printf(UI_ERR, "Warning: Could not read embedded file: %s\n", embedded_name);
            continue;
        }
        char embedded_hash[65];
        if (sha256_hex_of_string(content, embedded_hash) != 0) {
            free(content);
            continue;
        }

        if (!file_exists(dest_path)) {
            if (write_file(dest_path, content) == 0) {
                extracted++;
                if (state != MANIFEST_CORRUPT) {
                    manifest_set(manifest, embedded_name, embedded_hash);
                    dirty = 1;
                }
            } else {
                ui_printf(UI_ERR, "Warning: Could not write tool file: %s\n", dest_path);
            }
            free(content);
            continue;
        }

        /* Existing file: refresh it only when we can prove it is an
         * unmodified install -- either it already is the embedded
         * version, its hash still matches the manifest entry, or it
         * has no manifest entry (extracted before manifests existed,
         * or dropped by a previous run). Only a recorded hash that
         * differs from the file proves a user edit. */
        char installed_hash[65];
        if (state == MANIFEST_CORRUPT || sha256_hex_of_file(dest_path, installed_hash) != 0) {
            free(content);
            continue;
        }
        if (strcmp(installed_hash, embedded_hash) == 0) {
            const char *recorded = manifest_get(manifest, embedded_name);
            if (recorded == NULL || strcmp(recorded, embedded_hash) != 0) {
                manifest_set(manifest, embedded_name, embedded_hash);
                dirty = 1;
            }
            free(content);
            continue;
        }
        const char *recorded = manifest_get(manifest, embedded_name);
        if (recorded == NULL || strcmp(installed_hash, recorded) == 0) {
            if (write_file(dest_path, content) == 0) {
                extracted++;
                manifest_set(manifest, embedded_name, embedded_hash);
                dirty = 1;
            } else {
                ui_printf(UI_ERR, "Warning: Could not write tool file: %s\n", dest_path);
            }
        }
        free(content);
    }

    if (state == MANIFEST_PRESENT) {
        remove_retired_tools(tools_dir, manifest, &dirty);
    }

    if (state != MANIFEST_CORRUPT && dirty) {
        if (manifest_save(tools_dir, manifest) != 0) {
            ui_printf(UI_ERR, "Warning: Could not write tool manifest\n");
        }
    }
    cJSON_Delete(manifest);
    return extracted;
}

int python_init_tool_files(void) {
    if (tool_files_initialized) {
        return 0;
    }

    char *tools_dir = get_tools_dir_path();
    if (tools_dir == NULL) {
        ui_printf(UI_ERR, "Error: Could not determine tools directory path\n");
        return -1;
    }

    if (!file_exists(tools_dir)) {
        if (mkdir_recursive(tools_dir) != 0) {
            ui_printf(UI_ERR, "Error: Could not create tools directory: %s\n", tools_dir);
            free(tools_dir);
            return -1;
        }
    }

    extract_default_tools(tools_dir);

    python_tool_registry.tools_dir = tools_dir;
    tool_files_initialized = 1;

    return 0;
}

static int extract_tool_schema(const char *func_name, PythonToolDef *tool_def) {
    if (!python_interpreter_is_initialized()) {
        return -1;
    }

    // Introspects function signature, docstring, and Match:/Thread-safe: directives
    const char *schema_code =
        "def _scaffold_parse_docstring_args(doc):\n"
        "    \"\"\"Parse Args section from Google-style docstring.\"\"\"\n"
        "    args_desc = {}\n"
        "    if not doc:\n"
        "        return args_desc\n"
        "    lines = doc.split('\\n')\n"
        "    in_args = False\n"
        "    current_param = None\n"
        "    current_desc = []\n"
        "    base_indent = 0\n"
        "    for line in lines:\n"
        "        stripped = line.strip()\n"
        "        if stripped == 'Args:' or stripped == 'Arguments:':\n"
        "            in_args = True\n"
        "            continue\n"
        "        if not in_args:\n"
        "            continue\n"
        "        # Check for end of Args section (Returns:, Raises:, etc.)\n"
        "        if stripped and stripped.endswith(':') and not stripped.startswith('-'):\n"
        "            if stripped in ('Returns:', 'Raises:', 'Yields:', 'Examples:', 'Note:', 'Notes:'):\n"
        "                break\n"
        "        # Calculate indentation\n"
        "        indent = len(line) - len(line.lstrip())\n"
        "        # New parameter line: has colon but doesn't start with dash\n"
        "        if ':' in stripped and not stripped.startswith('-') and not stripped.startswith('*'):\n"
        "            # Save previous parameter\n"
        "            if current_param:\n"
        "                args_desc[current_param] = ' '.join(current_desc)\n"
        "            parts = stripped.split(':', 1)\n"
        "            # Handle type annotations like 'param (type): desc'\n"
        "            param_part = parts[0].strip()\n"
        "            if '(' in param_part:\n"
        "                param_part = param_part.split('(')[0].strip()\n"
        "            current_param = param_part\n"
        "            current_desc = [parts[1].strip()] if len(parts) > 1 and parts[1].strip() else []\n"
        "            base_indent = indent\n"
        "        elif current_param and stripped:\n"
        "            # Continuation line for current parameter\n"
        "            current_desc.append(stripped)\n"
        "    # Save last parameter\n"
        "    if current_param:\n"
        "        args_desc[current_param] = ' '.join(current_desc)\n"
        "    return args_desc\n"
        "\n"
        "def _scaffold_parse_tool_directives(doc):\n"
        "    \"\"\"Parse Match: and Thread-safe: directives from docstring.\"\"\"\n"
        "    result = {'match_arg': None, 'thread_safe': False}\n"
        "    if not doc:\n"
        "        return result\n"
        "    for line in doc.split('\\n'):\n"
        "        stripped = line.strip()\n"
        "        if stripped.startswith('Match:'):\n"
        "            result['match_arg'] = stripped[6:].strip()\n"
        "        elif stripped.startswith('Thread-safe:'):\n"
        "            result['thread_safe'] = stripped[12:].strip().lower() == 'true'\n"
        "    return result\n"
        "\n"
        "def _scaffold_extract_schema(func_name):\n"
        "    import inspect\n"
        "    import json\n"
        "    import sys\n"
        "    func = globals().get(func_name)\n"
        "    if func is None or not callable(func):\n"
        "        return None\n"
        "    try:\n"
        "        sig = inspect.signature(func)\n"
        "        doc = func.__doc__ or ''\n"
        "        # Get module docstring for Match:/Thread-safe: directives\n"
        "        main_module = sys.modules.get('__main__')\n"
        "        module_doc = getattr(main_module, '__doc__', '') or ''\n"
        "        tool_info = _scaffold_parse_tool_directives(module_doc)\n"
        "        # Also check function docstring for directives\n"
        "        if tool_info['match_arg'] is None:\n"
        "            func_info = _scaffold_parse_tool_directives(doc)\n"
        "            tool_info['match_arg'] = func_info['match_arg']\n"
        "            tool_info['thread_safe'] = tool_info['thread_safe'] or func_info['thread_safe']\n"
        "        # Get first line of docstring as description\n"
        "        desc = doc.split('\\n')[0].strip() if doc else func_name\n"
        "        # Parse Args section for parameter descriptions\n"
        "        arg_descriptions = _scaffold_parse_docstring_args(doc)\n"
        "        params = []\n"
        "        for name, param in sig.parameters.items():\n"
        "            p = {'name': name, 'type': 'string', 'required': True}\n"
        "            if param.annotation != inspect.Parameter.empty:\n"
        "                ann = param.annotation\n"
        "                if ann == str: p['type'] = 'string'\n"
        "                elif ann == int: p['type'] = 'number'\n"
        "                elif ann == float: p['type'] = 'number'\n"
        "                elif ann == bool: p['type'] = 'boolean'\n"
        "                elif ann == list: p['type'] = 'array'\n"
        "                elif ann == dict: p['type'] = 'object'\n"
        "            if param.default != inspect.Parameter.empty:\n"
        "                p['required'] = False\n"
        "            # Use parsed docstring description or fall back to param name\n"
        "            p['description'] = arg_descriptions.get(name, name)\n"
        "            # Check for {PARAM}_ITEMS_SCHEMA constant for array item schemas\n"
        "            if p['type'] == 'array':\n"
        "                schema_var = name.upper() + '_ITEMS_SCHEMA'\n"
        "                schema_val = globals().get(schema_var)\n"
        "                if schema_val and isinstance(schema_val, dict):\n"
        "                    p['items_schema'] = json.dumps(schema_val)\n"
        "            params.append(p)\n"
        "        return json.dumps({\n"
        "            'name': func_name,\n"
        "            'description': desc,\n"
        "            'parameters': params,\n"
        "            'match_arg': tool_info['match_arg'],\n"
        "            'thread_safe': tool_info['thread_safe']\n"
        "        })\n"
        "    except Exception as e:\n"
        "        return None\n";

    PyObject *main_module = PyImport_AddModule("__main__");
    if (main_module == NULL) {
        return -1;
    }

    PyObject *globals = PyModule_GetDict(main_module);

    PyObject *result = PyRun_String(schema_code, Py_file_input, globals, globals);
    if (result == NULL) {
        PyErr_Clear();
        return -1;
    }
    Py_DECREF(result);

    char call_code[512];
    snprintf(call_code, sizeof(call_code),
             "_scaffold_schema_result = _scaffold_extract_schema('%s')", func_name);

    result = PyRun_String(call_code, Py_file_input, globals, globals);
    if (result == NULL) {
        PyErr_Clear();
        return -1;
    }
    Py_DECREF(result);

    PyObject *schema_result = PyDict_GetItemString(globals, "_scaffold_schema_result");
    if (schema_result == NULL || schema_result == Py_None) {
        return -1;
    }

    const char *schema_json = PyUnicode_AsUTF8(schema_result);
    if (schema_json == NULL) {
        PyErr_Clear();
        return -1;
    }

    cJSON *schema = cJSON_Parse(schema_json);
    if (schema == NULL) {
        return -1;
    }

    cJSON *name_item = cJSON_GetObjectItem(schema, "name");
    cJSON *desc_item = cJSON_GetObjectItem(schema, "description");
    cJSON *params_item = cJSON_GetObjectItem(schema, "parameters");
    cJSON *match_item = cJSON_GetObjectItem(schema, "match_arg");
    cJSON *thread_safe_item = cJSON_GetObjectItem(schema, "thread_safe");

    if (!cJSON_IsString(name_item) || !cJSON_IsString(desc_item)) {
        cJSON_Delete(schema);
        return -1;
    }

    tool_def->name = strdup(name_item->valuestring);
    if (tool_def->name == NULL) {
        cJSON_Delete(schema);
        return -1;
    }
    tool_def->description = strdup(desc_item->valuestring);
    if (tool_def->description == NULL) {
        free(tool_def->name);
        tool_def->name = NULL;
        cJSON_Delete(schema);
        return -1;
    }

    // Extract the match argument if specified.
    // This is optional metadata - NULL is acceptable (indicates not specified).
    // strdup failure is handled gracefully by leaving NULL.
    tool_def->match_arg = NULL;
    tool_def->thread_safe = cJSON_IsTrue(thread_safe_item) ? 1 : 0;
    if (cJSON_IsString(match_item) && match_item->valuestring != NULL) {
        tool_def->match_arg = strdup(match_item->valuestring);
    }

    if (cJSON_IsArray(params_item)) {
        int param_count = cJSON_GetArraySize(params_item);
        if (param_count > 0) {
            tool_def->parameters = calloc(param_count, sizeof(ToolParameter));
            if (tool_def->parameters == NULL) {
                free(tool_def->name);
                free(tool_def->description);
                cJSON_Delete(schema);
                return -1;
            }

            tool_def->parameter_count = param_count;

            for (int i = 0; i < param_count; i++) {
                cJSON *param = cJSON_GetArrayItem(params_item, i);
                cJSON *p_name = cJSON_GetObjectItem(param, "name");
                cJSON *p_type = cJSON_GetObjectItem(param, "type");
                cJSON *p_desc = cJSON_GetObjectItem(param, "description");
                cJSON *p_req = cJSON_GetObjectItem(param, "required");
                cJSON *p_items = cJSON_GetObjectItem(param, "items_schema");

                if (cJSON_IsString(p_name)) {
                    tool_def->parameters[i].name = strdup(p_name->valuestring);
                }
                if (cJSON_IsString(p_type)) {
                    tool_def->parameters[i].type = strdup(p_type->valuestring);
                }
                if (cJSON_IsString(p_desc)) {
                    tool_def->parameters[i].description = strdup(p_desc->valuestring);
                }
                tool_def->parameters[i].required = cJSON_IsTrue(p_req) ? 1 : 0;
                tool_def->parameters[i].enum_values = NULL;
                tool_def->parameters[i].enum_count = 0;
                tool_def->parameters[i].items_schema = NULL;
                if (cJSON_IsString(p_items) && p_items->valuestring != NULL) {
                    tool_def->parameters[i].items_schema = strdup(p_items->valuestring);
                }
            }
        }
    }

    cJSON_Delete(schema);
    return 0;
}

// Per-call state lives in locals, so concurrent calls on different threads
// never share a result slot. Top-level nulls are dropped so parameter
// defaults apply.
static const char *INVOKE_HELPER_CODE =
    "def _scaffold_invoke(name, args_json):\n"
    "    import json\n"
    "    try:\n"
    "        args = {k: v for k, v in json.loads(args_json or '{}').items() if v is not None}\n"
    "        value = globals()[name](**args)\n"
    "        if isinstance(value, dict):\n"
    "            return json.dumps(value)\n"
    "        if isinstance(value, str):\n"
    "            return json.dumps({'result': value, 'success': True})\n"
    "        if isinstance(value, list):\n"
    "            return json.dumps({'results': value, 'success': True})\n"
    "        return json.dumps({'result': str(value), 'success': True})\n"
    "    except Exception as e:\n"
    "        import traceback\n"
    "        return json.dumps({'error': str(e), 'traceback': traceback.format_exc(), 'success': False})\n";

int python_load_tool_files(void) {
    if (!tool_files_initialized || python_tool_registry.tools_dir == NULL) {
        ui_printf(UI_ERR, "Error: Tool files not initialized\n");
        return -1;
    }

    if (!python_interpreter_is_initialized()) {
        ui_printf(UI_ERR, "Error: Python interpreter not initialized\n");
        return -1;
    }

    // Prevent memory leak on double-init
    if (python_tool_registry.tools != NULL) {
        for (int i = 0; i < python_tool_registry.count; i++) {
            PythonToolDef *tool = &python_tool_registry.tools[i];
            free(tool->name);
            free(tool->description);
            free(tool->file_path);
            free(tool->match_arg);
            if (tool->parameters != NULL) {
                for (int j = 0; j < tool->parameter_count; j++) {
                    free(tool->parameters[j].name);
                    free(tool->parameters[j].type);
                    free(tool->parameters[j].description);
                    free(tool->parameters[j].items_schema);
                }
                free(tool->parameters);
            }
        }
        free(python_tool_registry.tools);
        python_tool_registry.tools = NULL;
        python_tool_registry.count = 0;
    }

    DIR *dir = opendir(python_tool_registry.tools_dir);
    if (dir == NULL) {
        ui_printf(UI_ERR, "Error: Could not open tools directory: %s\n",
                python_tool_registry.tools_dir);
        return -1;
    }

    if (python_tool_registry.tools == NULL) {
        python_tool_registry.tools = calloc(MAX_PYTHON_TOOLS, sizeof(PythonToolDef));
        if (python_tool_registry.tools == NULL) {
            closedir(dir);
            return -1;
        }
    }

    PyGILState_STATE gil = PyGILState_Ensure();
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') continue;

        size_t name_len = strlen(entry->d_name);
        if (name_len < 4 || strcmp(entry->d_name + name_len - 3, ".py") != 0) {
            continue;
        }

        if (python_tool_registry.count >= MAX_PYTHON_TOOLS) {
            ui_printf(UI_ERR, "Warning: Maximum number of Python tools reached\n");
            break;
        }

        char full_path[512];
        snprintf(full_path, sizeof(full_path), "%s/%s",
                 python_tool_registry.tools_dir, entry->d_name);

        FILE *f = fopen(full_path, "r");
        if (f == NULL) {
            ui_printf(UI_ERR, "Warning: Could not read tool file: %s\n", full_path);
            continue;
        }

        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);

        if (size <= 0 || size > 1024 * 1024) {
            fclose(f);
            continue;
        }

        char *content = malloc(size + 1);
        if (content == NULL) {
            fclose(f);
            continue;
        }

        size_t read = fread(content, 1, size, f);
        fclose(f);
        content[read] = '\0';

        PyObject *main_module = PyImport_AddModule("__main__");
        if (main_module == NULL) {
            free(content);
            continue;
        }

        PyObject *globals = PyModule_GetDict(main_module);
        /* Files share __main__; a file without a module docstring must not
         * inherit the previous file's directives. */
        PyDict_SetItemString(globals, "__doc__", Py_None);
        PyObject *result = PyRun_String(content, Py_file_input, globals, globals);
        free(content);

        if (result == NULL) {
            PyErr_Print();
            PyErr_Clear();
            continue;
        }
        Py_DECREF(result);

        char func_name[256];
        strncpy(func_name, entry->d_name, sizeof(func_name) - 1);
        func_name[name_len - 3] = '\0';

        PythonToolDef *tool_def = &python_tool_registry.tools[python_tool_registry.count];
        memset(tool_def, 0, sizeof(PythonToolDef));

        if (extract_tool_schema(func_name, tool_def) == 0) {
            tool_def->file_path = strdup(full_path);
            python_tool_registry.count++;
        }
    }
    PyObject *main_module = PyImport_AddModule("__main__");
    PyObject *helper = main_module != NULL
        ? PyRun_String(INVOKE_HELPER_CODE, Py_file_input,
                       PyModule_GetDict(main_module), PyModule_GetDict(main_module))
        : NULL;
    if (helper == NULL) {
        PyErr_Print();
        PyErr_Clear();
    }
    Py_XDECREF(helper);
    PyGILState_Release(gil);

    closedir(dir);
    return 0;
}

int python_register_tool_schemas(ToolRegistry *registry) {
    if (registry == NULL) {
        return -1;
    }

    if (python_tool_registry.count == 0) {
        return 0;  // No tools to register
    }

    for (int i = 0; i < python_tool_registry.count; i++) {
        PythonToolDef *tool = &python_tool_registry.tools[i];

        if (tool->name == NULL) continue;

        // register_tool deep-copies, but we need our own copy since tool_def owns the originals
        ToolParameter *params = NULL;
        if (tool->parameter_count > 0 && tool->parameters != NULL) {
            params = calloc(tool->parameter_count, sizeof(ToolParameter));
            if (params == NULL) continue;

            for (int j = 0; j < tool->parameter_count; j++) {
                params[j].name = tool->parameters[j].name ? strdup(tool->parameters[j].name) : NULL;
                params[j].type = tool->parameters[j].type ? strdup(tool->parameters[j].type) : NULL;
                params[j].description = tool->parameters[j].description ? strdup(tool->parameters[j].description) : NULL;
                params[j].required = tool->parameters[j].required;
                params[j].enum_values = NULL;
                params[j].enum_count = 0;
                params[j].items_schema = tool->parameters[j].items_schema ? strdup(tool->parameters[j].items_schema) : NULL;
            }
        }

        int result = register_tool(registry, tool->name, tool->description,
                                   params, tool->parameter_count,
                                   execute_python_file_tool_call);

        if (params != NULL) {
            for (int j = 0; j < tool->parameter_count; j++) {
                free(params[j].name);
                free(params[j].type);
                free(params[j].description);
                free(params[j].items_schema);
            }
            free(params);
        }

        if (result != 0) {
            ui_printf(UI_ERR, "Warning: Failed to register Python tool: %s\n", tool->name);
        } else if (tool->thread_safe) {
            tool_set_thread_safe(registry, tool->name, 1);
        }
    }

    return 0;
}

int execute_python_file_tool_call(const ToolCall *tool_call, ToolResult *result) {
    if (tool_call == NULL || result == NULL) {
        return -1;
    }

    result->tool_call_id = strdup(tool_call->id);
    if (result->tool_call_id == NULL) {
        return -1;
    }

    if (!python_interpreter_is_initialized()) {
        result->result = strdup("{\"error\": \"Python interpreter not initialized\", \"success\": false}");
        result->success = 0;
        return 0;
    }

    // Freeform tool support: if the tool has a match_arg and arguments is not
    // JSON (doesn't start with '{'), treat the raw arguments string as the
    // value of the match_arg parameter, bypassing JSON parsing.  This is how
    // Codex models send apply_patch — raw patch text without JSON wrapping.
    const char *match_arg = python_tool_get_match_arg(tool_call->name);
    int freeform = (match_arg != NULL && tool_call->arguments != NULL
                    && tool_call->arguments[0] != '\0'
                    && tool_call->arguments[0] != '{');

    cJSON *args = NULL;
    if (freeform) {
        // Synthesize a JSON object with the match_arg as key
        args = cJSON_CreateObject();
        if (args != NULL) {
            cJSON_AddStringToObject(args, match_arg, tool_call->arguments);
        }
    } else {
        args = cJSON_Parse(tool_call->arguments);
    }

    if (args == NULL) {
        LOG_DEBUG("Failed to parse arguments for %s", tool_call->name);
        LOG_DEBUG("Arguments string: '%s'",
                  tool_call->arguments ? tool_call->arguments : "(NULL)");
        if (!freeform) {
            const char *error_ptr = cJSON_GetErrorPtr();
            LOG_DEBUG("cJSON error near: '%s'",
                      error_ptr ? error_ptr : "(unknown)");
        }

        result->result = strdup("{\"error\": \"Failed to parse arguments\", \"success\": false}");
        result->success = 0;
        return 0;
    }

    char *args_json = cJSON_PrintUnformatted(args);
    cJSON_Delete(args);
    if (args_json == NULL) {
        result->result = strdup("{\"error\": \"Memory allocation failed\", \"success\": false}");
        result->success = 0;
        return 0;
    }

    PyGILState_STATE gil = PyGILState_Ensure();
    PyObject *main_module = PyImport_AddModule("__main__");
    PyObject *invoke = main_module != NULL
        ? PyDict_GetItemString(PyModule_GetDict(main_module), "_scaffold_invoke")
        : NULL;
    if (invoke == NULL) {
        PyGILState_Release(gil);
        free(args_json);
        result->result = strdup("{\"error\": \"Python tool helper not loaded\", \"success\": false}");
        result->success = 0;
        return 0;
    }

    PythonToolRun run;
    python_tool_run_begin(&run);
    PyObject *result_obj = PyObject_CallFunction(invoke, "ss", tool_call->name, args_json);
    python_tool_run_end(&run);
    free(args_json);
    if (result_obj == NULL && PyErr_ExceptionMatches(PyExc_KeyboardInterrupt)
        && interrupt_requested()) {
        PyErr_Clear();
        PyGILState_Release(gil);
        result->result = strdup(TOOL_BATCH_INTERRUPTED_RESULT);
        result->success = 0;
        return 0;
    }
    if (result_obj == NULL) {
        PyErr_Print();
        PyErr_Clear();
        PyGILState_Release(gil);
        result->result = strdup("{\"error\": \"Python execution failed\", \"success\": false}");
        result->success = 0;
        return 0;
    }

    const char *result_str = PyUnicode_AsUTF8(result_obj);
    if (result_str == NULL) {
        PyErr_Clear();
        Py_DECREF(result_obj);
        PyGILState_Release(gil);
        result->result = strdup("{\"error\": \"Failed to get result string\", \"success\": false}");
        result->success = 0;
        return 0;
    }

    result->result = strdup(result_str);
    Py_DECREF(result_obj);
    PyGILState_Release(gil);

    cJSON *result_json = cJSON_Parse(result->result);
    if (result_json != NULL) {
        cJSON *error_item = cJSON_GetObjectItem(result_json, "error");
        if (error_item != NULL && cJSON_IsString(error_item)) {
            // Explicit error field means failure
            result->success = 0;
        } else {
            // Check for exit_code (shell commands return this)
            // Non-zero exit_code means the command failed
            cJSON *exit_code = cJSON_GetObjectItemCaseSensitive(result_json, "exit_code");
            if (exit_code != NULL && cJSON_IsNumber(exit_code) && exit_code->valueint != 0) {
                result->success = 0;
            } else {
                result->success = 1;
            }
        }
        cJSON_Delete(result_json);
    } else {
        result->success = 0;
    }

    return 0;
}

int is_python_file_tool(const char *name) {
    if (name == NULL) return 0;

    for (int i = 0; i < python_tool_registry.count; i++) {
        if (python_tool_registry.tools[i].name != NULL &&
            strcmp(python_tool_registry.tools[i].name, name) == 0) {
            return 1;
        }
    }
    return 0;
}

const char* python_get_tools_dir(void) {
    return python_tool_registry.tools_dir;
}

const char* python_tool_get_match_arg(const char *name) {
    if (name == NULL) return NULL;

    for (int i = 0; i < python_tool_registry.count; i++) {
        if (python_tool_registry.tools[i].name != NULL &&
            strcmp(python_tool_registry.tools[i].name, name) == 0) {
            return python_tool_registry.tools[i].match_arg;
        }
    }
    return NULL;
}

void python_cleanup_tool_files(void) {
    if (python_tool_registry.tools != NULL) {
        for (int i = 0; i < python_tool_registry.count; i++) {
            PythonToolDef *tool = &python_tool_registry.tools[i];
            free(tool->name);
            free(tool->description);
            free(tool->file_path);
            free(tool->match_arg);
            if (tool->parameters != NULL) {
                for (int j = 0; j < tool->parameter_count; j++) {
                    free(tool->parameters[j].name);
                    free(tool->parameters[j].type);
                    free(tool->parameters[j].description);
                    free(tool->parameters[j].items_schema);
                }
                free(tool->parameters);
            }
        }
        free(python_tool_registry.tools);
    }

    free(python_tool_registry.tools_dir);
    memset(&python_tool_registry, 0, sizeof(python_tool_registry));
    tool_files_initialized = 0;
}
