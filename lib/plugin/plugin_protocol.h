#ifndef LIB_PLUGIN_PROTOCOL_H
#define LIB_PLUGIN_PROTOCOL_H

#include "../tools/tools_system.h"
#include <cJSON.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PLUGIN_PROTOCOL_VERSION 3

/* A plugin's media/... notification line starts with exactly this prefix: the
 * router in plugin_manager.c matches it before parsing JSON, so the key order
 * (jsonrpc, method, params) is part of the protocol (docs/plugins.md). */
#define PLUGIN_MEDIA_NOTIFY_PREFIX "{\"jsonrpc\":\"2.0\",\"method\":\"media/"

#define PLUGIN_CAPABILITY_NAME_MAX 32
#define PLUGIN_CAPABILITY_HINT_MAX 200
#define PLUGIN_MAX_CAPABILITIES 8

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

/** One entry of the manifest's capabilities object. status is one of
 * "ready", "partial", "missing" or "disabled"; hint is a one-line string
 * (never NULL, possibly empty). */
typedef struct {
    char *name;
    char *status;
    char *hint;
} PluginCapability;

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
    PluginCapability *capabilities;
    int capability_count;
    int priority;
} PluginManifest;

/** Hook receiving an id-less media/... notification from a plugin that declares
 * the media capability, owned by the caller only during the call. `dropped` is
 * nonzero when `line` is only the captured prefix of a line the reader dropped
 * for exceeding its ceiling: it is cut short and does not parse. */
typedef void (*PluginMediaRouteFn)(const char *plugin_name, const char *line, int dropped);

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

/* The manifest's capability named `name` (case-sensitive), or NULL. */
const PluginCapability *plugin_manifest_capability(const PluginManifest *manifest, const char *name);

/* Nonzero when the capability's status is "ready". */
int plugin_capability_is_ready(const PluginCapability *capability);

/* Hint of the first capability whose status is not "ready" and whose hint is
 * non-empty; NULL when there is none. */
const char *plugin_manifest_unready_hint(const PluginManifest *manifest);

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
