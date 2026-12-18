/* speak plugin core: config, text cleanup, chunking, request body. */
#include "unity/unity.h"
#include "../../plugins/speak/speak.h"
#include <cJSON.h>
#include <stdlib.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static void assert_clean(const char *in, const char *want) {
    char *got = speak_clean_text(in);
    TEST_ASSERT_NOT_NULL_MESSAGE(got, in);
    TEST_ASSERT_EQUAL_STRING(want, got);
    free(got);
}

static void assert_clean_null(const char *in) {
    char *got = speak_clean_text(in);
    TEST_ASSERT_NULL_MESSAGE(got, in);
    free(got);
}

static void test_config_defaults(void) {
    SpeakConfig c;
    speak_config_defaults(&c);
    TEST_ASSERT_EQUAL_STRING("http://127.0.0.1:17801/v1/audio/speech", c.endpoint);
    TEST_ASSERT_EQUAL_STRING("mlx-community--Kokoro-82M-bf16", c.model);
    TEST_ASSERT_EQUAL_STRING("af_heart", c.voice);
    TEST_ASSERT_TRUE(1.0 == c.speed);
    TEST_ASSERT_EQUAL_STRING("", c.api_key);
    TEST_ASSERT_EQUAL_INT(25, c.max_time);
    TEST_ASSERT_EQUAL_STRING("", c.response_format);
    TEST_ASSERT_EQUAL_STRING("wav", speak_chunk_ext(&c));
}

static void test_response_format(void) {
    SpeakConfig c;
    speak_config_defaults(&c);
    char *body = speak_request_body(&c, "hi");
    cJSON *j = cJSON_Parse(body);
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(j, "response_format"), "unset must send none");
    cJSON_Delete(j);
    free(body);
    speak_config_parse_line(&c, "response_format=mp3");
    TEST_ASSERT_EQUAL_STRING("mp3", speak_chunk_ext(&c));
    body = speak_request_body(&c, "hi");
    j = cJSON_Parse(body);
    TEST_ASSERT_EQUAL_STRING("mp3", cJSON_GetObjectItem(j, "response_format")->valuestring);
    cJSON_Delete(j);
    free(body);
    const char *bad[] = {"response_format=pcm", "response_format=flac", "response_format=MP3"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) speak_config_parse_line(&c, bad[i]);
    TEST_ASSERT_EQUAL_STRING("mp3", c.response_format);
    speak_config_parse_line(&c, "response_format=wav");
    TEST_ASSERT_EQUAL_STRING("wav", c.response_format);
    speak_config_parse_line(&c, "response_format=");
    TEST_ASSERT_EQUAL_STRING("", c.response_format);
}

static void test_config_parse_overrides(void) {
    SpeakConfig c;
    speak_config_defaults(&c);
    speak_config_parse_line(&c, " voice = bm_george \n");
    speak_config_parse_line(&c, "speed=1.5");
    speak_config_parse_line(&c, "max_time=20");
    speak_config_parse_line(&c, "api_key=sk-1");
    speak_config_parse_line(&c, "# voice=zz");
    speak_config_parse_line(&c, "nope=1");
    TEST_ASSERT_EQUAL_STRING("bm_george", c.voice);
    TEST_ASSERT_TRUE(1.5 == c.speed);
    TEST_ASSERT_EQUAL_INT(20, c.max_time);
    TEST_ASSERT_EQUAL_STRING("sk-1", c.api_key);
    TEST_ASSERT_EQUAL_STRING("mlx-community--Kokoro-82M-bf16", c.model);
}

static void test_config_parse_rejects_bad_values(void) {
    const char *bad[] = {"speed=0.1", "speed=5", "speed=abc", "max_time=0", "max_time=-3", "max_time=26", "max_time=x"};
    SpeakConfig c;
    speak_config_defaults(&c);
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) speak_config_parse_line(&c, bad[i]);
    TEST_ASSERT_TRUE(1.0 == c.speed);
    TEST_ASSERT_EQUAL_INT(25, c.max_time);
    speak_config_parse_line(&c, "max_time=25");
    TEST_ASSERT_EQUAL_INT(25, c.max_time);
    speak_config_parse_line(&c, "max_time=1");
    TEST_ASSERT_EQUAL_INT(1, c.max_time);
}

