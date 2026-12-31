#include "../../test/unity/unity.h"
#include "util/config.h"
#include "util/app_home.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *g_test_home = "/tmp/test_config_home";

static void remove_test_home(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/config.json", g_test_home);
    unlink(path);
    rmdir(g_test_home);
}

void setUp(void) {
    config_cleanup();
    app_home_cleanup();

    remove_test_home();
    mkdir(g_test_home, 0755);
    app_home_init(g_test_home);

    unlink("test_config.json");

    unsetenv("API_URL");
    unsetenv("MODEL");
    unsetenv("OPENAI_API_KEY");
    unsetenv("ANTHROPIC_API_KEY");
    unsetenv("OPENAI_API_URL");
    unsetenv("EMBEDDING_MODEL");
    unsetenv("CONTEXT_WINDOW");
    unsetenv("MAX_TOKENS");
}

void tearDown(void) {
    config_cleanup();
    unlink("test_config.json");
    remove_test_home();
    app_home_cleanup();
}

void test_config_init_with_defaults(void) {
    TEST_ASSERT_EQUAL(0, config_init());

    agent_config_t *config = config_get();
    TEST_ASSERT_NOT_NULL(config);
    TEST_ASSERT_NOT_NULL(config->api_url);
    TEST_ASSERT_NOT_NULL(config->model);
    TEST_ASSERT_EQUAL_STRING("https://api.openai.com/v1/chat/completions", config->api_url);
    TEST_ASSERT_EQUAL_STRING("gpt-5-mini-2025-08-07", config->model);
    TEST_ASSERT_EQUAL(8192, config->context_window);
    TEST_ASSERT_EQUAL(32768, config->tool_result_max_bytes);
    TEST_ASSERT_EQUAL(-1, config->max_tokens);
    TEST_ASSERT_TRUE(config->enable_streaming);  // Default should be true
}

void test_config_init_with_anthropic_config(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/config.json", g_test_home);
    FILE *test_file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(test_file);

    const char *json_content =
        "{\n"
        "  \"api_url\": \"https://api.anthropic.com/v1/messages\",\n"
        "  \"model\": \"claude-3-sonnet-20240229\",\n"
        "  \"anthropic_api_key\": \"test-key\",\n"
        "  \"context_window\": 4096,\n"
        "  \"tool_result_max_bytes\": 1024,\n"
        "  \"max_tokens\": 1000\n"
        "}\n";

    fprintf(test_file, "%s", json_content);
    fclose(test_file);

    TEST_ASSERT_EQUAL(0, config_init());

    agent_config_t *config = config_get();
    TEST_ASSERT_NOT_NULL(config);
    TEST_ASSERT_EQUAL_STRING("https://api.anthropic.com/v1/messages", config->api_url);
    TEST_ASSERT_EQUAL_STRING("claude-3-sonnet-20240229", config->model);
    TEST_ASSERT_EQUAL_STRING("test-key", config->api_key);
    TEST_ASSERT_EQUAL_STRING("test-key", config->anthropic_api_key);
    TEST_ASSERT_EQUAL(4096, config->context_window);
    TEST_ASSERT_EQUAL(1024, config->tool_result_max_bytes);
    TEST_ASSERT_EQUAL(1000, config->max_tokens);
}

void test_config_load_from_json_file(void) {
    // Create a test JSON config file
    FILE *test_file = fopen("test_config.json", "w");
    TEST_ASSERT_NOT_NULL(test_file);
    
    const char *json_content = 
        "{\n"
        "  \"api_url\": \"https://api.example.com/v1/chat\",\n"
        "  \"model\": \"test-model\",\n"
        "  \"openai_api_key\": \"test-openai-key\",\n"
        "  \"embedding_model\": \"text-embedding-test\",\n"
        "  \"context_window\": 2048,\n"
        "  \"max_tokens\": 500\n"
        "}\n";
    
    fwrite(json_content, 1, strlen(json_content), test_file);
    fclose(test_file);
    
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    
    agent_config_t *config = config_get();
    TEST_ASSERT_NOT_NULL(config);
    TEST_ASSERT_EQUAL_STRING("https://api.example.com/v1/chat", config->api_url);
    TEST_ASSERT_EQUAL_STRING("test-model", config->model);
    TEST_ASSERT_EQUAL_STRING("test-openai-key", config->openai_api_key);
    TEST_ASSERT_EQUAL_STRING("test-openai-key", config->api_key); // Should be set from openai_api_key
    TEST_ASSERT_EQUAL_STRING("text-embedding-test", config->embedding_model);
    TEST_ASSERT_EQUAL(2048, config->context_window);
    TEST_ASSERT_EQUAL(500, config->max_tokens);
}

