#ifndef UI_TUI_TEXT_C_H
#define UI_TUI_TEXT_C_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Terminal cells occupied by s, counting wide characters as 2 and escape
 * sequences as 0. NULL is 0. */
size_t ui_text_width(const char *s);

/* Writes src into dst cut to at most max_cells cells, ending with ellipsis
 * when cut, never splitting a character. Invalid UTF-8 bytes are written as
 * U+FFFD. Cuts further if the result would not fit dst_size bytes. Always
 * NUL-terminates (dst_size > 0); returns the width written. NULL src writes "". */
size_t ui_text_truncate(char *dst, size_t dst_size, const char *src,
                        size_t max_cells, const char *ellipsis);

#ifdef __cplusplus
}
#endif

#endif
