#include "unity/unity.h"
#include "plugin/plugin_protocol.h"
#include <cJSON.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>

void setUp(void) {}
void tearDown(void) {}

/* --- Build tests --- */

static void test_build_initialize(void) {
    char *json = plugin_protocol_build_initialize(1, NULL, NULL);
    TEST_ASSERT_NOT_NULL(json);

    cJSON *root = cJSON_Parse(json);
    TEST_ASSERT_NOT_NULL(root);

    TEST_ASSERT_EQUAL_STRING("2.0", cJSON_GetObjectItem(root, "jsonrpc")->valuestring);
    TEST_ASSERT_EQUAL_STRING("initialize", cJSON_GetObjectItem(root, "method")->valuestring);
    TEST_ASSERT_EQUAL(1, cJSON_GetObjectItem(root, "id")->valueint);

    cJSON *params = cJSON_GetObjectItem(root, "params");
    TEST_ASSERT_NOT_NULL(params);
    TEST_ASSERT_EQUAL(1, cJSON_GetObjectItem(params, "protocol_version")->valueint);
    TEST_ASSERT_NULL(cJSON_GetObjectItem(params, "mode"));
    TEST_ASSERT_NULL(cJSON_GetObjectItem(params, "session_id"));

    cJSON_Delete(root);
    free(json);
}

static void test_parse_error_message(void) {
    char *msg = plugin_protocol_parse_error(
        "{\"jsonrpc\":\"2.0\",\"id\":1,\"error\":{\"code\":-32602,\"message\":\"needs a newer scaffold\"}}");
    TEST_ASSERT_EQUAL_STRING("needs a newer scaffold", msg);
    free(msg);
    TEST_ASSERT_NULL(plugin_protocol_parse_error("{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{\"name\":\"x\"}}"));
    TEST_ASSERT_NULL(plugin_protocol_parse_error("{\"id\":1,\"error\":{\"code\":-32602}}"));
    TEST_ASSERT_NULL(plugin_protocol_parse_error("not json"));
    TEST_ASSERT_NULL(plugin_protocol_parse_error(NULL));
}

static void test_build_initialize_with_mode_and_session(void) {
    char *json = plugin_protocol_build_initialize(1, "repl", "sess-123");
    TEST_ASSERT_NOT_NULL(json);

    cJSON *root = cJSON_Parse(json);
    TEST_ASSERT_NOT_NULL(root);
    cJSON *params = cJSON_GetObjectItem(root, "params");
    TEST_ASSERT_EQUAL_STRING("repl", cJSON_GetObjectItem(params, "mode")->valuestring);
    TEST_ASSERT_EQUAL_STRING("sess-123", cJSON_GetObjectItem(params, "session_id")->valuestring);

    cJSON_Delete(root);
    free(json);
}

static void test_build_hook_event(void) {
    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "message", "hello");

    char *json = plugin_protocol_build_hook_event("post_user_input", params);
    cJSON_Delete(params);
    TEST_ASSERT_NOT_NULL(json);

    cJSON *root = cJSON_Parse(json);
    TEST_ASSERT_NOT_NULL(root);

    TEST_ASSERT_EQUAL_STRING("hook/post_user_input",
                              cJSON_GetObjectItem(root, "method")->valuestring);

    cJSON *p = cJSON_GetObjectItem(root, "params");
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_EQUAL_STRING("hello", cJSON_GetObjectItem(p, "message")->valuestring);

    cJSON_Delete(root);
    free(json);
}

static void test_build_hook_event_null_params(void) {
    char *json = plugin_protocol_build_hook_event("context_enhance", NULL);
    TEST_ASSERT_NOT_NULL(json);

    cJSON *root = cJSON_Parse(json);
    TEST_ASSERT_NOT_NULL(root);

    cJSON *p = cJSON_GetObjectItem(root, "params");
    TEST_ASSERT_NOT_NULL(p);
    TEST_ASSERT_TRUE(cJSON_IsObject(p));

    cJSON_Delete(root);
    free(json);
}

static void test_build_tool_execute(void) {
    char *json = plugin_protocol_build_tool_execute("git_log", "{\"count\":5}");
    TEST_ASSERT_NOT_NULL(json);

    cJSON *root = cJSON_Parse(json);
    TEST_ASSERT_NOT_NULL(root);

    TEST_ASSERT_EQUAL_STRING("tool/execute",
                              cJSON_GetObjectItem(root, "method")->valuestring);

    cJSON *p = cJSON_GetObjectItem(root, "params");
    TEST_ASSERT_EQUAL_STRING("git_log", cJSON_GetObjectItem(p, "name")->valuestring);

    cJSON *args = cJSON_GetObjectItem(p, "arguments");
    TEST_ASSERT_NOT_NULL(args);
    TEST_ASSERT_EQUAL(5, cJSON_GetObjectItem(args, "count")->valueint);

    cJSON_Delete(root);
    free(json);
}

