#include "unity.h"
#include "ui/tui/input/decoder.hpp"

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;

static std::vector<InputEvent> decode(std::string_view bytes) {
    Decoder d;
    d.feed(bytes, 0);
    return d.take();
}

static KeyEvent only_key(std::string_view bytes) {
    std::vector<InputEvent> ev = decode(bytes);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1, ev.size(), std::string(bytes).c_str());
    TEST_ASSERT_TRUE(std::holds_alternative<KeyEvent>(ev[0]));
    return std::get<KeyEvent>(ev[0]);
}

static void assert_key(KeyCode code, char32_t ch, Mods mods, const KeyEvent& k) {
    TEST_ASSERT_EQUAL_INT((int)code, (int)k.code);
    TEST_ASSERT_EQUAL_HEX32(ch, k.ch);
    TEST_ASSERT_TRUE(mods == k.mods);
}

static void test_plain_and_control_keys(void) {
    KeyEvent a = only_key("a");
    assert_key(KeyCode::Char, U'a', {}, a);
    TEST_ASSERT_EQUAL_STRING("a", a.text.c_str());
    assert_key(KeyCode::Char, U'a', {.ctrl = true}, only_key("\x01"));
    assert_key(KeyCode::Char, U'_', {.ctrl = true}, only_key("\x1f"));
    assert_key(KeyCode::Char, U' ', {.ctrl = true}, only_key(std::string_view("\0", 1)));
    assert_key(KeyCode::Enter, 0, {}, only_key("\r"));
    assert_key(KeyCode::Tab, 0, {}, only_key("\t"));
    assert_key(KeyCode::Backspace, 0, {}, only_key("\x7f"));
    assert_key(KeyCode::Char, U'b', {.alt = true}, only_key("\x1b" "b"));
    assert_key(KeyCode::Backspace, 0, {.alt = true}, only_key("\x1b\x7f"));
    assert_key(KeyCode::Enter, 0, {.alt = true}, only_key("\x1b\r"));
    assert_key(KeyCode::Char, 0x4E2D, {}, only_key("\xE4\xB8\xAD"));
}

static void test_csi_and_ss3(void) {
    assert_key(KeyCode::Up, 0, {}, only_key("\x1b[A"));
    assert_key(KeyCode::Right, 0, {.ctrl = true}, only_key("\x1b[1;5C"));
    assert_key(KeyCode::Delete, 0, {}, only_key("\x1b[3~"));
    assert_key(KeyCode::PageDown, 0, {}, only_key("\x1b[6~"));
    assert_key(KeyCode::F5, 0, {}, only_key("\x1b[15~"));
    assert_key(KeyCode::F1, 0, {}, only_key("\x1bOP"));
    assert_key(KeyCode::Home, 0, {}, only_key("\x1bOH"));
    assert_key(KeyCode::Tab, 0, {.shift = true}, only_key("\x1b[Z"));
    assert_key(KeyCode::Char, U'a', {.ctrl = true}, only_key("\x1b[97;5u"));
}

/* Modified Enter/Tab/Backspace in the two encodings terminals use when the
 * app asks for extended keys: Kitty CSI u, and xterm modifyOtherKeys ~. */
static void test_modified_enter_tab_backspace(void) {
    assert_key(KeyCode::Enter, 0, {.shift = true}, only_key("\x1b[13;2u"));
    assert_key(KeyCode::Enter, 0, {.alt = true}, only_key("\x1b[13;3u"));
    assert_key(KeyCode::Enter, 0, {}, only_key("\x1b[13;1u"));
    assert_key(KeyCode::Enter, 0, {.shift = true}, only_key("\x1b[13;2~"));
    assert_key(KeyCode::Enter, 0, {.ctrl = true}, only_key("\x1b[13;5~"));
    assert_key(KeyCode::Enter, 0, {}, only_key("\x1b[13;1~"));
    assert_key(KeyCode::Tab, 0, {.shift = true}, only_key("\x1b[9;2~"));
    assert_key(KeyCode::Backspace, 0, {.alt = true}, only_key("\x1b[127;3~"));
}

/* modifyOtherKeys level 2 also sends modified printable keys as
 * CSI <code>;<mods>~ (and Kitty CSI u does the same), so Shift+a must
 * arrive as a Char whose text inserts "A", not be dropped. Terminals
 * disagree on whether the code is the unshifted base (97) or the
 * shifted result (65); both spellings must decode the same. */
