#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace tui {

/* Input history on libhistory (the history file keeps readline's format).
 * Entries are stored one per line with '\\' and '\n' escaped, so multi-line
 * input round-trips; entries saved before escaping existed are read with
 * escapes interpreted, so an old literal backslash-n reads back as a newline.
 * libhistory's state is global, hence one instance per process. */
class History {
public:
    static History& instance();

    bool load(const std::string& path);
    bool save(const std::string& path) const;
    void add(std::string_view entry);
    void clear();

    size_t size() const;
    std::string at(size_t i) const;  // 0 = oldest
    /* Newest entry at or before `from` containing needle. */
    std::optional<size_t> search_back(std::string_view needle, size_t from) const;

private:
    History();
};

}  // namespace tui
