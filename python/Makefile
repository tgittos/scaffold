# Cosmopolitan Python Build
# Shares dependencies with main scaffold project (../deps/)
# Outputs static library to main build directory (../build/)

.PHONY: all clean distclean

# Dependency versions - must match main Makefile
PYTHON_VERSION := 3.12.3
ZLIB_VERSION := 1.3.1
SQLITE_VERSION := 3450000

# Paths
SCAFFOLD_ROOT := $(shell pwd)/..
DEPDIR ?= $(SCAFFOLD_ROOT)/deps
PYTHON_DIR ?= $(SCAFFOLD_ROOT)/build
DEPS_DIR := $(DEPDIR)
BUILD_OUTPUT := $(PYTHON_DIR)

# Shared dependencies
ZLIB_LIB := $(DEPS_DIR)/zlib-$(ZLIB_VERSION)/libz.a
SQLITE_LIB := $(DEPS_DIR)/sqlite-autoconf-$(SQLITE_VERSION)/.libs/libsqlite3.a

all: python.com

# Build Python - depends on zlib from main project
python.com: build.py Setup.local $(ZLIB_LIB) $(SQLITE_LIB)
	uv run python build.py

# Build SQLite if not already built by main Makefile
$(SQLITE_LIB):
	@echo "Building SQLite dependency from main project..."
	$(MAKE) -C $(SCAFFOLD_ROOT) DEPDIR="$(DEPDIR)" $(SQLITE_LIB)

# Build zlib if not already built by main Makefile
$(ZLIB_LIB):
	@echo "Building zlib dependency from main project..."
	$(MAKE) -C $(SCAFFOLD_ROOT) DEPDIR="$(DEPDIR)" $(ZLIB_LIB)

clean:
	rm -rf $(PYTHON_DIR)/cpython-build
	rm -f python.com python.com.x86_64 python.com.aarch64
	rm -f $(BUILD_OUTPUT)/libpython*.a
	rm -rf $(BUILD_OUTPUT)/python-include

distclean: clean
	rm -rf __pycache__/
	rm -rf build/
	find . -name "*.pyc" -delete
