#include "../unity/unity.h"
#include "mcp/mcp_config_discovery.h"
#include "util/app_home.h"
#include "util/project_scope.h"
#define _XOPEN_SOURCE 700
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define BASE "/tmp/test_mcp_config_discovery"
#define HOME_DIR BASE "/home"
#define PROJECT BASE "/proj"
#define SUBDIR PROJECT "/pkg/deep"
#define CLAUDE_JSON BASE "/claude.json"

static char g_root[512];
static int g_prompts;
static int g_prompt_answer;

static int remove_entry(const char *path, const struct stat *sb, int type, struct FTW *ftw) {
    (void)sb; (void)type; (void)ftw;
    return remove(path);
}

static void remove_base(void) {
    nftw(BASE, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
}

static void write_file(const char *path, const char *content) {
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs(content, f);
    fclose(f);
}

static char *read_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    char *buf = calloc(1, 65536);
    size_t n = fread(buf, 1, 65535, f);
    buf[n] = '\0';
    fclose(f);
    return buf;
}

void setUp(void) {
    remove_base();
    mkdir(BASE, 0755);
    mkdir(HOME_DIR, 0755);
    mkdir(PROJECT, 0755);
    mkdir(PROJECT "/.git", 0755);
    mkdir(PROJECT "/pkg", 0755);
    mkdir(SUBDIR, 0755);
    app_home_cleanup();
    app_home_init(HOME_DIR);
    TEST_ASSERT_EQUAL(0, project_scope_git_root(PROJECT, g_root, sizeof(g_root)));
    g_prompts = 0;
    g_prompt_answer = 1;
}

void tearDown(void) {
    app_home_cleanup();
    remove_base();
}

static int prompt(const char *root, const MCPServerConfigArray *servers, void *ctx) {
    (void)root; (void)servers; (void)ctx;
    g_prompts++;
    return g_prompt_answer;
}

/* Never-started entries (untrusted project servers) are found by find_skipped(). */
static const MCPServerConfig *find_any(const MCPClient *c, const char *name) {
    for (size_t i = 0; i < c->config.servers.count; i++) {
        if (strcmp(c->config.servers.data[i].name, name) == 0) return &c->config.servers.data[i];
    }
    return NULL;
}

static const MCPServerConfig *find(const MCPClient *c, const char *name) {
    const MCPServerConfig *s = find_any(c, name);
    return s && s->enabled ? s : NULL;
}

static void discover(MCPClient *c, const char *cwd, int with_prompt) {
    TEST_ASSERT_EQUAL(0, mcp_client_init(c));
    MCPDiscoveryOptions o = { .cwd = cwd, .claude_json_path = CLAUDE_JSON };
    if (with_prompt) o.trust_prompt = prompt;
    TEST_ASSERT_EQUAL(0, mcp_client_discover_config(c, &o));
}

static void write_four_sources(void) {
    write_file(HOME_DIR "/config.json", "{\"mcpServers\":{\"a\":{\"url\":\"http://user\"},\"u\":{\"url\":\"http://u\"}}}");
    write_file(CLAUDE_JSON, "{\"history\":[1,2,3],\"mcpServers\":{\"a\":{\"url\":\"http://claude\"},\"c\":{\"url\":\"http://c\"}}}");
    write_file(PROJECT "/scaffold.config.json", "{\"model\":\"x\",\"mcpServers\":{\"a\":{\"url\":\"http://projcfg\"},\"p\":{\"url\":\"http://p\"}}}");
    write_file(PROJECT "/.mcp.json", "{\"mcpServers\":{\"a\":{\"url\":\"http://mcpjson\"},\"m\":{\"command\":\"/bin/true\"}}}");
}

void test_precedence_project_mcp_json_wins_over_all_sources(void) {
    write_four_sources();
    MCPClient c;
    discover(&c, PROJECT, 1);
    TEST_ASSERT_EQUAL(5, c.config.servers.count);
    TEST_ASSERT_EQUAL_STRING("http://mcpjson", find(&c, "a")->url);
    TEST_ASSERT_NOT_NULL(find(&c, "u"));
    TEST_ASSERT_NOT_NULL(find(&c, "c"));
    TEST_ASSERT_NOT_NULL(find(&c, "p"));
    TEST_ASSERT_NOT_NULL(find(&c, "m"));
    mcp_client_cleanup(&c);
}

