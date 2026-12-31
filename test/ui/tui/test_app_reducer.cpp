#include "unity.h"
#include "ui/tui/app/state.hpp"
#include "ui/tui/app/sinks.hpp"
#include "ui/tui/media/frame_host.hpp"

#include <cstdio>
#include <cstring>

#include <string>
#include <vector>

extern "C" void setUp(void) {}
extern "C" void tearDown(void) {}

using namespace tui;
using namespace tui::app;

static void run_turn(AppState& s, TurnKind kind) {
    reduce(s, ev::TurnStart{kind, "hi"}, 0);
    reduce(s, ev::TextDelta{"# H\nbo"}, 0);
    reduce(s, ev::TextDelta{"dy"}, 0);
    reduce(s, ev::RoundEnd{10, 5}, 0);
    reduce(s, ev::TurnEnd{}, 0);
}

static void test_turn_builds_transcript_and_tokens(void) {
    AppState s;
    run_turn(s, TurnKind::User);
    TEST_ASSERT_EQUAL(2, s.transcript.size());
    TEST_ASSERT_EQUAL(ItemKind::UserMessage, s.transcript[0].kind);
    TEST_ASSERT_EQUAL_STRING("hi", s.transcript[0].text.c_str());
    TEST_ASSERT_EQUAL(ItemKind::Answer, s.transcript[1].kind);
    TEST_ASSERT_EQUAL(2, s.transcript[1].blocks.size());
    TEST_ASSERT_TRUE(std::holds_alternative<MdHeading>(s.transcript[1].blocks[0]));
    TEST_ASSERT_TRUE(std::holds_alternative<MdParagraph>(s.transcript[1].blocks[1]));
    TEST_ASSERT_EQUAL(10, s.status.prompt_tokens);
    TEST_ASSERT_EQUAL(5, s.status.completion_tokens);
    TEST_ASSERT_EQUAL(5, s.status.last_response_tokens);
    TEST_ASSERT_FALSE(s.turn.has_value());
}

static void test_steered_message_splits_the_turn(void) {
    AppState s;
    reduce(s, ev::TurnStart{TurnKind::User, "hi"}, 0);
    reduce(s, ev::TextDelta{"first"}, 0);
    reduce(s, ev::RoundEnd{10, 5}, 0);
    reduce(s, ev::Steered{"more\n"}, 0);
    reduce(s, ev::TextDelta{"second"}, 0);
    reduce(s, ev::TurnEnd{}, 0);
    TEST_ASSERT_EQUAL(4, s.transcript.size());
    TEST_ASSERT_EQUAL(ItemKind::Answer, s.transcript[1].kind);
    TEST_ASSERT_EQUAL(ItemKind::UserMessage, s.transcript[2].kind);
    TEST_ASSERT_EQUAL_STRING("more", s.transcript[2].text.c_str());
    TEST_ASSERT_EQUAL(ItemKind::Answer, s.transcript[3].kind);
}

static void test_unsaved_turn_leaves_tokens(void) {
    AppState s;
    run_turn(s, TurnKind::Unsaved);
    TEST_ASSERT_EQUAL(0, s.status.prompt_tokens);
    TEST_ASSERT_EQUAL(0, s.status.last_response_tokens);
}

static void test_cancel_appends_one_notice(void) {
    AppState s;
    reduce(s, ev::TurnStart{TurnKind::User, ""}, 0);
    reduce(s, ev::TurnEnd{.ok = false, .cancelled = true}, 0);
    TEST_ASSERT_EQUAL(1, s.transcript.size());
    TEST_ASSERT_EQUAL(ItemKind::Notice, s.transcript[0].kind);
    TEST_ASSERT_EQUAL(Level::Warn, s.transcript[0].level);
    TEST_ASSERT_EQUAL_STRING("Cancelled - nothing saved to history.", s.transcript[0].text.c_str());
}

static void test_error_item(void) {
    AppState s;
    reduce(s, ev::TurnStart{TurnKind::User, ""}, 0);
    reduce(s, ev::TurnEnd{.ok = false, .error = "boom"}, 0);
    TEST_ASSERT_EQUAL(ItemKind::Error, s.transcript.back().kind);
    TEST_ASSERT_EQUAL_STRING("boom", s.transcript.back().text.c_str());
}