static void test_config_notes(void) {
    SpeakConfig c;
    speak_config_defaults(&c);
    speak_config_parse_line(&c, "# comment");
    speak_config_parse_line(&c, "");
    speak_config_parse_line(&c, "speed=9");
    speak_config_parse_line(&c, "bogus=1");
    speak_config_parse_line(&c, "no equals here");
    speak_config_parse_line(&c, "max_time=x");
    speak_config_parse_line(&c, "response_format=pcm");
    speak_config_parse_line(&c, "voice=");
    TEST_ASSERT_EQUAL_STRING("speed=9 rejected, keeping 1\n"
                             "unknown key bogus\n"
                             "line 5 not understood\n"
                             "max_time=x rejected, keeping 25\n"
                             "response_format=pcm rejected, keeping unset\n"
                             "voice= rejected, keeping af_heart\n",
                             c.notes);
}

static void test_config_notes_never_hold_api_key(void) {
    SpeakConfig c;
    speak_config_defaults(&c);
    char line[800] = "api_key=";
    memset(line + 8, 'k', 600);
    line[608] = '\0';
    speak_config_parse_line(&c, line);
    speak_config_parse_line(&c, "api_key=sk-fine");
    speak_config_parse_line(&c, "api_kye=sk-secret");
    TEST_ASSERT_EQUAL_STRING("api_key rejected, keeping the previous key\n"
                             "unknown key api_kye\n",
                             c.notes);
    TEST_ASSERT_EQUAL_STRING("sk-fine", c.api_key);
}

static void test_config_long_line_note(void) {
    SpeakConfig c;
    speak_config_defaults(&c);
    speak_config_parse_line(&c, "voice=a");
    speak_config_skip_line(&c, "too long");
    speak_config_skip_line(&c, "has a NUL byte");
    speak_config_parse_line(&c, "voice=b");
    TEST_ASSERT_EQUAL_STRING("line 2 too long\nline 3 has a NUL byte\n", c.notes);
    TEST_ASSERT_EQUAL_STRING("b", c.voice);
}

static void assert_redacted(const char *url, const char *want) {
    char out[128];
    speak_redact_endpoint(url, out, sizeof(out));
    TEST_ASSERT_EQUAL_STRING_MESSAGE(want, out, url);
}

static void test_redact_endpoint(void) {
    assert_redacted("http://user:pw@host:1/v1", "http://host:1/v1");
    assert_redacted("http://host/v1", "http://host/v1");
    assert_redacted("alice:pw@host/x", "host/x");
    assert_redacted("http://host/v1#frag", "http://host/v1");
    assert_redacted("http://u:p@host?key=secret#f", "http://host");
    /* The text is only displayed, so ambiguity hides more: everything up to the last "@" goes. */
    assert_redacted("http://user:pa/ss@host", "http://host");
    assert_redacted("http://u:p#x@host", "http://host");
    assert_redacted("host?u=http://x@y", "y");
    assert_redacted("https://tok@host/p@q", "https://q");
    assert_redacted("http://host:1/v1?x=a@b", "http://b");
}

static void test_config_notes_redact_endpoint(void) {
    SpeakConfig c;
    speak_config_defaults(&c);
    snprintf(c.endpoint, sizeof(c.endpoint), "http://user:pw@host/v1?key=secret");
    speak_config_parse_line(&c, "endpoint=");
    TEST_ASSERT_EQUAL_STRING("endpoint= rejected, keeping http://host/v1\n", c.notes);
}

static void test_clean_inline_code_and_links(void) {
    assert_clean("Run `make check` then see [the docs](http://x/y).", "Run make check then see the docs.");
}

static void test_clean_code_block(void) {
    assert_clean("Before\n\n```c\nint x;\n```\n\nAfter", "Before\n\ncode block\n\nAfter");
}

