#include "markdown_parse.hpp"

#include <cctype>
#include <map>

namespace tui {

namespace {

bool is_punct(char c) { return std::ispunct(static_cast<unsigned char>(c)) != 0; }
bool is_alnum(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

bool blank(std::string_view s) { return trim(s).empty(); }

void push_text(std::vector<Inline>& out, std::string_view s) {
    if (s.empty()) return;
    if (!out.empty() && out.back().kind == Inline::Text) out.back().text += s;
    else out.push_back({.kind = Inline::Text, .text = std::string(s)});
}

/* Index of the closing delimiter `d` at or after `from`, skipping escapes
 * and code spans; npos when there is none. A single `*`/`_` closer is not
 * half of a doubled one, and `_` must not be followed by a word character. */
size_t find_closer(std::string_view s, size_t from, std::string_view d) {
    for (size_t i = from; i < s.size(); i++) {
        if (s[i] == '\\') {
            i++;
        } else if (s[i] == '`' && d != "`") {
            const size_t end = s.find('`', i + 1);
            if (end == std::string_view::npos) return std::string_view::npos;
            i = end;
        } else if (s.substr(i, d.size()) == d) {
            if (d.size() == 1 && (d[0] == '*' || d[0] == '_')) {
                if (i + 1 < s.size() && s[i + 1] == d[0]) {
                    i++;
                    continue;
                }
                if (d[0] == '_' && i + 1 < s.size() && is_alnum(s[i + 1])) continue;
            }
            if (i > from && !std::isspace(static_cast<unsigned char>(s[i - 1]))) return i;
        }
    }
    return std::string_view::npos;
}

}  // namespace

std::vector<Inline> parse_inlines(std::string_view s, bool optimistic) {
    std::vector<Inline> out;
    /* Per delimiter, the earliest position a closer search failed from: no
     * closer exists after it, so later openers need not search again. */
    std::map<std::string_view, size_t> no_closer_from;
    size_t i = 0;
    while (i < s.size()) {
        const char c = s[i];
        if (c == '\\' && i + 1 < s.size() && is_punct(s[i + 1])) {
            push_text(out, s.substr(i + 1, 1));
            i += 2;
            continue;
        }
        if (c == '`') {
            const size_t end = s.find('`', i + 1);
            if (end != std::string_view::npos) {
                out.push_back({.kind = Inline::Code, .text = std::string(s.substr(i + 1, end - i - 1))});
                i = end + 1;
            } else if (optimistic && i + 1 < s.size()) {
                out.push_back({.kind = Inline::Code, .text = std::string(s.substr(i + 1))});
                i = s.size();
            } else {
                push_text(out, "`");
                i++;
            }
            continue;
        }
        if (c == '[') {
            const size_t close = s.find(']', i + 1);
            if (close != std::string_view::npos && close + 1 < s.size() && s[close + 1] == '(') {
                const size_t end = s.find(')', close + 2);
                if (end != std::string_view::npos) {
                    out.push_back({.kind = Inline::Link,
                                   .url = std::string(s.substr(close + 2, end - close - 2)),
                                   .children = parse_inlines(s.substr(i + 1, close - i - 1), optimistic)});
                    i = end + 1;
                    continue;
                }
            }
            push_text(out, "[");
            i++;
            continue;
        }
        std::string_view delim;
        Inline::Kind kind = Inline::Text;
        if (s.substr(i, 3) == "***") {
            delim = "***";
            kind = Inline::Bold;
        } else if (s.substr(i, 2) == "**" || s.substr(i, 2) == "__") {
            delim = s.substr(i, 2);
            kind = Inline::Bold;
        } else if (s.substr(i, 2) == "~~") {
            delim = "~~";
            kind = Inline::Strike;
        } else if (c == '*' || (c == '_' && (i == 0 || !is_alnum(s[i - 1])))) {
            delim = s.substr(i, 1);
            kind = Inline::Italic;
        }
        /* An opener must be followed by non-space, so `2 * 3` stays literal. */
        if (kind != Inline::Text && i + delim.size() < s.size() &&
            !std::isspace(static_cast<unsigned char>(s[i + delim.size()]))) {
            const size_t body = i + delim.size();
            const auto miss = no_closer_from.find(delim);
            size_t end = std::string_view::npos;
            if (miss == no_closer_from.end() || body < miss->second) {
                end = find_closer(s, body, delim);
                if (end == std::string_view::npos) no_closer_from[delim] = body;
            }
            auto wrap = [&](std::vector<Inline> children) {
                if (delim == "***") children = {{.kind = Inline::Italic, .children = std::move(children)}};
                out.push_back({.kind = kind, .children = std::move(children)});
            };
            if (end != std::string_view::npos) {
                wrap(parse_inlines(s.substr(body, end - body), optimistic));
                i = end + delim.size();
                continue;
            }
            /* Inside an unclosed run, further unclosed openers stay literal,
             * which bounds the recursion. */
            if (optimistic) {
                wrap(parse_inlines(s.substr(body), false));
                i = s.size();
                continue;
            }
        }
        const size_t run = kind != Inline::Text ? delim.size() : 1;
        push_text(out, s.substr(i, run));
        i += run;
    }
    return out;
}

namespace {

struct Fence {
    char ch;
    size_t len;
    std::string_view rest;
};

std::optional<Fence> fence(std::string_view l) {
    l = trim(l);
    if (l.size() < 3 || (l[0] != '`' && l[0] != '~')) return std::nullopt;
    size_t n = 0;
    while (n < l.size() && l[n] == l[0]) n++;
    if (n < 3) return std::nullopt;
    return Fence{l[0], n, trim(l.substr(n))};
}

/* Three or more of one of `-`, `*`, `_`, spaces allowed between them. */
bool rule(std::string_view l) {
    l = trim(l);
    if (l.empty() || (l[0] != '-' && l[0] != '*' && l[0] != '_')) return false;
    int n = 0;
    for (char c : l) {
        if (c == l[0]) n++;
        else if (c != ' ') return false;
    }
    return n >= 3;
}

std::optional<MdHeading> heading(std::string_view l, bool optimistic) {
    size_t n = 0;
    while (n < l.size() && l[n] == '#') n++;
    if (n == 0 || n > 6 || (n < l.size() && l[n] != ' ')) return std::nullopt;
    std::string_view text = trim(l.substr(n));
    /* A closing run of `#` after a space is not part of the title. */
    size_t end = text.size();
    while (end > 0 && text[end - 1] == '#') end--;
    if (end == 0 || text[end - 1] == ' ') text = trim(text.substr(0, end));
    return MdHeading{static_cast<int>(n), parse_inlines(text, optimistic)};
}

std::optional<MdListItem> list_item(std::string_view l, bool optimistic) {
    size_t sp = 0;
    while (sp < l.size() && l[sp] == ' ') sp++;
    std::string_view r = l.substr(sp);
    if (r.size() >= 2 && (r[0] == '-' || r[0] == '*' || r[0] == '+') && r[1] == ' ') {
        return MdListItem{static_cast<int>(sp / 2), false, 0, parse_inlines(trim(r.substr(2)), optimistic)};
    }
    size_t d = 0;
    while (d < r.size() && std::isdigit(static_cast<unsigned char>(r[d]))) d++;
    if (d > 0 && d < 10 && d + 1 < r.size() && (r[d] == '.' || r[d] == ')') && r[d + 1] == ' ') {
        return MdListItem{static_cast<int>(sp / 2), true, std::stoi(std::string(r.substr(0, d))),
                          parse_inlines(trim(r.substr(d + 2)), optimistic)};
    }
    return std::nullopt;
}

bool table_line(std::string_view l) { return !trim(l).empty() && trim(l)[0] == '|'; }

/* `![title](media:<view-id>)` as the whole line: a media view embedded in a
 * reply. The view id is `<kind>-<n>` (letters, digits, `-`, `_`, `.`), and
 * anything else — an http image, an empty id, trailing text — is not one. */
std::optional<MdMedia> media_ref(std::string_view l) {
    l = trim(l);
    if (l.size() < 10 || l.substr(0, 2) != "![") return std::nullopt;
    const size_t open = l.find("](", 2);
    if (open == std::string_view::npos) return std::nullopt;
    if (l.back() != ')' || l.size() - 1 <= open + 3) return std::nullopt;
    const std::string_view target = l.substr(open + 2, l.size() - open - 3);
    if (target.substr(0, 6) != "media:") return std::nullopt;
    const std::string_view view = target.substr(6);
    if (view.empty()) return std::nullopt;
    for (char c : view) {
        if (!is_alnum(c) && c != '-' && c != '_' && c != '.') return std::nullopt;
    }
    return MdMedia{std::string(view), std::string(l.substr(2, open - 2))};
}

std::vector<std::string> cells(std::string_view l) {
    l = trim(l);
    if (!l.empty() && l.front() == '|') l.remove_prefix(1);
    if (!l.empty() && l.back() == '|' && (l.size() < 2 || l[l.size() - 2] != '\\')) l.remove_suffix(1);
    std::vector<std::string> out;
    std::string cur;
    for (size_t i = 0; i < l.size(); i++) {
        if (l[i] == '\\' && i + 1 < l.size() && l[i + 1] == '|') {
            cur += '|';
            i++;
        } else if (l[i] == '|') {
            out.emplace_back(trim(cur));
            cur.clear();
        } else {
            cur += l[i];
        }
    }
    out.emplace_back(trim(cur));
    return out;
}

std::optional<std::vector<ColAlign>> delimiter_row(std::string_view l, size_t columns) {
    if (!table_line(l)) return std::nullopt;
    std::vector<ColAlign> align;
    for (const std::string& c : cells(l)) {
        std::string_view v = c;
        const bool left = !v.empty() && v.front() == ':', right = !v.empty() && v.back() == ':';
        if (left) v.remove_prefix(1);
        if (right && !v.empty()) v.remove_suffix(1);
        if (v.empty() || v.find_first_not_of('-') != std::string_view::npos) return std::nullopt;
        align.push_back(left && right ? ColAlign::Center : right ? ColAlign::Right : ColAlign::Left);
    }
    if (align.size() != columns) return std::nullopt;
    return align;
}

}  // namespace

void MarkdownStream::append(std::string_view bytes) {
    for (char c : bytes) {
        if (c == '\r') continue;
        source_ += c;
        if (c == '\n') {
            const std::string l = std::move(partial_);
            partial_.clear();
            line(l);
        } else {
            partial_ += c;
        }
    }
}

void MarkdownStream::finish() {
    if (finished_) return;
    finished_ = true;
    if (!partial_.empty()) {
        const std::string l = std::move(partial_);
        partial_.clear();
        line(l);
    }
    if (table_header_) {
        paragraph_.push_back(*table_header_);
        table_header_.reset();
    }
    flush_table();
    flush_paragraph();
    if (in_fence_) {
        emit(MdCodeLine{fence_lang_, "", MdCodeLine::Close});
        in_fence_ = false;
    }
}

void MarkdownStream::flush_paragraph() {
    if (paragraph_.empty()) return;
    std::string joined;
    for (const std::string& l : paragraph_) {
        if (!joined.empty()) joined += ' ';
        joined += trim(l);
    }
    paragraph_.clear();
    emit(MdParagraph{parse_inlines(joined, optimistic_)});
}

void MarkdownStream::flush_table() {
    if (!table_) return;
    emit(std::move(*table_));
    table_.reset();
}

void MarkdownStream::line(std::string_view l) {
    if (in_fence_) {
        const std::optional<Fence> f = fence(l);
        if (f && f->ch == fence_char_ && f->len >= fence_len_ && f->rest.empty()) {
            emit(MdCodeLine{fence_lang_, "", MdCodeLine::Close});
            in_fence_ = false;
        } else {
            emit(MdCodeLine{fence_lang_, std::string(l), MdCodeLine::Body});
        }
        return;
    }
    if (table_header_) {
        const std::vector<std::string> header = cells(*table_header_);
        if (const auto align = delimiter_row(l, header.size())) {
            table_ = MdTable{header, *align, {}};
            table_header_.reset();
            return;
        }
        paragraph_.push_back(*table_header_);
        table_header_.reset();
    }
    if (table_) {
        if (table_line(l)) {
            std::vector<std::string> row = cells(l);
            row.resize(table_->header.size());
            table_->rows.push_back(std::move(row));
            return;
        }
        flush_table();
    }
    if (blank(l)) {
        flush_paragraph();
        return;
    }
    if (const std::optional<Fence> f = fence(l)) {
        flush_paragraph();
        in_fence_ = true;
        fence_char_ = f->ch;
        fence_len_ = f->len;
        fence_lang_ = std::string(f->rest);
        emit(MdCodeLine{fence_lang_, "", MdCodeLine::Open});
        return;
    }
    if (rule(l)) {
        flush_paragraph();
        emit(MdRule{});
        return;
    }
    if (auto h = heading(l, optimistic_)) {
        flush_paragraph();
        emit(std::move(*h));
        return;
    }
    if (auto li = list_item(l, optimistic_)) {
        flush_paragraph();
        emit(std::move(*li));
        return;
    }
    if (trim(l).starts_with('>')) {
        flush_paragraph();
        std::string_view q = trim(l).substr(1);
        if (q.starts_with(' ')) q.remove_prefix(1);
        emit(MdQuote{parse_inlines(q, optimistic_)});
        return;
    }
    if (auto m = media_ref(l)) {
        flush_paragraph();
        emit(std::move(*m));
        return;
    }
    if (table_line(l)) {
        flush_paragraph();
        table_header_ = std::string(l);
        return;
    }
    paragraph_.emplace_back(l);
}

std::vector<MdBlock> MarkdownStream::take_stable() {
    std::vector<MdBlock> out = std::move(stable_);
    stable_.clear();
    return out;
}

std::optional<MdBlock> MarkdownStream::tail() const {
    if (in_fence_) {
        if (partial_.empty()) return std::nullopt;
        return MdCodeLine{fence_lang_, partial_, MdCodeLine::Body};
    }
    if (finished_) return std::nullopt;
    /* Copy only what finish() reads: source_ holds the whole message and
     * stable_ every committed block, and both grow with the response. */
    MarkdownStream rest;
    rest.partial_ = partial_;
    rest.paragraph_ = paragraph_;
    rest.table_header_ = table_header_;
    rest.table_ = table_;
    rest.optimistic_ = true;
    rest.finish();
    if (rest.stable_.empty()) return std::nullopt;
    return std::move(rest.stable_.front());
}

int markdown_gap(const MdBlock& prev, const MdBlock& next) {
    if (std::holds_alternative<MdListItem>(prev) && std::holds_alternative<MdListItem>(next)) return 0;
    if (std::holds_alternative<MdQuote>(prev) && std::holds_alternative<MdQuote>(next)) return 0;
    const auto* a = std::get_if<MdCodeLine>(&prev);
    const auto* b = std::get_if<MdCodeLine>(&next);
    if (a && b && a->pos != MdCodeLine::Close && b->pos != MdCodeLine::Open) return 0;
    return 1;
}

}  // namespace tui
