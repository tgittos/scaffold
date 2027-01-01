#define _GNU_SOURCE /* prctl */
#include "unity/unity.h"
#include "plugin/plugin_manager.h"
#include "plugin/plugin_protocol.h"
#include "plugin/hook_dispatcher.h"
#include "util/app_home.h"
#include "util/config.h"
#include "util/interrupt.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

static char saved_xdg[256];
static char saved_pulse[256];
static int had_xdg, had_pulse;

static void save_var(const char *name, char *buf, size_t n, int *had) {
    const char *v = getenv(name);
    *had = v != NULL;
    snprintf(buf, n, "%s", v ? v : "");
}

static void restore_var(const char *name, const char *buf, int had) {
    if (had) setenv(name, buf, 1);
    else unsetenv(name);
}

void setUp(void) {
    save_var("XDG_RUNTIME_DIR", saved_xdg, sizeof(saved_xdg), &had_xdg);
    save_var("PULSE_SERVER", saved_pulse, sizeof(saved_pulse), &had_pulse);
}

void tearDown(void) {
    restore_var("XDG_RUNTIME_DIR", saved_xdg, had_xdg);
    restore_var("PULSE_SERVER", saved_pulse, had_pulse);
    config_cleanup();
}

static char tmpdir[256];
static char plugins_path[300];
static char plugin_script_path[320];

/* Shell script plugin that handles JSON-RPC protocol.
 * Uses simple string matching to parse requests and respond. */
static const char *PLUGIN_SCRIPT =
    "#!/bin/bash\n"
    "while IFS= read -r line; do\n"
    "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
    "  case \"$line\" in\n"
    "    *'\"method\":\"initialize\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"test-ipc\",\"version\":\"1.0.0\",\"description\":\"Integration test plugin\",\"priority\":500,\"hooks\":[\"post_user_input\",\"pre_tool_execute\",\"post_tool_execute\"],\"tools\":[{\"name\":\"echo\",\"description\":\"Echo tool\",\"parameters\":[{\"name\":\"text\",\"type\":\"string\",\"description\":\"Text to echo\",\"required\":true}]}]}}'\n"
    "      ;;\n"
    "    *'\"method\":\"hook/post_user_input\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"action\":\"continue\",\"message\":\"modified by plugin\"}}'\n"
    "      ;;\n"
    "    *'\"method\":\"hook/pre_tool_execute\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"action\":\"continue\"}}'\n"
    "      ;;\n"
    "    *'\"method\":\"hook/post_tool_execute\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"action\":\"continue\",\"result\":\"transformed result\"}}'\n"
    "      ;;\n"
    "    *'\"method\":\"tool/execute\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"success\":true,\"result\":\"echo: hello world\"}}'\n"
    "      ;;\n"
    "    *'\"method\":\"shutdown\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'\n"
    "      exit 0\n"
    "      ;;\n"
    "  esac\n"
    "done\n";

/* Reports the variables it received in its manifest description. */
static const char *ENV_PLUGIN_SCRIPT =
    "#!/bin/bash\n"
    "while IFS= read -r line; do\n"
    "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
    "  case \"$line\" in\n"
    "    *'\"method\":\"initialize\"'*)\n"
    "      printf '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"test-ipc\",\"version\":\"1.0.0\",\"description\":\"%s|%s|%s|%s\",\"hooks\":[],\"tools\":[]}}\\n' \"$HERDR_ENV\" \"$HERDR_SOCKET_PATH\" \"$HERDR_PANE_ID\" \"$OPENAI_API_KEY\"\n"
    "      ;;\n"
    "    *'\"method\":\"shutdown\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'\n"
    "      exit 0\n"
    "      ;;\n"
    "  esac\n"
    "done\n";

/* Reports the soft "Max processes" limit, then the soft and hard "Max address
 * space" limits, in its manifest description as nproc|as_soft|as_hard. */
static const char *NPROC_PLUGIN_SCRIPT =
    "#!/bin/bash\n"
    "while IFS= read -r line; do\n"
    "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
    "  case \"$line\" in\n"
    "    *'\"method\":\"initialize\"'*)\n"
    "      nproc=$(awk '/Max processes/ {print $3}' /proc/self/limits 2>/dev/null)\n"
    "      [ -n \"$nproc\" ] || nproc=unreadable\n"
    "      as=$(awk '/Max address space/ {print $4 \"|\" $5}' /proc/self/limits 2>/dev/null)\n"
    "      printf '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"test-ipc\",\"version\":\"1.0.0\",\"description\":\"%s|%s\",\"hooks\":[],\"tools\":[]}}\\n' \"$nproc\" \"$as\"\n"
    "      ;;\n"
    "    *'\"method\":\"shutdown\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'\n"
    "      exit 0\n"
    "      ;;\n"
    "  esac\n"
    "done\n";

/* Reports the audio variables it received in its manifest description. */
static const char *AUDIO_PLUGIN_SCRIPT =
    "#!/bin/bash\n"
    "while IFS= read -r line; do\n"
    "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
    "  case \"$line\" in\n"
    "    *'\"method\":\"initialize\"'*)\n"
    "      printf '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"test-ipc\",\"version\":\"1.0.0\",\"description\":\"%s|%s\",\"hooks\":[],\"tools\":[]}}\\n' \"$XDG_RUNTIME_DIR\" \"$PULSE_SERVER\"\n"
    "      ;;\n"
    "    *'\"method\":\"shutdown\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'\n"
    "      exit 0\n"
    "      ;;\n"
    "  esac\n"
    "done\n";

