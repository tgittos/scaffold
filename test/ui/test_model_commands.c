#include "../../test/unity/unity.h"
#include "ui/model_commands.h"
#include "agent/session.h"
#include "util/config.h"
#include "util/app_home.h"
#include "llm/model_capabilities.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>

static int g_saved_stdout = -1;
static char g_capture_path[64];
static char g_capture_buf[1024];
static char g_file_buf[8192];
static const char g_test_home[] = "/tmp/test_model_cmds_home";
static const char g_test_config_path[] = "test_model_config.json";

static const char g_fixture_json[] =
    "{\n"
    "  \"api_url\": \"https://api.openai.com/v1/chat/completions\",\n"
    "  \"model\": \"gpt-5-mini-2025-08-07\",\n"
    "  \"openai_api_key\": \"openai-key\",\n"
    "  \"anthropic_api_key\": \"anthropic-key\",\n"
    "  \"context_window\": 8192,\n"
    "  \"model_configs\": {\n"
    "    \"local-qwen\": { \"model\": \"qwen3-27b\", \"api_url\": \"http://localhost:11434/v1/chat/completions\", \"context_window\": 131072 },\n"
    "    \"openai-frontier\": { \"model\": \"gpt-5.2-2025-12-11\", \"api_url\": \"https://api.openai.com/v1/chat/completions\", \"context_window\": 400000 },\n"
    "    \"claude-sonnet\": { \"model\": \"claude-sonnet-4-20250514\", \"api_url\": \"https://api.anthropic.com/v1/messages\" },\n"
    "    \"local-claude\": { \"model\": \"claude-local-1\", \"api_url\": \"http://localhost:11434/v1/chat/completions\" },\n"
    "    \"qwen-no-url\": { \"model\": \"qwen3-27b\" }\n"
    "  }\n"
    "}\n";

static const char g_bare_fixture_json[] =
    "{\n"
    "  \"api_url\": \"https://api.openai.com/v1/chat/completions\",\n"
    "  \"model\": \"gpt-5-mini-2025-08-07\",\n"
    "  \"openai_api_key\": \"openai-key\",\n"
    "  \"anthropic_api_key\": \"anthropic-key\",\n"
    "  \"context_window\": 8192\n"
    "}\n";

static void capture_begin(void) {
    fflush(stdout);
    g_saved_stdout = dup(STDOUT_FILENO);
    snprintf(g_capture_path, sizeof(g_capture_path), "/tmp/test_model_cmds.XXXXXX");
    int fd = mkstemp(g_capture_path);
    TEST_ASSERT_TRUE(fd >= 0);
    dup2(fd, STDOUT_FILENO);
    close(fd);
}

static const char *capture_end(void) {
    fflush(stdout);
    dup2(g_saved_stdout, STDOUT_FILENO);
    close(g_saved_stdout);
    g_saved_stdout = -1;
    FILE *in = fopen(g_capture_path, "r");
    TEST_ASSERT_NOT_NULL(in);
    size_t n = fread(g_capture_buf, 1, sizeof(g_capture_buf) - 1, in);
    g_capture_buf[n] = '\0';
    fclose(in);
    remove(g_capture_path);
    return g_capture_buf;
}

static const char *read_test_config_file(void) {
    FILE *in = fopen(g_test_config_path, "r");
    TEST_ASSERT_NOT_NULL(in);
    size_t n = fread(g_file_buf, 1, sizeof(g_file_buf) - 1, in);
    g_file_buf[n] = '\0';
    fclose(in);
    return g_file_buf;
}

/* Reload from a config without model_configs. A plain load would keep the
   previous entries, so reset the global config first. */
static void load_bare_config(void) {
    config_cleanup();
    FILE *out = fopen(g_test_config_path, "w");
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_EQUAL_INT((int)strlen(g_bare_fixture_json),
                          (int)fwrite(g_bare_fixture_json, 1, strlen(g_bare_fixture_json), out));
    fclose(out);
    config_init();
    TEST_ASSERT_EQUAL_INT(0, config_load_from_file(g_test_config_path));
    TEST_ASSERT_EQUAL_INT(0, (int)config_model_config_count());
}

static AgentSession g_session;