void test_config_save_to_json_file(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    
    // Set some configuration values
    TEST_ASSERT_EQUAL(0, config_set("api_url", "https://api.example.com/v1/chat"));
    TEST_ASSERT_EQUAL(0, config_set("model", "test-model"));
    TEST_ASSERT_EQUAL(0, config_set("openai_api_key", "test-key"));
    TEST_ASSERT_EQUAL(0, config_set("context_window", "2048"));
    
    // Save to file
    TEST_ASSERT_EQUAL(0, config_save_to_file("test_config.json"));
    
    // Verify file exists
    FILE *test_file = fopen("test_config.json", "r");
    TEST_ASSERT_NOT_NULL(test_file);
    fclose(test_file);
    
    // Load configuration from file to verify saved content
    config_cleanup();
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    
    agent_config_t *config = config_get();
    TEST_ASSERT_EQUAL_STRING("https://api.example.com/v1/chat", config->api_url);
    TEST_ASSERT_EQUAL_STRING("test-model", config->model);
    TEST_ASSERT_EQUAL_STRING("test-key", config->openai_api_key);
    TEST_ASSERT_EQUAL(2048, config->context_window);
}

void test_config_local_override_priority(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/config.json", g_test_home);
    FILE *config_file = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(config_file);

    const char *json =
        "{\n"
        "  \"api_url\": \"https://local.example.com/v1/chat\",\n"
        "  \"model\": \"local-model\"\n"
        "}\n";

    fwrite(json, 1, strlen(json), config_file);
    fclose(config_file);

    TEST_ASSERT_EQUAL(0, config_init());

    agent_config_t *config = config_get();
    TEST_ASSERT_NOT_NULL(config);
    TEST_ASSERT_EQUAL_STRING("https://local.example.com/v1/chat", config->api_url);
    TEST_ASSERT_EQUAL_STRING("local-model", config->model);
}

void test_config_get_string(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    
    TEST_ASSERT_EQUAL(0, config_set("api_url", "https://test.example.com"));
    TEST_ASSERT_EQUAL(0, config_set("model", "test-model"));
    
    TEST_ASSERT_EQUAL_STRING("https://test.example.com", config_get_string("api_url"));
    TEST_ASSERT_EQUAL_STRING("test-model", config_get_string("model"));
    TEST_ASSERT_NULL(config_get_string("nonexistent_key"));
}

void test_config_get_int(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    
    TEST_ASSERT_EQUAL(0, config_set("context_window", "4096"));
    TEST_ASSERT_EQUAL(0, config_set("max_tokens", "1000"));
    
    TEST_ASSERT_EQUAL(4096, config_get_int("context_window", -1));
    TEST_ASSERT_EQUAL(1000, config_get_int("max_tokens", -1));
    TEST_ASSERT_EQUAL(0, config_set("tool_result_max_bytes", "2048"));
    TEST_ASSERT_EQUAL(2048, config_get_int("tool_result_max_bytes", -1));
    TEST_ASSERT_EQUAL(999, config_get_int("nonexistent_key", 999)); // Should return default
}

void test_config_set_invalid_key(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    
    // Should return -1 for invalid key
    TEST_ASSERT_EQUAL(-1, config_set("invalid_key", "value"));
}

void test_config_set_api_max_retries(void) {
    TEST_ASSERT_EQUAL(0, config_init());

    agent_config_t *config = config_get();
    int original = config->api_max_retries;

    // Set to zero (disable retries)
    TEST_ASSERT_EQUAL(0, config_set("api_max_retries", "0"));
    TEST_ASSERT_EQUAL(0, config->api_max_retries);

    // Set to positive value
    TEST_ASSERT_EQUAL(0, config_set("api_max_retries", "5"));
    TEST_ASSERT_EQUAL(5, config->api_max_retries);

    // Negative value should be rejected (unchanged)
    TEST_ASSERT_EQUAL(0, config_set("api_max_retries", "-1"));
    TEST_ASSERT_EQUAL(5, config->api_max_retries);

    // NULL value should not crash
    TEST_ASSERT_EQUAL(0, config_set("api_max_retries", NULL));

    // Restore original
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", original);
    config_set("api_max_retries", buf);
}

void test_config_anthropic_api_key_selection(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    
    // Set up Anthropic URL and key
    TEST_ASSERT_EQUAL(0, config_set("api_url", "https://api.anthropic.com/v1/messages"));
    TEST_ASSERT_EQUAL(0, config_set("anthropic_api_key", "anthropic-key"));
    TEST_ASSERT_EQUAL(0, config_set("openai_api_key", "openai-key"));
    
    agent_config_t *config = config_get();
    // Should select anthropic key for anthropic URL
    TEST_ASSERT_EQUAL_STRING("anthropic-key", config->api_key);
}

