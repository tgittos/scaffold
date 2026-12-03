#!/bin/sh
# Passes only when the stdio poison header rejects a direct printf.
# Usage: CC=<compiler> scripts/check_no_stdio.sh <compiler flags...>
obj=$(mktemp)
out=$("${CC:-cc}" "$@" -c test/fixtures/no_stdio_violation.c -o "$obj" -MF "$obj.d" 2>&1)
rm -f "$obj" "$obj.d"
if printf '%s' "$out" | grep -q 'poisoned "printf"'; then
    echo "no-stdio check: ok"
    exit 0
fi
echo "no-stdio check: printf was not rejected" >&2
printf '%s\n' "$out" >&2
exit 1