static void test_tools_group(void) {
    AppState s;
    reduce(s, ev::TurnStart{TurnKind::User, ""}, 0);
    reduce(s, ev::ToolStart{"1", "shell", "ls"}, 100);
    TEST_ASSERT_EQUAL(1, s.tools.size());
    TEST_ASSERT_EQUAL(100, s.tools[0].started_ms);
    reduce(s, ev::ToolProgress{"1", "line"}, 0);
    TEST_ASSERT_EQUAL_STRING("line", s.tools[0].progress.c_str());
    reduce(s, ev::ToolEnd{"1", "shell", true, ""}, 0);
    TEST_ASSERT_EQUAL(0, s.tools.size());
    reduce(s, ev::ToolStart{"2", "read", "a.txt"}, 0);
    reduce(s, ev::ToolEnd{"2", "read", false, "no such file"}, 0);
    TEST_ASSERT_EQUAL(1, s.transcript.size());
    TEST_ASSERT_EQUAL(ItemKind::ToolGroup, s.transcript[0].kind);
    TEST_ASSERT_EQUAL_STRING("✓ shell (ls)\n✗ read (a.txt)\n  └─ Error: no such file", s.transcript[0].text.c_str());
}

static void test_progress_goes_to_its_tool(void) {
    AppState s;
    reduce(s, ev::TurnStart{TurnKind::User, ""}, 0);
    reduce(s, ev::ToolStart{"1", "shell", "ls"}, 0);
    reduce(s, ev::ToolStart{"2", "remember", ""}, 0);
    reduce(s, ev::ToolProgress{"1", "line"}, 0);
    TEST_ASSERT_EQUAL_STRING("line", s.tools[0].progress.c_str());
    TEST_ASSERT_EQUAL_STRING("", s.tools[1].progress.c_str());
}

static void test_status_and_print(void) {
    AppState s;
    reduce(s, ev::StatusPatch{.model = "gpt", .context_window = 1000,
                              .agents = std::vector<RunningWork>{{"task", 3}}}, 0);
    TEST_ASSERT_EQUAL_STRING("gpt", s.status.model.c_str());
    TEST_ASSERT_EQUAL(1000, s.status.context_window);
    TEST_ASSERT_EQUAL(1, s.status.agents.size());
    s.status.context_known = true;
    reduce(s, ev::StatusPatch{.invalidate_context = true}, 0);
    TEST_ASSERT_FALSE(s.status.context_known);
    reduce(s, ev::Print{false, "a\n"}, 0);
    reduce(s, ev::Print{false, "b\n"}, 0);
    TEST_ASSERT_EQUAL(1, s.transcript.size());
    TEST_ASSERT_EQUAL_STRING("a\nb", s.transcript[0].text.c_str());
    reduce(s, ev::Queued{{"x"}}, 0);
    TEST_ASSERT_EQUAL(1, s.queued.size());
    reduce(s, ev::Queued{{"y", "z"}, true}, 0);
    TEST_ASSERT_EQUAL(1, s.queued.size());
    TEST_ASSERT_EQUAL(2, s.steering.size());
    reduce(s, ev::OpenView{"memory", ""}, 0);
    TEST_ASSERT_EQUAL_STRING("memory", s.open_view->c_str());
}

static void test_thinking_commits_before_answer(void) {
    AppState s;
    reduce(s, ev::TurnStart{TurnKind::User, ""}, 0);
    reduce(s, ev::ThinkingDelta{"a\n\nb"}, 0);
    reduce(s, ev::TextDelta{"c\n\nd"}, 0);
    reduce(s, ev::RoundEnd{1, 1}, 0);
    TEST_ASSERT_EQUAL(2, s.transcript.size());
    TEST_ASSERT_EQUAL(ItemKind::Thinking, s.transcript[0].kind);
    TEST_ASSERT_EQUAL(2, s.transcript[0].blocks.size());
    TEST_ASSERT_EQUAL(ItemKind::Answer, s.transcript[1].kind);
    TEST_ASSERT_EQUAL(2, s.transcript[1].blocks.size());
}