void test_config_api_key_expands_env_reference(void) {
    setenv("SCAFFOLD_TEST_KEY", "expanded-key", 1);
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_set("api_url", "https://api.anthropic.com/v1/messages"));
    TEST_ASSERT_EQUAL(0, config_set("anthropic_api_key", "${SCAFFOLD_TEST_KEY}"));

    TEST_ASSERT_EQUAL_STRING("expanded-key", config_get()->api_key);

    TEST_ASSERT_EQUAL(0, config_save_to_file("test_config.json"));
    config_cleanup();
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL_STRING("${SCAFFOLD_TEST_KEY}", config_get()->anthropic_api_key);
    TEST_ASSERT_EQUAL_STRING("expanded-key", config_get()->api_key);
    unsetenv("SCAFFOLD_TEST_KEY");
}

void test_config_openai_api_key_selection(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    
    // Set up OpenAI URL and key
    TEST_ASSERT_EQUAL(0, config_set("api_url", "https://api.openai.com/v1/chat/completions"));
    TEST_ASSERT_EQUAL(0, config_set("anthropic_api_key", "anthropic-key"));
    TEST_ASSERT_EQUAL(0, config_set("openai_api_key", "openai-key"));
    
    agent_config_t *config = config_get();
    // Should select openai key for openai URL
    TEST_ASSERT_EQUAL_STRING("openai-key", config->api_key);
}

void test_config_load_nonexistent_file(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    
    // Should return -1 for nonexistent file
    TEST_ASSERT_EQUAL(-1, config_load_from_file("nonexistent_file.json"));
}

void test_config_save_invalid_path(void) {
    TEST_ASSERT_EQUAL(0, config_init());

    // Should return -1 for invalid path
    TEST_ASSERT_EQUAL(-1, config_save_to_file("/invalid/path/config.json"));
}

void test_config_enable_streaming_default(void) {
    TEST_ASSERT_EQUAL(0, config_init());

    // Default should be true
    TEST_ASSERT_TRUE(config_get_bool("enable_streaming", false));

    agent_config_t *config = config_get();
    TEST_ASSERT_NOT_NULL(config);
    TEST_ASSERT_TRUE(config->enable_streaming);
}

void test_config_enable_streaming_load_from_file(void) {
    // Create a test JSON config file with streaming disabled
    FILE *test_file = fopen("test_config.json", "w");
    TEST_ASSERT_NOT_NULL(test_file);

    const char *json_content =
        "{\n"
        "  \"api_url\": \"https://api.example.com/v1/chat\",\n"
        "  \"model\": \"test-model\",\n"
        "  \"enable_streaming\": false\n"
        "}\n";

    fwrite(json_content, 1, strlen(json_content), test_file);
    fclose(test_file);

    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));

    agent_config_t *config = config_get();
    TEST_ASSERT_NOT_NULL(config);
    TEST_ASSERT_FALSE(config->enable_streaming);
    TEST_ASSERT_FALSE(config_get_bool("enable_streaming", true));
}

void test_config_enable_streaming_save_to_file(void) {
    TEST_ASSERT_EQUAL(0, config_init());

    // Modify streaming setting
    agent_config_t *config = config_get();
    TEST_ASSERT_NOT_NULL(config);
    config->enable_streaming = false;

    // Save to file
    TEST_ASSERT_EQUAL(0, config_save_to_file("test_config.json"));

    // Reload and verify
    config_cleanup();
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));

    config = config_get();
    TEST_ASSERT_NOT_NULL(config);
    TEST_ASSERT_FALSE(config->enable_streaming);
}

void test_config_get_bool_nonexistent_key(void) {
    TEST_ASSERT_EQUAL(0, config_init());

    // Should return default for nonexistent key
    TEST_ASSERT_TRUE(config_get_bool("nonexistent_key", true));
    TEST_ASSERT_FALSE(config_get_bool("nonexistent_key", false));
}

void test_config_tier_keys_absent(void) {
    TEST_ASSERT_EQUAL(0, config_init());

    TEST_ASSERT_NULL(config_get_string("model_simple"));
    TEST_ASSERT_NULL(config_get_string("model_standard"));
    TEST_ASSERT_NULL(config_get_string("model_high"));
    TEST_ASSERT_EQUAL(-1, config_set("model_simple", "x"));
}