static void test_build_shutdown(void) {
    char *json = plugin_protocol_build_shutdown();
    TEST_ASSERT_NOT_NULL(json);

    cJSON *root = cJSON_Parse(json);
    TEST_ASSERT_NOT_NULL(root);

    TEST_ASSERT_EQUAL_STRING("shutdown", cJSON_GetObjectItem(root, "method")->valuestring);

    cJSON_Delete(root);
    free(json);
}

/* --- Parse tests --- */

static void test_parse_manifest_basic(void) {
    const char *json =
        "{\"jsonrpc\":\"2.0\",\"result\":{"
        "\"name\":\"test-plugin\",\"version\":\"1.2.3\","
        "\"description\":\"A test plugin\","
        "\"hooks\":[\"post_user_input\",\"context_enhance\"],"
        "\"tools\":[],"
        "\"priority\":300"
        "},\"id\":1}";

    PluginManifest m;
    TEST_ASSERT_EQUAL(0, plugin_protocol_parse_manifest(json, &m));

    TEST_ASSERT_EQUAL_STRING("test-plugin", m.name);
    TEST_ASSERT_EQUAL_STRING("1.2.3", m.version);
    TEST_ASSERT_EQUAL_STRING("A test plugin", m.description);
    TEST_ASSERT_EQUAL(300, m.priority);
    TEST_ASSERT_EQUAL(2, m.hook_count);
    TEST_ASSERT_EQUAL_STRING("post_user_input", m.hooks[0]);
    TEST_ASSERT_EQUAL_STRING("context_enhance", m.hooks[1]);
    TEST_ASSERT_EQUAL(0, m.tool_count);

    plugin_manifest_cleanup(&m);
}

static void test_parse_manifest_with_tools(void) {
    const char *json =
        "{\"jsonrpc\":\"2.0\",\"result\":{"
        "\"name\":\"tool-plugin\",\"version\":\"0.1.0\","
        "\"description\":\"\","
        "\"hooks\":[],"
        "\"tools\":["
        "  {\"name\":\"my_tool\",\"description\":\"Does stuff\","
        "   \"parameters\":[{\"name\":\"arg1\",\"type\":\"string\",\"description\":\"First arg\",\"required\":true}]}"
        "],"
        "\"priority\":500"
        "},\"id\":1}";

    PluginManifest m;
    TEST_ASSERT_EQUAL(0, plugin_protocol_parse_manifest(json, &m));

    TEST_ASSERT_EQUAL(1, m.tool_count);
    TEST_ASSERT_EQUAL_STRING("my_tool", m.tools[0].name);
    TEST_ASSERT_EQUAL_STRING("Does stuff", m.tools[0].description);
    TEST_ASSERT_EQUAL(1, m.tools[0].parameter_count);
    TEST_ASSERT_EQUAL_STRING("arg1", m.tools[0].parameters[0].name);
    TEST_ASSERT_EQUAL_STRING("string", m.tools[0].parameters[0].type);
    TEST_ASSERT_EQUAL(1, m.tools[0].parameters[0].required);

    plugin_manifest_cleanup(&m);
}

static void test_parse_manifest_defaults(void) {
    const char *json =
        "{\"jsonrpc\":\"2.0\",\"result\":{"
        "\"name\":\"minimal\""
        "},\"id\":1}";

    PluginManifest m;
    TEST_ASSERT_EQUAL(0, plugin_protocol_parse_manifest(json, &m));

    TEST_ASSERT_EQUAL_STRING("minimal", m.name);
    TEST_ASSERT_EQUAL_STRING("0.0.0", m.version);
    TEST_ASSERT_EQUAL(500, m.priority);
    TEST_ASSERT_EQUAL(0, m.hook_count);
    TEST_ASSERT_EQUAL(0, m.tool_count);

    plugin_manifest_cleanup(&m);
}

static void test_parse_manifest_invalid(void) {
    PluginManifest m;
    TEST_ASSERT_EQUAL(-1, plugin_protocol_parse_manifest("not json", &m));
    TEST_ASSERT_EQUAL(-1, plugin_protocol_parse_manifest("{}", &m));
    TEST_ASSERT_EQUAL(-1, plugin_protocol_parse_manifest(NULL, &m));
}

static void test_protocol_version_is_3(void) {
    TEST_ASSERT_EQUAL_INT(3, PLUGIN_PROTOCOL_VERSION);
}

static void test_media_notify_prefix(void) {
    TEST_ASSERT_EQUAL_STRING("{\"jsonrpc\":\"2.0\",\"method\":\"media/",
                             PLUGIN_MEDIA_NOTIFY_PREFIX);
    const char *line = "{\"jsonrpc\":\"2.0\",\"method\":\"media/open\",\"params\":{\"view\":\"v1\"}}";
    TEST_ASSERT_EQUAL(0, strncmp(line, PLUGIN_MEDIA_NOTIFY_PREFIX,
                                 strlen(PLUGIN_MEDIA_NOTIFY_PREFIX)));
    /* A different key order is not the prefix the router matches. */
    const char *other = "{\"method\":\"media/open\",\"jsonrpc\":\"2.0\",\"params\":{}}";
    TEST_ASSERT_NOT_EQUAL(0, strncmp(other, PLUGIN_MEDIA_NOTIFY_PREFIX,
                                     strlen(PLUGIN_MEDIA_NOTIFY_PREFIX)));
}

