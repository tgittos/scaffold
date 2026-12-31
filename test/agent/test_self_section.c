#include "unity/unity.h"
#include "agent/session_configurator.h"
#include "agent/session.h"
#include "util/config.h"
#include "plugin/plugin_manager.h"
#include "util/app_home.h"
#include <ftw.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static char tmpdir[256];
static PluginManager g_mgr;
static PluginManager g_fake;
static AgentSession g_session;
static int g_session_live;

/* %s slot: the manifest's commands array. */
static const char *SCRIPT_TEMPLATE =
    "#!/bin/bash\n"
    "trap 'exit 0' TERM\n"
    "reply() { echo '{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":'\"$1\"'}'; }\n"
    "while IFS= read -r line; do\n"
    "  id=$(printf '%%s' \"$line\" | sed -n 's/.*\"id\":\\([0-9]*\\).*/\\1/p')\n"
    "  case \"$line\" in\n"
    "    *'\"method\":\"initialize\"'*)\n"
    "      reply '{\"name\":\"speak\",\"version\":\"1.2.0\",\"description\":\"Reads replies aloud\","
    "\"hooks\":[],\"tools\":[{\"name\":\"say\",\"description\":\"Say text\",\"parameters\":[]}],"
    "\"commands\":%s}'\n"
    "      ;;\n"
    "    *'\"method\":\"shutdown\"'*)\n"
    "      reply '{\"status\":\"ok\"}'\n"
    "      exit 0\n"
    "      ;;\n"
    "  esac\n"
    "done\n";

static void start_plugin(const char *commands_json) {
    char path[512];
    snprintf(path, sizeof(path), "%s/plugins", tmpdir);
    TEST_ASSERT_EQUAL_INT(0, mkdir(path, 0755));
    snprintf(path, sizeof(path), "%s/plugins/speak", tmpdir);
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f, SCRIPT_TEMPLATE, commands_json);
    fclose(f);
    chmod(path, 0755);

    TEST_ASSERT_EQUAL_INT(1, plugin_manager_discover(&g_mgr));
    TEST_ASSERT_EQUAL_INT(0, plugin_manager_start_all(&g_mgr, NULL));
    TEST_ASSERT_EQUAL_INT(1, g_mgr.plugins[0].initialized);
}

static int remove_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb; (void)flag; (void)ftw;
    return remove(path);
}

