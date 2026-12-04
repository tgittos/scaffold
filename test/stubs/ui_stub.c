/* The UI's C API as plain stdio, for standalone tests that link library
 * code without the UI. */
#include "ui/tui/app/ui.h"

#include <stdarg.h>
#include <stdio.h>

static FILE *stream(UiStream s) { return s == UI_ERR ? stderr : stdout; }

void ui_vprintf(UiStream s, const char *fmt, va_list ap) { vfprintf(stream(s), fmt, ap); }

void ui_printf(UiStream s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stream(s), fmt, ap);
    va_end(ap);
}

void ui_print_flush(UiStream s) { fflush(stream(s)); }

void ui_notice(UiLevel level, const char *fmt, ...) {
    (void)level;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}
