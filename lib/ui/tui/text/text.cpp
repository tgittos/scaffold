#include "text.hpp"

#include "cluster.hpp"

namespace tui {

namespace {

std::vector<Cluster> split_clusters(std::string_view s) {
    std::vector<Cluster> out;
    for (size_t pos = 0; pos < s.size();) {
        Cluster c = next_cluster(s, pos);
        out.push_back(c);
        pos += c.len;
    }
    return out;
}

bool is_escape(std::string_view s, const Cluster& c) { return s[c.offset] == '\x1b'; }

std::string_view slice(std::string_view s, const Cluster& c) { return s.substr(c.offset, c.len); }

/* Indices [0, n) of the longest prefix of clusters fitting budget cells. */
size_t fit_prefix(const std::vector<Cluster>& cs, size_t from, size_t to, int budget) {
    int used = 0;
    size_t i = from;
    while (i < to && used + cs[i].width <= budget) used += cs[i++].width;
    return i;
}

/* First index of the longest suffix of clusters in [from, to) fitting budget. */
size_t fit_suffix(const std::vector<Cluster>& cs, size_t from, size_t to, int budget) {
    int used = 0;
    size_t i = to;
    while (i > from && used + cs[i - 1].width <= budget) used += cs[--i].width;
    return i;
}

void append_range(std::string& out, std::string_view s, const std::vector<Cluster>& cs, size_t from, size_t to) {
    for (size_t i = from; i < to; i++) out += slice(s, cs[i]);
}

void append_escapes(std::string& out, std::string_view s, const std::vector<Cluster>& cs, size_t from, size_t to) {
    for (size_t i = from; i < to; i++) {
        if (is_escape(s, cs[i])) out += slice(s, cs[i]);
    }
}

bool is_space(std::string_view s, const Cluster& c) {
    return c.len == 1 && (s[c.offset] == ' ' || s[c.offset] == '\t');
}

class LineBuilder {
public:
    LineBuilder(std::vector<std::string>& lines, int width) : lines_(lines), width_(width) {}

    /* Appends one cluster, breaking first when it would overflow a non-empty
     * line. Zero-width escapes are held until the next visible cluster so
     * they travel with the text they style. */
    void put(std::string_view text, int w, bool escape) {
        if (escape) { held_ += text; return; }
        if (used_ > 0 && used_ + w > width_) newline();
        line_ += held_;
        held_.clear();
        line_ += text;
        used_ += w;
    }

    void newline() {
        lines_.push_back(std::move(line_));
        line_.clear();
        used_ = 0;
    }

    void finish() {
        line_ += held_;
        held_.clear();
        newline();
    }

    int used() const { return used_; }

private:
    std::vector<std::string>& lines_;
    int width_;
    std::string line_;
    std::string held_;
    int used_ = 0;
};

void wrap_hard(std::string_view para, int width, std::vector<std::string>& lines) {
    LineBuilder line(lines, width);
    for (const Cluster& c : split_clusters(para)) line.put(slice(para, c), c.width, is_escape(para, c));
    line.finish();
}

void wrap_words(std::string_view para, int width, std::vector<std::string>& lines) {
    const std::vector<Cluster> cs = split_clusters(para);
    LineBuilder line(lines, width);
    size_t i = 0;

    while (i < cs.size() && is_space(para, cs[i])) {
        line.put(slice(para, cs[i]), 1, false);
        i++;
    }

    std::string gap;
    int gap_width = 0;
    while (i < cs.size()) {
        if (is_space(para, cs[i])) {
            gap += slice(para, cs[i]);
            gap_width++;
            i++;
            continue;
        }
        size_t end = i;
        int word_width = 0;
        while (end < cs.size() && !is_space(para, cs[end])) word_width += cs[end++].width;

        if (line.used() > 0) {
            if (line.used() + gap_width + word_width <= width) {
                line.put(gap, gap_width, false);
            } else {
                line.newline();
            }
        }
        for (; i < end; i++) line.put(slice(para, cs[i]), cs[i].width, is_escape(para, cs[i]));
        gap.clear();
        gap_width = 0;
    }
    line.finish();
}

}  // namespace

int cell_width(std::string_view s) noexcept {
    int w = 0;
    for (size_t pos = 0; pos < s.size();) {
        Cluster c = next_cluster(s, pos);
        w += c.width;
        pos += c.len;
    }
    return w;
}

std::string truncate(std::string_view s, int max_cells, Truncate where, std::string_view ellipsis) {
    if (cell_width(s) <= max_cells) return std::string(s);
    if (max_cells <= 0) return {};

    const std::vector<Cluster> cs = split_clusters(s);
    const size_t n = cs.size();
    const int ellipsis_width = cell_width(ellipsis);
    const bool with_ellipsis = max_cells >= ellipsis_width;
    const int budget = with_ellipsis ? max_cells - ellipsis_width : max_cells;
    const std::string_view mark = with_ellipsis ? ellipsis : std::string_view{};

    std::string out;
    if (where == Truncate::Start && with_ellipsis) {
        const size_t keep = fit_suffix(cs, 0, n, budget);
        append_escapes(out, s, cs, 0, keep);
        out += mark;
        append_range(out, s, cs, keep, n);
    } else if (where == Truncate::Middle && with_ellipsis) {
        const size_t head = fit_prefix(cs, 0, n, (budget + 1) / 2);
        const size_t tail = fit_suffix(cs, head, n, budget / 2);
        append_range(out, s, cs, 0, head);
        out += mark;
        append_escapes(out, s, cs, head, tail);
        append_range(out, s, cs, tail, n);
    } else {
        /* Escapes at the cut style nothing that is kept, so they count as
         * dropped; any dropped escape collapses to one reset, which bounds
         * the output size and stops colour bleeding past the ellipsis. */
        size_t head = fit_prefix(cs, 0, n, budget);
        while (head > 0 && is_escape(s, cs[head - 1])) head--;
        append_range(out, s, cs, 0, head);
        out += mark;
        for (size_t i = head; i < n; i++) {
            if (is_escape(s, cs[i])) {
                out += "\x1b[0m";
                break;
            }
        }
    }
    return out;
}

std::vector<std::string> wrap(std::string_view s, int width, Wrap mode) {
    if (width < 1) width = 1;
    std::vector<std::string> lines;
    size_t start = 0;
    while (true) {
        const size_t nl = s.find('\n', start);
        const std::string_view para = s.substr(start, nl == std::string_view::npos ? std::string_view::npos : nl - start);
        if (mode == Wrap::Hard) {
            wrap_hard(para, width, lines);
        } else {
            wrap_words(para, width, lines);
        }
        if (nl == std::string_view::npos) break;
        start = nl + 1;
    }
    return lines;
}

}  // namespace tui

namespace tui {

std::string expand_tabs(std::string_view s, int stop) {
    if (s.find('\t') == std::string_view::npos) return std::string(s);
    std::string out;
    int col = 0;
    for (size_t pos = 0; pos < s.size();) {
        const Cluster c = next_cluster(s, pos);
        if (s[pos] == '\t') {
            const int n = stop - col % stop;
            out.append(static_cast<size_t>(n), ' ');
            col += n;
        } else {
            out.append(s.substr(pos, c.len));
            col = s[pos] == '\n' ? 0 : col + c.width;
        }
        pos += c.len;
    }
    return out;
}

}  // namespace tui
