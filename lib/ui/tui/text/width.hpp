#pragma once

namespace tui {

/* Terminal cells a code point occupies: 0, 1 or 2. Controls (C0, DEL, C1)
 * are 0; callers strip or translate them before display. */
int codepoint_width(char32_t cp) noexcept;

bool is_extended_pictographic(char32_t cp) noexcept;

}  // namespace tui
