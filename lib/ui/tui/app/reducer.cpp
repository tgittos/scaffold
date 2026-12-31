#include "state.hpp"

#include <algorithm>

#include "../media/frame_host.hpp"
#include "../text/text.hpp"

namespace tui::app {

namespace {

TranscriptItem& push_item(AppState& s, TranscriptItem item) {
    item.seq = s.next_seq++;
    s.transcript.push_back(std::move(item));
    return s.transcript.back();
}

/* Moves newly stable blocks into the turn's item of `kind`, creating it
 * when the transcript's last item is anything else. */
void commit(AppState& s, MarkdownStream& m, ItemKind kind) {
    std::vector<MdBlock> blocks = m.take_stable();
    if (blocks.empty()) return;
    if (!s.transcript.empty() && s.transcript.size() > s.turn_first_item && s.transcript.back().kind == kind) {
        auto& dst = s.transcript.back().blocks;
        dst.insert(dst.end(), std::make_move_iterator(blocks.begin()), std::make_move_iterator(blocks.end()));
    } else {
        push_item(s, {.kind = kind, .blocks = std::move(blocks)});
    }
}

void finish_streams(AppState& s) {
    s.thinking.finish();
    commit(s, s.thinking, ItemKind::Thinking);
    s.answer.finish();
    commit(s, s.answer, ItemKind::Answer);
    s.thinking = MarkdownStream();
    s.answer = MarkdownStream();
}

void append_text(AppState& s, ItemKind kind, std::string text, Level level = Level::Info) {
    while (!text.empty() && text.back() == '\n') text.pop_back();
    push_item(s, {.kind = kind, .text = std::move(text), .level = level});
}

/* The media item of an open view, or nullptr. */
TranscriptItem* find_media_item(AppState& s, const std::string& view) {
    for (auto it = s.transcript.rbegin(); it != s.transcript.rend(); ++it) {
        if (it->kind == ItemKind::Media && it->media && it->media->view_id == view) return &*it;
    }
    return nullptr;
}

void remove_media_item(AppState& s, const std::string& view) {
    std::erase_if(s.transcript, [&](const TranscriptItem& it) {
        return it.kind == ItemKind::Media && it.media && it.media->view_id == view;
    });
}

std::string tool_line(const ev::ToolEnd& e, const std::string& args) {
    std::string line = std::string(e.ok ? "✓ " : "✗ ") + e.name;
    if (!args.empty()) line += " (" + args + ")";
    if (!e.ok && !e.result.empty()) line += "\n  └─ Error: " + truncate(e.result, 70, Truncate::End, "...");
    return line;
}

struct Reducer {
    AppState& s;
    int64_t now;

    void operator()(ev::TurnStart& e) {
        s.turn_first_item = s.transcript.size();
        if (!e.user_text.empty()) append_text(s, ItemKind::UserMessage, std::move(e.user_text));
        s.turn = e.kind;
        s.busy = true;
        s.answer = MarkdownStream();
        s.thinking = MarkdownStream();
    }
    /* Switching between thinking and answer text closes the other stream, so
     * its unfinished tail commits before the new text, not after it. */
    void operator()(ev::TextDelta& e) {
        close(s.thinking, ItemKind::Thinking);
        s.answer.append(e.bytes);
        commit(s, s.answer, ItemKind::Answer);
    }
    void operator()(ev::ThinkingDelta& e) {
        close(s.answer, ItemKind::Answer);
        s.thinking.append(e.bytes);
        commit(s, s.thinking, ItemKind::Thinking);
    }
    void close(MarkdownStream& m, ItemKind kind) {
        if (m.empty()) return;
        m.finish();
        commit(s, m, kind);
        m = MarkdownStream();
    }
    void operator()(ev::RoundEnd& e) {
        finish_streams(s);
        if (s.turn == TurnKind::Unsaved) return;
        s.status.prompt_tokens = e.input_tokens;
        s.status.completion_tokens = e.output_tokens;
        if (e.output_tokens > 0) s.status.last_response_tokens = e.output_tokens;
    }
    void operator()(ev::ToolStart& e) {
        s.tools.push_back({.id = std::move(e.id), .name = std::move(e.name), .args = std::move(e.args), .started_ms = now});
    }
    void operator()(ev::ToolProgress& e) {
        const auto it = std::find_if(s.tools.begin(), s.tools.end(), [&](const ToolActivity& t) { return t.id == e.id; });
        if (it != s.tools.end()) it->progress = std::move(e.line);
    }
    void operator()(ev::ToolEnd& e) {
        std::string args;
        const auto it = std::find_if(s.tools.begin(), s.tools.end(), [&](const ToolActivity& t) { return t.id == e.id; });
        if (it != s.tools.end()) {
            args = it->args;
            s.tools.erase(it);
        }
        add_tool_line(tool_line(e, args));
    }
    void operator()(ev::ToolStop& e) {
        std::erase_if(s.tools, [&](const ToolActivity& t) { return t.id == e.id; });
    }
    void operator()(ev::ToolLine& e) { add_tool_line(std::move(e.text)); }
    void add_tool_line(std::string line) {
        while (!line.empty() && line.back() == '\n') line.pop_back();
        if (!s.transcript.empty() && s.transcript.size() > s.turn_first_item &&
            s.transcript.back().kind == ItemKind::ToolGroup) {
            s.transcript.back().text += "\n" + line;
        } else {
            append_text(s, ItemKind::ToolGroup, std::move(line));
        }
    }
    void operator()(ev::TurnEnd& e) {
        finish_streams(s);
        if (e.cancelled) append_text(s, ItemKind::Notice, "Cancelled - nothing saved to history.", Level::Warn);
        if (!e.error.empty()) append_text(s, ItemKind::Error, std::move(e.error), Level::Error);
        s.turn.reset();
        s.tools.clear();
        s.busy = false;
    }
    void operator()(ev::Notice& e) { append_text(s, ItemKind::Notice, std::move(e.text), e.level); }
    void operator()(ev::StatusPatch& e) {
        Status& st = s.status;
        if (e.model) st.model = std::move(*e.model);
        if (e.context_window) st.context_window = *e.context_window;
        if (e.prompt_tokens) st.prompt_tokens = *e.prompt_tokens;
        if (e.completion_tokens) st.completion_tokens = *e.completion_tokens;
        if (e.last_response_tokens) st.last_response_tokens = *e.last_response_tokens;
        if (e.mode) st.mode = *e.mode;
        if (e.agents) st.agents = std::move(*e.agents);
        if (e.plugins) st.plugins = std::move(*e.plugins);
        if (e.invalidate_context) {
            st.context_known = false;
            st.prompt_tokens = 0;
        }
    }
    void operator()(ev::Print& e) {
        /* The text is whole lines: drop only the final newline, so blank
         * lines the caller printed survive however its writes were split. */
        std::string text = std::move(e.text);
        if (!text.empty() && text.back() == '\n') text.pop_back();
        if (!s.transcript.empty() && s.transcript.back().kind == ItemKind::CommandOutput &&
            s.transcript.back().err == e.is_err) {
            s.transcript.back().text += "\n" + text;
        } else {
            push_item(s, {.kind = ItemKind::CommandOutput, .text = std::move(text), .err = e.is_err});
        }
    }
    void operator()(ev::Queued& e) { (e.steering ? s.steering : s.queued) = std::move(e.pending); }
    void operator()(ev::Steered& e) { append_text(s, ItemKind::UserMessage, std::move(e.text)); }
    void operator()(ev::OpenView& e) { s.open_view = std::move(e.name); }
    void operator()(ev::Table& e) { push_item(s, {.kind = ItemKind::Table, .table = std::move(e.table)}); }
    void operator()(ev::OpenChoice& e) { s.choice = std::move(e.choice); }
    void operator()(ev::CloseChoice&) { s.choice.reset(); }