static void test_clean_markdown_symbols(void) {
    char *got = speak_clean_text("# Title\n- **one**\n- _two_\n> quoted\n| a | b |");
    TEST_ASSERT_NOT_NULL(got);
    TEST_ASSERT_NULL(strpbrk(got, "#*_>|"));
    const char *words[] = {"Title", "one", "two", "quoted", "a", "b"};
    const char *p = got;
    for (int i = 0; i < 6; i++) {
        p = strstr(p, words[i]);
        TEST_ASSERT_NOT_NULL_MESSAGE(p, words[i]);
        p += strlen(words[i]);
    }
    free(got);
}

static void test_clean_keeps_snake_case(void) { assert_clean("use my_var_name now", "use my_var_name now"); }
static void test_clean_inline_triple_backticks(void) { assert_clean("```x``` text\nmore", "x text\nmore"); }
static void test_clean_fence_closes_with_same_char(void) {
    assert_clean("~~~\n```\nhidden\n~~~\nAfter", "code block\nAfter");
    assert_clean("```\n~~~\nhidden\n```\nAfter", "code block\nAfter");
}
static void test_clean_only_code(void) { assert_clean("```\nls\n```", "code block"); }
static void test_clean_only_url(void) { assert_clean("https://example.com/a?b=c", "link"); }

static void test_clean_only_punctuation(void) {
    assert_clean_null("---");
    assert_clean_null("***");
    assert_clean_null("  \n\n ");
    assert_clean_null("");
}

static void test_chunks_paragraphs(void) {
    int n = 0;
    char **c = speak_chunks("Hi there. More.\n\n  Second para.  \n\n\n\nThird", &n);
    TEST_ASSERT_EQUAL_INT(3, n);
    TEST_ASSERT_EQUAL_STRING("Hi there. More.", c[0]);
    TEST_ASSERT_EQUAL_STRING("Second para.", c[1]);
    TEST_ASSERT_EQUAL_STRING("Third", c[2]);
    speak_chunks_free(c, n);
}

static void test_chunks_empty(void) {
    int n = 7;
    TEST_ASSERT_NULL(speak_chunks("", &n));
    TEST_ASSERT_EQUAL_INT(0, n);
    n = 7;
    TEST_ASSERT_NULL(speak_chunks("\n\n", &n));
    TEST_ASSERT_EQUAL_INT(0, n);
}

static void test_request_body_escapes(void) {
    SpeakConfig c;
    speak_config_defaults(&c);
    const char *input = "say \"hi\"\n\\ ok \xF0\x9F\x8E\x89";
    char *body = speak_request_body(&c, input);
    TEST_ASSERT_NOT_NULL(body);
    cJSON *j = cJSON_Parse(body);
    TEST_ASSERT_NOT_NULL(j);
    TEST_ASSERT_EQUAL_STRING(input, cJSON_GetObjectItem(j, "input")->valuestring);
    TEST_ASSERT_EQUAL_STRING(c.model, cJSON_GetObjectItem(j, "model")->valuestring);
    TEST_ASSERT_EQUAL_STRING(c.voice, cJSON_GetObjectItem(j, "voice")->valuestring);
    TEST_ASSERT_TRUE(c.speed == cJSON_GetObjectItem(j, "speed")->valuedouble);
    cJSON_Delete(j);
    free(body);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_config_defaults);
    RUN_TEST(test_response_format);
    RUN_TEST(test_config_parse_overrides);
    RUN_TEST(test_config_parse_rejects_bad_values);
    RUN_TEST(test_config_notes);
    RUN_TEST(test_config_notes_never_hold_api_key);
    RUN_TEST(test_config_long_line_note);
    RUN_TEST(test_redact_endpoint);
    RUN_TEST(test_config_notes_redact_endpoint);
    RUN_TEST(test_clean_inline_code_and_links);
    RUN_TEST(test_clean_code_block);
    RUN_TEST(test_clean_markdown_symbols);
    RUN_TEST(test_clean_keeps_snake_case);
    RUN_TEST(test_clean_only_code);
    RUN_TEST(test_clean_only_url);
    RUN_TEST(test_clean_only_punctuation);
    RUN_TEST(test_clean_inline_triple_backticks);
    RUN_TEST(test_clean_fence_closes_with_same_char);
    RUN_TEST(test_chunks_paragraphs);
    RUN_TEST(test_chunks_empty);
    RUN_TEST(test_request_body_escapes);
    return UNITY_END();
}