static void test_print_keeps_its_stream(void) {
    AppState s;
    reduce(s, ev::Print{false, "out\n"}, 0);
    reduce(s, ev::Print{true, "warn\n"}, 0);
    reduce(s, ev::Print{true, "more\n"}, 0);
    TEST_ASSERT_EQUAL(2, s.transcript.size());
    TEST_ASSERT_FALSE(s.transcript[0].err);
    TEST_ASSERT_TRUE(s.transcript[1].err);
    TEST_ASSERT_EQUAL_STRING("warn\nmore", s.transcript[1].text.c_str());
}

static void test_invalidate_context_forgets_prompt_tokens(void) {
    AppState s;
    reduce(s, ev::StatusPatch{.prompt_tokens = 500}, 0);
    reduce(s, ev::StatusPatch{.invalidate_context = true}, 0);
    TEST_ASSERT_EQUAL(0, s.status.prompt_tokens);
}

static void test_plain_sink_routes_err_items(void) {
    FILE* out = tmpfile();
    FILE* err = tmpfile();
    PlainSink sink(out, err, 80);
    AppState s;
    reduce(s, ev::Print{true, "warn\n"}, 0);
    sink.write(s);
    reduce(s, ev::Print{false, "out\n"}, 0);
    sink.write(s);
    char buf[64] = {0};
    rewind(out);
    fread(buf, 1, sizeof(buf) - 1, out);
    TEST_ASSERT_EQUAL_STRING("out\n", buf);
    memset(buf, 0, sizeof(buf));
    rewind(err);
    fread(buf, 1, sizeof(buf) - 1, err);
    TEST_ASSERT_EQUAL_STRING("warn\n", buf);
    fclose(out);
    fclose(err);
}

static void test_print_keeps_blank_lines(void) {
    AppState s;
    reduce(s, ev::Print{false, "a\n\n"}, 0);
    reduce(s, ev::Print{false, "b\n"}, 0);
    TEST_ASSERT_EQUAL_STRING("a\n\nb", s.transcript[0].text.c_str());
    FILE* out = tmpfile();
    PlainSink sink(out, out, 80);
    AppState t;
    reduce(t, ev::Print{false, "\n"}, 0);
    sink.write(t);
    reduce(t, ev::Print{false, "x\n\n"}, 0);
    sink.write(t);
    reduce(t, ev::Print{false, "y\n"}, 0);
    sink.write(t);
    char buf[64] = {0};
    rewind(out);
    fread(buf, 1, sizeof(buf) - 1, out);
    TEST_ASSERT_EQUAL_STRING("\nx\n\ny\n", buf);
    fclose(out);
}

/* A media view's events: open, layout, frame (into the host's pending slot),
 * supersede, close, status. Notes go to a capture transport. */
struct MediaNotes {
    std::vector<std::pair<std::string, std::string>> notes;
};

static void capture_note(void* ctx, const char* plugin, const char* line) {
    static_cast<MediaNotes*>(ctx)->notes.push_back({plugin, line});
}

static MediaHostConfig media_host_config() {
    MediaHostConfig c;
    c.terminal_graphics = true;
    return c;
}

static ImageBuffer png_frame(int width, int height) {
    ImageBuffer b;
    b.base64 = "AAAA";
    b.width = width;
    b.height = height;
    return b;
}

