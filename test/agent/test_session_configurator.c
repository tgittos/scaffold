#include "unity/unity.h"
#include "agent/session_configurator.h"
#include "agent/session.h"
#include "util/config.h"
#include "util/app_home.h"
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char tmpdir[256];
static AgentSession g_session;

static const char FIXTURE_JSON[] =
    "{ \"api_url\": \"https://api.openai.com/v1/chat/completions\", "
    "\"model\": \"gpt-5-mini-2025-08-07\", "
    "\"openai_api_key\": \"openai-key\", "
    "\"anthropic_api_key\": \"anthropic-key\", "
    "\"context_window\": 8192, "
    "\"model_configs\": { "
    "\"claude-sonnet\": { \"model\": \"claude-sonnet-4-20250514\", "
    "\"api_url\": \"https://api.anthropic.com/v1/messages\", "
    "\"context_window\": 8192 }, "
    "\"claude-no-window\": { \"model\": \"claude-sonnet-4-20250514\", "
    "\"api_url\": \"https://api.anthropic.com/v1/messages\" }, "
    "\"local-qwen\": { \"model\": \"qwen3-27b\", "
    "\"api_url\": \"http://localhost:11434/v1/chat/completions\", "
    "\"context_window\": 131072 } } }";

static int remove_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb; (void)flag; (void)ftw;
    return remove(path);
}

void setUp(void) {
    unsetenv("OPENAI_API_KEY");
    unsetenv("ANTHROPIC_API_KEY");
    strcpy(tmpdir, "/tmp/scaffold_session_configurator_XXXXXX");
    TEST_ASSERT_NOT_NULL(mkdtemp(tmpdir));
    TEST_ASSERT_EQUAL_INT(0, app_home_init(tmpdir));
    char *config_path = app_home_path("config.json");
    TEST_ASSERT_NOT_NULL(config_path);
    FILE *out = fopen(config_path, "w");
    TEST_ASSERT_NOT_NULL(out);
    TEST_ASSERT_EQUAL_INT((int)strlen(FIXTURE_JSON),
                          (int)fwrite(FIXTURE_JSON, 1, strlen(FIXTURE_JSON), out));
    fclose(out);
    free(config_path);
}

void tearDown(void) {
    free(g_session.session_data.config.api_url);
    free(g_session.session_data.config.model);
    free(g_session.session_data.config.api_key);
    free(g_session.session_data.config.system_prompt);
    g_session.session_data.config.api_url = NULL;
    g_session.session_data.config.model = NULL;
    g_session.session_data.config.api_key = NULL;
    g_session.session_data.config.system_prompt = NULL;
    config_cleanup();
    unsetenv("OPENAI_API_KEY");
    unsetenv("ANTHROPIC_API_KEY");
    nftw(tmpdir, remove_entry, 8, FTW_DEPTH | FTW_PHYS);
    app_home_cleanup();
}

/* config_init() inside the load reads the fixture from the app home, so
   each case starts from a clean global config. The system prompt override
   skips load_system_prompt(). */
static void load_with(const char *model_override, int context_window_override) {
    config_cleanup();
    memset(&g_session, 0, sizeof(g_session));
    g_session.model_override = model_override;
    g_session.context_window_override = context_window_override;
    g_session.system_prompt_override = "test prompt";
    TEST_ASSERT_EQUAL_INT(0, session_configurator_load(&g_session));
}

void test_startup_entry_switches_url_and_reselects_api_key(void) {
    load_with("claude-sonnet", 0);
    TEST_ASSERT_EQUAL_STRING("claude-sonnet-4-20250514",
                             g_session.session_data.config.model);
    TEST_ASSERT_EQUAL_STRING("https://api.anthropic.com/v1/messages",
                             g_session.session_data.config.api_url);
    /* The entry's api_url must reselect the key before the session copy:
       the base config's key is the OpenAI one. */
    TEST_ASSERT_EQUAL_STRING("anthropic-key", g_session.session_data.config.api_key);
    TEST_ASSERT_EQUAL_INT(API_TYPE_ANTHROPIC, g_session.session_data.config.api_type);
    TEST_ASSERT_EQUAL_STRING("max_tokens", g_session.session_data.config.max_tokens_param);
}

void test_startup_explicit_8192_window_not_replaced_by_registry(void) {
    load_with("claude-sonnet", 0);
    /* Explicit entry window, even the 8192 sentinel value, is kept;
       the registry window for "claude" is 200000. */
    TEST_ASSERT_EQUAL_INT(8192, g_session.session_data.config.context_window);
}

void test_startup_entry_without_window_uses_sentinel_registry_fallback(void) {
    load_with("claude-no-window", 0);
    /* No entry window: the base 8192 sentinel is replaced by the
       registry window for the resulting model. */
    TEST_ASSERT_EQUAL_INT(200000, g_session.session_data.config.context_window);
}

void test_startup_local_entry_applies_window_and_local_type(void) {
    load_with("local-qwen", 0);
    TEST_ASSERT_EQUAL_STRING("qwen3-27b", g_session.session_data.config.model);
    TEST_ASSERT_EQUAL_STRING("http://localhost:11434/v1/chat/completions",
                             g_session.session_data.config.api_url);
    TEST_ASSERT_EQUAL_INT(131072, g_session.session_data.config.context_window);
    TEST_ASSERT_EQUAL_INT(API_TYPE_LOCAL, g_session.session_data.config.api_type);
    TEST_ASSERT_EQUAL_STRING("max_tokens", g_session.session_data.config.max_tokens_param);
}

void test_startup_context_window_flag_wins_over_entry_window(void) {
    load_with("local-qwen", 77777);
    TEST_ASSERT_EQUAL_STRING("qwen3-27b", g_session.session_data.config.model);
    TEST_ASSERT_EQUAL_STRING("http://localhost:11434/v1/chat/completions",
                             g_session.session_data.config.api_url);
    TEST_ASSERT_EQUAL_INT(77777, g_session.session_data.config.context_window);
}

void test_startup_raw_id_keeps_base_url(void) {
    load_with("gpt-4o-2025-06-01", 0);
    TEST_ASSERT_EQUAL_STRING("gpt-4o-2025-06-01", g_session.session_data.config.model);
    TEST_ASSERT_EQUAL_STRING("https://api.openai.com/v1/chat/completions",
                             g_session.session_data.config.api_url);
    TEST_ASSERT_EQUAL_STRING("openai-key", g_session.session_data.config.api_key);
    TEST_ASSERT_EQUAL_INT(API_TYPE_OPENAI, g_session.session_data.config.api_type);
    TEST_ASSERT_EQUAL_STRING("max_completion_tokens",
                             g_session.session_data.config.max_tokens_param);
    TEST_ASSERT_EQUAL_INT(128000, g_session.session_data.config.context_window);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_startup_entry_switches_url_and_reselects_api_key);
    RUN_TEST(test_startup_explicit_8192_window_not_replaced_by_registry);
    RUN_TEST(test_startup_entry_without_window_uses_sentinel_registry_fallback);
    RUN_TEST(test_startup_local_entry_applies_window_and_local_type);
    RUN_TEST(test_startup_context_window_flag_wins_over_entry_window);
    RUN_TEST(test_startup_raw_id_keeps_base_url);
    return UNITY_END();
}