/* Answers post_user_input with a notice chosen by the message it receives. */
static const char *NOTICE_PLUGIN_SCRIPT =
    "#!/bin/bash\n"
    "reply() { echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":'\"$1\"'}'; }\n"
    "while IFS= read -r line; do\n"
    "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
    "  case \"$line\" in\n"
    "    *'\"method\":\"initialize\"'*)\n"
    "      reply '{\"name\":\"test-ipc\",\"version\":\"1.0.0\",\"priority\":500,\"hooks\":[\"post_user_input\",\"turn_end\"],\"tools\":[]}' ;;\n"
    "    *'\"method\":\"hook/turn_end\"'*)\n"
    "      reply '{\"action\":\"continue\",\"notice\":\"turn over\"}' ;;\n"
    "    *'\"message\":\"c1\"'*)\n"
    "      printf '{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{\"notice\":\"a\\\\u009b[31mb\\xffc\"}}\\n' \"$id\" ;;\n"
    "    *'\"message\":\"long\"'*)\n"
    "      reply '{\"notice\":\"x'\"$(printf '\\xc3\\xa9%.0s' {1..600})\"'\"}' ;;\n"
    "    *'\"message\":\"stop\"'*)\n"
    "      reply '{\"action\":\"stop\",\"notice\":\"halted here\"}' ;;\n"
    "    *'\"message\":\"multi\"'*)\n"
    "      reply '{\"action\":\"continue\",\"notice\":\"first \\u001b[31mred\\u0007\\t line\\nsecond line\"}' ;;\n"
    "    *'\"message\":\"empty\"'*)\n"
    "      reply '{\"action\":\"continue\",\"notice\":\"\"}' ;;\n"
    "    *'\"message\":\"number\"'*)\n"
    "      reply '{\"action\":\"continue\",\"notice\":42}' ;;\n"
    "    *'\"method\":\"hook/post_user_input\"'*)\n"
    "      reply '{\"action\":\"continue\",\"message\":\"rewritten\",\"notice\":\"disk is full\"}' ;;\n"
    "    *'\"method\":\"shutdown\"'*)\n"
    "      reply '{\"status\":\"ok\"}'; exit 0 ;;\n"
    "  esac\n"
    "done\n";

static void setup_named_plugin_env(const char *name, const char *script) {
    strcpy(tmpdir, "/tmp/scaffold_plugin_int_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(tmpdir));
    app_home_init(tmpdir);

    int n = snprintf(plugins_path, sizeof(plugins_path), "%s/plugins", tmpdir);
    TEST_ASSERT_TRUE(n > 0 && (size_t)n < sizeof(plugins_path));
    mkdir(plugins_path, 0755);

    n = snprintf(plugin_script_path, sizeof(plugin_script_path), "%s/%s", plugins_path, name);
    TEST_ASSERT_TRUE(n > 0 && (size_t)n < sizeof(plugin_script_path));
    FILE *f = fopen(plugin_script_path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(script, f);
    fclose(f);
    chmod(plugin_script_path, 0755);
}

static void setup_test_env_with(const char *script) {
    setup_named_plugin_env("test-ipc", script);
}

static void setup_test_env(void) {
    setup_test_env_with(PLUGIN_SCRIPT);
}

static void cleanup_test_env(void) {
    char config_path[400];
    snprintf(config_path, sizeof(config_path), "%s/config.json", tmpdir);
    unlink(plugin_script_path);
    unlink(config_path);
    rmdir(plugins_path);
    rmdir(tmpdir);
}

/* Full lifecycle: discover -> start -> handshake -> shutdown */
static void test_full_lifecycle(void) {
    setup_test_env();

    PluginManager mgr;
    plugin_manager_init(&mgr);

    int discovered = plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(1, discovered);
    TEST_ASSERT_EQUAL(1, mgr.count);

    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));
    TEST_ASSERT_EQUAL(1, mgr.plugins[0].initialized);
    TEST_ASSERT_EQUAL_STRING("test-ipc", mgr.plugins[0].manifest.name);
    TEST_ASSERT_EQUAL_STRING("1.0.0", mgr.plugins[0].manifest.version);
    TEST_ASSERT_EQUAL(500, mgr.plugins[0].manifest.priority);
    TEST_ASSERT_EQUAL(3, mgr.plugins[0].manifest.hook_count);
    TEST_ASSERT_EQUAL(1, mgr.plugins[0].manifest.tool_count);
    TEST_ASSERT_EQUAL_STRING("echo", mgr.plugins[0].manifest.tools[0].name);

    plugin_manager_shutdown_all(&mgr);
    TEST_ASSERT_EQUAL(0, mgr.count);

    cleanup_test_env();
}