/* --- Capabilities --- */

static int parse_caps(const char *caps_json, PluginManifest *m) {
    char buf[2048];
    snprintf(buf, sizeof(buf),
             "{\"result\":{\"name\":\"p\",\"capabilities\":%s}}", caps_json);
    return plugin_protocol_parse_manifest(buf, m);
}

static void test_parse_manifest_capabilities(void) {
    PluginManifest m;
    TEST_ASSERT_EQUAL(0, parse_caps(
        "{\"media\":{\"status\":\"ready\"},\"audio\":{\"status\":\"missing\",\"hint\":\"install foo\"}}",
        &m));
    TEST_ASSERT_EQUAL(2, m.capability_count);
    TEST_ASSERT_EQUAL_STRING("media", m.capabilities[0].name);
    TEST_ASSERT_EQUAL_STRING("ready", m.capabilities[0].status);
    TEST_ASSERT_EQUAL_STRING("", m.capabilities[0].hint);
    TEST_ASSERT_EQUAL_STRING("audio", m.capabilities[1].name);
    TEST_ASSERT_EQUAL_STRING("missing", m.capabilities[1].status);
    TEST_ASSERT_EQUAL_STRING("install foo", m.capabilities[1].hint);

    const PluginCapability *media = plugin_manifest_capability(&m, "media");
    TEST_ASSERT_NOT_NULL(media);
    TEST_ASSERT_EQUAL_STRING("ready", media->status);
    TEST_ASSERT_EQUAL(1, plugin_capability_is_ready(media));
    TEST_ASSERT_NULL(plugin_manifest_capability(&m, "Media"));
    TEST_ASSERT_NULL(plugin_manifest_capability(&m, "nope"));
    TEST_ASSERT_NULL(plugin_manifest_capability(NULL, "media"));

    const PluginCapability *audio = plugin_manifest_capability(&m, "audio");
    TEST_ASSERT_NOT_NULL(audio);
    TEST_ASSERT_EQUAL(0, plugin_capability_is_ready(audio));
    TEST_ASSERT_EQUAL_STRING("install foo", plugin_manifest_unready_hint(&m));

    plugin_manifest_cleanup(&m);
    TEST_ASSERT_NULL(m.capabilities);
    TEST_ASSERT_EQUAL(0, m.capability_count);
}

static void test_parse_manifest_capability_missing_status(void) {
    PluginManifest m;
    TEST_ASSERT_EQUAL(0, parse_caps("{\"media\":{}}", &m));
    TEST_ASSERT_EQUAL(1, m.capability_count);
    TEST_ASSERT_EQUAL_STRING("media", m.capabilities[0].name);
    TEST_ASSERT_EQUAL_STRING("missing", m.capabilities[0].status);
    TEST_ASSERT_EQUAL_STRING("", m.capabilities[0].hint);
    TEST_ASSERT_EQUAL(0, plugin_capability_is_ready(&m.capabilities[0]));
    TEST_ASSERT_NULL(plugin_manifest_unready_hint(&m));
    plugin_manifest_cleanup(&m);
}

static void test_parse_manifest_capability_hint_sanitized(void) {
    PluginManifest m;
    char long_hint[600];
    for (int i = 0; i < 500; i++) long_hint[i] = 'x';
    long_hint[500] = '\0';
    char buf[1024];
    snprintf(buf, sizeof(buf),
             "{\"result\":{\"name\":\"p\",\"capabilities\":{\"media\":{\"status\":\"partial\","
             "\"hint\":\"first\\tline\\u001b[31m %s\\nsecond\"}}}}", long_hint);
    TEST_ASSERT_EQUAL(0, plugin_protocol_parse_manifest(buf, &m));
    TEST_ASSERT_EQUAL(1, m.capability_count);
    const char *hint = m.capabilities[0].hint;
    TEST_ASSERT_NOT_NULL(hint);
    /* The ESC is cut as a cell before controls are removed, so the result is
     * at most 200 bytes. */
    TEST_ASSERT_TRUE(strlen(hint) <= 200);
    TEST_ASSERT_TRUE(strlen(hint) >= 198);
    TEST_ASSERT_EQUAL_STRING_LEN("first line", hint, 10);
    TEST_ASSERT_NULL(strchr(hint, '\n'));
    plugin_manifest_cleanup(&m);
}

