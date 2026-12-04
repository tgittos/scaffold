#pragma once

#include <string>
#include <vector>

#include "../core/element.hpp"

namespace tui {

enum class ColAlign { Left, Center, Right };

struct Column {
    std::string header;
    Dim width;  // Auto: the widest of header and cells
    ColAlign align = ColAlign::Left;
    TextWrap wrap = TextWrap::Wrap;
    bool operator==(const Column&) const = default;
};

struct TableProps {
    std::vector<Column> columns;
    std::vector<std::vector<std::string>> rows;
    BorderStyle border = BorderStyle::Single;
    bool header = true;
    bool operator==(const TableProps&) const = default;
};

/* Columns shrink to fit the available width; cells wrap within them. */
Element Table(TableProps p, Key key = {});

/* Content width of each column when the table may use `available` cells. */
std::vector<int> table_column_widths(const TableProps& p, int available);

}  // namespace tui
