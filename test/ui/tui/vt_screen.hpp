#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ui/tui/geometry.hpp"
#include "ui/tui/style/style.hpp"

namespace tui::test {

/* One APC graphics command (ESC _ G <k=v,...>;<payload> ESC \): the control
 * data keys, how many payload bytes followed, and the cursor position after
 * the preceding CUP when the string arrived. Non-G APC strings are consumed
 * but not recorded. */
struct ApcGraphics {
    std::string action;  // value of the a= key, empty when absent
    std::vector<std::pair<std::string, std::string>> params;
    size_t payload_len = 0;
    Point cursor;
    std::string param(std::string_view key) const;  // empty when absent
    bool has(std::string_view key) const;
};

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
    const std::vector<ApcGraphics>& apc_graphics() const { return apc_graphics_; }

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
    void record_apc(std::string_view body);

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
    std::string pending_string_;
    std::vector<ApcGraphics> apc_graphics_;
    bool pending_esc_ = false;  // a chunk ended on an undecided ESC
};

}  // namespace tui::test
