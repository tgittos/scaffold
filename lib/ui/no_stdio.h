/* Force-included into every C translation unit: terminal output goes through
 * ui.h (ui_printf, ui_notice) so it reaches the active sink. fprintf to a
 * caller's FILE* stays legal. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma GCC poison printf puts putchar stdout stderr
