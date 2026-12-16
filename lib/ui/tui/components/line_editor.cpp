#include "line_editor.hpp"

#include <algorithm>
#include <cctype>

#include "../text/cluster.hpp"

namespace tui {

namespace {

constexpr size_t kKillRingMax = 10;

}  // namespace

size_t LineEditor::prev_boundary(size_t pos) const {
    size_t p = 0, last = 0;
    while (p < pos) {
        last = p;
        p += next_cluster(text_, p).len;
    }
    return last;
}

size_t LineEditor::next_boundary(size_t pos) const {
    return pos >= text_.size() ? text_.size() : pos + next_cluster(text_, pos).len;
}

bool LineEditor::is_word(size_t pos, bool whitespace) const {
    const auto c = static_cast<unsigned char>(text_[pos]);
    if (whitespace) return !std::isspace(c);
    return c >= 0x80 || std::isalnum(c);
}

size_t LineEditor::word_left(size_t pos, bool whitespace) const {
    std::vector<size_t> starts;
    for (size_t p = 0; p < pos; p += next_cluster(text_, p).len) starts.push_back(p);
    size_t i = starts.size();
    while (i > 0 && !is_word(starts[i - 1], whitespace)) i--;
    while (i > 0 && is_word(starts[i - 1], whitespace)) i--;
    return i < starts.size() ? starts[i] : pos;
}

size_t LineEditor::word_right(size_t pos) const {
    while (pos < text_.size() && !is_word(pos, false)) pos = next_boundary(pos);
    while (pos < text_.size() && is_word(pos, false)) pos = next_boundary(pos);
    return pos;
}

void LineEditor::remember() { undo_.push_back({text_, cursor_}); }

void LineEditor::erase(size_t from, size_t to) {
    text_.erase(from, to - from);
    cursor_ = from;
}

void LineEditor::kill(size_t from, size_t to, bool backward) {
    if (from >= to) return;
    remember();
    const std::string killed = text_.substr(from, to - from);
    if (last_was_kill_ && !kill_ring_.empty()) {
        std::string& head = kill_ring_.back();
        head = backward ? killed + head : head + killed;
    } else {
        kill_ring_.push_back(killed);
        if (kill_ring_.size() > kKillRingMax) kill_ring_.erase(kill_ring_.begin());
    }
    erase(from, to);
}

void LineEditor::yank_entry(size_t index) {
    const std::string& s = kill_ring_[index];
    text_.insert(cursor_, s);
    cursor_ += s.size();
    yank_index_ = index;
    last_yank_len_ = s.size();
}

void LineEditor::insert(std::string_view s) {
    if (searching_) {
        query_ += s;
        search_step(search_pos_);
        return;
    }
    if (!last_was_insert_) remember();
    text_.insert(cursor_, s);
    cursor_ += s.size();
    last_was_insert_ = true;
    last_was_kill_ = last_was_yank_ = false;
}

void LineEditor::set(std::string s) {
    text_ = std::move(s);
    cursor_ = text_.size();
    undo_.clear();
    browsing_ = searching_ = false;
    last_was_insert_ = last_was_kill_ = last_was_yank_ = false;
}

void LineEditor::history_move(int dir) {
    if (!history_ || history_->size() == 0) return;
    const size_t n = history_->size();
    if (!browsing_) {
        if (dir > 0) return;
        draft_ = text_;
        history_pos_ = n;
        browsing_ = true;
    }
    size_t pos = history_pos_;
    do {
        if (dir < 0 && pos == 0) return;
        pos = dir < 0 ? pos - 1 : pos + 1;
    } while (pos < n && std::find(history_skip_.begin(), history_skip_.end(), history_->at(pos)) != history_skip_.end());
    history_pos_ = pos;
    if (history_pos_ >= n) {
        text_ = draft_;
        browsing_ = false;
    } else {
        text_ = history_->at(history_pos_);
    }
    cursor_ = text_.size();
    undo_.clear();
}

void LineEditor::search_step(size_t from) {
    if (!history_ || query_.empty()) return;
    const auto hit = history_->search_back(query_, from);
    if (!hit) return;
    search_pos_ = *hit;
    text_ = history_->at(*hit);
    cursor_ = text_.size();
}

void LineEditor::end_search() {
    searching_ = false;
    query_.clear();
    undo_.clear();
}

bool LineEditor::apply(std::string_view a) {
    if (searching_) {
        if (a == "input.search_back") {
            if (search_pos_ > 0 && search_pos_ <= history_->size()) search_step(search_pos_ - 1);
            return true;
        }
        if (a == "input.search_cancel") {
            text_ = before_search_.text;
            cursor_ = before_search_.cursor;
            end_search();
            return true;
        }
        if (a == "input.backspace") {
            if (!query_.empty()) query_.erase(query_.size() - 1);
            return true;
        }
        end_search();
    }

    const bool was_kill = last_was_kill_;
    const bool was_yank = last_was_yank_;
    last_was_insert_ = last_was_kill_ = last_was_yank_ = false;

    if (a == "input.left") cursor_ = prev_boundary(cursor_);
    else if (a == "input.right") cursor_ = next_boundary(cursor_);
    else if (a == "input.word_left") cursor_ = word_left(cursor_);
    else if (a == "input.word_right") cursor_ = word_right(cursor_);
    else if (a == "input.home") cursor_ = 0;
    else if (a == "input.end") cursor_ = text_.size();
    else if (a == "input.backspace") {
        if (cursor_ > 0) {
            remember();
            erase(prev_boundary(cursor_), cursor_);
        }
    } else if (a == "input.delete" || a == "input.delete_or_eof") {
        if (cursor_ < text_.size()) {
            remember();
            const size_t at = cursor_;
            erase(at, next_boundary(at));
        }
    } else if (a == "input.kill_end" || a == "input.kill_start" || a == "input.kill_word_back" ||
               a == "input.kill_word_back.word" || a == "input.kill_word") {
        last_was_kill_ = was_kill;
        if (a == "input.kill_end") kill(cursor_, text_.size(), false);
        else if (a == "input.kill_start") kill(0, cursor_, true);
        else if (a == "input.kill_word") kill(cursor_, word_right(cursor_), false);
        else kill(word_left(cursor_, a == "input.kill_word_back"), cursor_, true);
        last_was_kill_ = true;
    } else if (a == "input.yank") {
        if (!kill_ring_.empty()) {
            remember();
            yank_entry(kill_ring_.size() - 1);
            last_was_yank_ = true;
        }
    } else if (a == "input.yank_pop") {
        if (was_yank && !kill_ring_.empty()) {
            erase(cursor_ - last_yank_len_, cursor_);
            yank_entry((yank_index_ + kill_ring_.size() - 1) % kill_ring_.size());
            last_was_yank_ = true;
        }
    } else if (a == "input.undo") {
        if (!undo_.empty()) {
            text_ = std::move(undo_.back().text);
            cursor_ = undo_.back().cursor;
            undo_.pop_back();
        }
    } else if (a == "input.transpose") {
        if (cursor_ > 0 && next_boundary(0) < text_.size()) {
            remember();
            const size_t b = cursor_ == text_.size() ? prev_boundary(cursor_) : cursor_;
            const size_t start = prev_boundary(b), end = next_boundary(b);
            const std::string left = text_.substr(start, b - start);
            const std::string right = text_.substr(b, end - b);
            text_.replace(start, end - start, right + left);
            cursor_ = end;
        }
    } else if (a == "input.history_prev") history_move(-1);
    else if (a == "input.history_next") history_move(1);
    else if (a == "input.search_back") {
        if (history_) {
            before_search_ = {text_, cursor_};
            searching_ = true;
            query_.clear();
            search_pos_ = history_->size();
        }
    } else if (a == "input.search_cancel") {
    } else if (a == "input.newline") {
        insert("\n");
    } else {
        return false;
    }
    return true;
}

void register_text_input_bindings(Keymap& k) {
    static const std::pair<const char*, const char*> kBindings[] = {
        {"ctrl+b", "input.left"},           {"left", "input.left"},
        {"ctrl+f", "input.right"},          {"right", "input.right"},
        {"alt+b", "input.word_left"},       {"ctrl+left", "input.word_left"},
        {"alt+f", "input.word_right"},      {"ctrl+right", "input.word_right"},
        {"ctrl+a", "input.home"},           {"home", "input.home"},
        {"ctrl+e", "input.end"},            {"end", "input.end"},
        {"backspace", "input.backspace"},   {"delete", "input.delete"},
        {"ctrl+d", "input.delete_or_eof"},  {"ctrl+k", "input.kill_end"},
        {"ctrl+u", "input.kill_start"},     {"ctrl+w", "input.kill_word_back"},
        {"alt+backspace", "input.kill_word_back.word"},
        {"alt+d", "input.kill_word"},       {"ctrl+y", "input.yank"},
        {"alt+y", "input.yank_pop"},        {"ctrl+_", "input.undo"},
        {"ctrl+t", "input.transpose"},
        {"up", "input.history_prev"},       {"ctrl+p", "input.history_prev"},
        {"down", "input.history_next"},     {"ctrl+n", "input.history_next"},
        {"ctrl+r", "input.search_back"},    {"ctrl+g", "input.search_cancel"},
        {"enter", "input.submit"},          {"alt+enter", "input.newline"},
        {"ctrl+j", "input.newline"},        {"shift+enter", "input.newline"},
        {"tab", "input.complete"},          {"escape", "input.dismiss"},
    };
    for (const auto& [chord, action] : kBindings) k.bind("input", chord, action);
}

}  // namespace tui
