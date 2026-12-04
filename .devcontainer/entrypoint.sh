#!/bin/bash
# Install the APE loader and register it with binfmt_misc so Cosmopolitan
# binaries can be exec'd directly. Registration needs --privileged; without it
# the loader is still installed and binaries run via a shell.

# cosmocc ships one loader per architecture (ape-aarch64.elf, ape-x86_64.elf).
cp "/opt/cosmos/bin/ape-$(uname -m).elf" /usr/bin/ape 2>/dev/null || true

BINFMT=/proc/sys/fs/binfmt_misc
if [ -d "$BINFMT" ] && [ ! -e "$BINFMT/register" ]; then
    mount -t binfmt_misc binfmt_misc "$BINFMT" 2>/dev/null || true
fi

if [ -x /usr/bin/ape ] && [ -w "$BINFMT/register" ]; then
    # Ignore errors if already registered
    echo ':APE:M::MZqFpD::/usr/bin/ape:' >"$BINFMT/register" 2>/dev/null || true
    echo ':APE-jart:M::jartsr::/usr/bin/ape:' >"$BINFMT/register" 2>/dev/null || true
fi

# Execute the command passed to the container
exec "$@"