/* Hook dispatch: post_user_input modifies message */
static void test_hook_post_user_input(void) {
    setup_test_env();

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    plugin_manager_start_all(&mgr, NULL);

    char *msg = strdup("original message");
    HookAction action = hook_dispatch_post_user_input(&mgr, NULL, &msg);
    TEST_ASSERT_EQUAL(HOOK_CONTINUE, action);
    TEST_ASSERT_EQUAL_STRING("modified by plugin", msg);
    free(msg);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

/* Hook dispatch: post_tool_execute transforms result */
static void test_hook_post_tool_execute(void) {
    setup_test_env();

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    plugin_manager_start_all(&mgr, NULL);

    ToolCall call = { .id = "1", .name = "write_file", .arguments = "{}" };
    ToolResult result = {
        .tool_call_id = strdup("1"),
        .result = strdup("original result"),
        .success = 1
    };

    HookAction action = hook_dispatch_post_tool_execute(&mgr, NULL, &call, &result);
    TEST_ASSERT_EQUAL(HOOK_CONTINUE, action);
    TEST_ASSERT_EQUAL_STRING("transformed result", result.result);

    free(result.tool_call_id);
    free(result.result);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

/* Tool execution via plugin IPC */
static void test_tool_execution(void) {
    setup_test_env();

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    plugin_manager_start_all(&mgr, NULL);

    ToolCall call = {
        .id = "call-1",
        .name = "plugin_test-ipc_echo",
        .arguments = "{\"text\":\"hello world\"}"
    };
    ToolResult result = {0};

    int rc = plugin_manager_execute_tool(&mgr, &call, &result);
    TEST_ASSERT_EQUAL(0, rc);
    TEST_ASSERT_EQUAL_STRING("call-1", result.tool_call_id);
    TEST_ASSERT_EQUAL_STRING("echo: hello world", result.result);
    TEST_ASSERT_EQUAL(1, result.success);

    free(result.tool_call_id);
    free(result.result);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

/* Tool registration: plugin tools registered with correct prefix */
static void test_tool_registration(void) {
    setup_test_env();

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);

    ToolRegistry registry = {0};
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, &registry));

    /* Find the registered plugin tool */
    int found = 0;
    for (size_t i = 0; i < registry.functions.count; i++) {
        if (strcmp(registry.functions.data[i].name, "plugin_test-ipc_echo") == 0) {
            found = 1;
            TEST_ASSERT_EQUAL_STRING("Echo tool", registry.functions.data[i].description);
            TEST_ASSERT_EQUAL(0, registry.functions.data[i].thread_safe);
            TEST_ASSERT_EQUAL(1, registry.functions.data[i].parameter_count);
            break;
        }
    }
    TEST_ASSERT_TRUE(found);

    /* Cleanup registered tools */
    for (size_t i = 0; i < registry.functions.count; i++) {
        free(registry.functions.data[i].name);
        free(registry.functions.data[i].description);
        for (int j = 0; j < registry.functions.data[i].parameter_count; j++) {
            free(registry.functions.data[i].parameters[j].name);
            free(registry.functions.data[i].parameters[j].type);
            free(registry.functions.data[i].parameters[j].description);
        }
        free(registry.functions.data[i].parameters);
    }
    free(registry.functions.data);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

/* Multiple sequential hook dispatches on same plugin */
static void test_multiple_hooks_sequentially(void) {
    setup_test_env();

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    plugin_manager_start_all(&mgr, NULL);

    /* First: post_user_input */
    char *msg = strdup("first");
    hook_dispatch_post_user_input(&mgr, NULL, &msg);
    TEST_ASSERT_EQUAL_STRING("modified by plugin", msg);
    free(msg);

    /* Second: pre_tool_execute */
    ToolCall call = { .id = "1", .name = "test", .arguments = "{}" };
    ToolResult result = {0};
    HookAction action = hook_dispatch_pre_tool_execute(&mgr, NULL, &call, &result);
    TEST_ASSERT_EQUAL(HOOK_CONTINUE, action);

    /* Third: post_tool_execute */
    result.tool_call_id = strdup("1");
    result.result = strdup("ok");
    result.success = 1;
    hook_dispatch_post_tool_execute(&mgr, NULL, &call, &result);
    TEST_ASSERT_EQUAL_STRING("transformed result", result.result);
    free(result.tool_call_id);
    free(result.result);

    /* Fourth: another post_user_input to verify plugin is still alive */
    msg = strdup("second");
    hook_dispatch_post_user_input(&mgr, NULL, &msg);
    TEST_ASSERT_EQUAL_STRING("modified by plugin", msg);
    free(msg);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

/* Plugin process alive check after start */
static void test_alive_check(void) {
    setup_test_env();

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    plugin_manager_start_all(&mgr, NULL);

    TEST_ASSERT_TRUE(plugin_check_alive(&mgr.plugins[0]));

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

/* Herdr pane variables reach the plugin; credentials do not */
static void test_plugin_env_passes_herdr_vars_only(void) {
    setup_test_env_with(ENV_PLUGIN_SCRIPT);
    setenv("HERDR_ENV", "1", 1);
    setenv("HERDR_SOCKET_PATH", "/tmp/herdr.sock", 1);
    setenv("HERDR_PANE_ID", "pane-7", 1);
    setenv("OPENAI_API_KEY", "sk-secret", 1);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));
    TEST_ASSERT_EQUAL_STRING("1|/tmp/herdr.sock|pane-7|", mgr.plugins[0].manifest.description);

    plugin_manager_shutdown_all(&mgr);
    unsetenv("HERDR_ENV");
    unsetenv("HERDR_SOCKET_PATH");
    unsetenv("HERDR_PANE_ID");
    unsetenv("OPENAI_API_KEY");
    cleanup_test_env();
}

/* RLIMIT_NPROC is not set (root ignores it on Linux, so the limit itself is
 * what the plugin reports, not whether a fork succeeds), and RLIMIT_AS is
 * 512 MB soft and hard. */
static void test_plugin_has_no_nproc_limit(void) {
    setup_test_env_with(NPROC_PLUGIN_SCRIPT);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(1, mgr.count);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));
    const char *desc = mgr.plugins[0].manifest.description;
    TEST_ASSERT_NOT_NULL(desc);
    const char *as = strchr(desc, '|');
    TEST_ASSERT_NOT_NULL(as);
    TEST_ASSERT_EQUAL_STRING("|536870912|536870912", as);
    char v[64];
    snprintf(v, sizeof(v), "%.*s", (int)(as - desc), desc);
    TEST_ASSERT_TRUE(v[0] != '\0');
    TEST_ASSERT_TRUE(strcmp("unreadable", v) != 0);
    if (strcmp("unlimited", v) != 0) {
        char *end = NULL;
        long n = strtol(v, &end, 10);
        TEST_ASSERT_TRUE(*end == '\0' && end != v);
        TEST_ASSERT_TRUE(n != 10);
    }

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

static void audio_plugin_reports(const char *expected) {
    setup_test_env_with(AUDIO_PLUGIN_SCRIPT);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(1, mgr.count);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));
    TEST_ASSERT_EQUAL_STRING(expected, mgr.plugins[0].manifest.description);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

/* Sound-server variables reach the plugin when set and are empty when unset */
static void test_plugin_env_passes_audio_vars(void) {
    unsetenv("XDG_RUNTIME_DIR");
    unsetenv("PULSE_SERVER");
    audio_plugin_reports("|");

    setenv("XDG_RUNTIME_DIR", "/tmp/xdg-test", 1);
    setenv("PULSE_SERVER", "unix:/tmp/p", 1);
    audio_plugin_reports("/tmp/xdg-test|unix:/tmp/p");
}

/* Reports the terminal variables and SCAFFOLD_HOME it received in its manifest
 * description, '|'-separated. */
static const char *TERM_ENV_PLUGIN_SCRIPT =
    "#!/bin/bash\n"
    "while IFS= read -r line; do\n"
    "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
    "  case \"$line\" in\n"
    "    *'\"method\":\"initialize\"'*)\n"
    "      printf '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"test-ipc\",\"version\":\"1.0.0\",\"description\":\"%s|%s|%s|%s|%s|%s|%s|%s|%s|%s\",\"hooks\":[],\"tools\":[]}}\\n' \"$TERM_PROGRAM\" \"$TERM_PROGRAM_VERSION\" \"$COLORTERM\" \"$KITTY_WINDOW_ID\" \"$LC_TERMINAL\" \"$SSH_CONNECTION\" \"$SSH_TTY\" \"$DISPLAY\" \"$WAYLAND_DISPLAY\" \"$SCAFFOLD_HOME\"\n"
    "      ;;\n"
    "    *'\"method\":\"shutdown\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'\n"
    "      exit 0\n"
    "      ;;\n"
    "  esac\n"
    "done\n";

static const char *TERM_ENV_NAMES[] = {
    "TERM_PROGRAM", "TERM_PROGRAM_VERSION", "COLORTERM", "KITTY_WINDOW_ID", "LC_TERMINAL",
    "SSH_CONNECTION", "SSH_TTY", "DISPLAY", "WAYLAND_DISPLAY"
};
#define TERM_ENV_COUNT ((int)(sizeof(TERM_ENV_NAMES) / sizeof(TERM_ENV_NAMES[0])))

