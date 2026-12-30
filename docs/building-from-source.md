# Building from Source

Scaffold is written in C and compiled with [Cosmopolitan](https://github.com/jart/cosmopolitan), producing Actually Portable Executables that run on Linux, macOS, Windows, FreeBSD, and OpenBSD across x86_64 and ARM64.

## Using the devcontainer

The easiest way to build is with the included devcontainer, which has the Cosmopolitan toolchain pre-configured:

```bash
# Build the devcontainer image
docker build -t scaffold-dev .devcontainer/

# Build scaffold
scripts/docker-build.sh

# Build and test
scripts/docker-build.sh sh -c "./scripts/build.sh && ./scripts/run_tests.sh -q"
```

`scripts/docker-build.sh` runs its arguments (default `./scripts/build.sh`) in `scaffold-dev` with the checkout at `/workspaces/scaffold`. The container is named `scaffold-build-<checkout dir>`, so builds in several worktrees run side by side and each can be stopped with `docker stop scaffold-build-<checkout dir>`.

Without the wrapper:

```bash
docker run --rm --privileged \
    -v /your/checkout/path:/workspaces/scaffold \
    -w /workspaces/scaffold \
    scaffold-dev \
    ./scripts/build.sh
```

The `--privileged` flag registers the APE binary loader for Cosmopolitan executables.

### Shared dependency cache

The wrapper mounts the named volume `scaffold-deps` (override with `SCAFFOLD_DEPS_VOLUME`) at `/cache`. When `/cache` exists (override with `SCAFFOLD_DEPS_CACHE`), `./scripts/build.sh` sets `DEPDIR=/cache/<hash>/deps` and `PYTHON_DIR=/cache/<hash>/python`, where `<hash>` is `scripts/deps-hash.sh`: a hash of the `*_VERSION` pins in `mk/config.mk`, `mk/deps.mk`, `python/Makefile`, `python/Setup.local`, `python/build.py`, and the cosmocc release in `.devcontainer/Dockerfile`. Branches with different dependency versions use different directories.

The first build for a hash takes `/cache/<hash>.lock`, runs `make dependencies` into `/cache/<hash>`, logs to `/cache/<hash>.fill.log`, and writes `/cache/<hash>/.complete`. Concurrent builds wait on the lock and then reuse the result. A directory without `.complete` is deleted and rebuilt. Builds only read a completed directory (`DEPS_FROZEN=1`). Plain `make` in the container uses a completed directory the same way, but only `./scripts/build.sh` fills one. `clean`, `distclean` and `clean-python` ignore the cache; to drop it, `docker volume rm scaffold-deps`.

Without `/cache`, dependencies build in-tree: `deps/` for libraries and `build/` for Python (`build/cpython-build/` holds the CPython build tree). Setting `DEPDIR` or `PYTHON_DIR` yourself also bypasses the cache.

If you're using VS Code or a compatible editor, open the project in the devcontainer directly for an integrated development experience.

## Build commands

| Command | Description |
|---------|-------------|
| `./scripts/build.sh` | Build with compact output |
| `./scripts/build.sh -v` | Build with full output |
| `./scripts/build.sh clean` | Remove build artifacts (keeps dependencies) |
| `./scripts/build.sh distclean` | Remove everything including dependencies |

## Running tests

Always build before running tests:

```bash
# Build and run the full test suite
./scripts/build.sh && ./scripts/run_tests.sh

# Run tests with compact output
./scripts/run_tests.sh

# Summary only
./scripts/run_tests.sh -q

# Run tests matching a pattern
./scripts/run_tests.sh auth

# Build and run a single test
./scripts/build.sh test/test_config && ./test/test_config
```

Test names come from definitions in `mk/tests.mk`, not file paths.

## Memory checking

```bash
make check-valgrind
```

Check your architecture first with `uname -m`, then run valgrind against the appropriate binary:

```bash
# ARM64
valgrind --leak-check=full ./test/test_foo.aarch64.elf

# x86_64
valgrind --leak-check=full ./test/test_foo.com.dbg
```

## Debugging

Standard C debug tools work with platform-specific binaries (`.aarch64.elf` for ARM64, `.com.dbg` for x86_64).

### Tracing

```bash
# Function call tracing
./scaffold --ftrace "your message"

# System call tracing
./scaffold --strace "your message"

# Complete ftrace output (use -mdbg build)
```

### GDB

```bash
gdb ./scaffold.aarch64.elf   # ARM64
gdb ./scaffold.com.dbg       # x86_64
```

## Dependencies

All dependencies are vendored or linked at build time:

| Library | Purpose |
|---------|---------|
| libcurl | HTTP client |
| mbedtls | TLS/SSL |
| zlib | Compression |
| cJSON | JSON parsing |
| readline | Input history file (its libhistory only) |
| SQLite | Persistent storage |
| HNSWLIB | Vector similarity search |
| PDFio | PDF text extraction |
| ossp-uuid | UUID generation |
| Python 3.12 | Embedded Python interpreter |
| Unity | Testing framework |

No external package managers or system libraries are needed at runtime.

## Versioning

Version numbers come from git tags. The build generates `build/version.h` from `git describe --tags`:

- Tagged commits: `0.2.0`
- Dev builds: `0.2.0-14-gabcdef` (14 commits after v0.2.0)

### Releasing

Releases are cut on `master`: label the release PR `release:patch` (or `release:minor`/`release:major`) and merge it, or trigger the Release workflow from the GitHub Actions UI on `master` with a bump type and optional release notes. A label-triggered release from `develop` skips the test suite (its head already passed CI on `develop`); a hotfix merge and a manual dispatch (with `run_tests` on by default) run it. The workflow handles version calculation, tagging, building, testing when asked, and publishing.
