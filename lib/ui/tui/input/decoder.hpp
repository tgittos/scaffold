#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "events.hpp"

namespace tui {

/* Turns terminal input bytes into events. Bytes may arrive split anywhere:
 * an incomplete sequence waits for more input, and a lone ESC becomes the
 * Escape key once esc_timeout_ms passes without a following byte. Unknown
 * sequences are dropped whole, never delivered as text. */
class Decoder {
public:
    explicit Decoder(int esc_timeout_ms = 500) : timeout_(esc_timeout_ms) {}

    void feed(std::string_view bytes, int64_t now_ms);
    void tick(int64_t now_ms);
    std::vector<InputEvent> take();
    std::optional<int64_t> deadline() const;

private:
    void parse(bool flush);
    size_t parse_one(size_t pos, bool flush);  // bytes consumed; 0 = need more input

    /* What terminator to swallow after a string was dropped at flush. */
    enum class Swallow { None, Apc, Dcs };

    int timeout_;
    std::string buf_;
    int64_t pending_since_ = -1;
    bool in_paste_ = false;
    std::string paste_;
    Swallow swallow_ = Swallow::None;
    std::vector<InputEvent> out_;
};

}  // namespace tui