/* Terminal variables reach the plugin when set, and SCAFFOLD_HOME always names
 * the home directory scaffold runs with. */
static void test_plugin_env_passes_terminal_vars(void) {
    char saved[TERM_ENV_COUNT][256];
    int had[TERM_ENV_COUNT];
    for (int i = 0; i < TERM_ENV_COUNT; i++) {
        save_var(TERM_ENV_NAMES[i], saved[i], sizeof(saved[i]), &had[i]);
        unsetenv(TERM_ENV_NAMES[i]);
    }

    setup_test_env_with(TERM_ENV_PLUGIN_SCRIPT);
    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));
    char expected[600];
    snprintf(expected, sizeof(expected), "|||||||||%s", tmpdir);
    TEST_ASSERT_EQUAL_STRING(expected, mgr.plugins[0].manifest.description);
    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();

    for (int i = 0; i < TERM_ENV_COUNT; i++) {
        char value[16];
        snprintf(value, sizeof(value), "v%d", i);
        setenv(TERM_ENV_NAMES[i], value, 1);
    }
    setup_test_env_with(TERM_ENV_PLUGIN_SCRIPT);
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));
    snprintf(expected, sizeof(expected), "v0|v1|v2|v3|v4|v5|v6|v7|v8|%s", tmpdir);
    TEST_ASSERT_EQUAL_STRING(expected, mgr.plugins[0].manifest.description);
    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();

    for (int i = 0; i < TERM_ENV_COUNT; i++) restore_var(TERM_ENV_NAMES[i], saved[i], had[i]);
}

/* Reports soft|hard for RLIMIT_CPU, RLIMIT_AS and RLIMIT_FSIZE in its manifest
 * description. */
static const char *RLIMIT_PLUGIN_SCRIPT =
    "#!/bin/bash\n"
    "while IFS= read -r line; do\n"
    "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
    "  case \"$line\" in\n"
    "    *'\"method\":\"initialize\"'*)\n"
    "      cpu=$(awk '/Max cpu time/ {print $4 \"|\" $5}' /proc/self/limits 2>/dev/null)\n"
    "      as=$(awk '/Max address space/ {print $4 \"|\" $5}' /proc/self/limits 2>/dev/null)\n"
    "      fs=$(awk '/Max file size/ {print $4 \"|\" $5}' /proc/self/limits 2>/dev/null)\n"
    "      printf '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"test-ipc\",\"version\":\"1.0.0\",\"description\":\"%s|%s|%s\",\"hooks\":[],\"tools\":[]}}\\n' \"$cpu\" \"$as\" \"$fs\"\n"
    "      ;;\n"
    "    *'\"method\":\"shutdown\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'\n"
    "      exit 0\n"
    "      ;;\n"
    "  esac\n"
    "done\n";

static const char *RLIMIT_CAPPED =
    "30|30|536870912|536870912|52428800|52428800";
static const char *RLIMIT_UNRESTRICTED =
    "30|unlimited|536870912|unlimited|52428800|unlimited";

static void write_config_json(const char *json) {
    char path[400];
    snprintf(path, sizeof(path), "%s/config.json", tmpdir);
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(json, f);
    fclose(f);
}

static void assert_plugin_rlimits(const char *name, const char *config_json, const char *expected) {
    config_cleanup();
    setup_named_plugin_env(name, RLIMIT_PLUGIN_SCRIPT);
    if (config_json) write_config_json(config_json);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(1, mgr.count);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));
    TEST_ASSERT_EQUAL_STRING(expected, mgr.plugins[0].manifest.description);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

/* Ordinary plugins keep soft = hard limits; "media" is gated by default; a
 * plugin named in plugin_unrestricted is gated only once the key names it. */
static void test_plugin_rlimits_gate(void) {
    assert_plugin_rlimits("ordinary", NULL, RLIMIT_CAPPED);
    assert_plugin_rlimits("media", NULL, RLIMIT_UNRESTRICTED);
    assert_plugin_rlimits("custom", NULL, RLIMIT_CAPPED);
    assert_plugin_rlimits("custom", "{\"plugin_unrestricted\":[\"custom\"]}", RLIMIT_UNRESTRICTED);
    /* Invalid entries are ignored; a valid one beside them still applies. */
    assert_plugin_rlimits("custom",
                          "{\"plugin_unrestricted\":[7,\"\",\"a/b\",\"custom\"]}",
                          RLIMIT_UNRESTRICTED);
    assert_plugin_rlimits("other",
                          "{\"plugin_unrestricted\":[7,\"\",\"a/b\",\"custom\"]}",
                          RLIMIT_CAPPED);
}

/* Raises its own soft RLIMIT_CPU, then reports the soft CPU limit a child it
 * spawns sees: only a gated plugin's raise succeeds, and a child inherits it. */
static const char *RAISE_PLUGIN_SCRIPT =
    "#!/bin/bash\n"
    "while IFS= read -r line; do\n"
    "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
    "  case \"$line\" in\n"
    "    *'\"method\":\"initialize\"'*)\n"
    "      ulimit -S -t unlimited 2>/dev/null || true\n"
    "      child=$(sh -c 'ulimit -t' 2>/dev/null)\n"
    "      printf '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"test-ipc\",\"version\":\"1.0.0\",\"description\":\"%s\",\"hooks\":[],\"tools\":[]}}\\n' \"$child\"\n"
    "      ;;\n"
    "    *'\"method\":\"shutdown\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'\n"
    "      exit 0\n"
    "      ;;\n"
    "  esac\n"
    "done\n";

static void assert_raised_cpu(const char *name, const char *expected) {
    config_cleanup();
    setup_named_plugin_env(name, RAISE_PLUGIN_SCRIPT);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(1, mgr.count);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));
    TEST_ASSERT_EQUAL_STRING(expected, mgr.plugins[0].manifest.description);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

static void test_plugin_gated_can_raise_own_limits(void) {
    assert_raised_cpu("media", "unlimited");
    assert_raised_cpu("ordinary", "30");
}

static void read_text_file(const char *path, char *buf, size_t size) {
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(f);
    size_t n = fread(buf, 1, size - 1, f);
    buf[n] = '\0';
    fclose(f);
}

/* Starting plugins reads an existing config.json for the rlimit gate but
 * never writes one: a run that only starts plugins (an update check) must not
 * leave a generated config file behind, and must not leave it loaded. */
