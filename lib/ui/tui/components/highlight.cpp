#include "highlight.hpp"

#include <cctype>
#include <map>

namespace tui {

namespace {

std::map<std::string, Highlighter, std::less<>>& registry() {
    static std::map<std::string, Highlighter, std::less<>> r;
    return r;
}

bool ident(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

/* End of the quoted run starting at `i` (inside the quote); clears
 * `open_quote` when the closing quote is found. */
size_t scan_quote(std::string_view line, size_t i, HighlightState& st) {
    while (i < line.size()) {
        if (line[i] == '\\') {
            i += 2;
        } else if (line[i] == st.open_quote) {
            st.open_quote = 0;
            return i + 1;
        } else {
            i++;
        }
    }
    return line.size();
}

}  // namespace

void register_highlighter(std::string language, Highlighter fn) { registry()[std::move(language)] = std::move(fn); }

const Highlighter& highlighter_for(std::string_view language) {
    static const Highlighter generic = generic_highlighter;
    const auto it = registry().find(language);
    return it == registry().end() ? generic : it->second;
}

std::vector<HlSpan> generic_highlighter(std::string_view line, HighlightState& st) {
    std::vector<HlSpan> out;
    size_t i = 0;
    if (st.open_quote) {
        i = std::min(scan_quote(line, 0, st), line.size());
        out.push_back({0, i, "syntax.string"});
    }
    while (i < line.size()) {
        const char c = line[i];
        /* An apostrophe after a word character is prose, not a quote. */
        if (c == '"' || (c == '\'' && (i == 0 || !ident(line[i - 1])))) {
            st.open_quote = c;
            const size_t end = std::min(scan_quote(line, i + 1, st), line.size());
            out.push_back({i, end, "syntax.string"});
            i = end;
        } else if (c == '#' || line.substr(i, 2) == "//") {
            out.push_back({i, line.size(), "syntax.comment"});
            break;
        } else if (std::isdigit(static_cast<unsigned char>(c))) {
            size_t end = i;
            while (end < line.size() && std::isdigit(static_cast<unsigned char>(line[end]))) end++;
            if (end + 1 < line.size() && line[end] == '.' && std::isdigit(static_cast<unsigned char>(line[end + 1]))) {
                end++;
                while (end < line.size() && std::isdigit(static_cast<unsigned char>(line[end]))) end++;
            }
            out.push_back({i, end, "syntax.number"});
            i = end;
        } else if (ident(c)) {
            while (i < line.size() && ident(line[i])) i++;
        } else {
            i++;
        }
    }
    return out;
}

}  // namespace tui
