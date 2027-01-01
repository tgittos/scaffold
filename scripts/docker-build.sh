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

# A git worktree's .git is a file pointing at the parent repo's
# .git/worktrees/<name> by absolute path, so git inside the container cannot
# find it and scripts/gen_version.sh would stamp the build 0.0.0 (unknown).
# Mount the parent repo's .git at the same path to let git describe work.
git_mount=""
if [ -f "$root/.git" ]; then
    gitdir="$(sed -n 's/^gitdir: //p' "$root/.git")"
    common="$(dirname "$(dirname "$gitdir")")"
    case "$common" in
        *" "*) ;;
        *) [ -d "$common" ] && git_mount="-v $common:$common:ro" ;;
    esac
fi

exec docker run --rm --privileged \
    --name "scaffold-build-$(basename "$root")" \
    -v "$root":/workspaces/scaffold \
    -v "${SCAFFOLD_DEPS_VOLUME:-scaffold-deps}":/cache \
    $git_mount \
    -w /workspaces/scaffold \
    scaffold-dev "$@"