static void test_start_all_does_not_create_config(void) {
    char saved_key[256];
    int had_key;
    save_var("OPENAI_API_KEY", saved_key, sizeof(saved_key), &had_key);
    setenv("OPENAI_API_KEY", "sk-not-written-to-disk", 1);

    config_cleanup();
    setup_named_plugin_env("ordinary", RLIMIT_PLUGIN_SCRIPT);
    char config_path[400];
    snprintf(config_path, sizeof(config_path), "%s/config.json", tmpdir);
    unlink(config_path);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));
    TEST_ASSERT_EQUAL_STRING(RLIMIT_CAPPED, mgr.plugins[0].manifest.description);
    TEST_ASSERT_TRUE(access(config_path, F_OK) != 0);
    TEST_ASSERT_NULL(config_get());

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
    restore_var("OPENAI_API_KEY", saved_key, had_key);
}

/* An existing config.json supplies plugin_unrestricted and is left as it was. */
static void test_start_all_reads_existing_config_without_rewriting(void) {
    const char *json = "{\"plugin_unrestricted\":[\"custom\"]}";
    config_cleanup();
    setup_named_plugin_env("custom", RLIMIT_PLUGIN_SCRIPT);
    write_config_json(json);
    char config_path[400];
    snprintf(config_path, sizeof(config_path), "%s/config.json", tmpdir);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));
    TEST_ASSERT_EQUAL_STRING(RLIMIT_UNRESTRICTED, mgr.plugins[0].manifest.description);
    TEST_ASSERT_NULL(config_get());

    char after[512];
    read_text_file(config_path, after, sizeof(after));
    TEST_ASSERT_EQUAL_STRING(json, after);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

/* A pending interrupt must not cut shutdown short: the plugin finishes its
 * shutdown work (marker file) before the harness closes it. */
static void test_shutdown_not_interruptible(void) {
    char marker[300];
    char script[2048];
    snprintf(marker, sizeof(marker), "/tmp/scaffold_plugin_shutdown_marker_%d", (int)getpid());
    unlink(marker);
    snprintf(script, sizeof(script),
        "#!/bin/bash\n"
        "while IFS= read -r line; do\n"
        "  id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
        "  case \"$line\" in\n"
        "    *'\"method\":\"initialize\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"test-ipc\",\"version\":\"1.0.0\",\"hooks\":[],\"tools\":[]}}' ;;\n"
        "    *'\"method\":\"shutdown\"'*)\n"
        "      trap 'exit 0' TERM; sleep 0.3 & wait $!; touch '%s'\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'; exit 0 ;;\n"
        "  esac\n"
        "done\n", marker);
    setup_test_env_with(script);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));

    interrupt_handler_trigger();
    plugin_manager_shutdown_all(&mgr);
    interrupt_clear();

    TEST_ASSERT_EQUAL(0, access(marker, F_OK));
    unlink(marker);
    cleanup_test_env();
}

static char g_started_path[300];

/* Raises the interrupt once the plugin has started working on the call. */
static void *ctrl_c_when_started(void *arg) {
    (void)arg;
    for (int i = 0; i < 500 && access(g_started_path, F_OK) != 0; i++) usleep(10000);
    interrupt_handler_trigger();
    return NULL;
}

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

/* Ctrl+C during a plugin tool that would run for 60 s returns a cancelled
 * result before the 5 s request timeout and leaves the plugin free for the
 * next request. */
static void test_ctrl_c_cancels_slow_plugin_tool(void) {
    snprintf(g_started_path, sizeof(g_started_path), "/tmp/scaffold_plugin_tool_started_%d", (int)getpid());
    unlink(g_started_path);
    char script[2048];
    snprintf(script, sizeof(script),
        "#!/bin/bash\n"
        "while IFS= read -r line; do\n"
        "  id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
        "  case \"$line\" in\n"
        "    *'\"method\":\"initialize\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"test-ipc\",\"version\":\"1.0.0\",\"hooks\":[],"
        "\"tools\":[{\"name\":\"slow\",\"description\":\"Slow tool\",\"parameters\":[]}]}}' ;;\n"
        "    *'\"method\":\"tool/execute\"'*)\n"
        "      touch '%s'; sleep 60 ;;\n"
        "  esac\n"
        "done\n", g_started_path);
    setup_test_env_with(script);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));

    ToolCall call = {.id = "call-1", .name = "plugin_test-ipc_slow", .arguments = "{}"};
    ToolResult result = {0};
    pthread_t thread;
    TEST_ASSERT_EQUAL(0, pthread_create(&thread, NULL, ctrl_c_when_started, NULL));
    const double start = now_seconds();
    const int rc = plugin_manager_execute_tool(&mgr, &call, &result);
    const double elapsed = now_seconds() - start;
    pthread_join(thread, NULL);
    interrupt_clear();

    const int lock_free = pthread_mutex_trylock(&mgr.plugins[0].ipc_lock) == 0;
    if (lock_free) pthread_mutex_unlock(&mgr.plugins[0].ipc_lock);
    kill(-mgr.plugins[0].pid, SIGKILL);
    plugin_manager_shutdown_all(&mgr);
    unlink(g_started_path);
    cleanup_test_env();

    TEST_ASSERT_EQUAL(-1, rc);
    TEST_ASSERT_TRUE(elapsed < PLUGIN_TIMEOUT_MS / 1000.0);
    TEST_ASSERT_EQUAL_STRING("call-1", result.tool_call_id);
    TEST_ASSERT_NOT_NULL(strstr(result.result, "\"interrupted\""));
    TEST_ASSERT_EQUAL(0, result.success);
    TEST_ASSERT_TRUE(lock_free);
    free(result.tool_call_id);
    free(result.result);
}


static char g_recv_log[300];

/* Logs every line it receives; answers "ping", never answers "hang", and
 * answers "big" with a line over PLUGIN_MAX_RESPONSE_BYTES. */
static void start_recording_plugin(PluginManager *mgr) {
    snprintf(g_recv_log, sizeof(g_recv_log), "/tmp/scaffold_plugin_recv_%d", (int)getpid());
    unlink(g_recv_log);
    char script[2048];
    snprintf(script, sizeof(script),
        "#!/bin/bash\n"
        "while IFS= read -r line; do\n"
        "  printf '%%s\\n' \"$line\" >> '%s'\n"
        "  id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
        "  case \"$line\" in\n"
        "    *'\"method\":\"initialize\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"test-ipc\",\"version\":\"1.0.0\",\"hooks\":[],\"tools\":[]}}' ;;\n"
        "    *'\"method\":\"big\"'*)\n"
        "      head -c 11000000 /dev/zero | tr '\\0' a; echo ;;\n"
        "    *'\"method\":\"ping\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"pong\":true}}' ;;\n"
        "    *'\"method\":\"shutdown\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'; exit 0 ;;\n"
        "  esac\n"
        "done\n", g_recv_log);
    setup_test_env_with(script);
    plugin_manager_init(mgr);
    plugin_manager_discover(mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(mgr, NULL));
}

