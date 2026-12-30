#!/bin/sh
# The devcontainer image, keyed by the container definition's content so a
# changed Dockerfile or entrypoint gets a new tag. CI pulls the image from
# GHCR and only builds it when it is missing; local development builds the
# dev flavor with `docker build -t scaffold-dev .devcontainer/` instead.
#
# Usage:
#   scripts/devcontainer-image.sh ensure [ci|dev]   # print the image ref, pulling or building it if missing
#   scripts/devcontainer-image.sh tag [ci|dev]      # print the image ref
#
# The ci flavor is the slim build/test stage of the Dockerfile; dev (the
# Dockerfile's default final stage) adds the interactive tools (node,
# claude-code, valgrind, gdb). SCAFFOLD_IMAGE_REPO overrides the registry
# path; SCAFFOLD_IMAGE_PUSH=1 pushes an image that had to be built.
set -e
cd "$(dirname "$0")/.."

case "${1:-}" in
    ensure|tag) action="$1" ;;
    *) echo "Usage: $0 {ensure|tag} [ci|dev]" >&2; exit 2 ;;
esac

flavor="${2:-ci}"
case "$flavor" in
    ci|dev) ;;
    *) echo "Usage: $0 {ensure|tag} [ci|dev]" >&2; exit 2 ;;
esac

# The repository name matches the repo so GITHUB_TOKEN can publish the package
# in Actions (it cannot create a package under another name).
hash=$({ cat .devcontainer/Dockerfile .devcontainer/entrypoint.sh; } | { sha256sum 2>/dev/null || shasum -a 256; } | cut -c1-16)
image="${SCAFFOLD_IMAGE_REPO:-ghcr.io/tgittos/scaffold}:dev-${flavor}-${hash}"

if [ "$action" = "tag" ]; then
    printf '%s\n' "$image"
    exit 0
fi

if docker image inspect "$image" >/dev/null 2>&1; then
    printf '%s\n' "$image"
    exit 0
fi
if docker pull "$image" >/dev/null 2>&1; then
    printf '%s\n' "$image"
    exit 0
fi

echo "Image $image is not available; building it" >&2
docker build --target "$flavor" -t "$image" .devcontainer >&2
if [ "${SCAFFOLD_IMAGE_PUSH:-0}" = "1" ]; then
    docker push "$image" >&2 || echo "Warning: could not push $image" >&2
fi
printf '%s\n' "$image"