static void test_media_open_layout_frame_close(void) {
    MediaNotes notes;
    FrameHost host(media_host_config(), MediaTransport{.notify = capture_note, .ctx = &notes});
    AppState s;
    s.media_host = &host;

    reduce(s, ev::MediaOpen{"plug", "v1", "Chart", "", 20, 6}, 0);
    TEST_ASSERT_EQUAL(1, s.transcript.size());
    const TranscriptItem& item = s.transcript.back();
    TEST_ASSERT_EQUAL(ItemKind::Media, item.kind);
    TEST_ASSERT_TRUE(item.media.has_value());
    TEST_ASSERT_EQUAL_STRING("v1", item.media->view_id.c_str());
    TEST_ASSERT_EQUAL_STRING("plug", item.media->plugin.c_str());
    TEST_ASSERT_EQUAL_STRING("Chart", item.media->title.c_str());
    TEST_ASSERT_EQUAL(20, item.media->cols);
    TEST_ASSERT_EQUAL(6, item.media->rows);
    TEST_ASSERT_FALSE(item.media->focused);
    TEST_ASSERT_EQUAL(1, (int)host.view_count());
    TEST_ASSERT_NOT_NULL(host.view_tag("v1"));
    TEST_ASSERT_TRUE(item.seq > 0);

    reduce(s, ev::MediaLayout{"v1", 30, 8}, 0);
    TEST_ASSERT_EQUAL(30, s.transcript.back().media->cols);
    TEST_ASSERT_EQUAL(8, s.transcript.back().media->rows);
    TEST_ASSERT_EQUAL(30, host.find_view("v1")->cols);
    TEST_ASSERT_EQUAL(8, host.find_view("v1")->rows);

    reduce(s, ev::MediaFrame{"v1", 1, png_frame(100, 80), 30, 8}, 0);
    TEST_ASSERT_TRUE(host.find_view("v1")->has_pending);
    TEST_ASSERT_EQUAL(1, (int)host.find_view("v1")->generation);

    reduce(s, ev::MediaStatus{"plug", "partial", "install tgk"}, 0);
    TEST_ASSERT_EQUAL_STRING("partial", s.media_capabilities["plug"].status.c_str());
    TEST_ASSERT_EQUAL_STRING("install tgk", s.media_capabilities["plug"].hint.c_str());
    TEST_ASSERT_EQUAL_STRING("partial", s.transcript.back().media->status.c_str());

    reduce(s, ev::MediaClose{"v1", "done"}, 0);
    TEST_ASSERT_EQUAL(0, (int)host.view_count());
    /* The block is gone; the reason stays as a notice line. */
    TEST_ASSERT_EQUAL(1, s.transcript.size());
    TEST_ASSERT_EQUAL(ItemKind::Notice, s.transcript.back().kind);
    TEST_ASSERT_EQUAL_STRING("done", s.transcript.back().text.c_str());
}

static void test_media_frame_goes_to_pending_and_supersedes(void) {
    MediaNotes notes;
    FrameHost host(media_host_config(), MediaTransport{.notify = capture_note, .ctx = &notes});
    AppState s;
    s.media_host = &host;
    reduce(s, ev::MediaOpen{"plug", "v1", "Chart", "", 10, 4}, 0);

    reduce(s, ev::MediaFrame{"v1", 1, png_frame(100, 80), 10, 4}, 0);
    const MediaView* v = host.find_view("v1");
    TEST_ASSERT_TRUE(v->has_pending);
    TEST_ASSERT_EQUAL(1, (int)v->generation);
    TEST_ASSERT_EQUAL(1, (int)v->pending_frame);
    /* Ingest sends no ack. */
    TEST_ASSERT_EQUAL(0, (int)notes.notes.size());

    /* A newer frame supersedes the pending one: it is acked shown:false,
     * credit:true so the producer can send the next. */
    reduce(s, ev::MediaFrame{"v1", 2, png_frame(100, 80), 10, 4}, 0);
    v = host.find_view("v1");
    TEST_ASSERT_EQUAL(2, (int)v->generation);
    TEST_ASSERT_EQUAL(2, (int)v->pending_frame);
    const std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_EQUAL(1, (int)acks.size());
    TEST_ASSERT_EQUAL(1, (int)acks[0].frame);
    TEST_ASSERT_FALSE(acks[0].shown);
    TEST_ASSERT_TRUE(acks[0].credit);
}

/* A frame whose transport is not "png" is acked shown:false, credit:true and
 * the view (and its block) stays open. */