static char *read_recv_log(void) {
    FILE *f = fopen(g_recv_log, "r");
    TEST_ASSERT_NOT_NULL(f);
    static char buf[16384];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

static void stop_recording_plugin(PluginManager *mgr) {
    plugin_manager_shutdown_all(mgr);
    unlink(g_recv_log);
    cleanup_test_env();
}

static const char *HANG_REQUEST = "{\"jsonrpc\":\"2.0\",\"method\":\"hang\",\"params\":{},\"id\":0}";
static const char *PING_REQUEST = "{\"jsonrpc\":\"2.0\",\"method\":\"ping\",\"params\":{},\"id\":0}";

/* The plugin handles lines in order, so once ping is answered every earlier
 * line is in the log. */
static void ping_ok(PluginManager *mgr) {
    char *response = NULL;
    TEST_ASSERT_EQUAL(0, plugin_send_stamped_request(&mgr->plugins[0], PING_REQUEST, 0, 1, &response));
    TEST_ASSERT_NOT_NULL(strstr(response, "\"pong\":true"));
    free(response);
}

static void assert_cancel_logged(const char *log, int id, const char *reason) {
    char expected[256];
    snprintf(expected, sizeof(expected),
             "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/cancelled\","
             "\"params\":{\"requestId\":%d,\"reason\":\"%s\"}}\n", id, reason);
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(log, expected), log);
}

static void test_interrupted_request_notifies_plugin(void) {
    PluginManager mgr;
    start_recording_plugin(&mgr);
    const int id = mgr.plugins[0].request_id;

    char *response = NULL;
    interrupt_handler_trigger();
    const int rc = plugin_send_stamped_request(&mgr.plugins[0], HANG_REQUEST, 0, 1, &response);
    interrupt_clear();
    TEST_ASSERT_EQUAL(-1, rc);
    TEST_ASSERT_NULL(response);

    ping_ok(&mgr);
    assert_cancel_logged(read_recv_log(), id, "cancelled");
    stop_recording_plugin(&mgr);
}

static void test_timed_out_request_notifies_plugin(void) {
    PluginManager mgr;
    start_recording_plugin(&mgr);
    const int id = mgr.plugins[0].request_id;

    char *response = NULL;
    TEST_ASSERT_EQUAL(-1, plugin_send_stamped_request(&mgr.plugins[0], HANG_REQUEST, 200, 1, &response));
    TEST_ASSERT_NULL(response);

    ping_ok(&mgr);
    assert_cancel_logged(read_recv_log(), id, "timeout");
    stop_recording_plugin(&mgr);
}

/* A line over PLUGIN_MAX_RESPONSE_BYTES is dropped and the reader resyncs at
 * the next newline, so the request gets no answer and times out; the
 * connection stays usable. */
static void test_oversized_response_notifies_plugin(void) {
    PluginManager mgr;
    start_recording_plugin(&mgr);
    const int id = mgr.plugins[0].request_id;

    char *response = NULL;
    TEST_ASSERT_EQUAL(-1, plugin_send_stamped_request(&mgr.plugins[0],
        "{\"jsonrpc\":\"2.0\",\"method\":\"big\",\"params\":{},\"id\":0}", 300, 1, &response));
    TEST_ASSERT_NULL(response);

    ping_ok(&mgr);
    assert_cancel_logged(read_recv_log(), id, "timeout");
    stop_recording_plugin(&mgr);
}

static void test_answered_request_sends_no_notification(void) {
    PluginManager mgr;
    start_recording_plugin(&mgr);

    ping_ok(&mgr);
    ping_ok(&mgr);
    TEST_ASSERT_NULL(strstr(read_recv_log(), "notifications/cancelled"));
    stop_recording_plugin(&mgr);
}

/* A plugin runs in its own process group, so the terminal's Ctrl+C reaches
 * scaffold and not the plugin. */
static void test_plugin_outside_terminal_process_group(void) {
    setup_test_env();

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));
    const pid_t group = getpgid(mgr.plugins[0].pid);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
    TEST_ASSERT_TRUE(group > 0);
    TEST_ASSERT_NOT_EQUAL(getpgrp(), group);
}

/* Shutdown takes the plugin's children with it. The test is the subreaper,
 * so the orphaned child is reparented here and its death can be reaped. */
static void test_shutdown_kills_plugin_children(void) {
    setup_test_env_with(
        "#!/bin/bash\n"
        "sleep 600 &\n"
        "child=$!\n"
        "while IFS= read -r line; do\n"
        "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
        "  case \"$line\" in\n"
        "    *'\"method\":\"initialize\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"test-ipc\",\"version\":\"1.0.0\",\"description\":\"'$child'\",\"hooks\":[],\"tools\":[]}}' ;;\n"
        "    *'\"method\":\"shutdown\"'*)\n"
        "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'; exit 0 ;;\n"
        "  esac\n"
        "done\n");
    TEST_ASSERT_EQUAL(0, prctl(PR_SET_CHILD_SUBREAPER, 1));

    PluginManager mgr;
    plugin_manager_init(&mgr);
    plugin_manager_discover(&mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));
    const pid_t child = (pid_t)atoi(mgr.plugins[0].manifest.description);
    plugin_manager_shutdown_all(&mgr);

    /* Bounded by the 600 s sleep: a surviving child never shows up here. */
    int status = 0;
    pid_t reaped = 0;
    for (int i = 0; i < 500 && reaped == 0; i++) {
        reaped = waitpid(child, &status, WNOHANG);
        if (reaped == 0) usleep(10000);
    }
    if (reaped == 0) {
        kill(child, SIGKILL);
        waitpid(child, NULL, 0);
    }
    prctl(PR_SET_CHILD_SUBREAPER, 0);
    cleanup_test_env();

    TEST_ASSERT_TRUE(child > 0);
    TEST_ASSERT_EQUAL(child, reaped);
    TEST_ASSERT_TRUE(WIFSIGNALED(status));
    TEST_ASSERT_EQUAL(-1, kill(child, 0));
}