void test_config_models_section_ignored_and_dropped_on_save(void) {
    FILE *test_file = fopen("test_config.json", "w");
    TEST_ASSERT_NOT_NULL(test_file);

    const char *json_content =
        "{\n"
        "  \"model\": \"gpt-5-mini-2025-08-07\",\n"
        "  \"models\": {\n"
        "    \"simple\": \"custom-small\",\n"
        "    \"standard\": \"custom-medium\",\n"
        "    \"high\": \"custom-large\"\n"
        "  }\n"
        "}\n";

    fwrite(json_content, 1, strlen(json_content), test_file);
    fclose(test_file);

    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));

    TEST_ASSERT_EQUAL_STRING("simple", config_resolve_model("simple"));
    TEST_ASSERT_EQUAL((size_t)0, config_model_config_count());

    TEST_ASSERT_EQUAL(0, config_save_to_file("test_config.json"));

    FILE *saved = fopen("test_config.json", "r");
    TEST_ASSERT_NOT_NULL(saved);
    char text[8192];
    size_t read = fread(text, 1, sizeof(text) - 1, saved);
    fclose(saved);
    text[read] = '\0';
    TEST_ASSERT_NULL(strstr(text, "\"models\""));
}

void test_config_resolve_model_raw_id(void) {
    TEST_ASSERT_EQUAL(0, config_init());

    TEST_ASSERT_EQUAL_STRING("gpt-4o", config_resolve_model("gpt-4o"));
    TEST_ASSERT_EQUAL_STRING("claude-3-sonnet", config_resolve_model("claude-3-sonnet"));
}

void test_config_resolve_model_null(void) {
    TEST_ASSERT_EQUAL(0, config_init());

    TEST_ASSERT_NULL(config_resolve_model(NULL));
}

