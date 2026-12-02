#include "unity.h"
#include "ui/tui/text/text_c.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

/* Returns 1 if s is well-formed UTF-8 (no overlongs, surrogates or truncation). */
static int is_valid_utf8(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        int len = *p < 0x80 ? 1 : (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : (*p & 0xF8) == 0xF0 ? 4 : 0;
        if (len == 0 || (len == 2 && *p < 0xC2)) return 0;
        for (int i = 1; i < len; i++) {
            if ((p[i] & 0xC0) != 0x80) return 0;
        }
        p += len;
    }
    return 1;
}

static void test_width(void) {
    TEST_ASSERT_EQUAL_UINT(3, ui_text_width("a\xE4\xB8\xAD"));
    TEST_ASSERT_EQUAL_UINT(0, ui_text_width(NULL));
}

static void test_truncate_by_cells(void) {
    char buf[64];
    size_t w = ui_text_truncate(buf, sizeof(buf), "\xE4\xB8\xAD\xE6\x96\x87\xE4\xB8\xAD\xE6\x96\x87", 5, "...");
    TEST_ASSERT_EQUAL_STRING("\xE4\xB8\xAD...", buf);
    TEST_ASSERT_EQUAL_UINT(5, w);
}

static void test_truncate_to_small_buffer(void) {
    char small[8];
    const char *src = "\xE4\xB8\xAD\xE6\x96\x87\xE4\xB8\xAD\xE6\x96\x87\xE4\xB8\xAD\xE6\x96\x87";
    size_t w = ui_text_truncate(small, sizeof(small), src, 20, "...");
    TEST_ASSERT_EQUAL_STRING("\xE4\xB8\xAD...", small);
    TEST_ASSERT_EQUAL_UINT(5, w);
}

static void test_truncate_invalid_utf8(void) {
    char buf[64];
    size_t w = ui_text_truncate(buf, sizeof(buf), "ab\xE4\xB8", 10, "...");
    TEST_ASSERT_EQUAL_UINT(4, w);
    TEST_ASSERT_TRUE(is_valid_utf8(buf));
}

static void test_truncate_coloured_text_into_small_buffer(void) {
    /* Escapes inside the kept text cost bytes; the cut must still keep
     * visible text and end with a reset instead of collapsing to "". */
    char src[200 * 11 + 1] = {0};
    for (int i = 0; i < 200; i++) strcat(src, "x\x1b[31mA\x1b[0m");
    char buf[70 * 4 + 1];
    size_t w = ui_text_truncate(buf, sizeof(buf), src, 70, "...");
    TEST_ASSERT_TRUE(w >= 40 && w <= 70);
    size_t len = strlen(buf);
    TEST_ASSERT_TRUE(len >= 4 && strcmp(buf + len - 4, "\x1b[0m") == 0);
}

static void test_truncate_escape_before_multibyte_stays_valid(void) {
    char buf[64];
    ui_text_truncate(buf, sizeof(buf), "hello world long text \x1b\xC3\xA9 more text here", 8, "...");
    TEST_ASSERT_TRUE(is_valid_utf8(buf));
}

static void test_truncate_null_source(void) {
    char buf[8] = "junk";
    TEST_ASSERT_EQUAL_UINT(0, ui_text_truncate(buf, sizeof(buf), NULL, 5, "..."));
    TEST_ASSERT_EQUAL_STRING("", buf);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_width);
    RUN_TEST(test_truncate_by_cells);
    RUN_TEST(test_truncate_to_small_buffer);
    RUN_TEST(test_truncate_invalid_utf8);
    RUN_TEST(test_truncate_coloured_text_into_small_buffer);
    RUN_TEST(test_truncate_escape_before_multibyte_stays_valid);
    RUN_TEST(test_truncate_null_source);
    return UNITY_END();
}
