#!/bin/sh
# Record a clean demo: build a backend-heavy REST API with opus 5.5.
# Persistent scratch dir under demo-backend/ so the artifacts survive for the repo.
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

echo "\$ out/scaffold \"Build a REST API for a small task manager called Taskflow...\""
"$SCAFFOLD" --home "$TMPHOME" \
  "Build a REST API for a small task manager called Taskflow. Express + better-sqlite3 (SQLite). Endpoints: POST /signup and POST /login (JWT auth, bcrypt password hashing), and CRUD for tasks — GET /tasks?mine=true, POST /tasks, GET /tasks/:id, PUT /tasks/:id, DELETE /tasks/:id — with per-user ownership enforced on every endpoint. Include integration tests with a real SQLite database. Seed demo data. Keep it clean and runnable: a README with setup instructions, and an npm test that passes."