static void test_parse_manifest_capability_invalid_entries(void) {
    PluginManifest m;
    TEST_ASSERT_EQUAL(0, parse_caps(
        "{\"weird\":{\"status\":\"maybe\"},\"notobj\":\"ready\","
        "\"\":{\"status\":\"ready\"},\"ok\":{\"status\":\"disabled\"}}", &m));
    TEST_ASSERT_EQUAL(1, m.capability_count);
    TEST_ASSERT_EQUAL_STRING("ok", m.capabilities[0].name);
    TEST_ASSERT_EQUAL_STRING("disabled", m.capabilities[0].status);
    plugin_manifest_cleanup(&m);

    TEST_ASSERT_EQUAL(0, parse_caps("[\"media\"]", &m));
    TEST_ASSERT_EQUAL(0, m.capability_count);
    TEST_ASSERT_NULL(m.capabilities);
    plugin_manifest_cleanup(&m);

    /* A name longer than 32 bytes is ignored. */
    TEST_ASSERT_EQUAL(0, parse_caps(
        "{\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\":{\"status\":\"ready\"}}", &m));
    TEST_ASSERT_EQUAL(0, m.capability_count);
    plugin_manifest_cleanup(&m);
}

static void test_parse_manifest_capability_hint_c0_removed(void) {
    PluginManifest m;
    TEST_ASSERT_EQUAL(0, parse_caps(
        "{\"media\":{\"status\":\"missing\",\"hint\":\"a\\u0001b\\u0007c\\u001b[31md\\te\"}}", &m));
    TEST_ASSERT_EQUAL(1, m.capability_count);
    const char *hint = m.capabilities[0].hint;
    TEST_ASSERT_NOT_NULL(hint);
    /* C0 controls are removed (ESC included), a tab becomes a space; the
     * printable tail of an escape sequence is text like any other. */
    TEST_ASSERT_EQUAL_STRING("abc[31md e", hint);
    for (const char *p = hint; *p != '\0'; p++) {
        TEST_ASSERT_TRUE((unsigned char)*p >= 0x20);
    }
    plugin_manifest_cleanup(&m);
    TEST_ASSERT_NULL(m.capabilities);
    TEST_ASSERT_EQUAL(0, m.capability_count);
}

static void test_parse_manifest_ignores_unknown_fields(void) {
    const char *json =
        "{\"jsonrpc\":\"2.0\",\"result\":{\"name\":\"future\","
        "\"future_field\":{\"a\":1},\"another\":[1,2,3]},\"id\":1}";
    PluginManifest m;
    TEST_ASSERT_EQUAL(0, plugin_protocol_parse_manifest(json, &m));
    TEST_ASSERT_EQUAL_STRING("future", m.name);
    TEST_ASSERT_EQUAL(0, m.capability_count);
    plugin_manifest_cleanup(&m);
}

static void test_parse_manifest_unready_hint_picks_first(void) {
    PluginManifest m;
    TEST_ASSERT_EQUAL(0, parse_caps(
        "{\"a\":{\"status\":\"ready\",\"hint\":\"ignored\"},"
        "\"b\":{\"status\":\"partial\",\"hint\":\"\"},"
        "\"c\":{\"status\":\"missing\",\"hint\":\"first hint\"},"
        "\"d\":{\"status\":\"disabled\",\"hint\":\"second hint\"}}", &m));
    TEST_ASSERT_EQUAL_STRING("first hint", plugin_manifest_unready_hint(&m));
    plugin_manifest_cleanup(&m);

    TEST_ASSERT_EQUAL(0, parse_caps("{\"a\":{\"status\":\"ready\",\"hint\":\"x\"}}", &m));
    TEST_ASSERT_NULL(plugin_manifest_unready_hint(&m));
    plugin_manifest_cleanup(&m);
    TEST_ASSERT_NULL(plugin_manifest_unready_hint(NULL));
}

static void test_parse_hook_response_continue(void) {
    const char *json =
        "{\"jsonrpc\":\"2.0\",\"result\":{"
        "\"action\":\"continue\",\"message\":\"modified\"}"
        ",\"id\":2}";

    HookResponse hr;
    TEST_ASSERT_EQUAL(0, plugin_protocol_parse_hook_response(json, &hr));
    TEST_ASSERT_EQUAL(HOOK_CONTINUE, hr.action);
    TEST_ASSERT_NOT_NULL(hr.data);

    cJSON *msg = cJSON_GetObjectItem(hr.data, "message");
    TEST_ASSERT_EQUAL_STRING("modified", msg->valuestring);

    cJSON_Delete(hr.data);
}

static void test_parse_hook_response_stop(void) {
    const char *json =
        "{\"jsonrpc\":\"2.0\",\"result\":{"
        "\"action\":\"stop\",\"result\":\"{\\\"blocked\\\":true}\"}"
        ",\"id\":3}";

    HookResponse hr;
    TEST_ASSERT_EQUAL(0, plugin_protocol_parse_hook_response(json, &hr));
    TEST_ASSERT_EQUAL(HOOK_STOP, hr.action);

    cJSON_Delete(hr.data);
}

static void test_parse_hook_response_skip(void) {
    const char *json =
        "{\"jsonrpc\":\"2.0\",\"result\":{"
        "\"action\":\"skip\"}"
        ",\"id\":4}";

    HookResponse hr;
    TEST_ASSERT_EQUAL(0, plugin_protocol_parse_hook_response(json, &hr));
    TEST_ASSERT_EQUAL(HOOK_SKIP, hr.action);

    cJSON_Delete(hr.data);
}