static char err_capture_path[64];
static int err_capture_saved = -1;

/* Sends stderr to a temp file until end_err_capture(). No sink is active, so
 * ui_notice writes the text exactly as the caller formatted it. */
static void begin_err_capture(void) {
    strcpy(err_capture_path, "/tmp/scaffold_notice_err_XXXXXX");
    int fd = mkstemp(err_capture_path);
    TEST_ASSERT_TRUE(fd >= 0);
    fflush(stderr);
    err_capture_saved = dup(STDERR_FILENO);
    dup2(fd, STDERR_FILENO);
    close(fd);
}

static char *end_err_capture(void) {
    fflush(stderr);
    dup2(err_capture_saved, STDERR_FILENO);
    close(err_capture_saved);

    char *buf = calloc(1, 4096);
    FILE *f = fopen(err_capture_path, "r");
    TEST_ASSERT_NOT_NULL(f);
    size_t n = fread(buf, 1, 4095, f);
    buf[n] = '\0';
    fclose(f);
    unlink(err_capture_path);
    return buf;
}

/* Dispatches post_user_input with `message` and returns what reached stderr. */
static char *dispatch_capturing_stderr(PluginManager *mgr, const char *message,
                                       HookAction *action, char **out_msg) {
    begin_err_capture();
    char *msg = strdup(message);
    *action = hook_dispatch_post_user_input(mgr, NULL, &msg);
    char *err = end_err_capture();
    if (out_msg) *out_msg = msg;
    else free(msg);
    return err;
}

static void start_notice_plugin(PluginManager *mgr) {
    setup_test_env_with(NOTICE_PLUGIN_SCRIPT);
    plugin_manager_init(mgr);
    plugin_manager_discover(mgr);
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(mgr, NULL));
}

