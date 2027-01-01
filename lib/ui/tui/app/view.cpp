#include "view.hpp"

#include <map>
#include <memory>

#include "../components/basic.hpp"
#include "../components/markdown.hpp"
#include "../components/media_block.hpp"
#include "../components/scroll_view.hpp"
#include "../components/select_list.hpp"
#include "../components/text_input.hpp"
#include "../media/frame_host.hpp"
#include "../text/text.hpp"

namespace tui::app {

namespace {

bool has_blocks(ItemKind k) { return k == ItemKind::Answer || k == ItemKind::Thinking; }

const char* token_of(ItemKind k) { return k == ItemKind::Thinking ? "thinking" : "text"; }

/* One committed row group of the transcript: a block of an Answer or
 * Thinking item, or a line of a text item. Items only grow at the end, so
 * the list of units only grows at the end and Static can commit each once. */
struct Unit {
    size_t item;
    size_t part;
    size_t offset = 0, length = 0;  // a text line's bytes within the item
    bool operator==(const Unit&) const = default;
};

void append_units(const TranscriptItem& it, size_t i, std::vector<Unit>& out) {
    if (has_blocks(it.kind)) {
        for (size_t k = 0; k < it.blocks.size(); k++) out.push_back({i, k});
        return;
    }
    if (it.kind == ItemKind::Table) {
        out.push_back({i, 0});
        return;
    }
    size_t start = 0;
    for (size_t k = 0;; k++) {
        const size_t nl = it.text.find('\n', start);
        const size_t end = nl == std::string::npos ? it.text.size() : nl;
        out.push_back({i, k, start, end - start});
        if (nl == std::string::npos) break;
        start = nl + 1;
    }
}

/* The transcript only grows: items are appended and the last one gains text
 * or blocks. Units of every earlier item are therefore final, so only the
 * last item is scanned again each render. */
struct UnitCache {
    std::vector<Unit> units;
    std::vector<uint64_t> seqs;  // seq of each item whose units are final
    size_t items = 0;            // items whose units are final
    size_t stable = 0;           // units.size() of those items
};

void extend_units(UnitCache& c, const AppState& s) {
    const size_t n = s.transcript.size();
    /* A media item comes and goes with its view, shifting the items after
     * it, so the cache only holds while the items it scanned keep their seq
     * and the transcript has not shrunk. */
    bool same = n >= c.items && c.seqs.size() == c.items;
    for (size_t i = 0; same && i < c.items; i++) same = s.transcript[i].seq == c.seqs[i];
    if (!same) c = UnitCache{};
    c.units.resize(c.stable);
    const size_t last = n > 0 ? n - 1 : 0;
    for (size_t i = c.items; i < last; i++) {
        append_units(s.transcript[i], i, c.units);
        c.seqs.push_back(s.transcript[i].seq);
    }
    c.items = last;
    c.stable = c.units.size();
    for (size_t i = last; i < n; i++) append_units(s.transcript[i], i, c.units);
}

/* Committed rows are kept in chunks so a frame touches only the chunks it
 * shows: painting walks the chunk boxes, not every row of a long session. */
constexpr size_t kChunkRows = 64;

struct RowChunks {
    std::vector<Element> rows;  // one rendered row per unit
    std::vector<Element> full;  // complete chunk boxes over rows
    size_t rendered = 0;        // units already rendered
};

Element chunk_box(const std::vector<Element>& rows, size_t begin, size_t end) {
    return Box({.direction = FlexDirection::Column, .width = Dim::pct(100)},
               std::vector<Element>(rows.begin() + begin, rows.begin() + end));
}

Element user_line(const std::string& line, TextProps props = {}, const std::string& tag = "") {
    std::vector<Element> spans = {Text({.color = "prompt"}, "> "), Text({}, line)};
    if (!tag.empty()) spans.push_back(Text({}, "  · " + tag));
    return Box({.width = Dim::pct(100), .background = "user_message_bg"}, {Text(props, std::move(spans))});
}

Element text_line(const TranscriptItem& it, const std::string& line) {
    switch (it.kind) {
        case ItemKind::UserMessage: return user_line(line);
        case ItemKind::Error: return Text({.color = "error"}, line);
        case ItemKind::Notice:
            return Text({.color = it.level == Level::Error ? "error" : it.level == Level::Warn ? "warning" : "text"}, line);
        case ItemKind::ToolGroup: {
            if (line.rfind("✓", 0) == 0) return Text({}, {Text({.color = "success"}, "✓"), Text({}, line.substr(3))});
            if (line.rfind("✗", 0) == 0) return Text({}, {Text({.color = "error"}, "✗"), Text({}, line.substr(3))});
            return Text({.color = "error"}, line);
        }
        default: return Text({}, line);
    }
}

/* One media block: a reply's `![title](media:<view>)`, `instance` counting
 * the blocks of that view before it (the same view may be embedded twice, and
 * the host places each block separately). Its pixels, focus and geometry tag
 * belong to the frame host; without one (the plain sink) the block is its
 * text fallback, drawn by render_block. Empty when the view is not open. */
Element media_element(const AppState& s, const MediaItem& m, int instance) {
    MediaBlockProps p;
    p.title = m.title;
    p.cols = m.cols;
    p.rows = m.rows;
    p.focused = m.focused;
    p.graphics_supported = false;
    FrameHost* host = s.media_host;
    if (host != nullptr) {
        p.tag = host->block_tag(m.view_id, instance);
        if (const MediaView* v = host->find_view(m.view_id)) {
            p.focused = v->focused;
            p.has_frame = v->generation > 0;
        }
        /* Pending counts as supported: the probe resolves within 200 ms and
         * the block shows `loading…` until then. */
        p.graphics_supported = host->probe_state() != ProbeState::None;
    }
    return MediaBlock(std::move(p), "media:" + m.view_id + "#" + std::to_string(instance));
}

/* How many answer blocks before unit `i` already embed `view`. */
int media_instance_of(const AppState& s, const std::vector<Unit>& units, size_t i, const std::string& view) {
    int n = 0;
    for (size_t k = 0; k < i; k++) {
        const TranscriptItem& it = s.transcript[units[k].item];
        if (it.kind != ItemKind::Answer) continue;
        const auto* m = std::get_if<MdMedia>(&it.blocks[units[k].part]);
        if (m != nullptr && m->view == view) n++;
    }
    return n;
}

int margin_between(const AppState& s, const Unit* prev, const Unit& u) {
    if (!prev) return 0;
    const TranscriptItem& a = s.transcript[prev->item];
    const TranscriptItem& b = s.transcript[u.item];
    if (prev->item != u.item) return gap(a.kind, b.kind);
    return has_blocks(b.kind) ? markdown_gap(a.blocks[prev->part], b.blocks[u.part]) : 0;
}

Element with_margin(Element e, int rows) {
    if (!e || rows <= 0) return e;
    return Box({.direction = FlexDirection::Column, .margin_top = rows}, {std::move(e)});
}

/* Highlight state per code fence, keyed by item, carried between units. */
using Fences = std::map<size_t, HighlightState>;

Element render_unit(const AppState& s, const std::vector<Unit>& units, size_t i, Fences& fences) {
    const Unit& u = units[i];
    const TranscriptItem& it = s.transcript[u.item];
    Element e;
    bool hidden = false;
    if (has_blocks(it.kind)) {
        const MdBlock& b = it.blocks[u.part];
        if (const auto* m = std::get_if<MdMedia>(&b)) {
            /* A view is shown only by an answer embedding it: in the thinking
             * trace (or with no host, where the plain sink has already drawn
             * the text fallback) it takes no space at all. */
            if (it.kind != ItemKind::Answer) {
                hidden = true;
            } else if (s.media_host == nullptr) {
                e = render_block(b, nullptr, token_of(it.kind));  // no host: the text fallback
            } else {
                const auto it_view = s.media_views.find(m->view);
                if (it_view == s.media_views.end()) {
                    hidden = true;  // closed, or never opened
                } else {
                    e = media_element(s, it_view->second, media_instance_of(s, units, i, m->view));
                }
            }
        } else {
            const auto* code = std::get_if<MdCodeLine>(&b);
            if (code && code->pos == MdCodeLine::Open) fences[u.item] = HighlightState{};
            e = render_block(b, code ? &fences[u.item] : nullptr, token_of(it.kind));
        }
    } else if (it.kind == ItemKind::Table) {
        e = Table(*it.table);
    } else {
        e = text_line(it, it.text.substr(u.offset, u.length));
    }
    if (hidden) return Element{};
    return with_margin(std::move(e), margin_between(s, i > 0 ? &units[i - 1] : nullptr, u));
}

std::string tokens(int n) {
    char buf[16];
    if (n >= 10000000) snprintf(buf, sizeof(buf), "%dM", (n + 500000) / 1000000);
    else if (n >= 1000000) snprintf(buf, sizeof(buf), "%.1fM", n / 1000000.0);
    else if (n >= 10000) snprintf(buf, sizeof(buf), "%dk", (n + 500) / 1000);
    else if (n >= 1000) snprintf(buf, sizeof(buf), "%.1fk", n / 1000.0);
    else snprintf(buf, sizeof(buf), "%d", n);
    return buf;
}

std::string elapsed(int secs) {
    if (secs < 60) return std::to_string(secs) + "s";
    char buf[24];
    snprintf(buf, sizeof(buf), "%dm%02ds", secs / 60, secs % 60);
    return buf;
}

struct ToolRowProps {
    ToolActivity tool;
    bool operator==(const ToolRowProps&) const = default;
};

Element tool_row(const ToolRowProps& p, Hooks& h) {
    auto [tick, set_tick] = h.use_state_fn(0);
    h.use_interval(1000, [set_tick = set_tick] { set_tick([](const int& t) { return t + 1; }); });
    const int64_t secs = std::max<int64_t>(0, (h.now() - p.tool.started_ms) / 1000);
    /* Only the args and progress shrink, so a narrow row never wraps the name or the timer. */
    std::vector<Element> row;
    row.push_back(Box({.shrink = 0}, {Spinner({.label = p.tool.name}, p.tool.id)}));
    if (!p.tool.args.empty())
        row.push_back(Box({.padding_left = 1},
                          {Text({.dim = true, .wrap = TextWrap::TruncateEnd}, "(" + p.tool.args + ")")}));
    row.push_back(Box({.shrink = 0, .padding_left = 1}, {Text({}, std::to_string(secs) + "s")}));
    if (!p.tool.progress.empty())
        row.push_back(Box({.padding_left = 1},
                          {Text({.dim = true, .wrap = TextWrap::TruncateEnd}, truncate(p.tool.progress, 60))}));
    return Box({}, std::move(row));
}

Element activity_row(const AppState& s) {
    /* A running tool's row carries its own spinner. */
    if (s.busy && !s.tools.empty()) return nullptr;
    const std::string line = footer_left(s.status, s.busy);
    if (line.empty()) return nullptr;
    return Text({.dim = true, .wrap = TextWrap::TruncateEnd}, line);
}

/* The running subagents and background tasks, shown whether a turn is busy
 * or the prompt is idle. The blank row is added by the caller, so the line
 * rests directly on the row below it. */
Element agents_row(const AppState& s) {
    const std::string line = footer_agents(s.status);
    if (line.empty()) return nullptr;
    return Text({.dim = true, .wrap = TextWrap::TruncateEnd}, line);
}

constexpr int kWheelRows = 3;

Element jump_pill() {
    return Box({.justify = Justify::Center, .width = Dim::pct(100)},
               {Text({.color = "dim", .inverse = true, .wrap = TextWrap::TruncateEnd}, " ↓ Jump to latest message · Ctrl+End ")},
               "jump");
}

Element status_row(const AppState& s) {
    const std::string right = footer_right(s.status);
    if (right.empty()) return nullptr;
    std::string color = "dim";
    if (s.status.context_window > 0 && s.status.prompt_tokens > 0) {
        const double pct = s.status.prompt_tokens * 100.0 / s.status.context_window;
        if (pct > 90.0) color = "error";
        else if (pct > 70.0) color = "warning";
    }
    return Box({.width = Dim::pct(100)},
               {Spacer(), Box({.shrink = 1, .min_width = Dim::cells(0)},
                              {Text({.color = color, .wrap = TextWrap::TruncateStart}, right)})},
               "status");
}

}  // namespace

int gap(ItemKind prev, ItemKind next) {
    if (prev == ItemKind::ToolGroup && next == ItemKind::ToolGroup) return 0;
    return 1;
}

Element render_item(const TranscriptItem& item) {
    AppState one;
    one.transcript.push_back(item);
    UnitCache cache;
    extend_units(cache, one);
    const std::vector<Unit>& units = cache.units;
    Fences fences;
    std::vector<Element> rows;
    for (size_t i = 0; i < units.size(); i++) rows.push_back(render_unit(one, units, i, fences));
    return Box({.direction = FlexDirection::Column}, std::move(rows));
}

std::string footer_left(const Status& s, bool busy) {
    const int session = s.prompt_tokens + s.completion_tokens;
    if (busy) return "● Working...";
    if (s.last_response_tokens > 0) {
        std::string line = "  └ " + tokens(s.last_response_tokens) + " tokens";
        if (session > 0) line += "       " + tokens(session) + " session";
        return line;
    }
    return "";
}

std::string footer_agents(const Status& s) {
    if (!s.agents.empty()) {
        const size_t n = s.agents.size();
        size_t shells = 0;
        for (const RunningWork& w : s.agents) shells += w.shell;
        const auto count = [](size_t k, const char* noun) {
            return std::to_string(k) + " " + noun + (k > 1 ? "s" : "");
        };
        std::string line = "  ";
        if (n > shells) line += count(n - shells, "agent");
        if (n > shells && shells > 0) line += ", ";
        if (shells > 0) line += count(shells, "task");
        line += ": ";
        for (size_t i = 0; i < n && i < 3; i++) {
            if (i > 0) line += ", ";
            line += truncate(s.agents[i].task, 20, Truncate::End, "...") + " (" + elapsed(s.agents[i].elapsed) + ")";
        }
        if (n > 3) line += ", +" + std::to_string(n - 3) + " more";
        return line;
    }
    return "";
}

std::string footer_right(const Status& s) {
    std::string ctx;
    if (s.context_window > 0) {
        if (s.prompt_tokens > 0) {
            char pct[32];
            snprintf(pct, sizeof(pct), "%.1f%%", s.prompt_tokens * 100.0 / s.context_window);
            ctx = std::string(pct) + "/" + tokens(s.context_window);
        } else {
            ctx = "?/" + tokens(s.context_window);
        }
    } else if (!s.model.empty()) {
        ctx = "?";
    }
    if (!s.model.empty()) ctx += "  " + s.model;
    if (s.plugins.empty()) return ctx;
    return ctx.empty() ? s.plugins : s.plugins + "  " + ctx;
}

Element App(const AppProps& p, Hooks& h) {
    h.use_store(*p.store, +[](const AppState& s) { return s.revision; });
    const AppState& s = p.store->state();
    auto fences = h.use_ref(std::make_shared<Fences>());
    Store<AppState>* store = p.store;

    /* Fullscreen: nullopt follows the bottom, otherwise the transcript row at
     * the top of the window, held while output arrives below it. */
    const auto [top, set_top] = h.use_state(std::optional<int>{});
    auto metrics = h.use_ref(std::make_shared<ScrollMetrics>());
    /* Units never change once present, so each is rendered once, as Static would. */
    auto& unit_cache = h.use_ref(UnitCache{});
    extend_units(unit_cache, s);
    const std::vector<Unit>& units = unit_cache.units;
    auto& row_chunks = h.use_ref(RowChunks{});
    /* The committed rows are one cached element, rebuilt only when a unit is
     * added: an unchanged transcript then skips reconcile, layout and paint
     * bounds, leaving only the live rows to lay out each frame. */
    auto& transcript_box = h.use_ref(Element{});
    if (units.size() < row_chunks.rendered) {
        row_chunks = RowChunks{};
        transcript_box.reset();
    }

    std::vector<Element> rows;
    if (p.fullscreen) {
        bool dirty = false;
        while (row_chunks.rendered < units.size()) {
            row_chunks.rows.push_back(render_unit(s, units, row_chunks.rendered, *fences));
            row_chunks.rendered++;
            dirty = true;
        }
        /* A media block's frame, focus and layout change without its unit
         * moving, so its row renders again every pass and the chunk holding
         * it is rebuilt. */
        for (size_t i = 0; i < units.size(); i++) {
            const TranscriptItem& it = s.transcript[units[i].item];
            if (!has_blocks(it.kind) || !std::holds_alternative<MdMedia>(it.blocks[units[i].part])) continue;
            row_chunks.rows[i] = render_unit(s, units, i, *fences);
            const size_t chunk = i / kChunkRows;
            if ((chunk + 1) * kChunkRows <= row_chunks.rendered && chunk < row_chunks.full.size())
                row_chunks.full[chunk] =
                    chunk_box(row_chunks.rows, chunk * kChunkRows, (chunk + 1) * kChunkRows);
            dirty = true;
        }
        if (dirty) {
            while ((row_chunks.full.size() + 1) * kChunkRows <= row_chunks.rendered) {
                const size_t begin = row_chunks.full.size() * kChunkRows;
                row_chunks.full.push_back(chunk_box(row_chunks.rows, begin, begin + kChunkRows));
            }
            std::vector<Element> kids = row_chunks.full;
            const size_t open = row_chunks.full.size() * kChunkRows;
            if (open < row_chunks.rendered) kids.push_back(chunk_box(row_chunks.rows, open, row_chunks.rendered));
            transcript_box = Box({.direction = FlexDirection::Column, .width = Dim::pct(100)}, std::move(kids));
        }
        rows.push_back(transcript_box);
    } else {
        rows.push_back(Static(units.size(), [store, units = &unit_cache, fences](size_t i) {
            return render_unit(store->state(), units->units, i, *fences);
        }, "transcript"));
    }

    const Unit* last = units.empty() ? nullptr : &units.back();
    /* The first live row sits one gap below the transcript, as it will once committed. */
    const size_t transcript_rows = rows.size();
    auto live_margin = [&](ItemKind kind) {
        return rows.size() == transcript_rows && last ? gap(s.transcript[last->item].kind, kind) : 0;
    };
    for (const MarkdownStream* m : {&s.thinking, &s.answer}) {
        const std::optional<MdBlock> tail = m->tail();
        if (!tail) continue;
        const ItemKind kind = m == &s.answer ? ItemKind::Answer : ItemKind::Thinking;
        int margin = 0;
        if (last) {
            const TranscriptItem& li = s.transcript[last->item];
            margin = li.kind == kind && last->item >= s.turn_first_item ? markdown_gap(li.blocks[last->part], *tail)
                                                                        : gap(li.kind, kind);
        }
        /* An answer that is embedding a view shows the live block as soon as
         * the line is complete, before it is committed. */
        Element tail_row;
        const auto* media_ref = std::get_if<MdMedia>(&*tail);
        if (media_ref != nullptr) {
            if (kind == ItemKind::Answer && s.media_host != nullptr) {
                const auto it_view = s.media_views.find(media_ref->view);
                if (it_view != s.media_views.end()) {
                    const int instance = media_instance_of(s, units, units.size(), media_ref->view);
                    tail_row = media_element(s, it_view->second, instance);
                }
            }
        } else {
            tail_row = render_block(*tail, nullptr, token_of(kind));
        }
        if (tail_row) rows.push_back(with_margin(std::move(tail_row), margin));
    }
    for (const ToolActivity& t : s.tools)
        rows.push_back(with_margin(create(tool_row, ToolRowProps{t}, t.id), live_margin(ItemKind::ToolGroup)));
    /* Busy, the activity row sits a row below whatever is above it; idle, its └ hangs off the answer. */
    Element activity = activity_row(s);
    Element agents = agents_row(s);
    const bool has_agents = static_cast<bool>(agents);
    const bool above = last || rows.size() > transcript_rows;
    const bool has_activity = static_cast<bool>(activity) || has_agents;
    rows.push_back(with_margin(std::move(activity), s.busy && above ? 1 : 0));
    /* The space goes before the agents line, not after it. */
    rows.push_back(with_margin(std::move(agents), 1));
    if (p.fullscreen) {
        const int max = std::max(0, metrics->content_height() - metrics->view.h);
        const bool scrolled = top && *top < max;
        std::vector<Element> content = std::move(rows);
        rows = {ScrollView({.height = 0, .scroll_top = scrolled ? top : std::nullopt, .follow_bottom = true, .metrics = metrics},
                           std::move(content), "transcript")};
        if (scrolled) rows.push_back(jump_pill());
        /* Keys reach App after the prompt or choice list declines them. */
        auto scroll = [metrics, top = top, set_top = set_top](std::string_view act, int by = 0) {
            const int page = metrics->view.h;
            const int max = std::max(0, metrics->content_height() - page);
            const int cur = top ? std::min(*top, max) : max;
            const std::optional<int> next = by ? std::clamp(cur + by, 0, max) : scroll_target(act, cur, max, page);
            if (!next) return false;
            set_top(*next >= max ? std::nullopt : next);
            return true;
        };
        h.use_action("transcript", [scroll](std::string_view act) { return scroll(act); });
        h.use_input([metrics, scroll, scrolled](const InputEvent& ev) {
            const auto* m = std::get_if<MouseEvent>(&ev);
            if (!m) return false;
            if (m->kind == MouseEvent::WheelUp || m->kind == MouseEvent::WheelDown) {
                scroll({}, m->kind == MouseEvent::WheelUp ? -kWheelRows : kWheelRows);
                return true;
            }
            /* The pill sits on the row just below the window. */
            if (scrolled && m->kind == MouseEvent::Press && m->button == 0 && m->at.y == metrics->view.y + metrics->view.h)
                return scroll("scroll.bottom");
            return false;
        });
    }
    /* Pending input previews the user message it becomes: one gap above the block, none within it. */
    bool first_pending = true;
    auto pending_margin = [&] {
        const int m = first_pending && (above || has_activity) ? 1 : 0;
        first_pending = false;
        return m;
    };
    for (const std::string& q : s.steering)
        rows.push_back(with_margin(user_line(q, {.dim = true}, "steering"), pending_margin()));
    for (const std::string& q : s.queued)
        rows.push_back(with_margin(user_line(q, {.dim = true}, "queued"), pending_margin()));
    /* With agents shown and nothing pending between, the agents line rests
     * directly on the prompt; otherwise keep the usual gap. */
    const int input_margin = has_agents && first_pending ? 0 : has_activity || above || !first_pending ? 1 : 0;
    /* Non-interactive runs never read the terminal, so no prompt, no choice
     * list and no cursor: just the transcript and the status footer. */
    if (p.interactive) {
        /* Keyed: the rows above come and go, and the prompt must keep its text. */
        if (s.choice) {
            /* The first line of the title is the heading; further lines are detail. */
            const std::string& title = s.choice->title;
            const size_t nl = title.find('\n');
            rows.push_back(with_margin(Text({.bold = true}, title.substr(0, nl)), input_margin));
            for (size_t at = nl; at != std::string::npos;) {
                const size_t next = title.find('\n', at + 1);
                rows.push_back(Text({.dim = true}, title.substr(at + 1, next == std::string::npos ? next : next - at - 1)));
                at = next;
            }
            rows.push_back(SelectList({.items = s.choice->items,
                                       .initial = s.choice->initial,
                                       .focus_id = "choice",
                                       .on_select = [cb = p.on_choose](std::vector<std::string> v) {
                                           if (cb && !v.empty()) cb(v.front());
                                       },
                                       .on_cancel = p.on_choose_cancel},
                                      "choice"));
        } else {
            std::vector<std::string> pending = s.steering;
            pending.insert(pending.end(), s.queued.begin(), s.queued.end());
            rows.push_back(Box({.direction = FlexDirection::Column, .margin_top = input_margin},
                               {TextInput({.prompt = "> ",
                                           .history_skip = std::move(pending),
                                           .completions = p.completions,
                                           .on_submit = p.on_submit,
                                           .on_change = p.on_change,
                                           .on_eof = p.on_eof})}, "prompt"));
        }
    }
    rows.push_back(status_row(s));
    return Box({.direction = FlexDirection::Column, .width = Dim::pct(100), .height = p.fullscreen ? Dim::pct(100) : Dim{}},
               std::move(rows));
}

void register_transcript_bindings(Keymap& k) {
    k.bind("transcript", "pageup", "scroll.page_up");
    k.bind("transcript", "pagedown", "scroll.page_down");
    k.bind("transcript", "ctrl+end", "scroll.bottom");
}

}  // namespace tui::app
