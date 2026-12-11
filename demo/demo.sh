#!/bin/sh
# Record a clean demo: design+build a landing page with opus 5.5.
# Persistent scratch dir under demo/ so the artifacts survive for the repo.
set -eu

SCAFFOLD="$(cd "$(dirname "$0")/.." && pwd)/out/scaffold"
DEMO="$(cd "$(dirname "$0")" && pwd)"
SCRATCH="$DEMO/scratch/$(date +%s)"
mkdir -p "$SCRATCH"

TMPHOME=$(mktemp -d /tmp/scaffold-demo-home.XXXXXX)
cd "$SCRATCH"
git init -q . 2>/dev/null || true
git config user.email demo@local 2>/dev/null || true
git config user.name "Demo" 2>/dev/null || true

cat > "$TMPHOME/config.json" << 'CFG'
{
  "api_url": "https://api.anthropic.com/v1/messages",
  "model": "claude-opus-5-5",
  "anthropic_api_key": "${ANTHROPIC_API_KEY}",
  "effort": "medium",
  "max_tokens": 128000,
  "context_window": 1000000
}
CFG

trap 'rm -rf "$TMPHOME"' EXIT

echo "\$ out/scaffold \"Design and build a landing page for a fictional coffee subscription service called Daily Grind.\""
"$SCAFFOLD" --home "$TMPHOME" \
  "Design and build a landing page for a fictional coffee subscription service called Daily Grind. Three divergent directions, screenshot each, pick the strongest, build the final page. Keep every screenshot under 3000px tall — the API rejects larger images — so use shoot.sh with heights at or below 2800, and shoot in sections (top/bottom) if the page is long."