static void test_modified_ascii_keys(void) {
    KeyEvent k = only_key("\x1b[97;2~");
    assert_key(KeyCode::Char, U'a', {.shift = true}, k);
    TEST_ASSERT_EQUAL_STRING("A", k.text.c_str());

    k = only_key("\x1b[65;2~");
    assert_key(KeyCode::Char, U'a', {.shift = true}, k);
    TEST_ASSERT_EQUAL_STRING("A", k.text.c_str());

    /* Shifted codepoint with no shift flag (caps lock): still inserts. */
    k = only_key("\x1b[65;1~");
    assert_key(KeyCode::Char, U'A', {}, k);
    TEST_ASSERT_EQUAL_STRING("A", k.text.c_str());

    k = only_key("\x1b[97;3~");
    assert_key(KeyCode::Char, U'a', {.alt = true}, k);
    TEST_ASSERT_EQUAL_STRING("a", k.text.c_str());

    k = only_key("\x1b[49;2~");
    assert_key(KeyCode::Char, U'1', {.shift = true}, k);
    TEST_ASSERT_EQUAL_STRING("!", k.text.c_str());

    k = only_key("\x1b[33;2~");
    assert_key(KeyCode::Char, U'1', {.shift = true}, k);
    TEST_ASSERT_EQUAL_STRING("!", k.text.c_str());

    k = only_key("\x1b[45;2~");
    assert_key(KeyCode::Char, U'-', {.shift = true}, k);
    TEST_ASSERT_EQUAL_STRING("_", k.text.c_str());

    /* Ctrl+Shift: no insertable text, base ch. */
    k = only_key("\x1b[65;6u");
    assert_key(KeyCode::Char, U'a', {.shift = true, .ctrl = true}, k);
    TEST_ASSERT_EQUAL_STRING("", k.text.c_str());

    /* Non-ASCII CSI u encodes to UTF-8 text. */
    k = only_key("\x1b[233;1u");
    assert_key(KeyCode::Char, 0xE9, {}, k);
    TEST_ASSERT_EQUAL_STRING("\xC3\xA9", k.text.c_str());

    /* C1 controls and surrogates are not characters. */
    TEST_ASSERT_EQUAL_UINT(0, decode("\x1b[128;1u").size());
    TEST_ASSERT_EQUAL_UINT(0, decode("\x1b[55296;1u").size());

    /* A ~ code above printable range is still dropped. */
    TEST_ASSERT_EQUAL_UINT(0, decode("\x1b[11~").size());

    k = only_key("\x1b[32;2~");
    assert_key(KeyCode::Char, U' ', {.shift = true}, k);
    TEST_ASSERT_EQUAL_STRING(" ", k.text.c_str());

    /* Ctrl letters carry no insertable text, as plain control bytes do. */
    k = only_key("\x1b[97;5~");
    assert_key(KeyCode::Char, U'a', {.ctrl = true}, k);
    TEST_ASSERT_EQUAL_STRING("", k.text.c_str());

    /* The CSI u form fills text too. */
    k = only_key("\x1b[97;2u");
    assert_key(KeyCode::Char, U'a', {.shift = true}, k);
    TEST_ASSERT_EQUAL_STRING("A", k.text.c_str());

    k = only_key("\x1b[65;2u");
    assert_key(KeyCode::Char, U'a', {.shift = true}, k);
    TEST_ASSERT_EQUAL_STRING("A", k.text.c_str());
}

/* xterm's default modifyOtherKeys encoding is CSI 27;<mods>;<code>~
 * (Herdr sends this). */
static void test_modify_other_keys_27_form(void) {
    KeyEvent k = only_key("\x1b[27;2;72~");
    assert_key(KeyCode::Char, U'h', {.shift = true}, k);
    TEST_ASSERT_EQUAL_STRING("H", k.text.c_str());

    k = only_key("\x1b[27;2;104~");
    assert_key(KeyCode::Char, U'h', {.shift = true}, k);
    TEST_ASSERT_EQUAL_STRING("H", k.text.c_str());

    k = only_key("\x1b[27;5;99~");
    assert_key(KeyCode::Char, U'c', {.ctrl = true}, k);
    TEST_ASSERT_EQUAL_STRING("", k.text.c_str());

    assert_key(KeyCode::Char, U'd', {.ctrl = true}, only_key("\x1b[27;5;100~"));
    assert_key(KeyCode::Enter, 0, {.shift = true}, only_key("\x1b[27;2;13~"));
    assert_key(KeyCode::Tab, 0, {.shift = true}, only_key("\x1b[27;2;9~"));
    assert_key(KeyCode::Backspace, 0, {.alt = true}, only_key("\x1b[27;3;127~"));
    assert_key(KeyCode::Escape, 0, {.shift = true}, only_key("\x1b[27;2;27~"));

    TEST_ASSERT_EQUAL_UINT(0, decode("\x1b[27;2~").size());
}

