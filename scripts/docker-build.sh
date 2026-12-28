#!/bin/sh
# Run a command in the scaffold-dev container with this worktree mounted and
# the shared dependency cache volume at /cache. The container is named after
# the worktree directory so parallel builds can be found and stopped by name.
#
# Usage:
#   scripts/docker-build.sh                       # ./scripts/build.sh
#   scripts/docker-build.sh ./scripts/build.sh -q
#   scripts/docker-build.sh sh -c "./scripts/build.sh && ./scripts/run_tests.sh -q"
#
# SCAFFOLD_DEPS_VOLUME overrides the cache volume (default scaffold-deps).
set -e
root="$(cd "$(dirname "$0")/.." && pwd)"
[ $# -gt 0 ] || set -- ./scripts/build.sh
exec docker run --rm --privileged \
    --name "scaffold-build-$(basename "$root")" \
    -v "$root":/workspaces/scaffold \
    -v "${SCAFFOLD_DEPS_VOLUME:-scaffold-deps}":/cache \
    -w /workspaces/scaffold \
    scaffold-dev "$@"
