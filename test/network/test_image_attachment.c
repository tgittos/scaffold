#include "network/api_common.h"
#include "network/image_attachment.h"
#include "session/conversation_tracker.h"
#include "llm/llm_provider.h"
#include "util/config.h"
#include "unity.h"
#include <cJSON.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Minimal valid PNG: 8-byte signature + IHDR + IEND */
static const unsigned char TINY_PNG[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, /* PNG signature */
    0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, /* IHDR chunk */
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, /* 1x1 pixel */
    0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, /* RGB, CRC */
    0xDE, 0x00, 0x00, 0x00, 0x0C, 0x49, 0x44, 0x41, /* IDAT chunk */
    0x54, 0x08, 0xD7, 0x63, 0xF8, 0xCF, 0xC0, 0x00, /* compressed */
    0x00, 0x00, 0x02, 0x00, 0x01, 0xE2, 0x21, 0xBC, /* data + CRC */
    0x33, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, /* IEND chunk */
    0x44, 0xAE, 0x42, 0x60, 0x82
};
#define TINY_PNG_SIZE sizeof(TINY_PNG)

static char test_png_path[256];
static char test_jpg_path[256];

void setUp(void) {
    snprintf(test_png_path, sizeof(test_png_path), "/tmp/test_image_XXXXXX.png");
    int fd = mkstemps(test_png_path, 4);
    if (fd >= 0) {
        write(fd, TINY_PNG, TINY_PNG_SIZE);
        close(fd);
    }

    snprintf(test_jpg_path, sizeof(test_jpg_path), "/tmp/test_image_XXXXXX.jpg");
    fd = mkstemps(test_jpg_path, 4);
    if (fd >= 0) {
        write(fd, TINY_PNG, TINY_PNG_SIZE);
        close(fd);
    }
}

void tearDown(void) {
    remove(test_png_path);
    remove(test_jpg_path);
    api_common_clear_pending_images();
}

void test_no_images(void) {
    ImageParseResult result;
    TEST_ASSERT_EQUAL(0, image_attachment_parse("Hello world", &result));
    TEST_ASSERT_EQUAL(0, result.count);
    TEST_ASSERT_NOT_NULL(result.cleaned_text);
    TEST_ASSERT_EQUAL_STRING("Hello world", result.cleaned_text);
    image_attachment_cleanup(&result);
}

void test_single_image(void) {
    char input[512];
    snprintf(input, sizeof(input), "Look at @%s please", test_png_path);

    ImageParseResult result;
    TEST_ASSERT_EQUAL(0, image_attachment_parse(input, &result));
    TEST_ASSERT_EQUAL(1, result.count);
    TEST_ASSERT_NOT_NULL(result.items[0].filename);
    TEST_ASSERT_NOT_NULL(result.items[0].mime_type);
    TEST_ASSERT_EQUAL_STRING("image/png", result.items[0].mime_type);
    TEST_ASSERT_NOT_NULL(result.items[0].base64_data);
    TEST_ASSERT_TRUE(strlen(result.items[0].base64_data) > 0);

    /* Cleaned text should have [image: filename] placeholder */
    TEST_ASSERT_NOT_NULL(strstr(result.cleaned_text, "[image:"));
    TEST_ASSERT_NULL(strstr(result.cleaned_text, "@"));

    image_attachment_cleanup(&result);
}

void test_multiple_images(void) {
    char input[1024];
    snprintf(input, sizeof(input), "Compare @%s and @%s", test_png_path, test_jpg_path);

    ImageParseResult result;
    TEST_ASSERT_EQUAL(0, image_attachment_parse(input, &result));
    TEST_ASSERT_EQUAL(2, result.count);
    TEST_ASSERT_EQUAL_STRING("image/png", result.items[0].mime_type);
    TEST_ASSERT_EQUAL_STRING("image/jpeg", result.items[1].mime_type);

    /* Both placeholders should be in cleaned text */
    char *first = strstr(result.cleaned_text, "[image:");
    TEST_ASSERT_NOT_NULL(first);
    char *second = strstr(first + 1, "[image:");
    TEST_ASSERT_NOT_NULL(second);

    image_attachment_cleanup(&result);
}