    /* Media views: the frame host owns the pixels and the view slot, the
     * transcript item is the block the app draws. Without a host the item
     * still exists so a plain sink draws the fallback text. */
    void operator()(ev::MediaOpen& e) {
        FrameHost* host = s.media_host;
        if (host && !host->open_view(e.plugin, e.view, e.title, e.cols, e.rows, e.kind)) return;
        MediaItem item;
        item.view_id = e.view;
        item.plugin = e.plugin;
        item.title = media_clean_title(e.title);
        item.cols = std::max(1, e.cols);
        item.rows = std::max(1, e.rows);
        const auto cap = s.media_capabilities.find(e.plugin);
        if (cap != s.media_capabilities.end()) item.status = cap->second.status;
        push_item(s, {.kind = ItemKind::Media, .media = std::move(item)});
    }
    void operator()(ev::MediaLayout& e) {
        if (s.media_host) s.media_host->layout_view(e.view, e.cols, e.rows);
        TranscriptItem* it = find_media_item(s, e.view);
        if (!it) return;
        it->media->cols = std::max(1, e.cols);
        it->media->rows = std::max(1, e.rows);
    }
    void operator()(ev::MediaFrame& e) {
        FrameHost* host = s.media_host;
        if (!host) return;
        host->ingest_image(e.view, e.frame, std::move(e.buffer), e.cols, e.rows);
    }
    void operator()(ev::MediaFrameRejected& e) {
        if (s.media_host) s.media_host->reject_frame_transport(e.view, e.frame);
    }
    void operator()(ev::MediaClose& e) {
        if (s.media_host) s.media_host->close_view(e.view);
        remove_media_item(s, e.view);
        if (s.focused_view == e.view) s.focused_view.reset();
        if (!e.reason.empty()) append_text(s, ItemKind::Notice, e.reason, Level::Warn);
    }
    void operator()(ev::MediaStatus& e) {
        s.media_capabilities[e.plugin] = {e.status, e.hint};
        for (TranscriptItem& it : s.transcript) {
            if (it.kind == ItemKind::Media && it.media && it.media->plugin == e.plugin) it.media->status = e.status;
        }
    }
    void operator()(ev::MediaFocus& e) {
        if (s.media_host) s.media_host->set_focused(e.view, e.focused);
        if (TranscriptItem* it = find_media_item(s, e.view)) it->media->focused = e.focused;
        if (e.focused) {
            s.focused_view = e.view;
        } else if (s.focused_view == e.view) {
            s.focused_view.reset();
        }
    }
};

}  // namespace

void reduce(AppState& s, Event e, int64_t now_ms) {
    std::visit(Reducer{s, now_ms}, e);
    s.revision++;
}

}  // namespace tui::app