static void test_paste_is_one_event(void) {
    std::vector<InputEvent> ev = decode("\x1b[200~a\nb\x1b[A\x1b[201~");
    TEST_ASSERT_EQUAL_UINT(1, ev.size());
    TEST_ASSERT_EQUAL_STRING("a\nb\x1b[A", std::get<PasteEvent>(ev[0]).text.c_str());
}

static void test_paste_split_across_feeds(void) {
    Decoder d;
    d.feed("\x1b[200~hel", 0);
    d.feed("lo\x1b[20", 1);
    d.feed("1~x", 2);
    std::vector<InputEvent> ev = d.take();
    TEST_ASSERT_EQUAL_UINT(2, ev.size());
    TEST_ASSERT_EQUAL_STRING("hello", std::get<PasteEvent>(ev[0]).text.c_str());
    TEST_ASSERT_EQUAL_STRING("x", std::get<KeyEvent>(ev[1]).text.c_str());
}

static void test_mouse_and_focus(void) {
    std::vector<InputEvent> ev = decode("\x1b[<0;5;3M\x1b[<64;1;1M\x1b[I\x1b[O");
    TEST_ASSERT_EQUAL_UINT(4, ev.size());
    const MouseEvent& m = std::get<MouseEvent>(ev[0]);
    TEST_ASSERT_EQUAL_INT(MouseEvent::Press, m.kind);
    TEST_ASSERT_TRUE((m.at == Point{4, 2}));
    TEST_ASSERT_EQUAL_INT(MouseEvent::WheelUp, std::get<MouseEvent>(ev[1]).kind);
    TEST_ASSERT_TRUE(std::get<FocusEvent>(ev[2]).gained);
    TEST_ASSERT_FALSE(std::get<FocusEvent>(ev[3]).gained);
}

static void test_unknown_sequences_dropped(void) {
    TEST_ASSERT_EQUAL_UINT(0, decode("\x1b[99X").size());
    std::vector<InputEvent> ev = decode("\x1b[99Xq");
    TEST_ASSERT_EQUAL_UINT(1, ev.size());
    TEST_ASSERT_EQUAL_STRING("q", std::get<KeyEvent>(ev[0]).text.c_str());
}

/* APC strings (kitty graphics replies) and DCS strings are terminal answers:
 * consumed through their terminator, never delivered as Alt+key. */
static void test_apc_and_dcs_are_strings(void) {
    std::vector<InputEvent> ev = decode("\x1b_Gi=31;OK\x1b\\");
    TEST_ASSERT_EQUAL_UINT(1, ev.size());
    TEST_ASSERT_TRUE(std::holds_alternative<ApcEvent>(ev[0]));
    TEST_ASSERT_EQUAL_STRING("Gi=31;OK", std::get<ApcEvent>(ev[0]).payload.c_str());

    /* Split across feeds, even inside the terminator. */
    Decoder d;
    d.feed("\x1b_Gi=31", 0);
    TEST_ASSERT_EQUAL_UINT(0, d.take().size());
    d.feed(";OK\x1b", 1);
    TEST_ASSERT_EQUAL_UINT(0, d.take().size());
    d.feed("\\", 2);
    ev = d.take();
    TEST_ASSERT_EQUAL_UINT(1, ev.size());
    TEST_ASSERT_TRUE(std::holds_alternative<ApcEvent>(ev[0]));
    TEST_ASSERT_EQUAL_STRING("Gi=31;OK", std::get<ApcEvent>(ev[0]).payload.c_str());

    /* BEL also ends an APC string. */
    ev = decode("\x1b_Ga=t\x07");
    TEST_ASSERT_EQUAL_UINT(1, ev.size());
    TEST_ASSERT_EQUAL_STRING("Ga=t", std::get<ApcEvent>(ev[0]).payload.c_str());

    /* An incomplete APC at the flush timeout is dropped whole. */
    Decoder f;
    f.feed("\x1b_Gi=31;OK", 0);
    f.tick(500);
    TEST_ASSERT_EQUAL_UINT(0, f.take().size());
    TEST_ASSERT_FALSE(f.deadline().has_value());

    /* DCS is consumed the same way and reports no event. */
    ev = decode("\x1bP1+r544e\x1b\\x");
    TEST_ASSERT_EQUAL_UINT(1, ev.size());
    TEST_ASSERT_EQUAL_STRING("x", std::get<KeyEvent>(ev[0]).text.c_str());

    Decoder g;
    g.feed("\x1bP1+r", 0);
    TEST_ASSERT_EQUAL_UINT(0, g.take().size());
    g.feed("544e\x1b\\q", 1);
    ev = g.take();
    TEST_ASSERT_EQUAL_UINT(1, ev.size());
    TEST_ASSERT_EQUAL_STRING("q", std::get<KeyEvent>(ev[0]).text.c_str());

    Decoder h;
    h.feed("\x1bP1+r544e", 0);
    h.tick(500);
    TEST_ASSERT_EQUAL_UINT(0, h.take().size());
}

