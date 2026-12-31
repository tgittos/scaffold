#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "ui/tui/geometry.hpp"
#include "ui/tui/style/style.hpp"

namespace tui::test {

/* A terminal model that interprets exactly the escape subset the tui writer
 * may emit. Anything else is recorded in errors() so renderer tests catch
 * output a real terminal would misinterpret. */
class VtScreen {
public:
    VtScreen(int cols, int rows);

    void feed(std::string_view bytes);
    void resize(int cols, int rows);  // truncates or pads rows; no reflow

    std::string row(int y) const;  // trailing spaces trimmed
    const std::vector<std::string>& scrollback() const { return scrollback_; }
    Point cursor() const { return cursor_; }
    bool cursor_visible() const { return cursor_visible_; }
    bool alt_screen() const { return alt_; }
    bool mouse() const { return mouse_; }  // SGR button-event mouse reporting (?1002;1006)
    /* Kitty keyboard mode stack depth; terminals keep one per screen. */
    int kitty_depth(bool alt) const { return alt ? alt_kitty_ : main_kitty_; }
    const std::string& clipboard() const { return clipboard_; }  // last OSC 52 payload, base64
    Style style_at(int x, int y) const;
    const std::vector<std::string>& errors() const { return errors_; }

private:
    struct Cell {
        std::string ch = " ";
        Style style;
        bool cont = false;
    };
    using Grid = std::vector<std::vector<Cell>>;

    Grid& grid() { return alt_ ? alt_grid_ : main_; }
    const Grid& grid() const { return alt_ ? alt_grid_ : main_; }
    Grid blank_grid() const;
    void line_feed();
    void put(std::string_view cluster, int width);
    void csi(std::string_view params, char final);
    void private_mode(std::string_view params, char final);
    void erase_cells(int y, int from, int to);

    int cols_, rows_;
    Grid main_, alt_grid_;
    std::vector<std::string> scrollback_;
    std::string clipboard_;
    std::vector<std::string> errors_;
    Point cursor_{};
    Point saved_main_cursor_{};
    Style style_{};
    bool pending_wrap_ = false;
    bool cursor_visible_ = true;
    bool alt_ = false;
    bool mouse_ = false;
    int main_kitty_ = 0;
    int alt_kitty_ = 0;
    char string_kind_ = 0;  // inside an APC ('_') or DCS ('P') string
    bool pending_esc_ = false;  // a chunk ended on an undecided ESC
};

}  // namespace tui::test