static void test_media_frame_rejected_transport_acks_and_keeps_the_item(void) {
    MediaNotes notes;
    FrameHost host(media_host_config(), MediaTransport{.notify = capture_note, .ctx = &notes});
    AppState s;
    s.media_host = &host;
    reduce(s, ev::MediaOpen{"plug", "v1", "Chart", "", 10, 4}, 0);
    reduce(s, ev::MediaFrameRejected{"v1", 7}, 0);
    TEST_ASSERT_EQUAL(1, (int)host.view_count());
    TEST_ASSERT_EQUAL(1, s.transcript.size());
    TEST_ASSERT_EQUAL(0, (int)notes.notes.size());
    const std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_EQUAL(1, (int)acks.size());
    TEST_ASSERT_TRUE(acks[0].frame == 7);
    TEST_ASSERT_FALSE(acks[0].shown);
    TEST_ASSERT_TRUE(acks[0].credit);
}

static void test_plain_sink_media_fallback_has_no_escapes(void) {
    FILE* out = tmpfile();
    FILE* err = tmpfile();
    PlainSink sink(out, err, 80);
    AppState s;
    reduce(s, ev::MediaOpen{"plug", "v1", "Chart", "", 20, 6}, 0);
    TEST_ASSERT_EQUAL_STRING("Chart", s.transcript.back().media->title.c_str());
    sink.write(s);
    reduce(s, ev::MediaClose{"v1", ""}, 0);
    sink.write(s);
    reduce(s, ev::Print{false, "after\n"}, 0);
    sink.write(s);
    std::string text(1 << 14, '\0');
    rewind(out);
    const size_t n = fread(text.data(), 1, text.size(), out);
    text.resize(n);
    fclose(out);
    fclose(err);
    TEST_ASSERT_EQUAL_STRING("[media: Chart]\ngraphics not supported in this terminal\n\nafter\n", text.c_str());
    TEST_ASSERT_TRUE(text.find('\x1b') == std::string::npos);
}

/* A media view closed with no reason removes its item without replacing it,
 * so the item before it is back at the end of the transcript and grows again;
 * the lines added to it then must still be printed. */
static void test_plain_sink_prints_lines_added_after_a_media_item_closes(void) {
    FILE* out = tmpfile();
    FILE* err = tmpfile();
    PlainSink sink(out, err, 80);
    AppState s;
    reduce(s, ev::TurnStart{TurnKind::User, ""}, 0);
    reduce(s, ev::ToolLine{"first"}, 0);
    sink.write(s);
    reduce(s, ev::MediaOpen{"plug", "v1", "Chart", "", 20, 6}, 0);
    sink.write(s);
    reduce(s, ev::MediaClose{"v1", ""}, 0);
    TEST_ASSERT_EQUAL(1, s.transcript.size());
    reduce(s, ev::ToolLine{"second"}, 0);
    TEST_ASSERT_EQUAL(1, s.transcript.size());
    TEST_ASSERT_EQUAL_STRING("first\nsecond", s.transcript.back().text.c_str());
    sink.write(s);
    std::string text(1 << 14, '\0');
    rewind(out);
    const size_t n = fread(text.data(), 1, text.size(), out);
    text.resize(n);
    fclose(out);
    fclose(err);
    TEST_ASSERT_EQUAL_STRING(
        "first\n\n[media: Chart]\ngraphics not supported in this terminal\nsecond\n", text.c_str());
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_turn_builds_transcript_and_tokens);
    RUN_TEST(test_steered_message_splits_the_turn);
    RUN_TEST(test_unsaved_turn_leaves_tokens);
    RUN_TEST(test_cancel_appends_one_notice);
    RUN_TEST(test_error_item);
    RUN_TEST(test_tools_group);
    RUN_TEST(test_progress_goes_to_its_tool);
    RUN_TEST(test_status_and_print);
    RUN_TEST(test_thinking_commits_before_answer);
    RUN_TEST(test_print_keeps_its_stream);
    RUN_TEST(test_invalidate_context_forgets_prompt_tokens);
    RUN_TEST(test_plain_sink_routes_err_items);
    RUN_TEST(test_print_keeps_blank_lines);
    RUN_TEST(test_media_open_layout_frame_close);
    RUN_TEST(test_media_frame_goes_to_pending_and_supersedes);
    RUN_TEST(test_media_frame_rejected_transport_acks_and_keeps_the_item);
    RUN_TEST(test_plain_sink_media_fallback_has_no_escapes);
    RUN_TEST(test_plain_sink_prints_lines_added_after_a_media_item_closes);
    return UNITY_END();
}