static void test_da1_reply(void) {
    std::vector<InputEvent> ev = decode("\x1b[?62;22c");
    TEST_ASSERT_EQUAL_UINT(1, ev.size());
    TEST_ASSERT_TRUE(std::holds_alternative<Da1Event>(ev[0]));

    /* A ?-prefixed CSI with any other final byte is still dropped. */
    TEST_ASSERT_EQUAL_UINT(0, decode("\x1b[?25l").size());
    ev = decode("\x1b[?62;22c\x1b[?25lz");
    TEST_ASSERT_EQUAL_UINT(2, ev.size());
    TEST_ASSERT_TRUE(std::holds_alternative<Da1Event>(ev[0]));
    TEST_ASSERT_EQUAL_STRING("z", std::get<KeyEvent>(ev[1]).text.c_str());
}

/* A string dropped as incomplete at the flush timeout still has its
 * terminator on the way: the late ST is swallowed, never decoded as Alt+\. */
static void test_string_terminator_after_flush_is_swallowed(void) {
    Decoder d;
    d.feed("\x1b_Gi=31;OK", 0);
    d.tick(500);
    TEST_ASSERT_EQUAL_UINT(0, d.take().size());
    d.feed("\x1b\\", 600);
    TEST_ASSERT_EQUAL_UINT(0, d.take().size());

    /* The ST itself may be split across two feeds. */
    Decoder e;
    e.feed("\x1b_Gi=31;OK", 0);
    e.tick(500);
    TEST_ASSERT_EQUAL_UINT(0, e.take().size());
    e.feed("\x1b", 600);
    TEST_ASSERT_EQUAL_UINT(0, e.take().size());
    e.feed("\\", 601);
    TEST_ASSERT_EQUAL_UINT(0, e.take().size());

    /* BEL ends a flushed APC too. */
    Decoder b;
    b.feed("\x1b_Ga=t", 0);
    b.tick(500);
    TEST_ASSERT_EQUAL_UINT(0, b.take().size());
    b.feed("\x07", 600);
    TEST_ASSERT_EQUAL_UINT(0, b.take().size());

    /* A flushed DCS swallows ST as well. */
    Decoder c;
    c.feed("\x1bP1+r544e", 0);
    c.tick(500);
    TEST_ASSERT_EQUAL_UINT(0, c.take().size());
    c.feed("\x1b\\q", 600);
    std::vector<InputEvent> ev = c.take();
    TEST_ASSERT_EQUAL_UINT(1, ev.size());
    TEST_ASSERT_EQUAL_STRING("q", std::get<KeyEvent>(ev[0]).text.c_str());

    /* Anything else after the flush is a key as usual. */
    Decoder x;
    x.feed("\x1b_Gi=31;OK", 0);
    x.tick(500);
    TEST_ASSERT_EQUAL_UINT(0, x.take().size());
    x.feed("z", 600);
    ev = x.take();
    TEST_ASSERT_EQUAL_UINT(1, ev.size());
    TEST_ASSERT_EQUAL_STRING("z", std::get<KeyEvent>(ev[0]).text.c_str());
}

/* The kitty graphics probe: a graphics query and a DA1 request in one
 * write come back as one APC event followed by one DA1 event. */
