#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "table.hpp"

namespace tui {

struct Inline {
    enum Kind { Text, Bold, Italic, Code, Strike, Link } kind = Text;
    std::string text;  // Text and Code content
    std::string url;   // Link target
    std::vector<Inline> children;
    bool operator==(const Inline&) const = default;
};

struct MdParagraph {
    std::vector<Inline> inlines;
    bool operator==(const MdParagraph&) const = default;
};
struct MdHeading {
    int level = 1;
    std::vector<Inline> inlines;
    bool operator==(const MdHeading&) const = default;
};
struct MdListItem {
    int depth = 0;
    bool ordered = false;
    int number = 0;
    std::vector<Inline> inlines;
    bool operator==(const MdListItem&) const = default;
};
struct MdCodeLine {
    std::string language;
    std::string text;
    enum Pos { Open, Body, Close } pos = Body;
    bool operator==(const MdCodeLine&) const = default;
};
struct MdTable {
    std::vector<std::string> header;
    std::vector<ColAlign> align;
    std::vector<std::vector<std::string>> rows;
    bool operator==(const MdTable&) const = default;
};
struct MdQuote {
    std::vector<Inline> inlines;
    bool operator==(const MdQuote&) const = default;
};
struct MdRule {
    bool operator==(const MdRule&) const = default;
};

/* A line of its own, `![title](media:<view-id>)`: the model's reply embeds a
 * live media view there. `title` is the alt text, empty when absent. */
struct MdMedia {
    std::string view;
    std::string title;
    bool operator==(const MdMedia&) const = default;
};

using MdBlock = std::variant<MdParagraph, MdHeading, MdListItem, MdCodeLine, MdTable, MdQuote, MdRule, MdMedia>;

/* Incremental markdown: bytes arrive in any split, and a block is handed
 * out once no later input can change it. */
class MarkdownStream {
public:
    void append(std::string_view bytes);
    void finish();

    std::vector<MdBlock> take_stable();  // in order; each block once
    std::optional<MdBlock> tail() const;  // optimistic parse of what is not yet stable
    const std::string& plain_text() const { return source_; }  // the source with CR dropped
    bool empty() const { return source_.empty(); }

private:
    void line(std::string_view l);
    void flush_paragraph();
    void flush_table();
    void emit(MdBlock b) { stable_.push_back(std::move(b)); }

    std::string source_;
    std::string partial_;  // bytes after the last newline
    std::vector<MdBlock> stable_;
    std::vector<std::string> paragraph_;
    std::optional<std::string> table_header_;  // a `|` line awaiting its delimiter row
    std::optional<MdTable> table_;
    bool in_fence_ = false;
    char fence_char_ = 0;
    size_t fence_len_ = 0;
    std::string fence_lang_;
    bool optimistic_ = false;
    bool finished_ = false;
};

/* Unclosed openers are literal unless `optimistic`, which styles them to the end. */
std::vector<Inline> parse_inlines(std::string_view s, bool optimistic);

/* Blank rows between two consecutive blocks. */
int markdown_gap(const MdBlock& prev, const MdBlock& next);

}  // namespace tui
