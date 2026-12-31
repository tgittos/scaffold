#include "sinks.hpp"

#include "../components/markdown.hpp"
#include "../testing.hpp"

namespace tui::app {

namespace {

bool has_blocks(ItemKind k) { return k == ItemKind::Answer || k == ItemKind::Thinking; }

std::string tokens(int n) {
    char buf[16];
    if (n >= 10000000) snprintf(buf, sizeof(buf), "%dM", (n + 500000) / 1000000);
    else if (n >= 1000000) snprintf(buf, sizeof(buf), "%.1fM", n / 1000000.0);
    else if (n >= 10000) snprintf(buf, sizeof(buf), "%dk", (n + 500) / 1000);
    else if (n >= 1000) snprintf(buf, sizeof(buf), "%.1fk", n / 1000.0);
    else snprintf(buf, sizeof(buf), "%d", n);
    return buf;
}

}  // namespace

void PlainSink::separate(FILE* f, int rows) {
    bool& wrote = f == err_ && err_ != out_ ? wrote_err_ : wrote_out_;
    if (wrote) {
        for (int i = 0; i < rows; i++) fputc('\n', f);
    }
    wrote = true;
}

void PlainSink::block(const MdBlock& b) {
    const auto* code = std::get_if<MdCodeLine>(&b);
    if (code && code->pos == MdCodeLine::Open) fence_ = HighlightState{};
    separate(out_, last_block_ ? markdown_gap(*last_block_, b) : 1);
    fputs(render_to_string(render_block(b, &fence_), width_).c_str(), out_);
    fputc('\n', out_);
    last_block_ = b;
}

void PlainSink::write(const AppState& s) {
    /* Transcript items are written once, in seq order: an item closed and
     * removed shifts the ones after it, and seq skips what was written. */
    for (size_t item = 0; item < s.transcript.size(); item++) {
        const TranscriptItem& it = s.transcript[item];
        if (it.seq < last_seq_) continue;   // written by an earlier call
        if (it.seq > last_seq_) written_ = 0;  // a new item
        if (has_blocks(it.kind)) {
            if (written_ == 0) last_block_.reset();
            for (; written_ < it.blocks.size(); written_++) block(it.blocks[written_]);
        } else if (it.kind == ItemKind::Table) {
            if (written_ == 0) {
                separate(out_, 1);
                fputs(render_to_string(Table(*it.table), width_).c_str(), out_);
                fputc('\n', out_);
                written_ = 1;
            }
        } else if (it.kind == ItemKind::Media) {
            /* The plain sink has no graphics: the block's text fallback. */
            if (written_ == 0 && it.media) {
                separate(out_, 1);
                for (const std::string& line : {"[media: " + it.media->title + "]",
                                                std::string("graphics not supported in this terminal")}) {
                    fputs(render_to_string(Text({}, line), width_).c_str(), out_);
                    fputc('\n', out_);
                }
                written_ = 1;
            }
        } else if (it.kind != ItemKind::UserMessage && written_ <= it.text.size()) {
            /* written_ is the bytes written plus one, so an empty item still
             * writes its blank line; an extension starts after its "\n". */
            /* Warnings and errors are diagnostics: stderr, so a redirected
             * answer holds only the answer. */
            const bool diagnostic = it.kind == ItemKind::Error || (it.kind == ItemKind::Notice && it.level != Level::Info);
            FILE* f = diagnostic || it.err ? err_ : out_;
            std::string_view text = it.text;
            if (written_ > 0) text.remove_prefix(written_);
            else separate(f, 1);
            size_t start = 0;
            while (start <= text.size()) {
                size_t nl = text.find('\n', start);
                if (nl == std::string_view::npos) nl = text.size();
                /* Painting the line drops its SGR, as the terminal view would
                 * apply it, and wraps it at the sink's width. */
                const std::string line(text.substr(start, nl - start));
                fprintf(f, "%s\n", render_to_string(Text({}, line), width_).c_str());
                start = nl + 1;
            }
            written_ = it.text.size() + 1;
        }
        last_seq_ = it.seq;
    }
    fflush(out_);
    fflush(err_);
}

std::string footer_text(const Status& st) {
    std::string left;
    if (st.last_response_tokens > 0) left = "  └ " + tokens(st.last_response_tokens) + " tokens";
    std::string ctx;
    if (st.context_window > 0) {
        if (st.prompt_tokens > 0) {
            char pct[32];
            snprintf(pct, sizeof(pct), "%.1f%%", st.prompt_tokens * 100.0 / st.context_window);
            ctx = std::string(pct) + "/" + tokens(st.context_window);
        } else {
            ctx = "?/" + tokens(st.context_window);
        }
    } else if (!st.model.empty()) {
        ctx = "?";
    }
    std::string segment = ctx;
    if (!st.model.empty()) segment = ctx.empty() ? st.model : ctx + "  " + st.model;
    if (!left.empty() && !segment.empty()) return left + "   " + segment + "\n";
    if (!left.empty()) return left + "\n";
    if (!segment.empty()) return "  " + segment + "\n";
    return "";
}

}  // namespace tui::app