void test_missing_file(void) {
    ImageParseResult result;
    TEST_ASSERT_EQUAL(0, image_attachment_parse("Look at @nonexistent.png", &result));
    TEST_ASSERT_EQUAL(0, result.count);
    /* @nonexistent.png should remain in cleaned text as-is since we skip failed loads
       by advancing one char at a time */
    TEST_ASSERT_NOT_NULL(result.cleaned_text);
    image_attachment_cleanup(&result);
}

void test_non_image_at_ref(void) {
    ImageParseResult result;
    TEST_ASSERT_EQUAL(0, image_attachment_parse("Email @user about this", &result));
    TEST_ASSERT_EQUAL(0, result.count);
    TEST_ASSERT_EQUAL_STRING("Email @user about this", result.cleaned_text);
    image_attachment_cleanup(&result);
}

void test_mime_detection_png(void) {
    char input[512];
    snprintf(input, sizeof(input), "@%s", test_png_path);

    ImageParseResult result;
    TEST_ASSERT_EQUAL(0, image_attachment_parse(input, &result));
    TEST_ASSERT_EQUAL(1, result.count);
    TEST_ASSERT_EQUAL_STRING("image/png", result.items[0].mime_type);
    image_attachment_cleanup(&result);
}

void test_mime_detection_jpg(void) {
    char input[512];
    snprintf(input, sizeof(input), "@%s", test_jpg_path);

    ImageParseResult result;
    TEST_ASSERT_EQUAL(0, image_attachment_parse(input, &result));
    TEST_ASSERT_EQUAL(1, result.count);
    TEST_ASSERT_EQUAL_STRING("image/jpeg", result.items[0].mime_type);
    image_attachment_cleanup(&result);
}

void test_null_input(void) {
    ImageParseResult result;
    TEST_ASSERT_EQUAL(-1, image_attachment_parse(NULL, &result));
    TEST_ASSERT_EQUAL(-1, image_attachment_parse("text", NULL));
}

void test_openai_format(void) {
    char input[512];
    snprintf(input, sizeof(input), "Describe @%s", test_png_path);

    ImageParseResult result;
    TEST_ASSERT_EQUAL(0, image_attachment_parse(input, &result));
    TEST_ASSERT_EQUAL(1, result.count);

    api_common_set_pending_images(result.items, result.count);

    /* Build a minimal conversation and format with OpenAI formatter */
    ConversationHistory history;
    init_conversation_history(&history);

    char buffer[8192];
    int written = build_messages_json(buffer, sizeof(buffer), NULL, &history,
                                      result.cleaned_text, format_openai_message, 0);
    TEST_ASSERT_TRUE(written > 0);

    /* Verify OpenAI image_url format */
    TEST_ASSERT_NOT_NULL(strstr(buffer, "\"image_url\""));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "\"url\""));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "data:image/png;base64,"));

    cleanup_conversation_history(&history);
    api_common_clear_pending_images();
    image_attachment_cleanup(&result);
}

void test_anthropic_format(void) {
    char input[512];
    snprintf(input, sizeof(input), "Describe @%s", test_png_path);

    ImageParseResult result;
    TEST_ASSERT_EQUAL(0, image_attachment_parse(input, &result));
    TEST_ASSERT_EQUAL(1, result.count);

    api_common_set_pending_images(result.items, result.count);

    ConversationHistory history;
    init_conversation_history(&history);

    char buffer[8192];
    int written = build_messages_json(buffer, sizeof(buffer), NULL, &history,
                                      result.cleaned_text, format_anthropic_message, 1);
    TEST_ASSERT_TRUE(written > 0);

    /* Verify Anthropic image format */
    TEST_ASSERT_NOT_NULL(strstr(buffer, "\"type\":\"image\""));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "\"source\""));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "\"type\":\"base64\""));
    TEST_ASSERT_NOT_NULL(strstr(buffer, "\"media_type\":\"image/png\""));

    cleanup_conversation_history(&history);
    api_common_clear_pending_images();
    image_attachment_cleanup(&result);
}

