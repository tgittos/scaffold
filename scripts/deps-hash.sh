#!/bin/sh
# Print a short hash of every input that defines the third-party dependency
# build: version pins, dependency rules, the Python build, and the cosmocc
# release pinned in the dev image.
set -e
cd "$(dirname "$0")/.."
{
    grep '_VERSION :=' mk/config.mk
    cat mk/deps.mk python/Makefile python/Setup.local python/build.py
    grep -o 'cosmocc-[0-9.]*\.zip' .devcontainer/Dockerfile | sort -u
} | { sha256sum 2>/dev/null || shasum -a 256; } | cut -c1-16