void test_config_shell_max_timeout(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(300, config_get_int("shell_max_timeout", -1));

    FILE *f = fopen("test_config.json", "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("{\"shell_max_timeout\": 1800}", f);
    fclose(f);
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(1800, config_get_int("shell_max_timeout", -1));

    f = fopen("test_config.json", "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("{\"shell_max_timeout\": 0}", f);
    fclose(f);
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(1800, config_get_int("shell_max_timeout", -1));

    TEST_ASSERT_EQUAL(0, config_save_to_file("test_config.json"));
    config_cleanup();
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(1800, config_get_int("shell_max_timeout", -1));
}

void test_config_check_timeout_defaults_to_shell_max_timeout(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(300, config_get_int("check_timeout", -1));

    FILE *f = fopen("test_config.json", "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("{\"shell_max_timeout\": 600}", f);
    fclose(f);
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(600, config_get_int("check_timeout", -1));

    f = fopen("test_config.json", "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("{\"check_timeout\": 1200}", f);
    fclose(f);
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(1200, config_get_int("check_timeout", -1));
    TEST_ASSERT_EQUAL(600, config_get_int("shell_max_timeout", -1));

    TEST_ASSERT_EQUAL(0, config_save_to_file("test_config.json"));
    config_cleanup();
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(1200, config_get_int("check_timeout", -1));
}

void test_config_check_output_tail_bytes(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(8192, config_get_int("check_output_tail_bytes", -1));

    FILE *f = fopen("test_config.json", "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("{\"check_output_tail_bytes\": 1024}", f);
    fclose(f);
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(1024, config_get_int("check_output_tail_bytes", -1));

    f = fopen("test_config.json", "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("{\"check_output_tail_bytes\": 0}", f);
    fclose(f);
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(1024, config_get_int("check_output_tail_bytes", -1));
}

void test_config_theme_color_keybindings(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_NULL(config_get_json("keybindings"));

    FILE *f = fopen("test_config.json", "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("{\"theme\":\"mine\",\"color\":\"256\",\"keybindings\":{\"input\":{\"ctrl+j\":\"input.newline\"}}}", f);
    fclose(f);
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL_STRING("mine", config_get_string("theme"));
    TEST_ASSERT_EQUAL_STRING("256", config_get_string("color"));
    TEST_ASSERT_EQUAL_STRING("{\"input\":{\"ctrl+j\":\"input.newline\"}}", config_get_json("keybindings"));

    TEST_ASSERT_EQUAL(0, config_save_to_file("test_config.json"));
    config_cleanup();
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL_STRING("mine", config_get_string("theme"));
    TEST_ASSERT_EQUAL_STRING("{\"input\":{\"ctrl+j\":\"input.newline\"}}", config_get_json("keybindings"));
}

static const char *const kThreeModelConfigs =
    "{\n"
    "  \"model_configs\": {\n"
    "    \"local-qwen\": {\"model\": \"qwen3-27b\", \"api_url\": \"http://localhost:11434/v1/chat/completions\", \"context_window\": 131072},\n"
    "    \"openai-frontier\": {\"model\": \"gpt-5.2-2025-12-11\", \"api_url\": \"https://api.openai.com/v1/chat/completions\"},\n"
    "    \"claude-sonnet\": {\"model\": \"claude-sonnet-4-20250514\"}\n"
    "  }\n"
    "}\n";

static void write_test_config_file(const char *content) {
    FILE *f = fopen("test_config.json", "w");
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL((int)strlen(content), (int)fwrite(content, 1, strlen(content), f));
    fclose(f);
}

static void read_test_config_file(char *buf, size_t size) {
    FILE *f = fopen("test_config.json", "r");
    TEST_ASSERT_NOT_NULL(f);
    size_t n = fread(buf, 1, size - 1, f);
    buf[n] = '\0';
    fclose(f);
}

static size_t count_occurrences(const char *haystack, const char *needle) {
    size_t count = 0;
    size_t needle_len = strlen(needle);
    const char *p = haystack;
    while ((p = strstr(p, needle)) != NULL) {
        count++;
        p += needle_len;
    }
    return count;
}

static void assert_three_model_configs(void) {
    TEST_ASSERT_EQUAL((size_t)3, config_model_config_count());

    const model_config_t *first = config_model_config_at(0);
    TEST_ASSERT_NOT_NULL(first);
    TEST_ASSERT_EQUAL_STRING("local-qwen", first->name);
    TEST_ASSERT_EQUAL_STRING("qwen3-27b", first->model);
    TEST_ASSERT_EQUAL_STRING("http://localhost:11434/v1/chat/completions", first->api_url);
    TEST_ASSERT_EQUAL(131072, first->context_window);

    const model_config_t *second = config_model_config_at(1);
    TEST_ASSERT_NOT_NULL(second);
    TEST_ASSERT_EQUAL_STRING("openai-frontier", second->name);
    TEST_ASSERT_EQUAL_STRING("gpt-5.2-2025-12-11", second->model);
    TEST_ASSERT_EQUAL_STRING("https://api.openai.com/v1/chat/completions", second->api_url);
    TEST_ASSERT_EQUAL(0, second->context_window);

    const model_config_t *third = config_model_config_at(2);
    TEST_ASSERT_NOT_NULL(third);
    TEST_ASSERT_EQUAL_STRING("claude-sonnet", third->name);
    TEST_ASSERT_EQUAL_STRING("claude-sonnet-4-20250514", third->model);
    TEST_ASSERT_NULL(third->api_url);
    TEST_ASSERT_EQUAL(0, third->context_window);

    TEST_ASSERT_NULL(config_model_config_at(3));
}

void test_config_model_configs_load_order_and_optional_fields(void) {
    /* Accessors are safe before init. */
    TEST_ASSERT_EQUAL((size_t)0, config_model_config_count());
    TEST_ASSERT_NULL(config_model_config_at(0));
    TEST_ASSERT_NULL(config_find_model_config("local-qwen"));
    TEST_ASSERT_NULL(config_find_model_config(NULL));

    write_test_config_file(kThreeModelConfigs);
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));

    assert_three_model_configs();

    const model_config_t *found = config_find_model_config("openai-frontier");
    TEST_ASSERT_NOT_NULL(found);
    TEST_ASSERT_EQUAL_STRING("gpt-5.2-2025-12-11", found->model);
    TEST_ASSERT_NULL(config_find_model_config("Openai-Frontier"));
    TEST_ASSERT_NULL(config_find_model_config("missing"));
}

void test_config_model_configs_invalid_entries_skipped(void) {
    const char *json =
        "{"
        "\"model_configs\": {"
        "\"bad\": \"x\","
        "\"nomodel\": {\"api_url\": \"https://example.com\"},"
        "\"badmodel\": {\"model\": 123},"
        "\"badurl\": {\"model\": \"m\", \"api_url\": 42},"
        "\"zero_window\": {\"model\": \"m\", \"context_window\": 0},"
        "\"neg_window\": {\"model\": \"m\", \"context_window\": -5},"
        "\"string_window\": {\"model\": \"m\", \"context_window\": \"big\"},"
        "\"valid\": {\"model\": \"good-model\", \"context_window\": 4096}"
        "}}";
    write_test_config_file(json);
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));

    TEST_ASSERT_EQUAL((size_t)1, config_model_config_count());
    const model_config_t *valid = config_find_model_config("valid");
    TEST_ASSERT_NOT_NULL(valid);
    TEST_ASSERT_EQUAL_STRING("good-model", valid->model);
    TEST_ASSERT_EQUAL(4096, valid->context_window);
    TEST_ASSERT_NULL(valid->api_url);

    const char *invalid[] = {
        "bad", "nomodel", "badmodel", "badurl",
        "zero_window", "neg_window", "string_window",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
        TEST_ASSERT_NULL(config_find_model_config(invalid[i]));
    }
}

void test_config_model_configs_codex_url_skipped(void) {
    const char *json =
        "{"
        "\"model_configs\": {"
        "\"codex\": {\"model\": \"gpt-5.2-codex\", \"api_url\": \"https://chatgpt.com/backend-api/codex/responses\"},"
        "\"normal\": {\"model\": \"gpt-5-mini-2025-08-07\"}"
        "}}";
    write_test_config_file(json);
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));

    TEST_ASSERT_EQUAL((size_t)1, config_model_config_count());
    TEST_ASSERT_NULL(config_find_model_config("codex"));
    const model_config_t *normal = config_find_model_config("normal");
    TEST_ASSERT_NOT_NULL(normal);
    TEST_ASSERT_EQUAL_STRING("gpt-5-mini-2025-08-07", normal->model);
}

void test_config_model_configs_replaces_previous_list(void) {
    write_test_config_file(
        "{\"model_configs\": {"
        "\"one\": {\"model\": \"first\"},"
        "\"two\": {\"model\": \"second\"}"
        "}}");
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL((size_t)2, config_model_config_count());

    write_test_config_file(
        "{\"model_configs\": {"
        "\"three\": {\"model\": \"third\"}"
        "}}");
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));

    TEST_ASSERT_EQUAL((size_t)1, config_model_config_count());
    TEST_ASSERT_NULL(config_find_model_config("one"));
    TEST_ASSERT_NULL(config_find_model_config("two"));
    const model_config_t *third = config_find_model_config("three");
    TEST_ASSERT_NOT_NULL(third);
    TEST_ASSERT_EQUAL_STRING("third", third->model);
}