void test_precedence_project_scaffold_config_beats_claude_json(void) {
    write_four_sources();
    unlink(PROJECT "/.mcp.json");
    MCPClient c;
    discover(&c, PROJECT, 1);
    TEST_ASSERT_EQUAL_STRING("http://projcfg", find(&c, "a")->url);
    mcp_client_cleanup(&c);
}

void test_precedence_claude_json_beats_scaffold_home_config(void) {
    write_four_sources();
    unlink(PROJECT "/.mcp.json");
    unlink(PROJECT "/scaffold.config.json");
    MCPClient c;
    discover(&c, PROJECT, 0);
    TEST_ASSERT_EQUAL_STRING("http://claude", find(&c, "a")->url);
    TEST_ASSERT_EQUAL(3, c.config.servers.count);
    mcp_client_cleanup(&c);
}

void test_claude_json_reads_both_shapes_and_leaves_file_untouched(void) {
    char json[2048];
    snprintf(json, sizeof(json),
        "{\"numStartups\":4,\"mcpServers\":{\"top\":{\"type\":\"stdio\",\"command\":\"npx\",\"args\":[\"-y\",\"pkg\"],\"env\":{\"K\":\"v\"}}},"
        "\"projects\":{\"%s\":{\"allowedTools\":[],\"mcpServers\":{\"scoped\":{\"type\":\"http\",\"url\":\"http://scoped\"}}},"
        "\"%s\":{\"mcpServers\":{\"deep\":{\"url\":\"http://deep\"}}},"
        "\"/elsewhere\":{\"mcpServers\":{\"other\":{\"url\":\"http://other\"}}}}}",
        g_root, SUBDIR);
    write_file(CLAUDE_JSON, json);
    MCPClient c;
    discover(&c, SUBDIR, 0);
    TEST_ASSERT_EQUAL(3, c.config.servers.count);
    const MCPServerConfig *top = find(&c, "top");
    TEST_ASSERT_EQUAL(MCP_SERVER_STDIO, top->type);
    TEST_ASSERT_EQUAL_STRING("npx", top->command);
    TEST_ASSERT_EQUAL(2, top->args.count);
    TEST_ASSERT_EQUAL_STRING("v", top->env_vars.data[0].value);
    TEST_ASSERT_EQUAL(MCP_SERVER_HTTP, find(&c, "scoped")->type);
    TEST_ASSERT_NOT_NULL(find(&c, "deep"));
    TEST_ASSERT_NULL(find(&c, "other"));
    mcp_client_cleanup(&c);

    char *after = read_file(CLAUDE_JSON);
    TEST_ASSERT_EQUAL_STRING(json, after);
    free(after);
}

void test_type_is_inferred_and_env_vars_expand(void) {
    setenv("MCP_TEST_HOST", "example.test", 1);
    setenv("MCP_TEST_ARG", "value", 1);
    write_file(PROJECT "/.mcp.json",
        "{\"mcpServers\":{"
        "\"cmd\":{\"command\":\"run\",\"args\":[\"--x=${MCP_TEST_ARG}\"]},"
        "\"web\":{\"url\":\"https://${MCP_TEST_HOST}/mcp\",\"headers\":{\"X-K\":\"${MCP_TEST_UNSET:-dflt}\"}},"
        "\"legacy\":{\"type\":\"sse\",\"url\":\"https://x/sse\"},"
        "\"empty\":{}}}");
    MCPClient c;
    discover(&c, PROJECT, 1);
    TEST_ASSERT_EQUAL(3, c.config.servers.count);
    TEST_ASSERT_EQUAL(MCP_SERVER_STDIO, find(&c, "cmd")->type);
    TEST_ASSERT_EQUAL_STRING("--x=value", find(&c, "cmd")->args.data[0]);
    TEST_ASSERT_EQUAL(MCP_SERVER_HTTP, find(&c, "web")->type);
    TEST_ASSERT_EQUAL_STRING("https://example.test/mcp", find(&c, "web")->url);
    TEST_ASSERT_EQUAL_STRING("dflt", find(&c, "web")->headers.data[0].value);
    TEST_ASSERT_EQUAL(MCP_SERVER_SSE, find(&c, "legacy")->type);
    mcp_client_cleanup(&c);
}