void test_cleanup_idempotent(void) {
    ImageParseResult result;
    TEST_ASSERT_EQUAL(0, image_attachment_parse("no images here", &result));
    image_attachment_cleanup(&result);
    /* Second cleanup should not crash */
    image_attachment_cleanup(&result);
}

void test_at_sign_at_end_of_string(void) {
    ImageParseResult result;
    TEST_ASSERT_EQUAL(0, image_attachment_parse("trailing @", &result));
    TEST_ASSERT_EQUAL(0, result.count);
    TEST_ASSERT_EQUAL_STRING("trailing @", result.cleaned_text);
    image_attachment_cleanup(&result);
}

void test_empty_string(void) {
    ImageParseResult result;
    TEST_ASSERT_EQUAL(0, image_attachment_parse("", &result));
    TEST_ASSERT_EQUAL(0, result.count);
    TEST_ASSERT_EQUAL_STRING("", result.cleaned_text);
    image_attachment_cleanup(&result);
}


/* ---------- Images named by tool results ---------- */

static char tool_content[1024];

static const char *image_tool_result(const char *path) {
    snprintf(tool_content, sizeof(tool_content),
             "{\"success\": true, \"content\": \"[image: x.png]\", "
             "\"image\": {\"path\": \"%s\", \"mime_type\": \"image/png\"}}", path);
    return tool_content;
}

static cJSON *build_messages(const ConversationHistory *history, MessageFormatter formatter, int top_level) {
    size_t size = calculate_messages_buffer_size(NULL, history, NULL);
    char *buffer = malloc(size + 2);
    TEST_ASSERT_NOT_NULL(buffer);
    buffer[0] = '[';
    int written = build_messages_json(buffer + 1, size, NULL, history, NULL, formatter, top_level);
    TEST_ASSERT_TRUE_MESSAGE(written > 0, "build_messages_json failed");
    buffer[written + 1] = ']';
    buffer[written + 2] = '\0';
    cJSON *messages = cJSON_Parse(buffer);
    TEST_ASSERT_NOT_NULL_MESSAGE(messages, buffer);
    free(buffer);
    return messages;
}

void test_tool_result_image_loads(void) {
    ImageAttachment img = {0};
    TEST_ASSERT_EQUAL(0, image_attachment_from_tool_result(image_tool_result(test_png_path), &img));
    TEST_ASSERT_EQUAL_STRING("image/png", img.mime_type);
    TEST_ASSERT_TRUE(strlen(img.base64_data) > 0);
    image_attachment_free(&img);
}

void test_tool_result_without_image(void) {
    ImageAttachment img = {0};
    TEST_ASSERT_EQUAL(-1, image_attachment_from_tool_result("{\"success\": true, \"content\": \"hi\"}", &img));
    TEST_ASSERT_EQUAL(-1, image_attachment_from_tool_result("plain text", &img));
    TEST_ASSERT_EQUAL(-1, image_attachment_from_tool_result(image_tool_result("/nonexistent/x.png"), &img));
    TEST_ASSERT_NULL(img.base64_data);
}

void test_anthropic_tool_result_carries_image(void) {
    ConversationHistory history;
    init_conversation_history(&history);
    append_tool_message(&history, image_tool_result(test_png_path), "call_1", "read_file");

    cJSON *messages = build_messages(&history, format_anthropic_message, 1);
    cJSON *result = cJSON_GetArrayItem(cJSON_GetObjectItem(cJSON_GetArrayItem(messages, 0), "content"), 0);
    TEST_ASSERT_EQUAL_STRING("tool_result", cJSON_GetObjectItem(result, "type")->valuestring);
    cJSON *parts = cJSON_GetObjectItem(result, "content");
    TEST_ASSERT_TRUE(cJSON_IsArray(parts));
    TEST_ASSERT_EQUAL_STRING("text", cJSON_GetObjectItem(cJSON_GetArrayItem(parts, 0), "type")->valuestring);
    cJSON *image = cJSON_GetArrayItem(parts, 1);
    TEST_ASSERT_EQUAL_STRING("image", cJSON_GetObjectItem(image, "type")->valuestring);
    TEST_ASSERT_EQUAL_STRING("image/png",
        cJSON_GetObjectItem(cJSON_GetObjectItem(image, "source"), "media_type")->valuestring);

    cJSON_Delete(messages);
    cleanup_conversation_history(&history);
}

