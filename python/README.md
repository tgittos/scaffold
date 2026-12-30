# Cosmopolitan Python Build

Builds portable Python using Cosmopolitan Libc. Creates a fat binary that runs on Linux, macOS, Windows, and BSDs.

## Dependencies

- [git](https://git-scm.com)
- [python](https://www.python.org) - `python3.12`
- [uv](https://docs.astral.sh/uv) - `curl -LsSf https://astral.sh/uv/install.sh | sh`
- Cosmopolitan toolchain (cosmocc, cosmoc++, etc.)

## Shared Dependencies with Scaffold

This build shares dependencies with the main scaffold project to avoid rebuilding:

| Dependency | Version | Path |
|------------|---------|------|
| zlib | 1.3.1 | `../deps/zlib-1.3.1/` |
| SQLite | 3450000 | `../deps/sqlite-autoconf-3450000/` (static `_sqlite3` module; link `libsqlite3.a` after `libpython3.12.a`) |

If these dependencies exist (built by main `make`), they will be used automatically.

## Build

```bash
# From python/ directory
make

# Or to ensure deps are built first, from project root
make deps/zlib-1.3.1/libz.a
cd python && make
```

## Build Outputs

| Output | Location | Description |
|--------|----------|-------------|
| `python.com` | `python/python.com` | Portable Python fat binary |
| `libpython3.12.a` | `build/libpython3.12.a` | Static library for linking with scaffold |
| Python headers | `build/python-include/` | Headers for C/C++ embedding |

## Linking with Scaffold

After building Python, scaffold can link with the static library:

```makefile
PYTHON_LIB = $(BUILDDIR)/libpython3.12.a
PYTHON_INCLUDES = -I$(BUILDDIR)/python-include
```

## Clean

```bash
make clean      # Remove build artifacts, keep downloads
make distclean  # Remove everything including downloads
```