void test_config_model_configs_save_round_trip(void) {
    /* A save with no entries writes no model_configs key. */
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL((size_t)0, config_model_config_count());
    TEST_ASSERT_EQUAL(0, config_save_to_file("test_config.json"));
    char saved[8192];
    read_test_config_file(saved, sizeof(saved));
    TEST_ASSERT_NULL(strstr(saved, "model_configs"));

    write_test_config_file(kThreeModelConfigs);
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(0, config_save_to_file("test_config.json"));
    read_test_config_file(saved, sizeof(saved));
    TEST_ASSERT_NOT_NULL(strstr(saved, "\"model_configs\""));
    /* Unset fields are not synthesised: one entry window, two entry api_urls
     * (plus the top-level api_url). */
    TEST_ASSERT_EQUAL((size_t)1, count_occurrences(saved, "\"context_window\":\t131072"));
    TEST_ASSERT_EQUAL((size_t)3, count_occurrences(saved, "\"api_url\""));

    config_cleanup();
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    assert_three_model_configs();
}

void test_config_model_configs_resolve_named_before_raw(void) {
    write_test_config_file(
        "{\"model_configs\": {"
        "\"local-qwen\": {\"model\": \"qwen3-27b\"}"
        "}}");
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));

    TEST_ASSERT_EQUAL_STRING("qwen3-27b", config_resolve_model("local-qwen"));
    TEST_ASSERT_EQUAL_STRING("qwen3-27b", config_resolve_model("qwen3-27b"));
    TEST_ASSERT_EQUAL_STRING("Local-Qwen", config_resolve_model("Local-Qwen"));
    TEST_ASSERT_NULL(config_resolve_model(NULL));
}

void test_config_cleanup_frees_model_configs(void) {
    write_test_config_file(kThreeModelConfigs);
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL((size_t)3, config_model_config_count());

    config_cleanup();
    TEST_ASSERT_NULL(config_get());
    TEST_ASSERT_EQUAL((size_t)0, config_model_config_count());
    TEST_ASSERT_NULL(config_model_config_at(0));
    TEST_ASSERT_NULL(config_find_model_config("local-qwen"));
}

void test_config_subagent_timeout(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(3600, config_get_int("subagent_timeout", -1));

    /* 0 disables the timeout and must be honoured from the config file. */
    write_test_config_file("{\"subagent_timeout\": 0}");
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(0, config_get_int("subagent_timeout", -1));

    /* A positive value is used as given, past the old 1h cap too. */
    write_test_config_file("{\"subagent_timeout\": 7200}");
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(7200, config_get_int("subagent_timeout", -1));

    /* Negative values are ignored, keeping the current value. */
    write_test_config_file("{\"subagent_timeout\": -5}");
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(7200, config_get_int("subagent_timeout", -1));

    /* From a fresh default, a negative value leaves the default in place. */
    config_cleanup();
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(3600, config_get_int("subagent_timeout", -1));

    /* Fractional values are ignored rather than truncating to 0 or 5. */
    write_test_config_file("{\"subagent_timeout\": 0.5}");
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL(3600, config_get_int("subagent_timeout", -1));
}

