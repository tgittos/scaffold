#!/bin/sh
# Passes only when the binary embeds every docs/*.md, the scaffold-docs skill,
# and each /zip/docs path that skill names, and when docs/plugins.md has a
# "### " section per bundled plugin (heading lowercased, spaces as hyphens,
# equals the plugins/<dir> name).
# Usage: scripts/check_embedded_docs.sh <binary>
bin=${1:-out/scaffold}
listing=$(unzip -Z1 "$bin" 2>/dev/null) || { echo "embedded-docs check: cannot list $bin" >&2; exit 1; }
skill=data/skills/scaffold-docs/SKILL.md
missing=0
for want in $(ls docs/*.md) skills/scaffold-docs/SKILL.md \
            $(grep -o '/zip/docs/[A-Za-z0-9_.-]*\.md' "$skill" | sed 's|^/zip/||'); do
    if ! printf '%s\n' "$listing" | grep -qx "$want"; then
        echo "embedded-docs check: $bin lacks $want" >&2
        missing=1
    fi
done
for doc in docs/*.md; do
    if ! grep -q "/zip/$doc" "$skill"; then
        echo "embedded-docs check: $skill does not name /zip/$doc" >&2
        missing=1
    fi
done
headings=$(grep '^### ' docs/plugins.md | sed 's/^### //' | tr 'A-Z ' 'a-z-')
for dir in plugins/*/; do
    name=$(basename "$dir")
    if ! printf '%s\n' "$headings" | grep -qx "$name"; then
        echo "embedded-docs check: docs/plugins.md has no section for plugins/$name" >&2
        missing=1
    fi
done
[ "$missing" = 0 ] && echo "embedded-docs check: ok"
exit "$missing"