/* OpenAI chat tool messages are text-only, so images follow the whole batch. */
void test_openai_images_follow_tool_batch(void) {
    ConversationHistory history;
    init_conversation_history(&history);
    append_tool_message(&history, image_tool_result(test_png_path), "call_1", "read_file");
    append_tool_message(&history, "{\"success\": true}", "call_2", "shell");

    cJSON *messages = build_messages(&history, format_openai_message, 0);
    TEST_ASSERT_EQUAL_INT(3, cJSON_GetArraySize(messages));
    TEST_ASSERT_TRUE(cJSON_IsString(cJSON_GetObjectItem(cJSON_GetArrayItem(messages, 0), "content")));
    TEST_ASSERT_EQUAL_STRING("tool", cJSON_GetObjectItem(cJSON_GetArrayItem(messages, 1), "role")->valuestring);
    cJSON *user = cJSON_GetArrayItem(messages, 2);
    TEST_ASSERT_EQUAL_STRING("user", cJSON_GetObjectItem(user, "role")->valuestring);
    cJSON *parts = cJSON_GetObjectItem(user, "content");
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(parts));
    TEST_ASSERT_EQUAL_STRING("image_url", cJSON_GetObjectItem(cJSON_GetArrayItem(parts, 1), "type")->valuestring);

    cJSON_Delete(messages);
    cleanup_conversation_history(&history);
}

void test_codex_images_follow_tool_batch(void) {
    TEST_ASSERT_EQUAL(0, config_init());
    LLMProvider *provider = detect_provider_for_url(get_provider_registry(),
        "https://chatgpt.com/backend-api/codex/responses");
    TEST_ASSERT_NOT_NULL(provider);

    ConversationHistory history;
    init_conversation_history(&history);
    append_tool_message(&history, image_tool_result(test_png_path), "call_1", "read_file");
    char *payload = provider->build_request_json(provider, "test-model", NULL, &history, "", 100, NULL);
    cleanup_conversation_history(&history);
    TEST_ASSERT_NOT_NULL(payload);

    cJSON *root = cJSON_Parse(payload);
    cJSON *input = cJSON_GetObjectItem(root, "input");
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(input));
    cJSON *output = cJSON_GetArrayItem(input, 0);
    TEST_ASSERT_EQUAL_STRING("function_call_output", cJSON_GetObjectItem(output, "type")->valuestring);
    TEST_ASSERT_TRUE(cJSON_IsString(cJSON_GetObjectItem(output, "output")));
    cJSON *user = cJSON_GetArrayItem(input, 1);
    TEST_ASSERT_EQUAL_STRING("user", cJSON_GetObjectItem(user, "role")->valuestring);
    cJSON *image = cJSON_GetArrayItem(cJSON_GetObjectItem(user, "content"), 1);
    TEST_ASSERT_EQUAL_STRING("input_image", cJSON_GetObjectItem(image, "type")->valuestring);
    TEST_ASSERT_EQUAL(0, strncmp(cJSON_GetObjectItem(image, "image_url")->valuestring, "data:image/png;base64,", 22));

    cJSON_Delete(root);
    free(payload);
    config_cleanup();
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_no_images);
    RUN_TEST(test_single_image);
    RUN_TEST(test_multiple_images);
    RUN_TEST(test_missing_file);
    RUN_TEST(test_non_image_at_ref);
    RUN_TEST(test_mime_detection_png);
    RUN_TEST(test_mime_detection_jpg);
    RUN_TEST(test_null_input);
    RUN_TEST(test_openai_format);
    RUN_TEST(test_anthropic_format);
    RUN_TEST(test_cleanup_idempotent);
    RUN_TEST(test_at_sign_at_end_of_string);
    RUN_TEST(test_empty_string);
    RUN_TEST(test_tool_result_image_loads);
    RUN_TEST(test_tool_result_without_image);
    RUN_TEST(test_anthropic_tool_result_carries_image);
    RUN_TEST(test_openai_images_follow_tool_batch);
    RUN_TEST(test_codex_images_follow_tool_batch);
    return UNITY_END();
}
