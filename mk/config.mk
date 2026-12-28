# Configuration variables for scaffold build system

CC := cosmocc
CXX := cosmoc++
AR := cosmoar
RANLIB := aarch64-linux-cosmo-ranlib

CFLAGS := -Wall -Wextra -Werror -O2 -std=c11 -DHAVE_PDFIO -MMD -MP
CXXFLAGS := -Wall -Wextra -Werror -O2 -std=c++14 -Wno-unused-parameter -Wno-unused-function -Wno-type-limits -MMD -MP
# lib/ui/tui and C++ tests build as C++20; hnswlib stays on CXXFLAGS.
# Designated initialisers omit defaulted fields by design, which -Wextra flags.
CXXFLAGS_TUI := $(filter-out -std=c++14,$(CXXFLAGS)) -std=c++20 -Wno-missing-field-initializers

OUTDIR := out
TARGET := $(OUTDIR)/scaffold

# Directory structure
SRCDIR := src
LIBDIR := lib
TESTDIR := test
BUILDDIR := build

# A completed shared dependency cache (filled by scripts/build.sh) supplies
# DEPDIR and PYTHON_DIR unless DEPDIR is set or a clean target is requested,
# so distclean never deletes the cache.
SCAFFOLD_DEPS_CACHE ?= /cache
ifeq ($(origin DEPDIR)$(filter clean distclean clean-python,$(MAKECMDGOALS)),undefined)
ifneq ($(wildcard $(SCAFFOLD_DEPS_CACHE)),)
DEPS_CACHE_DIR := $(SCAFFOLD_DEPS_CACHE)/$(shell scripts/deps-hash.sh)
ifneq ($(wildcard $(DEPS_CACHE_DIR)/.complete),)
DEPDIR := $(DEPS_CACHE_DIR)/deps
PYTHON_DIR := $(DEPS_CACHE_DIR)/python
DEPS_FROZEN := 1
export DEPS_FROZEN
endif
endif
endif

DEPDIR ?= deps
# Python's cpython build tree and outputs.
PYTHON_DIR ?= $(BUILDDIR)
export DEPDIR PYTHON_DIR

# Dependency versions
CURL_VERSION := 8.4.0
MBEDTLS_VERSION := 3.5.1
HNSWLIB_VERSION := 0.8.0
PDFIO_VERSION := 1.3.1
ZLIB_VERSION := 1.3.1
CJSON_VERSION := 1.7.18
READLINE_VERSION := 8.2
SQLITE_VERSION := 3450000
OSSP_UUID_VERSION := 1.6.2
PYTHON_VERSION := 3.12

# Dependency directories
CURL_DIR := $(DEPDIR)/curl-$(CURL_VERSION)
MBEDTLS_DIR := $(DEPDIR)/mbedtls-$(MBEDTLS_VERSION)
HNSWLIB_DIR := $(DEPDIR)/hnswlib-$(HNSWLIB_VERSION)
PDFIO_DIR := $(DEPDIR)/pdfio-$(PDFIO_VERSION)
ZLIB_DIR := $(DEPDIR)/zlib-$(ZLIB_VERSION)
CJSON_DIR := $(DEPDIR)/cJSON-$(CJSON_VERSION)
READLINE_DIR := $(DEPDIR)/readline-$(READLINE_VERSION)
SQLITE_DIR := $(DEPDIR)/sqlite-autoconf-$(SQLITE_VERSION)
OSSP_UUID_DIR := $(DEPDIR)/uuid-$(OSSP_UUID_VERSION)