void setUp(void) {
    signal(SIGPIPE, SIG_IGN);
    strcpy(tmpdir, "/tmp/scaffold_self_section_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(tmpdir));
    app_home_init(tmpdir);
    plugin_manager_init(&g_mgr);
}

void tearDown(void) {
    if (g_session_live) {
        session_cleanup(&g_session);
        g_session_live = 0;
    }
    unsetenv("API_URL");
    unsetenv("MODEL");
    for (int i = 0; i < g_fake.count; i++) plugin_manifest_cleanup(&g_fake.plugins[i].manifest);
    memset(&g_fake, 0, sizeof(g_fake));
    plugin_manager_shutdown_all(&g_mgr);
    nftw(tmpdir, remove_entry, 8, FTW_DEPTH | FTW_PHYS);
    app_home_cleanup();
}

/* A started plugin with no process: manifest only. NULL description is allowed. */
static PluginManifest *add_fake(const char *name, const char *description,
                                const char *const *commands, int command_count) {
    PluginProcess *p = &g_fake.plugins[g_fake.count++];
    p->initialized = 1;
    p->manifest.name = strdup(name);
    p->manifest.version = strdup("0.1.0");
    p->manifest.description = description ? strdup(description) : NULL;
    p->manifest.commands = calloc((size_t)command_count + 1, sizeof(PluginCommand));
    for (int i = 0; i < command_count; i++) {
        p->manifest.commands[i].name = strdup(commands[2 * i]);
        p->manifest.commands[i].description = strdup(commands[2 * i + 1]);
    }
    p->manifest.command_count = command_count;
    return &p->manifest;
}

static const char *SPEAK_COMMANDS =
    "[{\"name\":\"speak\",\"description\":\"Toggle reading replies aloud\"}]";

static void add_capability(PluginManifest *m, const char *name, const char *status,
                           const char *hint) {
    m->capabilities = realloc(m->capabilities,
                              (size_t)(m->capability_count + 1) * sizeof(*m->capabilities));
    TEST_ASSERT_NOT_NULL(m->capabilities);
    PluginCapability *cap = &m->capabilities[m->capability_count++];
    cap->name = strdup(name);
    cap->status = strdup(status);
    cap->hint = strdup(hint ? hint : "");
}

/* The hint of the first capability that is not ready is appended to the
 * plugin's line; the capability name itself is never printed. */
void test_capability_hint_appended_to_plugin_line(void) {
    const char *cmds[] = {"web", "Open a web view"};
    PluginManifest *m = add_fake("media", "Media views", cmds, 1);
    add_capability(m, "media", "missing", "Install tgk to use /web.");
    char *s = session_configurator_self_section(&g_fake, 1);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_NOT_NULL(strstr(s,
        "- media 0.1.0: Media views. \xe2\x80\x94 Install tgk to use /web. "
        "Commands: /web (Open a web view).\n"));
    free(s);
}

void test_ready_capability_hint_is_omitted(void) {
    PluginManifest *m = add_fake("media", "Media views", NULL, 0);
    add_capability(m, "media", "ready", "Not needed when ready.");
    char *s = session_configurator_self_section(&g_fake, 0);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_NOT_NULL(strstr(s, "- media 0.1.0: Media views.\n"));
    TEST_ASSERT_NULL(strstr(s, "Not needed when ready."));
    TEST_ASSERT_NULL(strstr(s, "\xe2\x80\x94"));
    free(s);
}

void test_first_unready_capability_hint_wins(void) {
    PluginManifest *m = add_fake("cap", "Two capabilities", NULL, 0);
    add_capability(m, "first", "partial", "First hint.");
    add_capability(m, "second", "missing", "Second hint.");
    char *s = session_configurator_self_section(&g_fake, 0);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_NOT_NULL(strstr(s, " \xe2\x80\x94 First hint."));
    TEST_ASSERT_NULL(strstr(s, "Second hint."));
    free(s);
}

void test_capability_hint_is_one_line_and_capped(void) {
    char long_hint[400];
    memset(long_hint, 'h', 300);
    long_hint[300] = '\0';
    char hint[512];
    snprintf(hint, sizeof(hint), "Install\n# Heading\t%s", long_hint);
    PluginManifest *m = add_fake("cap", "D", NULL, 0);
    add_capability(m, "media", "missing", hint);
    char *s = session_configurator_self_section(&g_fake, 0);
    TEST_ASSERT_NOT_NULL(s);
    const char *h = strstr(s, "\xe2\x80\x94 ");
    TEST_ASSERT_NOT_NULL(h);
    h += 4;
    const char *end = strchr(h, '\n');
    TEST_ASSERT_NOT_NULL(end);
    TEST_ASSERT_EQUAL_INT(200, (int)(end - h));
    /* Whitespace runs collapse to one space: the hint stays on one line. */
    TEST_ASSERT_NOT_NULL(strstr(s, "\xe2\x80\x94 Install # Heading "));
    free(s);
}

void test_repl_lists_builtins_with_descriptions(void) {
    char *s = session_configurator_self_section(&g_mgr, 1);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_NOT_NULL(strstr(s, "- REPL commands: /help (Show available commands), "));
    TEST_ASSERT_NOT_NULL(strstr(s, "/mode (Switch behavioral mode)"));
    TEST_ASSERT_NOT_NULL(strstr(s, "/plugins (Show loaded plugins)"));
    free(s);
}

void test_no_plugins_lists_no_plugin_lines(void) {
    char *s = session_configurator_self_section(&g_mgr, 1);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_NULL(strstr(s, "Loaded plugins"));
    free(s);
    TEST_ASSERT_NULL(session_configurator_self_section(&g_mgr, 0));
}

void test_repl_lists_plugin_with_command_and_tool(void) {
    start_plugin(SPEAK_COMMANDS);
    char *s = session_configurator_self_section(&g_mgr, 1);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_NOT_NULL(strstr(s, "Loaded plugins"));
    TEST_ASSERT_NOT_NULL(strstr(s, "/zip/docs/plugins.md"));
    TEST_ASSERT_NOT_NULL(strstr(s,
        "- speak 1.2.0: Reads replies aloud. Commands: /speak (Toggle reading replies aloud). "
        "Tools: plugin_speak_say.\n"));
    free(s);
}

void test_plugin_command_shadowed_by_builtin_is_not_listed(void) {
    start_plugin("[{\"name\":\"help\",\"description\":\"Plugin help\"},"
                 "{\"name\":\"speak\",\"description\":\"Toggle\"}]");
    char *s = session_configurator_self_section(&g_mgr, 1);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_NULL(strstr(s, "Plugin help"));
    TEST_ASSERT_NOT_NULL(strstr(s, "Commands: /speak (Toggle)."));
    free(s);
}

void test_non_repl_lists_plugin_tools_without_commands(void) {
    start_plugin(SPEAK_COMMANDS);
    char *s = session_configurator_self_section(&g_mgr, 0);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_NULL(strstr(s, "REPL commands"));
    TEST_ASSERT_NULL(strstr(s, "/speak"));
    TEST_ASSERT_NOT_NULL(strstr(s, "- speak 1.2.0: Reads replies aloud. Tools: plugin_speak_say.\n"));
    free(s);
}

void test_plugin_text_is_one_line_valid_utf8_and_capped(void) {
    char big[400];
    memset(big, 'a', 300);
    big[300] = '\0';
    const char *cmds[] = {"say", big};
    add_fake("evil", "Evil\n# Heading\r\x01\x1b[31m red \xff\xc0\xafok\tend", cmds, 1);
    char *s = session_configurator_self_section(&g_fake, 1);
    TEST_ASSERT_NOT_NULL(s);
    TEST_ASSERT_NULL(strstr(s, "\n# Heading"));
    TEST_ASSERT_NULL(strstr(s, "\x1b"));
    TEST_ASSERT_NULL(strstr(s, "\xff"));
    TEST_ASSERT_NOT_NULL(strstr(s, "- evil 0.1.0: Evil # Heading [31m red ok end."));
    char capped[220];
    memset(capped, 'a', 200);
    strcpy(capped + 200, ")");
    const char *say = strstr(s, "/say (");
    TEST_ASSERT_NOT_NULL(say);
    TEST_ASSERT_EQUAL_INT(0, strncmp(say + 6, capped, 201));
    free(s);
}

void test_cap_never_splits_a_character(void) {
    char desc[400] = "a";
    for (int i = 0; i < 100; i++) strcat(desc, "\xc3\xa9");
    add_fake("acc", desc, NULL, 0);
    char *s = session_configurator_self_section(&g_fake, 0);
    TEST_ASSERT_NOT_NULL(s);
    const char *d = strstr(s, ": a") + 2;
    const char *end = strchr(d, '\n');
    TEST_ASSERT_EQUAL_INT(200, (int)(end - d));
    TEST_ASSERT_EQUAL_CHAR('.', end[-1]);
    free(s);
}

void test_plugin_without_description(void) {
    const char *cmds[] = {"hush", "Stop talking"};
    add_fake("quiet", NULL, cmds, 1);
    char *s = session_configurator_self_section(&g_fake, 1);
    TEST_ASSERT_NOT_NULL(strstr(s, "- quiet 0.1.0: Commands: /hush (Stop talking).\n"));
    free(s);
}

void test_command_with_empty_description(void) {
    const char *cmds[] = {"hush", ""};
    add_fake("quiet", "Quiet", cmds, 1);
    char *s = session_configurator_self_section(&g_fake, 1);
    TEST_ASSERT_NOT_NULL(strstr(s, "- quiet 0.1.0: Quiet. Commands: /hush.\n"));
    free(s);
}

void test_command_declared_by_two_plugins_lists_first(void) {
    const char *a[] = {"deploy", "From A"};
    const char *b[] = {"deploy", "From B"};
    add_fake("voice-a", "A", a, 1);
    add_fake("voice-b", "B", b, 1);
    char *s = session_configurator_self_section(&g_fake, 1);
    TEST_ASSERT_NOT_NULL(strstr(s, "- voice-a 0.1.0: A. Commands: /deploy (From A).\n"));
    TEST_ASSERT_NOT_NULL(strstr(s, "- voice-b 0.1.0: B.\n"));
    TEST_ASSERT_NULL(strstr(s, "From B"));
    free(s);
}

void test_alias_lists_only_its_target(void) {
    char *s = session_configurator_self_section(&g_fake, 1);
    TEST_ASSERT_NOT_NULL(strstr(s, ", /new (alias for /clear), "));
    TEST_ASSERT_NULL(strstr(s, "Start a new session (alias"));
    free(s);
}

static void load_session(int repl, const char *override) {
    start_plugin(SPEAK_COMMANDS);
    plugin_manager_shutdown_all(&g_mgr);
    setenv("API_URL", "http://127.0.0.1:1/v1/chat/completions", 1);
    setenv("MODEL", "test-model", 1);
    memset(&g_session, 0, sizeof(g_session));
    g_session.slash_commands_enabled = repl;
    g_session.system_prompt_override = override;
    TEST_ASSERT_EQUAL_INT(0, session_init(&g_session));
    g_session_live = 1;
    TEST_ASSERT_EQUAL_INT(0, session_load_config(&g_session));
}

void test_session_prompt_lists_started_plugin_in_repl(void) {
    load_session(1, NULL);
    const char *p = g_session.session_data.config.system_prompt;
    TEST_ASSERT_NOT_NULL(strstr(p, "- REPL commands: /help (Show available commands)"));
    TEST_ASSERT_NOT_NULL(strstr(p, "- speak 1.2.0: Reads replies aloud. Commands: /speak (Toggle reading replies aloud). "
                                   "Tools: plugin_speak_say.\n"));
}

void test_session_prompt_without_repl_lists_tools_only(void) {
    load_session(0, NULL);
    const char *p = g_session.session_data.config.system_prompt;
    TEST_ASSERT_NULL(strstr(p, "- REPL commands: /help"));
    TEST_ASSERT_NOT_NULL(strstr(p, "- speak 1.2.0: Reads replies aloud. Tools: plugin_speak_say.\n"));
}

void test_prompt_override_gets_no_section(void) {
    load_session(1, "custom prompt");
    TEST_ASSERT_EQUAL_STRING("custom prompt", g_session.session_data.config.system_prompt);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_repl_lists_builtins_with_descriptions);
    RUN_TEST(test_no_plugins_lists_no_plugin_lines);
    RUN_TEST(test_repl_lists_plugin_with_command_and_tool);
    RUN_TEST(test_plugin_command_shadowed_by_builtin_is_not_listed);
    RUN_TEST(test_non_repl_lists_plugin_tools_without_commands);
    RUN_TEST(test_plugin_text_is_one_line_valid_utf8_and_capped);
    RUN_TEST(test_cap_never_splits_a_character);
    RUN_TEST(test_plugin_without_description);
    RUN_TEST(test_command_with_empty_description);
    RUN_TEST(test_command_declared_by_two_plugins_lists_first);
    RUN_TEST(test_alias_lists_only_its_target);
    RUN_TEST(test_capability_hint_appended_to_plugin_line);
    RUN_TEST(test_ready_capability_hint_is_omitted);
    RUN_TEST(test_first_unready_capability_hint_wins);
    RUN_TEST(test_capability_hint_is_one_line_and_capped);
    RUN_TEST(test_session_prompt_lists_started_plugin_in_repl);
    RUN_TEST(test_session_prompt_without_repl_lists_tools_only);
    RUN_TEST(test_prompt_override_gets_no_section);
    return UNITY_END();
}
