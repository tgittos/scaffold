#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "../input/keymap.hpp"
#include "history.hpp"

namespace tui {

/* An emacs-style line editor over UTF-8 text. The cursor is a byte offset
 * that always sits on a cluster boundary. Actions are the `input.*` names
 * bound by register_text_input_bindings(). */
class LineEditor {
public:
    const std::string& text() const { return text_; }
    size_t cursor() const { return cursor_; }

    void insert(std::string_view s);
    void set(std::string s);
    bool apply(std::string_view action);  // false for unknown actions
    void attach_history(History* h) { history_ = h; }
    /* Entries history browsing steps over, such as lines still waiting to be sent. */
    void skip_history(std::vector<std::string> entries) { history_skip_ = std::move(entries); }

    bool searching() const { return searching_; }
    const std::string& search_query() const { return query_; }

private:
    struct Snapshot {
        std::string text;
        size_t cursor;
    };
    size_t prev_boundary(size_t pos) const;
    size_t next_boundary(size_t pos) const;
    size_t word_left(size_t pos, bool whitespace = false) const;
    size_t word_right(size_t pos) const;
    bool is_word(size_t pos, bool whitespace) const;
    void kill(size_t from, size_t to, bool backward);
    void erase(size_t from, size_t to);
    void yank_entry(size_t index);
    void remember();
    void history_move(int dir);
    void search_step(size_t from);
    void end_search();

    std::string text_;
    size_t cursor_ = 0;
    std::vector<std::string> kill_ring_;
    size_t yank_index_ = 0;  // entry the last yank inserted
    size_t last_yank_len_ = 0;
    bool last_was_kill_ = false;
    bool last_was_yank_ = false;
    bool last_was_insert_ = false;
    std::vector<Snapshot> undo_;
    History* history_ = nullptr;
    size_t history_pos_ = 0;   // == history size while editing the new line
    bool browsing_ = false;
    std::string draft_;        // the line being edited before browsing history
    std::vector<std::string> history_skip_;
    bool searching_ = false;
    std::string query_;
    size_t search_pos_ = 0;
    Snapshot before_search_;
};

/* Default `input` context bindings (readline's emacs defaults). */
void register_text_input_bindings(Keymap& k);

}  // namespace tui
