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

/* MediaOpen registers the view (no transcript item: a reply block embeds
 * it), MediaLayout and MediaStatus update the registry, MediaFrame goes to
 * the host's pending slot, MediaClose forgets the view and keeps its reason
 * as a notice. */
static void test_media_open_layout_frame_close(void) {
    MediaNotes notes;
    FrameHost host(media_host_config(), MediaTransport{.notify = capture_note, .ctx = &notes});
    AppState s;
    s.media_host = &host;

    reduce(s, ev::MediaOpen{"plug", "v1", "Chart", "", 20, 6}, 0);
    TEST_ASSERT_EQUAL(0, (int)s.transcript.size());
    TEST_ASSERT_EQUAL(1, (int)s.media_views.size());
    const MediaItem& m = s.media_views["v1"];
    TEST_ASSERT_EQUAL_STRING("v1", m.view_id.c_str());
    TEST_ASSERT_EQUAL_STRING("plug", m.plugin.c_str());
    TEST_ASSERT_EQUAL_STRING("Chart", m.title.c_str());
    TEST_ASSERT_EQUAL(20, m.cols);
    TEST_ASSERT_EQUAL(6, m.rows);
    TEST_ASSERT_FALSE(m.focused);
    TEST_ASSERT_FALSE(m.referenced);
    TEST_ASSERT_EQUAL(1, (int)host.view_count());
    TEST_ASSERT_NOT_NULL(host.view_tag("v1"));

    reduce(s, ev::MediaLayout{"v1", 30, 8}, 0);
    TEST_ASSERT_EQUAL(30, s.media_views["v1"].cols);
    TEST_ASSERT_EQUAL(8, s.media_views["v1"].rows);
    TEST_ASSERT_EQUAL(30, host.find_view("v1")->cols);
    TEST_ASSERT_EQUAL(8, host.find_view("v1")->rows);

    reduce(s, ev::MediaFrame{"v1", 1, png_frame(100, 80), 30, 8}, 0);
    TEST_ASSERT_TRUE(host.find_view("v1")->has_pending);
    TEST_ASSERT_EQUAL(1, (int)host.find_view("v1")->generation);

    reduce(s, ev::MediaStatus{"plug", "partial", "install tgk"}, 0);
    TEST_ASSERT_EQUAL_STRING("partial", s.media_capabilities["plug"].status.c_str());
    TEST_ASSERT_EQUAL_STRING("install tgk", s.media_capabilities["plug"].hint.c_str());
    TEST_ASSERT_EQUAL_STRING("partial", s.media_views["v1"].status.c_str());

    reduce(s, ev::MediaClose{"v1", "done"}, 0);
    TEST_ASSERT_EQUAL(0, (int)host.view_count());
    TEST_ASSERT_EQUAL(0, (int)s.media_views.size());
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
 * the view stays open. */
static void test_media_frame_rejected_transport_acks_and_keeps_the_item(void) {
    MediaNotes notes;
    FrameHost host(media_host_config(), MediaTransport{.notify = capture_note, .ctx = &notes});
    AppState s;
    s.media_host = &host;
    reduce(s, ev::MediaOpen{"plug", "v1", "Chart", "", 10, 4}, 0);
    reduce(s, ev::MediaFrameRejected{"v1", 7}, 0);
    TEST_ASSERT_EQUAL(1, (int)host.view_count());
    TEST_ASSERT_EQUAL(1, (int)s.media_views.size());
    TEST_ASSERT_EQUAL(0, (int)notes.notes.size());
    const std::vector<MediaAck> acks = host.take_acks();
    TEST_ASSERT_EQUAL(1, (int)acks.size());
    TEST_ASSERT_TRUE(acks[0].frame == 7);
    TEST_ASSERT_FALSE(acks[0].shown);
    TEST_ASSERT_TRUE(acks[0].credit);
}

/* A reply block embeds a view: the block is in the answer, the view stays
 * open after the turn, and its registry entry is marked referenced. */
static void test_answer_media_ref_keeps_the_view(void) {
    MediaNotes notes;
    FrameHost host(media_host_config(), MediaTransport{.notify = capture_note, .ctx = &notes});
    AppState s;
    s.media_host = &host;

    reduce(s, ev::TurnStart{TurnKind::User, "chart please"}, 0);
    reduce(s, ev::MediaOpen{"plug", "chart-1", "Chart", "", 20, 6}, 0);
    reduce(s, ev::TextDelta{"Here it is:\n\n![Chart](media:chart-1)\n"}, 0);
    reduce(s, ev::RoundEnd{10, 5}, 0);
    reduce(s, ev::TurnEnd{}, 0);

    TEST_ASSERT_EQUAL(1, (int)host.view_count());
    TEST_ASSERT_EQUAL(1, (int)s.media_views.size());
    TEST_ASSERT_TRUE(s.media_views["chart-1"].referenced);
    const TranscriptItem& answer = s.transcript.back();
    TEST_ASSERT_EQUAL(ItemKind::Answer, answer.kind);
    bool found = false;
    for (const MdBlock& b : answer.blocks) {
        const auto* m = std::get_if<MdMedia>(&b);
        if (m != nullptr && m->view == "chart-1" && m->title == "Chart") found = true;
    }
    TEST_ASSERT_TRUE(found);
}

/* A view opened during a turn that no reply block embedded is dropped at the
 * end of that turn: closed in the host, forgotten here, and its plugin is
 * told media/close. */
static void test_unreferenced_view_is_dropped_at_turn_end(void) {
    MediaNotes notes;
    FrameHost host(media_host_config(), MediaTransport{.notify = capture_note, .ctx = &notes});
    AppState s;
    s.media_host = &host;

    reduce(s, ev::TurnStart{TurnKind::User, "chart please"}, 0);
    reduce(s, ev::MediaOpen{"plug", "chart-1", "Chart", "", 20, 6}, 0);
    reduce(s, ev::TextDelta{"Here is the summary.\n"}, 0);
    reduce(s, ev::RoundEnd{10, 5}, 0);
    reduce(s, ev::TurnEnd{}, 0);

    TEST_ASSERT_EQUAL(0, (int)host.view_count());
    TEST_ASSERT_EQUAL(0, (int)s.media_views.size());
    bool told = false;
    for (const auto& [plugin, line] : notes.notes) {
        if (line.find("\"method\":\"media/close\"") != std::string::npos &&
            line.find("\"view\":\"chart-1\"") != std::string::npos && line.find("\"reason\":\"\"") != std::string::npos)
            told = true;
    }
    TEST_ASSERT_TRUE(told);
    /* The transcript says why the view is gone. */
    TEST_ASSERT_EQUAL(ItemKind::Notice, s.transcript.back().kind);
    TEST_ASSERT_EQUAL(Level::Warn, s.transcript.back().level);
    TEST_ASSERT_EQUAL_STRING("Media view chart-1 was closed: the reply did not embed it.",
                             s.transcript.back().text.c_str());
}

/* A draft replaced by a view the reply did embed is closed without a notice:
 * the reply did show a view, so the cleanup is not worth a warning. */
static void test_draft_replaced_by_embedded_view_closes_silently(void) {
    MediaNotes notes;
    FrameHost host(media_host_config(), MediaTransport{.notify = capture_note, .ctx = &notes});
    AppState s;
    s.media_host = &host;

    reduce(s, ev::TurnStart{TurnKind::User, "chart please"}, 0);
    reduce(s, ev::MediaOpen{"plug", "chart-1", "Draft", "", 20, 6}, 0);
    reduce(s, ev::MediaOpen{"plug", "chart-2", "Chart", "", 20, 6}, 0);
    reduce(s, ev::TextDelta{"Here it is:\n\n![Chart](media:chart-2)\n"}, 0);
    reduce(s, ev::RoundEnd{10, 5}, 0);
    reduce(s, ev::TurnEnd{}, 0);

    /* The draft is closed, the embedded view stays. */
    TEST_ASSERT_EQUAL(1, (int)host.view_count());
    TEST_ASSERT_EQUAL(1, (int)s.media_views.size());
    TEST_ASSERT_TRUE(s.media_views.count("chart-2") == 1);
    /* No warning: the last transcript item is the answer, not a Notice. */
    TEST_ASSERT_EQUAL(ItemKind::Answer, s.transcript.back().kind);
    for (const TranscriptItem& item : s.transcript) {
        TEST_ASSERT_FALSE_MESSAGE(item.kind == ItemKind::Notice && item.level == Level::Warn,
                                  "a replaced draft produced a warning notice");
    }
}

/* A reply that embeds a view opened in an earlier turn has still shown a
 * view: a draft opened this turn is closed silently, not with a warning. */
static void test_earlier_turn_view_embedded_again_closes_draft_silently(void) {
    MediaNotes notes;
    FrameHost host(media_host_config(), MediaTransport{.notify = capture_note, .ctx = &notes});
    AppState s;
    s.media_host = &host;

    reduce(s, ev::TurnStart{TurnKind::User, "chart please"}, 0);
    reduce(s, ev::MediaOpen{"plug", "chart-1", "Chart", "", 20, 6}, 0);
    reduce(s, ev::TextDelta{"![Chart](media:chart-1)\n"}, 0);
    reduce(s, ev::RoundEnd{10, 5}, 0);
    reduce(s, ev::TurnEnd{}, 0);

    reduce(s, ev::TurnStart{TurnKind::User, "show it again"}, 0);
    reduce(s, ev::MediaOpen{"plug", "chart-2", "Draft", "", 20, 6}, 0);
    reduce(s, ev::TextDelta{"Once more:\n\n![Chart](media:chart-1)\n"}, 0);
    reduce(s, ev::RoundEnd{10, 5}, 0);
    reduce(s, ev::TurnEnd{}, 0);

    /* The earlier turn's view stays and is shown again; this turn's draft is
     * dropped without a warning. */
    TEST_ASSERT_EQUAL(1, (int)host.view_count());
    TEST_ASSERT_TRUE(s.media_views.count("chart-1") == 1);
    TEST_ASSERT_TRUE(s.media_views.count("chart-2") == 0);
    for (const TranscriptItem& item : s.transcript) {
        TEST_ASSERT_FALSE_MESSAGE(item.kind == ItemKind::Notice && item.level == Level::Warn,
                                  "a draft was dropped with a warning though the reply embedded a view");
    }
}

/* A view embedded only in the thinking trace is not displayed by it: the
 * turn ends without a reply block embedding the view, so it is dropped. */
static void test_view_referenced_only_in_thinking_is_dropped(void) {
    MediaNotes notes;
    FrameHost host(media_host_config(), MediaTransport{.notify = capture_note, .ctx = &notes});
    AppState s;
    s.media_host = &host;

    reduce(s, ev::TurnStart{TurnKind::User, "chart please"}, 0);
    reduce(s, ev::MediaOpen{"plug", "chart-1", "Chart", "", 20, 6}, 0);
    reduce(s, ev::ThinkingDelta{"![Chart](media:chart-1)\n"}, 0);
    reduce(s, ev::TextDelta{"Done.\n"}, 0);
    reduce(s, ev::RoundEnd{10, 5}, 0);
    reduce(s, ev::TurnEnd{}, 0);

    TEST_ASSERT_EQUAL(0, (int)host.view_count());
    TEST_ASSERT_EQUAL(0, (int)s.media_views.size());
}

/* A view kept open by one turn's reply can be embedded again by a later
 * turn's reply: the registry entry stays, and the second answer has its own
 * block for the same view. */
static void test_later_turn_can_embed_an_open_view_again(void) {
    MediaNotes notes;
    FrameHost host(media_host_config(), MediaTransport{.notify = capture_note, .ctx = &notes});
    AppState s;
    s.media_host = &host;

    reduce(s, ev::TurnStart{TurnKind::User, "chart please"}, 0);
    reduce(s, ev::MediaOpen{"plug", "chart-1", "Chart", "", 20, 6}, 0);
    reduce(s, ev::TextDelta{"![Chart](media:chart-1)\n"}, 0);
    reduce(s, ev::RoundEnd{10, 5}, 0);
    reduce(s, ev::TurnEnd{}, 0);
    TEST_ASSERT_EQUAL(1, (int)host.view_count());

    reduce(s, ev::TurnStart{TurnKind::User, "show it again"}, 0);
    reduce(s, ev::TextDelta{"Once more:\n\n![Chart](media:chart-1)\n"}, 0);
    reduce(s, ev::RoundEnd{10, 5}, 0);
    reduce(s, ev::TurnEnd{}, 0);

    TEST_ASSERT_EQUAL(1, (int)host.view_count());
    TEST_ASSERT_EQUAL(1, (int)s.media_views.size());
    int blocks = 0;
    for (const TranscriptItem& it : s.transcript) {
        if (it.kind != ItemKind::Answer) continue;
        for (const MdBlock& b : it.blocks) {
            const auto* m = std::get_if<MdMedia>(&b);
            if (m != nullptr && m->view == "chart-1") blocks++;
        }
    }
    TEST_ASSERT_EQUAL(2, blocks);
    /* The same view shown twice has a block tag per block. */
    TEST_ASSERT_NOT_NULL(host.block_tag("chart-1", 1));
    TEST_ASSERT_TRUE(host.block_tag("chart-1", 1) != host.block_tag("chart-1", 0));
}

/* A view opened outside any turn (a plugin command) is not dropped: no turn
 * ends to drop it. */
static void test_view_opened_outside_a_turn_is_kept(void) {
    MediaNotes notes;
    FrameHost host(media_host_config(), MediaTransport{.notify = capture_note, .ctx = &notes});
    AppState s;
    s.media_host = &host;
    reduce(s, ev::MediaOpen{"plug", "v1", "Chart", "", 20, 6}, 0);
    reduce(s, ev::TurnStart{TurnKind::User, "hi"}, 0);
    reduce(s, ev::TextDelta{"hello\n"}, 0);
    reduce(s, ev::RoundEnd{1, 1}, 0);
    reduce(s, ev::TurnEnd{}, 0);
    TEST_ASSERT_EQUAL(1, (int)host.view_count());
    TEST_ASSERT_EQUAL(1, (int)s.media_views.size());
}

/* The plain sink prints a reply block's text fallback in place. */
static void test_plain_sink_media_fallback_has_no_escapes(void) {
    FILE* out = tmpfile();
    FILE* err = tmpfile();
    PlainSink sink(out, err, 80);
    AppState s;
    reduce(s, ev::TurnStart{TurnKind::User, "chart"}, 0);
    reduce(s, ev::MediaOpen{"plug", "v1", "Chart", "", 20, 6}, 0);
    reduce(s, ev::TextDelta{"Look:\n\n![Chart](media:v1)\n\nDone.\n"}, 0);
    sink.write(s);
    reduce(s, ev::RoundEnd{1, 1}, 0);
    reduce(s, ev::TurnEnd{}, 0);
    sink.write(s);
    std::string text(1 << 14, '\0');
    rewind(out);
    const size_t n = fread(text.data(), 1, text.size(), out);
    text.resize(n);
    fclose(out);
    fclose(err);
    TEST_ASSERT_EQUAL_STRING(
        "Look:\n\n[media: Chart]\ngraphics not supported in this terminal\n\nDone.\n", text.c_str());
    TEST_ASSERT_TRUE(text.find('\x1b') == std::string::npos);
}

/* A view closed after a reply embedded it: the plain sink has already printed
 * the block's text fallback and keeps printing the lines after it. */
static void test_plain_sink_prints_lines_after_a_view_closes(void) {
    FILE* out = tmpfile();
    FILE* err = tmpfile();
    PlainSink sink(out, err, 80);
    AppState s;
    reduce(s, ev::TurnStart{TurnKind::User, "chart"}, 0);
    reduce(s, ev::ToolLine{"first"}, 0);
    reduce(s, ev::MediaOpen{"plug", "v1", "Chart", "", 20, 6}, 0);
    reduce(s, ev::TextDelta{"![Chart](media:v1)\n"}, 0);
    sink.write(s);
    reduce(s, ev::MediaClose{"v1", ""}, 0);
    TEST_ASSERT_EQUAL(0, (int)s.media_views.size());
    reduce(s, ev::ToolLine{"second"}, 0);
    sink.write(s);
    std::string text(1 << 14, '\0');
    rewind(out);
    const size_t n = fread(text.data(), 1, text.size(), out);
    text.resize(n);
    fclose(out);
    fclose(err);
    TEST_ASSERT_EQUAL_STRING(
        "first\n\n[media: Chart]\ngraphics not supported in this terminal\n\nsecond\n", text.c_str());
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
    RUN_TEST(test_answer_media_ref_keeps_the_view);
    RUN_TEST(test_unreferenced_view_is_dropped_at_turn_end);
    RUN_TEST(test_draft_replaced_by_embedded_view_closes_silently);
    RUN_TEST(test_earlier_turn_view_embedded_again_closes_draft_silently);
    RUN_TEST(test_view_referenced_only_in_thinking_is_dropped);
    RUN_TEST(test_later_turn_can_embed_an_open_view_again);
    RUN_TEST(test_view_opened_outside_a_turn_is_kept);
    RUN_TEST(test_plain_sink_media_fallback_has_no_escapes);
    RUN_TEST(test_plain_sink_prints_lines_after_a_view_closes);
    return UNITY_END();
}