void setUp(void) {
    config_cleanup();
    app_home_cleanup();
    remove(g_test_config_path);
    mkdir(g_test_home, 0755);
    app_home_init(g_test_home);

    FILE *out = fopen(g_test_config_path, "w");
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_EQUAL_INT((int)strlen(g_fixture_json), (int)fwrite(g_fixture_json, 1, strlen(g_fixture_json), out));
    fclose(out);

    config_init();
    TEST_ASSERT_EQUAL_INT(0, config_load_from_file(g_test_config_path));

    memset(&g_session, 0, sizeof(g_session));
    g_session.session_data.config.model = strdup("gpt-5-mini-2025-08-07");
    g_session.session_data.config.api_url = strdup("https://api.openai.com/v1/chat/completions");
    g_session.session_data.config.api_key = strdup("openai-key");
    g_session.session_data.config.context_window = 8192;
    g_session.session_data.config.api_type = API_TYPE_OPENAI;
    g_session.session_data.config.max_tokens_param = "max_completion_tokens";
    g_session.model_registry = get_model_registry();
    TEST_ASSERT_NOT_NULL(g_session.session_data.config.model);
    TEST_ASSERT_NOT_NULL(g_session.session_data.config.api_url);
    TEST_ASSERT_NOT_NULL(g_session.session_data.config.api_key);
}

void tearDown(void) {
    free(g_session.session_data.config.model);
    free(g_session.session_data.config.api_url);
    free(g_session.session_data.config.api_key);
    g_session.session_data.config.model = NULL;
    g_session.session_data.config.api_url = NULL;
    g_session.session_data.config.api_key = NULL;
    config_cleanup();
    remove(g_test_config_path);
    remove(g_test_home);
    app_home_cleanup();
}

void test_model_command_null_params(void) {
    TEST_ASSERT_EQUAL_INT(-1, process_model_command(NULL, &g_session));
    TEST_ASSERT_EQUAL_INT(-1, process_model_command("", NULL));
}

void test_model_command_show_current(void) {
    int result = process_model_command("", &g_session);
    TEST_ASSERT_EQUAL_INT(0, result);
}

void test_model_command_list(void) {
    int result = process_model_command("list", &g_session);
    TEST_ASSERT_EQUAL_INT(0, result);
}

void test_model_command_switch_raw_id(void) {
    int result = process_model_command("gpt-4o-2025-06-01", &g_session);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_STRING("gpt-4o-2025-06-01", g_session.session_data.config.model);
}

void test_model_pick_raw_id_keeps_url_and_updates_config(void) {
    process_model_command("gpt-4o-2025-06-01", &g_session);
    TEST_ASSERT_EQUAL_STRING("gpt-4o-2025-06-01", g_session.session_data.config.model);
    TEST_ASSERT_EQUAL_STRING("https://api.openai.com/v1/chat/completions",
                             g_session.session_data.config.api_url);
    TEST_ASSERT_EQUAL_STRING("gpt-4o-2025-06-01", config_get_string("model"));
    const char *file = read_test_config_file();
    TEST_ASSERT_NOT_NULL(strstr(file, "\"model\":\t\"gpt-4o-2025-06-01\""));
}

void test_model_command_claude_on_openai_rejected(void) {
    process_model_command("claude-3-opus", &g_session);
    TEST_ASSERT_EQUAL_STRING("gpt-5-mini-2025-08-07", g_session.session_data.config.model);
}

void test_model_command_non_claude_on_anthropic_rejected(void) {
    process_model_command("claude-sonnet", &g_session);
    TEST_ASSERT_EQUAL_STRING("claude-sonnet-4-20250514", g_session.session_data.config.model);
    process_model_command("gpt-5-mini-2025-08-07", &g_session);
    TEST_ASSERT_EQUAL_STRING("claude-sonnet-4-20250514", g_session.session_data.config.model);
    TEST_ASSERT_EQUAL_STRING("https://api.anthropic.com/v1/messages",
                             g_session.session_data.config.api_url);
}

void test_model_pick_config_applies_url_window_type_and_key(void) {
    int result = process_model_command("local-qwen", &g_session);
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_EQUAL_STRING("qwen3-27b", g_session.session_data.config.model);
    TEST_ASSERT_EQUAL_STRING("http://localhost:11434/v1/chat/completions",
                             g_session.session_data.config.api_url);
    TEST_ASSERT_EQUAL_INT(131072, g_session.session_data.config.context_window);
    TEST_ASSERT_EQUAL_INT(API_TYPE_LOCAL, g_session.session_data.config.api_type);
    TEST_ASSERT_EQUAL_STRING("max_tokens", g_session.session_data.config.max_tokens_param);
}

