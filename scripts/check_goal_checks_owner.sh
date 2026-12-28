#!/bin/sh
# Passes only when lib/db/goal_store.c is the only source naming the
# goal_checks ledger table, so every write goes through goal_store_record_check().
# Usage: scripts/check_goal_checks_owner.sh
hits=$(grep -rln 'goal_checks' lib src \
    --include='*.c' --include='*.h' --include='*.cpp' --include='*.py' \
    | grep -v -e '^lib/db/goal_store\.c$')
if [ -z "$hits" ]; then
    echo "goal_checks owner check: ok"
    exit 0
fi
echo "goal_checks owner check: only lib/db/goal_store.c may name goal_checks; found in:" >&2
printf '%s\n' "$hits" >&2
exit 1