void test_config_set_subagent_timeout_strict_parse(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(3600, config_get_int("subagent_timeout", -1));

    /* 0 disables the timeout, a positive integer is used as given. */
    TEST_ASSERT_EQUAL(0, config_set("subagent_timeout", "0"));
    TEST_ASSERT_EQUAL(0, config_get_int("subagent_timeout", -1));
    TEST_ASSERT_EQUAL(0, config_set("subagent_timeout", "7200"));
    TEST_ASSERT_EQUAL(7200, config_get_int("subagent_timeout", -1));

    /* Fractions, garbage, negatives and out-of-range values are ignored and
     * leave the current value unchanged rather than truncating to 0. */
    TEST_ASSERT_EQUAL(0, config_set("subagent_timeout", "1.5"));
    TEST_ASSERT_EQUAL(7200, config_get_int("subagent_timeout", -1));
    TEST_ASSERT_EQUAL(0, config_set("subagent_timeout", "abc"));
    TEST_ASSERT_EQUAL(7200, config_get_int("subagent_timeout", -1));
    TEST_ASSERT_EQUAL(0, config_set("subagent_timeout", ""));
    TEST_ASSERT_EQUAL(7200, config_get_int("subagent_timeout", -1));
    TEST_ASSERT_EQUAL(0, config_set("subagent_timeout", "-1"));
    TEST_ASSERT_EQUAL(7200, config_get_int("subagent_timeout", -1));
    TEST_ASSERT_EQUAL(0, config_set("subagent_timeout", "99999999999999999999"));
    TEST_ASSERT_EQUAL(7200, config_get_int("subagent_timeout", -1));
    TEST_ASSERT_EQUAL(0, config_set("subagent_timeout", "2147483648"));
    TEST_ASSERT_EQUAL(7200, config_get_int("subagent_timeout", -1));

    /* INT_MAX itself is accepted. */
    TEST_ASSERT_EQUAL(0, config_set("subagent_timeout", "2147483647"));
    TEST_ASSERT_EQUAL(INT_MAX, config_get_int("subagent_timeout", -1));
}

void test_config_init_existing_does_not_create_config_file(void) {
    char path[512];
    snprintf(path, sizeof(path), "%s/config.json", g_test_home);
    unlink(path);

    /* config_init_existing() reads the environment but writes no default
     * file, even with an API key set (which config_init() would save). */
    setenv("OPENAI_API_KEY", "sk-env-test", 1);
    TEST_ASSERT_EQUAL(0, config_init_existing());
    TEST_ASSERT_TRUE(access(path, F_OK) != 0);
    agent_config_t *config = config_get();
    TEST_ASSERT_NOT_NULL(config);
    TEST_ASSERT_EQUAL_STRING("sk-env-test", config->openai_api_key);

    /* A second call is a no-op: the loaded config stays as it is. */
    setenv("ANTHROPIC_API_KEY", "ak-env-test", 1);
    TEST_ASSERT_EQUAL(0, config_init_existing());
    TEST_ASSERT_NULL(config_get()->anthropic_api_key);

    /* An existing $SCAFFOLD_HOME/config.json is read like config_init() reads
     * it. */
    FILE *f = fopen(path, "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("{\"model\": \"from-existing\"}", f);
    fclose(f);
    config_cleanup();
    TEST_ASSERT_EQUAL(0, config_init_existing());
    TEST_ASSERT_EQUAL_STRING("from-existing", config_get_string("model"));

    /* config_init() itself still generates the default file when there is
     * none. */
    unlink(path);
    config_cleanup();
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, access(path, F_OK));
}

void test_config_plugin_unrestricted_entries(void) {
    TEST_ASSERT_EQUAL(0, config_init());

    write_test_config_file(
        "{\"plugin_unrestricted\":[\"custom\",7,\"\",\"a/b\",\"media\"]}");
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    agent_config_t *config = config_get();
    TEST_ASSERT_NOT_NULL(config);
    TEST_ASSERT_EQUAL((size_t)2, config->plugin_unrestricted_count);
    TEST_ASSERT_EQUAL_STRING("custom", config->plugin_unrestricted[0]);
    TEST_ASSERT_EQUAL_STRING("media", config->plugin_unrestricted[1]);

    /* A value that is not an array is ignored, as invalid entries are. */
    write_test_config_file("{\"plugin_unrestricted\": \"custom\"}");
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL((size_t)2, config_get()->plugin_unrestricted_count);

    /* The array is saved and read back. */
    TEST_ASSERT_EQUAL(0, config_save_to_file("test_config.json"));
    char saved[4096];
    read_test_config_file(saved, sizeof(saved));
    TEST_ASSERT_NOT_NULL(strstr(saved, "\"custom\""));
    TEST_ASSERT_NOT_NULL(strstr(saved, "\"media\""));
    config_cleanup();
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL((size_t)2, config_get()->plugin_unrestricted_count);
}