static void test_parse_hook_response_error(void) {
    const char *json =
        "{\"jsonrpc\":\"2.0\",\"error\":{\"code\":-1,\"message\":\"fail\"},\"id\":5}";

    HookResponse hr;
    TEST_ASSERT_EQUAL(-1, plugin_protocol_parse_hook_response(json, &hr));
}

static void test_parse_tool_result_success(void) {
    const char *json =
        "{\"jsonrpc\":\"2.0\",\"result\":{"
        "\"success\":true,\"result\":\"commit log output\"}"
        ",\"id\":8}";

    PluginToolResult tr;
    TEST_ASSERT_EQUAL(0, plugin_protocol_parse_tool_result(json, &tr));
    TEST_ASSERT_EQUAL(1, tr.success);
    TEST_ASSERT_EQUAL_STRING("commit log output", tr.result);

    plugin_tool_result_cleanup(&tr);
}

static void test_parse_tool_result_failure(void) {
    const char *json =
        "{\"jsonrpc\":\"2.0\",\"result\":{"
        "\"success\":false,\"result\":\"not found\"}"
        ",\"id\":9}";

    PluginToolResult tr;
    TEST_ASSERT_EQUAL(0, plugin_protocol_parse_tool_result(json, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);
    TEST_ASSERT_EQUAL_STRING("not found", tr.result);

    plugin_tool_result_cleanup(&tr);
}

static void test_parse_tool_result_error(void) {
    const char *json =
        "{\"jsonrpc\":\"2.0\",\"error\":{\"code\":-32601,\"message\":\"Unknown tool\"},\"id\":10}";

    PluginToolResult tr;
    TEST_ASSERT_EQUAL(0, plugin_protocol_parse_tool_result(json, &tr));
    TEST_ASSERT_EQUAL(0, tr.success);
    TEST_ASSERT_EQUAL_STRING("Unknown tool", tr.result);

    plugin_tool_result_cleanup(&tr);
}

static int parse_cmds(const char *cmds_json, PluginManifest *m) {
    char buf[1024];
    snprintf(buf, sizeof(buf), "{\"result\":{\"name\":\"p\",\"commands\":%s}}", cmds_json);
    return plugin_protocol_parse_manifest(buf, m);
}

static void test_parse_manifest_commands_full(void) {
    PluginManifest m;
    TEST_ASSERT_EQUAL(0, parse_cmds("[{\"name\":\"deploy\",\"description\":\"Ship it\",\"turn\":true,\"timeout_ms\":30000}]", &m));
    TEST_ASSERT_EQUAL(1, m.command_count);
    TEST_ASSERT_EQUAL_STRING("deploy", m.commands[0].name);
    TEST_ASSERT_EQUAL_STRING("Ship it", m.commands[0].description);
    TEST_ASSERT_EQUAL(1, m.commands[0].turn);
    TEST_ASSERT_EQUAL(30000, m.commands[0].timeout_ms);
    plugin_manifest_cleanup(&m);
}

static void test_parse_manifest_commands_defaults(void) {
    PluginManifest m;
    TEST_ASSERT_EQUAL(0, parse_cmds("[{\"name\":\"deploy\"}]", &m));
    TEST_ASSERT_EQUAL(1, m.command_count);
    TEST_ASSERT_EQUAL_STRING("", m.commands[0].description);
    TEST_ASSERT_EQUAL(0, m.commands[0].turn);
    TEST_ASSERT_EQUAL(5000, m.commands[0].timeout_ms);
    plugin_manifest_cleanup(&m);
}

static void test_parse_manifest_commands_timeout_clamped(void) {
    PluginManifest m;
    const char *cases[] = {
        "[{\"name\":\"a\",\"turn\":true}]",
        "[{\"name\":\"a\",\"turn\":true,\"timeout_ms\":0}]",
        "[{\"name\":\"a\",\"turn\":true,\"timeout_ms\":-5}]",
        "[{\"name\":\"a\",\"turn\":true,\"timeout_ms\":999999}]",
        "[{\"name\":\"a\",\"turn\":true,\"timeout_ms\":\"abc\"}]",
        "[{\"name\":\"a\",\"turn\":true,\"timeout_ms\":0.5}]",
    };
    int expect[] = {5000, 5000, 5000, 120000, 5000, 5000};
    for (int i = 0; i < 6; i++) {
        TEST_ASSERT_EQUAL(0, parse_cmds(cases[i], &m));
        TEST_ASSERT_EQUAL(1, m.command_count);
        TEST_ASSERT_EQUAL(expect[i], m.commands[0].timeout_ms);
        plugin_manifest_cleanup(&m);
    }
}

static void test_parse_manifest_commands_non_turn_timeout_capped(void) {
    PluginManifest m;
    TEST_ASSERT_EQUAL(0, parse_cmds("[{\"name\":\"a\",\"timeout_ms\":30000},{\"name\":\"b\",\"turn\":false,\"timeout_ms\":2000}]", &m));
    TEST_ASSERT_EQUAL(2, m.command_count);
    TEST_ASSERT_EQUAL(5000, m.commands[0].timeout_ms);
    TEST_ASSERT_EQUAL(2000, m.commands[1].timeout_ms);
    plugin_manifest_cleanup(&m);
}

static void test_parse_manifest_commands_turn_requires_bool(void) {
    PluginManifest m;
    TEST_ASSERT_EQUAL(0, parse_cmds("[{\"name\":\"a\",\"turn\":1}]", &m));
    TEST_ASSERT_EQUAL(0, m.commands[0].turn);
    plugin_manifest_cleanup(&m);
}

static void test_parse_manifest_commands_invalid_name_dropped(void) {
    PluginManifest m;
    char err[1024];
    FILE *capture = tmpfile();
    TEST_ASSERT_NOT_NULL(capture);
    fflush(stderr);
    int saved = dup(STDERR_FILENO);
    dup2(fileno(capture), STDERR_FILENO);
    int rc = parse_cmds("[{\"name\":\"9bad\"},{\"name\":\"bad name\"},{\"name\":\"ok-cmd\"}]", &m);
    fflush(stderr);
    dup2(saved, STDERR_FILENO);
    close(saved);
    rewind(capture);
    err[fread(err, 1, sizeof(err) - 1, capture)] = '\0';
    fclose(capture);
    TEST_ASSERT_EQUAL(0, rc);
    TEST_ASSERT_NOT_NULL(strstr(err, "Warning: plugin 'p': command '9bad' refused (invalid name)"));
    TEST_ASSERT_NOT_NULL(strstr(err, "Warning: plugin 'p': command 'bad name' refused (invalid name)"));
    TEST_ASSERT_EQUAL(1, m.command_count);
    TEST_ASSERT_EQUAL_STRING("ok-cmd", m.commands[0].name);
    plugin_manifest_cleanup(&m);
}

static void test_parse_manifest_no_commands(void) {
    PluginManifest m;
    TEST_ASSERT_EQUAL(0, plugin_protocol_parse_manifest("{\"result\":{\"name\":\"p\"}}", &m));
    TEST_ASSERT_EQUAL(0, m.command_count);
    TEST_ASSERT_NULL(m.commands);
    plugin_manifest_cleanup(&m);
}

static void test_cleanup_frees_commands(void) {
    PluginManifest m;
    TEST_ASSERT_EQUAL(0, parse_cmds("[{\"name\":\"a\",\"description\":\"d\"},{\"name\":\"b\"}]", &m));
    plugin_manifest_cleanup(&m);
    TEST_ASSERT_NULL(m.commands);
    TEST_ASSERT_EQUAL(0, m.command_count);
}

static void parse_cr(const char *json, PluginCommandResult *r, int rc) {
    TEST_ASSERT_EQUAL(rc, plugin_protocol_parse_command_result(json, r));
}

static void test_build_command_execute(void) {
    char *json = plugin_protocol_build_command_execute("deploy", "a b c");
    TEST_ASSERT_NOT_NULL(json);
    cJSON *root = cJSON_Parse(json);
    TEST_ASSERT_NOT_NULL(root);
    TEST_ASSERT_EQUAL_STRING("command/execute", cJSON_GetObjectItem(root, "method")->valuestring);
    cJSON *params = cJSON_GetObjectItem(root, "params");
    TEST_ASSERT_EQUAL_STRING("deploy", cJSON_GetObjectItem(params, "name")->valuestring);
    TEST_ASSERT_EQUAL_STRING("a b c", cJSON_GetObjectItem(params, "args")->valuestring);
    cJSON_Delete(root);
    free(json);
}

static void test_build_command_execute_null_args(void) {
    char *json = plugin_protocol_build_command_execute("deploy", NULL);
    TEST_ASSERT_NOT_NULL(json);
    cJSON *root = cJSON_Parse(json);
    cJSON *args = cJSON_GetObjectItem(cJSON_GetObjectItem(root, "params"), "args");
    TEST_ASSERT_TRUE(cJSON_IsString(args));
    TEST_ASSERT_EQUAL_STRING("", args->valuestring);
    cJSON_Delete(root);
    free(json);
}

static void test_parse_command_result_success(void) {
    PluginCommandResult r;
    parse_cr("{\"result\":{\"output\":\"deployed!\"}}", &r, 0);
    TEST_ASSERT_EQUAL_STRING("deployed!", r.output);
    TEST_ASSERT_NULL(r.error);
    TEST_ASSERT_NULL(r.submit);
    plugin_command_result_cleanup(&r);
}

static void test_parse_command_result_error_wins(void) {
    PluginCommandResult r;
    parse_cr("{\"result\":{\"output\":\"ignored\",\"error\":\"boom\"}}", &r, 0);
    TEST_ASSERT_EQUAL_STRING("boom", r.error);
    TEST_ASSERT_NULL(r.output);
    plugin_command_result_cleanup(&r);
}

static void test_parse_command_result_neither(void) {
    PluginCommandResult r;
    parse_cr("{\"result\":{}}", &r, 0);
    TEST_ASSERT_EQUAL_STRING("plugin returned no output", r.error);
    plugin_command_result_cleanup(&r);
}

static void test_parse_command_result_rpc_error(void) {
    PluginCommandResult r;
    parse_cr("{\"error\":{\"code\":-1,\"message\":\"bad\"}}", &r, 0);
    TEST_ASSERT_EQUAL_STRING("bad", r.error);
    plugin_command_result_cleanup(&r);
    parse_cr("{\"error\":{}}", &r, 0);
    TEST_ASSERT_EQUAL_STRING("Plugin error", r.error);
    plugin_command_result_cleanup(&r);
}

static void test_parse_command_result_malformed(void) {
    PluginCommandResult r;
    parse_cr("not json", &r, -1);
    parse_cr("{\"jsonrpc\":\"2.0\"}", &r, -1);
    parse_cr("{\"result\":\"x\"}", &r, -1);
}

static void test_parse_command_result_empty_output(void) {
    PluginCommandResult r;
    parse_cr("{\"result\":{\"output\":\"\"}}", &r, 0);
    TEST_ASSERT_EQUAL_STRING("", r.output);
    TEST_ASSERT_NULL(r.error);
    plugin_command_result_cleanup(&r);
}

static void test_parse_command_result_submit(void) {
    PluginCommandResult r;
    parse_cr("{\"result\":{\"submit\":\"hello\"}}", &r, 0);
    TEST_ASSERT_EQUAL_STRING("hello", r.submit);
    TEST_ASSERT_NULL(r.output);
    TEST_ASSERT_NULL(r.error);
    plugin_command_result_cleanup(&r);
}

static void test_parse_command_result_output_and_submit(void) {
    PluginCommandResult r;
    parse_cr("{\"result\":{\"output\":\"o\",\"submit\":\"s\"}}", &r, 0);
    TEST_ASSERT_EQUAL_STRING("o", r.output);
    TEST_ASSERT_EQUAL_STRING("s", r.submit);
    plugin_command_result_cleanup(&r);
}

static void test_parse_command_result_error_beats_submit(void) {
    PluginCommandResult r;
    parse_cr("{\"result\":{\"submit\":\"s\",\"error\":\"boom\"}}", &r, 0);
    TEST_ASSERT_EQUAL_STRING("boom", r.error);
    TEST_ASSERT_NULL(r.submit);
    plugin_command_result_cleanup(&r);
}

static void test_parse_command_result_empty_submit(void) {
    PluginCommandResult r;
    parse_cr("{\"result\":{\"submit\":\"\"}}", &r, 0);
    TEST_ASSERT_EQUAL_STRING("plugin returned no output", r.error);
    TEST_ASSERT_NULL(r.submit);
    plugin_command_result_cleanup(&r);
}

static void test_cleanup_command_result(void) {
    PluginCommandResult r;
    parse_cr("{\"result\":{\"output\":\"o\",\"submit\":\"s\"}}", &r, 0);
    plugin_command_result_cleanup(&r);
    TEST_ASSERT_NULL(r.output);
    TEST_ASSERT_NULL(r.submit);
    plugin_command_result_cleanup(NULL);
}

/* --- Plugin-initiated messages --- */

static void assert_notification(const char *json, PluginNotifyKind kind, const char *text) {
    char *got = NULL;
    TEST_ASSERT_EQUAL_INT(kind, plugin_protocol_parse_notification(json, &got));
    if (text) {
        TEST_ASSERT_EQUAL_STRING(text, got);
    } else {
        TEST_ASSERT_NULL(got);
    }
    free(got);
}

static void test_parse_notification_methods(void) {
    assert_notification("{\"jsonrpc\":\"2.0\",\"method\":\"input/submit\",\"params\":{\"text\":\"hi there\"}}",
                        PLUGIN_NOTIFY_INPUT_SUBMIT, "hi there");
    assert_notification("{\"jsonrpc\":\"2.0\",\"method\":\"status/set\",\"params\":{\"text\":\"busy\"}}",
                        PLUGIN_NOTIFY_STATUS_SET, "busy");
    assert_notification("{\"jsonrpc\":\"2.0\",\"method\":\"status/set\",\"params\":{\"text\":\"\"}}",
                        PLUGIN_NOTIFY_STATUS_SET, "");
    assert_notification("{\"jsonrpc\":\"2.0\",\"method\":\"notice\",\"params\":{\"text\":\"done\"}}",
                        PLUGIN_NOTIFY_NOTICE, "done");
}

static void test_parse_notification_rejects(void) {
    /* A reply carries an id; a notification never does. */
    assert_notification("{\"jsonrpc\":\"2.0\",\"id\":3,\"method\":\"notice\",\"params\":{\"text\":\"x\"}}",
                        PLUGIN_NOTIFY_NONE, NULL);
    assert_notification("{\"jsonrpc\":\"2.0\",\"method\":\"other\",\"params\":{\"text\":\"x\"}}",
                        PLUGIN_NOTIFY_NONE, NULL);
    assert_notification("{\"jsonrpc\":\"2.0\",\"method\":\"notice\",\"params\":{\"text\":7}}",
                        PLUGIN_NOTIFY_NONE, NULL);
    assert_notification("{\"jsonrpc\":\"2.0\",\"method\":\"notice\"}", PLUGIN_NOTIFY_NONE, NULL);
    assert_notification("not json", PLUGIN_NOTIFY_NONE, NULL);
    assert_notification(NULL, PLUGIN_NOTIFY_NONE, NULL);
}

static void test_sanitize_text_first_line_without_controls(void) {
    char out[160];
    plugin_protocol_sanitize_text(out, sizeof(out), "a\tb\x01" "c\xc2\x85" "d\nsecond", 32);
    TEST_ASSERT_EQUAL_STRING("a bcd", out);
}

static void test_sanitize_text_caps_columns(void) {
    char out[160];
    plugin_protocol_sanitize_text(out, sizeof(out), "0123456789012345678901234567890123456789", 32);
    TEST_ASSERT_EQUAL_STRING("01234567890123456789012345678901", out);
    /* A wide character is two columns: 16 of them fill 32. */
    char wide[64] = "";
    for (int i = 0; i < 20; i++) strcat(wide, "\xe4\xb8\xad");
    plugin_protocol_sanitize_text(out, sizeof(out), wide, 32);
    TEST_ASSERT_EQUAL_size_t(16 * 3, strlen(out));
}

int main(void) {
    UNITY_BEGIN();

    /* Build tests */
    RUN_TEST(test_build_initialize);
    RUN_TEST(test_build_initialize_with_mode_and_session);
    RUN_TEST(test_build_hook_event);
    RUN_TEST(test_build_hook_event_null_params);
    RUN_TEST(test_build_tool_execute);
    RUN_TEST(test_build_shutdown);
    RUN_TEST(test_build_command_execute);
    RUN_TEST(test_build_command_execute_null_args);

    /* Parse tests */
    RUN_TEST(test_parse_manifest_basic);
    RUN_TEST(test_parse_manifest_with_tools);
    RUN_TEST(test_parse_manifest_defaults);
    RUN_TEST(test_parse_manifest_invalid);
    RUN_TEST(test_protocol_version_is_3);
    RUN_TEST(test_media_notify_prefix);
    RUN_TEST(test_parse_manifest_capabilities);
    RUN_TEST(test_parse_manifest_capability_missing_status);
    RUN_TEST(test_parse_manifest_capability_hint_sanitized);
    RUN_TEST(test_parse_manifest_capability_hint_c0_removed);
    RUN_TEST(test_parse_manifest_capability_invalid_entries);
    RUN_TEST(test_parse_manifest_ignores_unknown_fields);
    RUN_TEST(test_parse_manifest_unready_hint_picks_first);
    RUN_TEST(test_parse_manifest_commands_full);
    RUN_TEST(test_parse_manifest_commands_defaults);
    RUN_TEST(test_parse_manifest_commands_timeout_clamped);
    RUN_TEST(test_parse_manifest_commands_non_turn_timeout_capped);
    RUN_TEST(test_parse_manifest_commands_turn_requires_bool);
    RUN_TEST(test_parse_manifest_commands_invalid_name_dropped);
    RUN_TEST(test_parse_manifest_no_commands);
    RUN_TEST(test_cleanup_frees_commands);
    RUN_TEST(test_parse_command_result_success);
    RUN_TEST(test_parse_command_result_error_wins);
    RUN_TEST(test_parse_command_result_neither);
    RUN_TEST(test_parse_command_result_rpc_error);
    RUN_TEST(test_parse_command_result_malformed);
    RUN_TEST(test_parse_command_result_empty_output);
    RUN_TEST(test_parse_command_result_submit);
    RUN_TEST(test_parse_command_result_output_and_submit);
    RUN_TEST(test_parse_command_result_error_beats_submit);
    RUN_TEST(test_parse_command_result_empty_submit);
    RUN_TEST(test_cleanup_command_result);
    RUN_TEST(test_parse_hook_response_continue);
    RUN_TEST(test_parse_hook_response_stop);
    RUN_TEST(test_parse_hook_response_skip);
    RUN_TEST(test_parse_hook_response_error);
    RUN_TEST(test_parse_tool_result_success);
    RUN_TEST(test_parse_tool_result_failure);
    RUN_TEST(test_parse_tool_result_error);
    RUN_TEST(test_parse_notification_methods);
    RUN_TEST(test_parse_notification_rejects);
    RUN_TEST(test_sanitize_text_first_line_without_controls);
    RUN_TEST(test_sanitize_text_caps_columns);
    RUN_TEST(test_parse_error_message);

    return UNITY_END();
}
