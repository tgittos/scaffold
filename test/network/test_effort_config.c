/*
 * Test: "effort" config key mapped onto each provider's request payload
 *
 * effort unset (default) must leave the request JSON unchanged; a valid
 * value is mapped to the provider-specific field; an invalid value is
 * rejected (one warning, config_get_string("effort") stays unset) so
 * nothing is sent.
 */

#include "unity.h"
#include "llm/llm_provider.h"
#include "llm/providers/codex_provider.h"
#include "network/api_common.h"
#include "session/conversation_tracker.h"
#include "tools/tools_system.h"
#include "util/app_home.h"
#include "util/config.h"
#include <cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void setUp(void) {
    app_home_init(NULL);
    TEST_ASSERT_EQUAL(0, config_init());
}

void tearDown(void) {
    config_cleanup();
    app_home_cleanup();
}

static char* build_payload(int system_at_top_level) {
    ConversationHistory conv;
    init_conversation_history(&conv);
    char* payload = build_json_payload_common("test-model", NULL, &conv,
                                               "hi", "max_tokens", 100,
                                               NULL,
                                               system_at_top_level ? format_anthropic_message
                                                                    : format_openai_message,
                                               system_at_top_level);
    cleanup_conversation_history(&conv);
    return payload;
}

void test_effort_unset_leaves_payload_unchanged(void) {
    TEST_ASSERT_NULL(config_get_string("effort"));

    char* anthropic_payload = build_payload(1);
    TEST_ASSERT_NOT_NULL(anthropic_payload);
    TEST_ASSERT_NULL(strstr(anthropic_payload, "output_config"));
    free(anthropic_payload);

    char* openai_payload = build_payload(0);
    TEST_ASSERT_NOT_NULL(openai_payload);
    TEST_ASSERT_NULL(strstr(openai_payload, "reasoning_effort"));
    free(openai_payload);
}

void test_effort_medium_maps_to_anthropic_output_config(void) {
    TEST_ASSERT_EQUAL(0, config_set("effort", "medium"));

    char* payload = build_payload(1);
    TEST_ASSERT_NOT_NULL(payload);

    cJSON* root = cJSON_Parse(payload);
    TEST_ASSERT_NOT_NULL(root);
    cJSON* output_config = cJSON_GetObjectItem(root, "output_config");
    TEST_ASSERT_NOT_NULL(output_config);
    cJSON* effort = cJSON_GetObjectItem(output_config, "effort");
    TEST_ASSERT_NOT_NULL(effort);
    TEST_ASSERT_EQUAL_STRING("medium", effort->valuestring);

    cJSON_Delete(root);
    free(payload);
}

void test_effort_medium_maps_to_openai_reasoning_effort(void) {
    TEST_ASSERT_EQUAL(0, config_set("effort", "medium"));

    char* payload = build_payload(0);
    TEST_ASSERT_NOT_NULL(payload);

    cJSON* root = cJSON_Parse(payload);
    TEST_ASSERT_NOT_NULL(root);
    cJSON* effort = cJSON_GetObjectItem(root, "reasoning_effort");
    TEST_ASSERT_NOT_NULL(effort);
    TEST_ASSERT_EQUAL_STRING("medium", effort->valuestring);

    cJSON_Delete(root);
    free(payload);
}

void test_effort_medium_maps_to_codex_reasoning_effort(void) {
    TEST_ASSERT_EQUAL(0, config_set("effort", "medium"));

    ProviderRegistry* registry = get_provider_registry();
    LLMProvider* provider = detect_provider_for_url(registry,
        "https://chatgpt.com/backend-api/codex/responses");
    TEST_ASSERT_NOT_NULL(provider);

    ConversationHistory conv;
    init_conversation_history(&conv);
    char* payload = provider->build_request_json(provider, "test-model", NULL, &conv,
                                                  "hi", 100, NULL);
    cleanup_conversation_history(&conv);
    TEST_ASSERT_NOT_NULL(payload);

    cJSON* root = cJSON_Parse(payload);
    TEST_ASSERT_NOT_NULL(root);
    cJSON* reasoning = cJSON_GetObjectItem(root, "reasoning");
    TEST_ASSERT_NOT_NULL(reasoning);
    cJSON* effort = cJSON_GetObjectItem(reasoning, "effort");
    TEST_ASSERT_NOT_NULL(effort);
    TEST_ASSERT_EQUAL_STRING("medium", effort->valuestring);

    cJSON_Delete(root);
    free(payload);
}

void test_effort_invalid_value_rejected_with_nothing_sent(void) {
    TEST_ASSERT_EQUAL(0, config_set("effort", "bogus"));
    TEST_ASSERT_NULL_MESSAGE(config_get_string("effort"),
                             "an invalid effort value must not be stored");

    char* anthropic_payload = build_payload(1);
    TEST_ASSERT_NOT_NULL(anthropic_payload);
    TEST_ASSERT_NULL(strstr(anthropic_payload, "output_config"));
    free(anthropic_payload);

    char* openai_payload = build_payload(0);
    TEST_ASSERT_NOT_NULL(openai_payload);
    TEST_ASSERT_NULL(strstr(openai_payload, "reasoning_effort"));
    free(openai_payload);
}

void test_effort_invalid_value_in_config_file_is_ignored(void) {
    FILE* f = fopen("test_effort_config.json", "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("{\"effort\": \"bogus\"}", f);
    fclose(f);

    TEST_ASSERT_EQUAL(0, config_load_from_file("test_effort_config.json"));
    TEST_ASSERT_NULL(config_get_string("effort"));

    unlink("test_effort_config.json");
}

void test_effort_valid_value_round_trips_through_config_file(void) {
    FILE* f = fopen("test_effort_config.json", "w");
    TEST_ASSERT_NOT_NULL(f);
    fputs("{\"effort\": \"high\"}", f);
    fclose(f);

    TEST_ASSERT_EQUAL(0, config_load_from_file("test_effort_config.json"));
    TEST_ASSERT_EQUAL_STRING("high", config_get_string("effort"));

    unlink("test_effort_config.json");
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_effort_unset_leaves_payload_unchanged);
    RUN_TEST(test_effort_medium_maps_to_anthropic_output_config);
    RUN_TEST(test_effort_medium_maps_to_openai_reasoning_effort);
    RUN_TEST(test_effort_medium_maps_to_codex_reasoning_effort);
    RUN_TEST(test_effort_invalid_value_rejected_with_nothing_sent);
    RUN_TEST(test_effort_invalid_value_in_config_file_is_ignored);
    RUN_TEST(test_effort_valid_value_round_trips_through_config_file);
    return UNITY_END();
}