/* media_transport: auto|raw|png; an invalid value is warned about and left
 * as it was; the value saves and loads back. */
void test_config_media_transport(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_NULL(config_get_string("media_transport"));

    write_test_config_file("{\"media_transport\":\"png\"}");
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL_STRING("png", config_get_string("media_transport"));

    TEST_ASSERT_EQUAL(0, config_save_to_file("test_config.json"));
    char saved[4096];
    read_test_config_file(saved, sizeof(saved));
    TEST_ASSERT_NOT_NULL(strstr(saved, "\"media_transport\""));
    TEST_ASSERT_NOT_NULL(strstr(saved, "\"png\""));

    write_test_config_file("{\"media_transport\":\"bogus\"}");
    TEST_ASSERT_EQUAL(0, config_load_from_file("test_config.json"));
    TEST_ASSERT_EQUAL_STRING("png", config_get_string("media_transport"));

    TEST_ASSERT_EQUAL(0, config_set("media_transport", "raw"));
    TEST_ASSERT_EQUAL_STRING("raw", config_get_string("media_transport"));
    TEST_ASSERT_EQUAL(0, config_set("media_transport", "auto"));
    TEST_ASSERT_EQUAL_STRING("auto", config_get_string("media_transport"));
    /* An invalid value is warned about and ignored. */
    TEST_ASSERT_EQUAL(0, config_set("media_transport", "gif"));
    TEST_ASSERT_EQUAL_STRING("auto", config_get_string("media_transport"));
    config_cleanup();
    TEST_ASSERT_EQUAL(0, config_init());
    TEST_ASSERT_NULL(config_get_string("media_transport"));
    config_cleanup();
}

int main(void) {
    UNITY_BEGIN();
    
    RUN_TEST(test_config_init_with_defaults);
    RUN_TEST(test_config_init_with_anthropic_config);
    RUN_TEST(test_config_load_from_json_file);
    RUN_TEST(test_config_save_to_json_file);
    RUN_TEST(test_config_local_override_priority);
    RUN_TEST(test_config_get_string);
    RUN_TEST(test_config_get_int);
    RUN_TEST(test_config_set_invalid_key);
    RUN_TEST(test_config_set_api_max_retries);
    RUN_TEST(test_config_anthropic_api_key_selection);
    RUN_TEST(test_config_openai_api_key_selection);
    RUN_TEST(test_config_api_key_expands_env_reference);
    RUN_TEST(test_config_load_nonexistent_file);
    RUN_TEST(test_config_save_invalid_path);
    RUN_TEST(test_config_enable_streaming_default);
    RUN_TEST(test_config_enable_streaming_load_from_file);
    RUN_TEST(test_config_enable_streaming_save_to_file);
    RUN_TEST(test_config_get_bool_nonexistent_key);
    RUN_TEST(test_config_tier_keys_absent);
    RUN_TEST(test_config_models_section_ignored_and_dropped_on_save);
    RUN_TEST(test_config_resolve_model_raw_id);
    RUN_TEST(test_config_resolve_model_null);
    RUN_TEST(test_config_shell_max_timeout);
    RUN_TEST(test_config_check_timeout_defaults_to_shell_max_timeout);
    RUN_TEST(test_config_check_output_tail_bytes);
    RUN_TEST(test_config_theme_color_keybindings);
    RUN_TEST(test_config_model_configs_load_order_and_optional_fields);
    RUN_TEST(test_config_model_configs_invalid_entries_skipped);
    RUN_TEST(test_config_model_configs_codex_url_skipped);
    RUN_TEST(test_config_model_configs_replaces_previous_list);
    RUN_TEST(test_config_model_configs_save_round_trip);
    RUN_TEST(test_config_model_configs_resolve_named_before_raw);
    RUN_TEST(test_config_cleanup_frees_model_configs);
    RUN_TEST(test_config_subagent_timeout);
    RUN_TEST(test_config_set_subagent_timeout_strict_parse);
    RUN_TEST(test_config_init_existing_does_not_create_config_file);
    RUN_TEST(test_config_plugin_unrestricted_entries);
    RUN_TEST(test_config_media_transport);

    return UNITY_END();
}