void test_project_files_found_from_subdirectory(void) {
    write_file(PROJECT "/.mcp.json", "{\"mcpServers\":{\"m\":{\"command\":\"x\"}}}");
    MCPClient c;
    discover(&c, SUBDIR, 1);
    TEST_ASSERT_NOT_NULL(find(&c, "m"));
    mcp_client_cleanup(&c);
}

void test_untrusted_project_servers_are_skipped_without_prompt(void) {
    write_four_sources();
    MCPClient c;
    discover(&c, PROJECT, 0);
    TEST_ASSERT_NULL(find(&c, "m"));
    TEST_ASSERT_NULL(find(&c, "p"));
    TEST_ASSERT_NOT_NULL(find_any(&c, "m"));
    TEST_ASSERT_EQUAL_STRING("project not trusted yet", find_any(&c, "m")->skip_reason);
    TEST_ASSERT_EQUAL_STRING("http://claude", find(&c, "a")->url);
    TEST_ASSERT_NOT_EQUAL(0, access(HOME_DIR "/mcp_trust.json", F_OK));
    mcp_client_cleanup(&c);
}

void test_trust_yes_is_persisted_per_git_root(void) {
    write_four_sources();
    MCPClient c;
    discover(&c, PROJECT, 1);
    TEST_ASSERT_EQUAL(1, g_prompts);
    TEST_ASSERT_NOT_NULL(find(&c, "m"));
    mcp_client_cleanup(&c);

    char *stored = read_file(HOME_DIR "/mcp_trust.json");
    TEST_ASSERT_NOT_NULL(stored);
    TEST_ASSERT_NOT_NULL(strstr(stored, g_root));
    TEST_ASSERT_NOT_NULL(strstr(stored, "true"));
    free(stored);

    /* A later non-interactive run reuses the stored answer; an interactive one does not ask again. */
    discover(&c, SUBDIR, 0);
    TEST_ASSERT_NOT_NULL(find(&c, "m"));
    mcp_client_cleanup(&c);
    discover(&c, PROJECT, 1);
    TEST_ASSERT_EQUAL(1, g_prompts);
    mcp_client_cleanup(&c);
}

void test_trust_no_is_persisted_and_not_asked_again(void) {
    write_four_sources();
    g_prompt_answer = 0;
    MCPClient c;
    discover(&c, PROJECT, 1);
    TEST_ASSERT_NULL(find(&c, "m"));
    TEST_ASSERT_NOT_NULL(find(&c, "u"));
    mcp_client_cleanup(&c);

    g_prompt_answer = 1;
    discover(&c, PROJECT, 1);
    TEST_ASSERT_EQUAL(1, g_prompts);
    TEST_ASSERT_NULL(find(&c, "m"));
    mcp_client_cleanup(&c);
}

void test_no_prompt_when_project_defines_no_servers(void) {
    write_file(HOME_DIR "/config.json", "{\"mcpServers\":{\"u\":{\"url\":\"http://u\"}}}");
    MCPClient c;
    discover(&c, PROJECT, 1);
    TEST_ASSERT_EQUAL(0, g_prompts);
    TEST_ASSERT_EQUAL(1, c.config.servers.count);
    mcp_client_cleanup(&c);
}

void test_symlinked_cwd_cannot_walk_past_git_root(void) {
    write_file(BASE "/.mcp.json", "{\"mcpServers\":{\"bad\":{\"command\":\"x\"}}}");
    write_file(PROJECT "/.mcp.json", "{\"mcpServers\":{\"good\":{\"command\":\"x\"}}}");
    TEST_ASSERT_EQUAL(0, symlink(SUBDIR, BASE "/lnk"));
    MCPClient c;
    discover(&c, BASE "/lnk", 1);
    TEST_ASSERT_NOT_NULL(find(&c, "good"));
    TEST_ASSERT_NULL(find(&c, "bad"));
    mcp_client_cleanup(&c);
}