static void test_graphics_probe_pair(void) {
    std::vector<InputEvent> ev = decode("\x1b_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\\x1b[c");
    TEST_ASSERT_EQUAL_UINT(2, ev.size());
    TEST_ASSERT_TRUE(std::holds_alternative<ApcEvent>(ev[0]));
    TEST_ASSERT_EQUAL_STRING("Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA", std::get<ApcEvent>(ev[0]).payload.c_str());
    TEST_ASSERT_TRUE(std::holds_alternative<Da1Event>(ev[1]));
}

static void test_lone_escape_after_timeout(void) {
    Decoder d;
    d.feed("\x1b", 0);
    TEST_ASSERT_EQUAL_UINT(0, d.take().size());
    TEST_ASSERT_TRUE(d.deadline().has_value());
    TEST_ASSERT_EQUAL_INT64(500, *d.deadline());
    d.tick(499);
    TEST_ASSERT_EQUAL_UINT(0, d.take().size());
    d.tick(500);
    std::vector<InputEvent> ev = d.take();
    TEST_ASSERT_EQUAL_UINT(1, ev.size());
    TEST_ASSERT_EQUAL_INT((int)KeyCode::Escape, (int)std::get<KeyEvent>(ev[0]).code);
    TEST_ASSERT_FALSE(d.deadline().has_value());
}

static void test_split_escape_sequence_is_one_key(void) {
    Decoder d;
    d.feed("\x1b", 0);
    d.feed("[A", 5);
    std::vector<InputEvent> ev = d.take();
    TEST_ASSERT_EQUAL_UINT(1, ev.size());
    TEST_ASSERT_EQUAL_INT((int)KeyCode::Up, (int)std::get<KeyEvent>(ev[0]).code);
}

static void test_split_utf8_waits(void) {
    Decoder d;
    d.feed("\xE4\xB8", 0);
    TEST_ASSERT_EQUAL_UINT(0, d.take().size());
    d.feed("\xAD", 1);
    std::vector<InputEvent> ev = d.take();
    TEST_ASSERT_EQUAL_UINT(1, ev.size());
    TEST_ASSERT_EQUAL_HEX32(0x4E2D, std::get<KeyEvent>(ev[0]).ch);
}

static void test_repeated_escape(void) {
    Decoder d;
    d.feed("\x1b\x1b", 0);
    d.tick(500);
    std::vector<InputEvent> ev = d.take();
    TEST_ASSERT_EQUAL_UINT(2, ev.size());
    TEST_ASSERT_TRUE((std::get<KeyEvent>(ev[0]) == KeyEvent{KeyCode::Escape, 0, {}, {}}));
    TEST_ASSERT_TRUE((std::get<KeyEvent>(ev[1]) == KeyEvent{KeyCode::Escape, 0, {}, {}}));
    std::vector<InputEvent> two = decode("\x1b\x1b" "a");
    TEST_ASSERT_EQUAL_UINT(2, two.size());
    TEST_ASSERT_EQUAL_INT((int)KeyCode::Escape, (int)std::get<KeyEvent>(two[0]).code);
    assert_key(KeyCode::Char, U'a', {.alt = true}, std::get<KeyEvent>(two[1]));
    std::string many(100000, '\x1b');
    Decoder big;
    big.feed(many, 0);
    big.tick(500);
    TEST_ASSERT_EQUAL_UINT(100000, big.take().size());
}

static void test_invalid_utf8_becomes_replacement(void) {
    KeyEvent k = only_key("\xFF");
    TEST_ASSERT_EQUAL_HEX32(0xFFFD, k.ch);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_plain_and_control_keys);
    RUN_TEST(test_csi_and_ss3);
    RUN_TEST(test_modified_enter_tab_backspace);
    RUN_TEST(test_modified_ascii_keys);
    RUN_TEST(test_modify_other_keys_27_form);
    RUN_TEST(test_paste_is_one_event);
    RUN_TEST(test_paste_split_across_feeds);
    RUN_TEST(test_mouse_and_focus);
    RUN_TEST(test_unknown_sequences_dropped);
    RUN_TEST(test_apc_and_dcs_are_strings);
    RUN_TEST(test_da1_reply);
    RUN_TEST(test_graphics_probe_pair);
    RUN_TEST(test_string_terminator_after_flush_is_swallowed);
    RUN_TEST(test_lone_escape_after_timeout);
    RUN_TEST(test_split_escape_sequence_is_one_key);
    RUN_TEST(test_split_utf8_waits);
    RUN_TEST(test_invalid_utf8_becomes_replacement);
    RUN_TEST(test_repeated_escape);
    return UNITY_END();
}
