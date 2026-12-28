#ifndef LIB_PLUGIN_PROTOCOL_H
#define LIB_PLUGIN_PROTOCOL_H

#include "../tools/tools_system.h"
#include <cJSON.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PLUGIN_PROTOCOL_VERSION 2

/* Line in a plugin release's notes naming the protocol the plugin needs;
 * written by .github/workflows/plugin-release.yml. */
#define PLUGIN_RELEASE_PROTOCOL_MARKER "Plugin protocol: "

/** Hook action codes returned by plugins */
typedef enum {
    HOOK_CONTINUE = 0,   /**< Continue to next plugin / normal flow */
    HOOK_STOP     = 1,   /**< Stop hook chain, use provided result */
    HOOK_SKIP     = 2    /**< Discard the event (e.g. skip user message) */
} HookAction;

/** Slash command declared in a plugin manifest */
typedef struct {
    char *name;
    char *description;
    int turn;          /**< 1: runs on the executor as an unsaved turn */
    int timeout_ms;    /**< Clamped to 120000 when turn, else 5000 */
} PluginCommand;

/** Plugin manifest parsed from initialize response */
typedef struct {
    char *name;
    char *version;
    char *description;
    char **hooks;
    int hook_count;
    ToolFunction *tools;
    int tool_count;
    PluginCommand *commands;
    int command_count;
    int priority;
} PluginManifest;

/** Kinds of id-less message a plugin may send at any time */
typedef enum {
    PLUGIN_NOTIFY_NONE = 0,     /**< Not one of the messages below */
    PLUGIN_NOTIFY_INPUT_SUBMIT, /**< input/submit */
    PLUGIN_NOTIFY_STATUS_SET,   /**< status/set */
    PLUGIN_NOTIFY_NOTICE        /**< notice */
} PluginNotifyKind;

/** Parsed hook response from a plugin */
typedef struct {
    HookAction action;
    cJSON *data;         /**< Owned by caller; must be freed with cJSON_Delete */
} HookResponse;

/** Parsed tool execution result from a plugin */
typedef struct {
    int success;
    char *result;
} PluginToolResult;

/** Parsed command/execute result: either error alone, or output and/or submit */
typedef struct {
    char *output;
    char *submit;
    char *error;
} PluginCommandResult;

/**
 * Validate a plugin or command name.
 * Must start with a letter, be 1-64 chars, and contain only [a-zA-Z0-9-].
 *
 * @return 0 if valid, -1 if invalid
 */
int plugin_validate_name(const char *name);

/* --- Message builders (return heap-allocated JSON strings, caller frees) --- */

/* mode and session_id are omitted from the params when NULL. */
char *plugin_protocol_build_initialize(int protocol_version, const char *mode,
                                       const char *session_id);
char *plugin_protocol_build_hook_event(const char *hook_name, cJSON *params);
char *plugin_protocol_build_tool_execute(const char *name, const char *arguments);
char *plugin_protocol_build_command_execute(const char *name, const char *args);
char *plugin_protocol_build_shutdown(void);

/* --- Response parsers --- */

int plugin_protocol_parse_manifest(const char *json, PluginManifest *out);
int plugin_protocol_parse_hook_response(const char *json, HookResponse *out);
int plugin_protocol_parse_tool_result(const char *json, PluginToolResult *out);
int plugin_protocol_parse_command_result(const char *json, PluginCommandResult *out);

/* A response's error.message (heap, caller frees); NULL when it has none. */
char *plugin_protocol_parse_error(const char *json);

/* Classifies an id-less message; *text gets its params.text (heap, caller
 * frees). NONE, with *text NULL, for a message with an id, an unknown
 * method or a missing or non-string text. */
PluginNotifyKind plugin_protocol_parse_notification(const char *json, char **text);

/* Writes src's first line into dst cut to max_cells cells, C0/C1 controls
 * removed (TAB becomes a space), invalid UTF-8 replaced by U+FFFD. */
void plugin_protocol_sanitize_text(char *dst, size_t dst_size, const char *src, size_t max_cells);

/* Shows "<plugin_name>: <text>" through ui_notice, text sanitized to at most
 * 512 bytes. Shows nothing when the sanitized text is empty. */
void plugin_protocol_show_notice_text(const char *plugin_name, const char *text);

/* plugin_protocol_show_notice_text() of a reply's result.notice; ignores a
 * reply without a string notice. */
void plugin_protocol_show_notice(const char *plugin_name, const char *json);

/* --- Cleanup --- */

void plugin_manifest_cleanup(PluginManifest *manifest);
void plugin_tool_result_cleanup(PluginToolResult *result);
void plugin_command_result_cleanup(PluginCommandResult *result);

#ifdef __cplusplus
}
#endif

#endif /* LIB_PLUGIN_PROTOCOL_H */