void test_model_pick_config_omitting_url_keeps_current_url(void) {
    process_model_command("qwen-no-url", &g_session);
    TEST_ASSERT_EQUAL_STRING("qwen3-27b", g_session.session_data.config.model);
    TEST_ASSERT_EQUAL_STRING("https://api.openai.com/v1/chat/completions",
                             g_session.session_data.config.api_url);
    TEST_ASSERT_EQUAL_INT(API_TYPE_OPENAI, g_session.session_data.config.api_type);
    TEST_ASSERT_EQUAL_STRING("max_completion_tokens", g_session.session_data.config.max_tokens_param);
    TEST_ASSERT_EQUAL_INT(32768, g_session.session_data.config.context_window);
}

void test_model_pick_registry_window_applies_when_omitted(void) {
    ModelCapabilities *caps = detect_model_capabilities(g_session.model_registry,
                                                         "claude-sonnet-4-20250514");
    TEST_ASSERT_NOT_NULL(caps);
    process_model_command("claude-sonnet", &g_session);
    TEST_ASSERT_EQUAL_INT(caps->max_context_length, g_session.session_data.config.context_window);
}

void test_model_pick_persists_top_level_keys(void) {
    process_model_command("local-qwen", &g_session);
    TEST_ASSERT_EQUAL_INT(131072, config_get_int("context_window", -1));
    const char *file = read_test_config_file();
    TEST_ASSERT_NOT_NULL(strstr(file, "\"model\":\t\"qwen3-27b\""));
    TEST_ASSERT_NOT_NULL(strstr(file, "\"api_url\":\t\"http://localhost:11434/v1/chat/completions\""));
    TEST_ASSERT_NOT_NULL(strstr(file, "\"context_window\":\t131072"));
    TEST_ASSERT_NOT_NULL(strstr(file, "\"local-qwen\""));

    process_model_command("qwen-no-url", &g_session);
    file = read_test_config_file();
    /* Registry/omitted window must not be persisted; still the local-qwen value. */
    TEST_ASSERT_NOT_NULL(strstr(file, "\"context_window\":\t131072"));
}

void test_model_pick_incompatible_changes_nothing(void) {
    process_model_command("local-claude", &g_session);
    TEST_ASSERT_EQUAL_STRING("gpt-5-mini-2025-08-07", g_session.session_data.config.model);
    TEST_ASSERT_EQUAL_STRING("https://api.openai.com/v1/chat/completions",
                             g_session.session_data.config.api_url);
    TEST_ASSERT_EQUAL_INT(8192, g_session.session_data.config.context_window);
    TEST_ASSERT_EQUAL_INT(API_TYPE_OPENAI, g_session.session_data.config.api_type);
    TEST_ASSERT_EQUAL_STRING("max_completion_tokens", g_session.session_data.config.max_tokens_param);
    TEST_ASSERT_EQUAL_STRING("openai-key", g_session.session_data.config.api_key);
    TEST_ASSERT_EQUAL_STRING("gpt-5-mini-2025-08-07", config_get_string("model"));

    ModelCapabilities *caps = detect_model_capabilities(g_session.model_registry,
                                                         "claude-sonnet-4-20250514");
    TEST_ASSERT_NOT_NULL(caps);
    process_model_command("claude-sonnet", &g_session);
    TEST_ASSERT_EQUAL_INT(caps->max_context_length, g_session.session_data.config.context_window);
    TEST_ASSERT_EQUAL_STRING("max_tokens", g_session.session_data.config.max_tokens_param);
    TEST_ASSERT_EQUAL_STRING("anthropic-key", g_session.session_data.config.api_key);
    process_model_command("gpt-5-mini-2025-08-07", &g_session);
    TEST_ASSERT_EQUAL_STRING("claude-sonnet-4-20250514", g_session.session_data.config.model);
    TEST_ASSERT_EQUAL_STRING("https://api.anthropic.com/v1/messages",
                             g_session.session_data.config.api_url);
    TEST_ASSERT_EQUAL_INT(caps->max_context_length, g_session.session_data.config.context_window);
    TEST_ASSERT_EQUAL_INT(API_TYPE_ANTHROPIC, g_session.session_data.config.api_type);
    TEST_ASSERT_EQUAL_STRING("max_tokens", g_session.session_data.config.max_tokens_param);
    TEST_ASSERT_EQUAL_STRING("anthropic-key", g_session.session_data.config.api_key);
    TEST_ASSERT_EQUAL_STRING("claude-sonnet-4-20250514", config_get_string("model"));
}