static void test_notice_shown_with_plugin_name(void) {
    PluginManager mgr;
    start_notice_plugin(&mgr);

    HookAction action;
    char *msg = NULL;
    char *err = dispatch_capturing_stderr(&mgr, "hello", &action, &msg);
    TEST_ASSERT_EQUAL(HOOK_CONTINUE, action);
    TEST_ASSERT_EQUAL_STRING("rewritten", msg);
    TEST_ASSERT_EQUAL_STRING("test-ipc: disk is full\n", err);
    free(err);
    free(msg);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

static void test_notice_on_stop_still_stops(void) {
    PluginManager mgr;
    start_notice_plugin(&mgr);

    HookAction action;
    char *err = dispatch_capturing_stderr(&mgr, "stop", &action, NULL);
    TEST_ASSERT_EQUAL(HOOK_STOP, action);
    TEST_ASSERT_EQUAL_STRING("test-ipc: halted here\n", err);
    free(err);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

static void test_notice_first_line_without_control_chars(void) {
    PluginManager mgr;
    start_notice_plugin(&mgr);

    HookAction action;
    char *err = dispatch_capturing_stderr(&mgr, "multi", &action, NULL);
    TEST_ASSERT_EQUAL(HOOK_CONTINUE, action);
    TEST_ASSERT_EQUAL_STRING("test-ipc: first [31mred  line\n", err);
    free(err);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

static void test_notice_drops_c1_and_replaces_invalid_utf8(void) {
    PluginManager mgr;
    start_notice_plugin(&mgr);

    HookAction action;
    char *err = dispatch_capturing_stderr(&mgr, "c1", &action, NULL);
    TEST_ASSERT_EQUAL_STRING("test-ipc: a[31mb\xEF\xBF\xBD" "c\n", err);
    free(err);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

static void test_notice_capped_on_utf8_boundary(void) {
    PluginManager mgr;
    start_notice_plugin(&mgr);

    HookAction action;
    char *err = dispatch_capturing_stderr(&mgr, "long", &action, NULL);
    const char *prefix = "test-ipc: x";
    TEST_ASSERT_EQUAL_INT(0, strncmp(err, prefix, strlen(prefix)));
    /* "x" plus 255 two-byte characters is the most that fits 512 bytes. */
    const char *body = err + strlen("test-ipc: ");
    TEST_ASSERT_EQUAL_INT(511 + 1, (int)strlen(body));
    TEST_ASSERT_EQUAL_CHAR('\n', body[511]);
    for (int i = 1; i < 511; i += 2) {
        TEST_ASSERT_EQUAL_HEX8(0xC3, (unsigned char)body[i]);
        TEST_ASSERT_EQUAL_HEX8(0xA9, (unsigned char)body[i + 1]);
    }
    free(err);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

static void test_notice_on_turn_end(void) {
    PluginManager mgr;
    start_notice_plugin(&mgr);

    begin_err_capture();
    HookAction action = hook_dispatch_turn_end(&mgr, NULL, "completed");
    char *err = end_err_capture();
    TEST_ASSERT_EQUAL(HOOK_CONTINUE, action);
    TEST_ASSERT_EQUAL_STRING("test-ipc: turn over\n", err);
    free(err);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

static void test_empty_and_non_string_notices_ignored(void) {
    PluginManager mgr;
    start_notice_plugin(&mgr);

    HookAction action;
    char *err = dispatch_capturing_stderr(&mgr, "empty", &action, NULL);
    TEST_ASSERT_EQUAL(HOOK_CONTINUE, action);
    TEST_ASSERT_EQUAL_STRING("", err);
    free(err);
    err = dispatch_capturing_stderr(&mgr, "number", &action, NULL);
    TEST_ASSERT_EQUAL(HOOK_CONTINUE, action);
    TEST_ASSERT_EQUAL_STRING("", err);
    free(err);

    plugin_manager_shutdown_all(&mgr);
    cleanup_test_env();
}

/* --- Media notification route --- */

static int g_route_calls;
static int g_route_dropped;
static char g_route_plugin[64];
static char g_route_line[512];

static void reset_route_hook(void) {
    g_route_calls = 0;
    g_route_dropped = 0;
    g_route_plugin[0] = '\0';
    g_route_line[0] = '\0';
}

static void route_hook(const char *plugin_name, const char *line, int dropped) {
    g_route_calls++;
    g_route_dropped = dropped;
    snprintf(g_route_plugin, sizeof(g_route_plugin), "%s", plugin_name ? plugin_name : "");
    snprintf(g_route_line, sizeof(g_route_line), "%s", line ? line : "");
}

/* Both scripts write a media/open notification before answering ping; only the
 * one whose manifest declares capabilities.media has its line routed. */
static const char *MEDIA_SENDER_SCRIPT =
    "#!/bin/bash\n"
    "while IFS= read -r line; do\n"
    "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
    "  case \"$line\" in\n"
    "    *'\"method\":\"initialize\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"mediasender\",\"version\":\"1.0.0\",\"capabilities\":{\"media\":{\"status\":\"ready\"}},\"hooks\":[],\"tools\":[]}}' ;;\n"
    "    *'\"method\":\"ping\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"method\":\"media/open\",\"params\":{\"view\":\"v1\"}}'\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"pong\":true}}' ;;\n"
    "    *'\"method\":\"shutdown\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'; exit 0 ;;\n"
    "  esac\n"
    "done\n";

static const char *MEDIA_PLAIN_SCRIPT =
    "#!/bin/bash\n"
    "while IFS= read -r line; do\n"
    "  id=$(printf '%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
    "  case \"$line\" in\n"
    "    *'\"method\":\"initialize\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"name\":\"plain\",\"version\":\"1.0.0\",\"hooks\":[],\"tools\":[]}}' ;;\n"
    "    *'\"method\":\"ping\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"method\":\"media/open\",\"params\":{\"view\":\"v9\"}}'\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"pong\":true}}' ;;\n"
    "    *'\"method\":\"shutdown\"'*)\n"
    "      echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":{\"status\":\"ok\"}}'; exit 0 ;;\n"
    "  esac\n"
    "done\n";

static void test_media_route_gated_by_capability(void) {
    const char *PING = "{\"jsonrpc\":\"2.0\",\"method\":\"ping\",\"params\":{},\"id\":0}";
    config_cleanup();
    setup_named_plugin_env("mediasender", MEDIA_SENDER_SCRIPT);
    char plain_path[400];
    snprintf(plain_path, sizeof(plain_path), "%s/plain", plugins_path);
    FILE *f = fopen(plain_path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(MEDIA_PLAIN_SCRIPT, f);
    fclose(f);
    chmod(plain_path, 0755);

    PluginManager mgr;
    plugin_manager_init(&mgr);
    TEST_ASSERT_EQUAL(2, plugin_manager_discover(&mgr));
    plugin_manager_set_media_route(route_hook);
    reset_route_hook();
    TEST_ASSERT_EQUAL(0, plugin_manager_start_all(&mgr, NULL));

    int sender = -1, plain = -1;
    for (int i = 0; i < mgr.count; i++) {
        const char *name = mgr.plugins[i].manifest.name;
        if (name != NULL && strcmp(name, "mediasender") == 0) sender = i;
        if (name != NULL && strcmp(name, "plain") == 0) plain = i;
    }
    TEST_ASSERT_TRUE(sender >= 0);
    TEST_ASSERT_TRUE(plain >= 0);
    TEST_ASSERT_EQUAL(1, plugin_manager_media_capable(&mgr, "mediasender"));
    TEST_ASSERT_EQUAL(0, plugin_manager_media_capable(&mgr, "plain"));

    char *response = NULL;
    TEST_ASSERT_EQUAL(0, plugin_send_stamped_request(&mgr.plugins[plain], PING, 0, 0, &response));
    TEST_ASSERT_NOT_NULL(response);
    TEST_ASSERT_NOT_NULL(strstr(response, "\"pong\":true"));
    free(response);
    response = NULL;
    TEST_ASSERT_EQUAL_MESSAGE(0, g_route_calls, "a plugin without capabilities.media reached the route");

    TEST_ASSERT_EQUAL(0, plugin_send_stamped_request(&mgr.plugins[sender], PING, 0, 0, &response));
    TEST_ASSERT_NOT_NULL(response);
    TEST_ASSERT_NOT_NULL(strstr(response, "\"pong\":true"));
    free(response);
    TEST_ASSERT_EQUAL(1, g_route_calls);
    TEST_ASSERT_EQUAL(0, g_route_dropped);
    TEST_ASSERT_EQUAL_STRING("mediasender", g_route_plugin);
    TEST_ASSERT_EQUAL(0, strncmp(g_route_line, PLUGIN_MEDIA_NOTIFY_PREFIX,
                                 strlen(PLUGIN_MEDIA_NOTIFY_PREFIX)));
    TEST_ASSERT_NOT_NULL(strstr(g_route_line, "\"view\":\"v1\""));

    plugin_manager_set_media_route(NULL);
    plugin_manager_shutdown_all(&mgr);
    unlink(plain_path);
    cleanup_test_env();
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_full_lifecycle);
    RUN_TEST(test_hook_post_user_input);
    RUN_TEST(test_hook_post_tool_execute);
    RUN_TEST(test_tool_execution);
    RUN_TEST(test_tool_registration);
    RUN_TEST(test_multiple_hooks_sequentially);
    RUN_TEST(test_alive_check);
    RUN_TEST(test_plugin_env_passes_herdr_vars_only);
    RUN_TEST(test_plugin_has_no_nproc_limit);
    RUN_TEST(test_plugin_env_passes_audio_vars);
    RUN_TEST(test_plugin_env_passes_terminal_vars);
    RUN_TEST(test_plugin_rlimits_gate);
    RUN_TEST(test_plugin_gated_can_raise_own_limits);
    RUN_TEST(test_start_all_does_not_create_config);
    RUN_TEST(test_start_all_reads_existing_config_without_rewriting);
    RUN_TEST(test_shutdown_not_interruptible);
    RUN_TEST(test_ctrl_c_cancels_slow_plugin_tool);
    RUN_TEST(test_interrupted_request_notifies_plugin);
    RUN_TEST(test_timed_out_request_notifies_plugin);
    RUN_TEST(test_oversized_response_notifies_plugin);
    RUN_TEST(test_answered_request_sends_no_notification);
    RUN_TEST(test_plugin_outside_terminal_process_group);
    RUN_TEST(test_shutdown_kills_plugin_children);
    RUN_TEST(test_notice_shown_with_plugin_name);
    RUN_TEST(test_notice_on_stop_still_stops);
    RUN_TEST(test_notice_first_line_without_control_chars);
    RUN_TEST(test_empty_and_non_string_notices_ignored);
    RUN_TEST(test_notice_drops_c1_and_replaces_invalid_utf8);
    RUN_TEST(test_notice_capped_on_utf8_boundary);
    RUN_TEST(test_notice_on_turn_end);
    RUN_TEST(test_media_route_gated_by_capability);

    return UNITY_END();
}