# Library paths
CURL_LIB := $(CURL_DIR)/lib/.libs/libcurl.a
MBEDTLS_LIB1 := $(MBEDTLS_DIR)/library/libmbedtls.a
MBEDTLS_LIB2 := $(MBEDTLS_DIR)/library/libmbedx509.a
MBEDTLS_LIB3 := $(MBEDTLS_DIR)/library/libmbedcrypto.a
PDFIO_LIB := $(PDFIO_DIR)/libpdfio.a
ZLIB_LIB := $(ZLIB_DIR)/libz.a
CJSON_LIB := $(CJSON_DIR)/libcjson.a
HISTORY_LIB := $(READLINE_DIR)/libhistory.a
SQLITE_LIB := $(SQLITE_DIR)/.libs/libsqlite3.a
OSSP_UUID_LIB := $(OSSP_UUID_DIR)/.libs/libuuid.a
PYTHON_LIB := $(PYTHON_DIR)/libpython$(PYTHON_VERSION).a
PYTHON_INCLUDE := $(PYTHON_DIR)/python-include

# Grouped library sets
LIBS_MBEDTLS := $(CURL_LIB) $(MBEDTLS_LIB1) $(MBEDTLS_LIB2) $(MBEDTLS_LIB3)
ALL_LIBS := $(LIBS_MBEDTLS) $(PDFIO_LIB) $(ZLIB_LIB) $(CJSON_LIB) $(HISTORY_LIB) $(SQLITE_LIB) $(OSSP_UUID_LIB) $(PYTHON_LIB)
# HISTORY_LIB is the UI input history, which every libagent test links.
LIBS_STANDARD := $(HISTORY_LIB) $(LIBS_MBEDTLS) $(PDFIO_LIB) $(CJSON_LIB) $(OSSP_UUID_LIB) $(PYTHON_LIB) $(SQLITE_LIB) $(ZLIB_LIB) -lm -lpthread

# Dependencies required for include paths to exist (order-only prerequisites)
# These ensure deps are downloaded/built before compilation, without triggering
# rebuilds when libs change. Must be defined here (before lib.mk is included).
COMPILE_DEPS := $(LIBS_MBEDTLS) $(CJSON_LIB) $(SQLITE_LIB) $(PDFIO_LIB) $(ZLIB_LIB) \
    $(OSSP_UUID_LIB) $(HISTORY_LIB) $(PYTHON_LIB) $(HNSWLIB_DIR)/hnswlib/hnswlib.h

# Include paths
# -I. allows includes like "lib/tools/tools_system.h"
INCLUDES := -I. -I$(CURL_DIR)/include -I$(MBEDTLS_DIR)/include -I$(HNSWLIB_DIR) \
    -I$(PDFIO_DIR) -I$(ZLIB_DIR) -I$(CJSON_DIR) -I$(READLINE_DIR) \
    -I$(SQLITE_DIR) \
    -I$(OSSP_UUID_DIR) -I$(PYTHON_INCLUDE) \
    -I$(BUILDDIR)/generated \
    -I$(SRCDIR)

TEST_INCLUDES := $(INCLUDES) -I$(TESTDIR)/unity -I$(TESTDIR) \
    -I$(TESTDIR)/scaffold -I$(TESTDIR)/network -I$(TESTDIR)/llm \
    -I$(TESTDIR)/session -I$(TESTDIR)/tools -I$(TESTDIR)/utils \
    -I$(TESTDIR)/auth

LDFLAGS := -L$(CURL_DIR)/lib/.libs -L$(MBEDTLS_DIR)/library -L$(PDFIO_DIR) \
    -L$(ZLIB_DIR) -L$(CJSON_DIR)

LIBS := -lcurl -lmbedtls -lmbedx509 -lmbedcrypto $(PDFIO_LIB) $(ZLIB_LIB) \
    $(CJSON_LIB) $(HISTORY_LIB) \
    $(OSSP_UUID_LIB) $(PYTHON_LIB) $(SQLITE_LIB) -lm

# CA Certificate
CACERT_PEM := $(BUILDDIR)/cacert.pem
CACERT_SOURCE := $(LIBDIR)/network/embedded_cacert.c

# Python paths
PYTHON_STDLIB_DIR := $(PYTHON_DIR)/cpython-build/results/py-tmp
PYTHON_DEFAULTS_DIR := src/tools/python_defaults

# Valgrind settings
VALGRIND_FLAGS := --tool=memcheck --leak-check=full --show-leak-kinds=all --track-origins=yes --error-exitcode=1