void test_model_pick_anthropic_url_reselects_key(void) {
    process_model_command("claude-sonnet", &g_session);
    TEST_ASSERT_EQUAL_STRING("anthropic-key", g_session.session_data.config.api_key);

    process_model_command("local-qwen", &g_session);
    const char *expected = config_get_string("api_key");
    TEST_ASSERT_NOT_NULL(expected);
    TEST_ASSERT_EQUAL_STRING(expected, g_session.session_data.config.api_key);
}

void test_model_no_args_no_terminal_sink_prints_current(void) {
    capture_begin();
    int result = process_model_command("", &g_session);
    const char *out = capture_end();
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_NOT_NULL(strstr(out, "gpt-5-mini-2025-08-07"));
    TEST_ASSERT_NOT_NULL(strstr(out, "https://api.openai.com/v1/chat/completions"));
    TEST_ASSERT_NULL(strstr(out, "Usage:"));
}

void test_model_list_marks_active(void) {
    process_model_command("openai-frontier", &g_session);
    capture_begin();
    int result = process_model_command("list", &g_session);
    const char *out = capture_end();
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_NOT_NULL(strstr(out, "local-qwen"));
    TEST_ASSERT_NOT_NULL(strstr(out, "qwen3-27b"));
    TEST_ASSERT_NOT_NULL(strstr(out, "400000"));

    /* "(active)" appears exactly once, on the picked entry. */
    int count = 0;
    const char *p = out;
    while ((p = strstr(p, "(active)")) != NULL) {
        count++;
        p += strlen("(active)");
    }
    TEST_ASSERT_EQUAL_INT(1, count);
    TEST_ASSERT_NOT_NULL(strstr(out, "openai-frontier"));
}

void test_model_no_configs_empty_paths(void) {
    load_bare_config();

    /* Empty args: open_model_choice falls back to print_current_model,
       which prints the hint exactly once. */
    capture_begin();
    int result = process_model_command("", &g_session);
    const char *out = capture_end();
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_NOT_NULL(strstr(out, "Current model: gpt-5-mini-2025-08-07"));
    TEST_ASSERT_NOT_NULL(strstr(out, "API URL: https://api.openai.com/v1/chat/completions"));
    int hints = 0;
    const char *p = out;
    while ((p = strstr(p, "Define model_configs in your config file to pick from a list.")) != NULL) {
        hints++;
        p += strlen("Define model_configs in your config file to pick from a list.");
    }
    TEST_ASSERT_EQUAL_INT(1, hints);
    TEST_ASSERT_NULL(strstr(out, "local-qwen"));

    /* list: empty message. */
    capture_begin();
    result = process_model_command("list", &g_session);
    out = capture_end();
    TEST_ASSERT_EQUAL_INT(0, result);
    TEST_ASSERT_NOT_NULL(strstr(out, "No model configs defined."));
    TEST_ASSERT_NOT_NULL(strstr(out, "Define model_configs in your config file to pick from a list."));
    TEST_ASSERT_NULL(strstr(out, "local-qwen"));

    TEST_ASSERT_EQUAL_STRING("gpt-5-mini-2025-08-07", g_session.session_data.config.model);
    TEST_ASSERT_EQUAL_STRING("https://api.openai.com/v1/chat/completions",
                             g_session.session_data.config.api_url);
}

int main(void) {
    UNITY_BEGIN();

    RUN_TEST(test_model_command_null_params);
    RUN_TEST(test_model_command_show_current);
    RUN_TEST(test_model_command_list);
    RUN_TEST(test_model_command_switch_raw_id);
    RUN_TEST(test_model_pick_raw_id_keeps_url_and_updates_config);
    RUN_TEST(test_model_command_claude_on_openai_rejected);
    RUN_TEST(test_model_command_non_claude_on_anthropic_rejected);
    RUN_TEST(test_model_pick_config_applies_url_window_type_and_key);
    RUN_TEST(test_model_pick_config_omitting_url_keeps_current_url);
    RUN_TEST(test_model_pick_registry_window_applies_when_omitted);
    RUN_TEST(test_model_pick_persists_top_level_keys);
    RUN_TEST(test_model_pick_incompatible_changes_nothing);
    RUN_TEST(test_model_pick_anthropic_url_reselects_key);
    RUN_TEST(test_model_no_args_no_terminal_sink_prints_current);
    RUN_TEST(test_model_list_marks_active);
    RUN_TEST(test_model_no_configs_empty_paths);

    return UNITY_END();
}