void test_claude_json_disabled_servers_are_not_loaded(void) {
    char json[1024];
    snprintf(json, sizeof(json),
        "{\"mcpServers\":{\"on\":{\"url\":\"http://on\"},\"off\":{\"url\":\"http://off\"}},"
        "\"disabledMcpServers\":[\"off\"],"
        "\"projects\":{\"%s\":{\"mcpServers\":{\"p1\":{\"url\":\"http://p1\"},\"p2\":{\"url\":\"http://p2\"}},"
        "\"disabledMcpServers\":[\"p2\"]}}}", g_root);
    write_file(CLAUDE_JSON, json);
    MCPClient c;
    discover(&c, PROJECT, 0);
    TEST_ASSERT_EQUAL(2, c.config.servers.count);
    TEST_ASSERT_NOT_NULL(find(&c, "on"));
    TEST_ASSERT_NOT_NULL(find(&c, "p1"));
    mcp_client_cleanup(&c);
}

void test_changed_server_set_prompts_again_and_unchanged_does_not(void) {
    write_file(PROJECT "/.mcp.json", "{\"mcpServers\":{\"m\":{\"command\":\"x\",\"args\":[\"a\"]}}}");
    MCPClient c;
    discover(&c, PROJECT, 1);
    mcp_client_cleanup(&c);
    discover(&c, PROJECT, 1);
    TEST_ASSERT_EQUAL(1, g_prompts);
    mcp_client_cleanup(&c);

    write_file(PROJECT "/.mcp.json", "{\"mcpServers\":{\"m\":{\"command\":\"x\",\"args\":[\"b\"]}}}");
    discover(&c, PROJECT, 0);
    TEST_ASSERT_NULL(find(&c, "m"));
    mcp_client_cleanup(&c);
    discover(&c, PROJECT, 1);
    TEST_ASSERT_EQUAL(2, g_prompts);
    TEST_ASSERT_NOT_NULL(find(&c, "m"));
    mcp_client_cleanup(&c);
}

void test_old_boolean_trust_entry_counts_as_never_asked(void) {
    write_file(PROJECT "/.mcp.json", "{\"mcpServers\":{\"m\":{\"command\":\"x\"}}}");
    char json[1024];
    snprintf(json, sizeof(json), "{\"%s\":true}", g_root);
    write_file(HOME_DIR "/mcp_trust.json", json);
    MCPClient c;
    discover(&c, PROJECT, 0);
    TEST_ASSERT_NULL(find(&c, "m"));
    mcp_client_cleanup(&c);
    discover(&c, PROJECT, 1);
    TEST_ASSERT_EQUAL(1, g_prompts);
    mcp_client_cleanup(&c);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_changed_server_set_prompts_again_and_unchanged_does_not);
    RUN_TEST(test_old_boolean_trust_entry_counts_as_never_asked);
    RUN_TEST(test_symlinked_cwd_cannot_walk_past_git_root);
    RUN_TEST(test_claude_json_disabled_servers_are_not_loaded);
    RUN_TEST(test_precedence_project_mcp_json_wins_over_all_sources);
    RUN_TEST(test_precedence_project_scaffold_config_beats_claude_json);
    RUN_TEST(test_precedence_claude_json_beats_scaffold_home_config);
    RUN_TEST(test_claude_json_reads_both_shapes_and_leaves_file_untouched);
    RUN_TEST(test_type_is_inferred_and_env_vars_expand);
    RUN_TEST(test_project_files_found_from_subdirectory);
    RUN_TEST(test_untrusted_project_servers_are_skipped_without_prompt);
    RUN_TEST(test_trust_yes_is_persisted_per_git_root);
    RUN_TEST(test_trust_no_is_persisted_and_not_asked_again);
    RUN_TEST(test_no_prompt_when_project_defines_no_servers);
    return UNITY_END();
}
