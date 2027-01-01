# scaffold Makefile - Modular build system
# Built with Cosmopolitan for universal binary compatibility

# =============================================================================
# INCLUDES
# =============================================================================

include mk/config.mk
include mk/lib.mk
include mk/sources.mk
include mk/deps.mk
include mk/tests.mk

# =============================================================================
# VERSION HEADER
# =============================================================================

VERSION_HEADER := $(BUILDDIR)/version.h

# Always run gen_version.sh, but the script only touches the file when content
# changes (compare-and-swap), so unchanged builds don't trigger recompilation.
# After the first build, compiler-generated .o.d files track version.h as a
# dependency of any .o that includes it — so only those files recompile.
$(VERSION_HEADER): FORCE
	@scripts/gen_version.sh "$@"

FORCE:

# Ensure version header exists before any source file compiles
COMPILE_DEPS += $(VERSION_HEADER)

# =============================================================================
# DATA GENERATION
# =============================================================================

GENERATED_DATA := $(BUILDDIR)/generated/prompt_data.h \
                  $(BUILDDIR)/generated/defaults.h \
                  $(BUILDDIR)/generated/mode_prompts.h \
                  $(BUILDDIR)/generated/oauth_callback_page.h

$(GENERATED_DATA) &: data/prompts/scaffold_system.txt data/defaults.json data/oauth/callback.html scripts/gen_data.sh \
                     $(wildcard data/prompts/modes/*.txt)
	@scripts/gen_data.sh "$(BUILDDIR)/generated"

COMPILE_DEPS += $(GENERATED_DATA)

# =============================================================================
# PRIMARY TARGETS
# =============================================================================

# Set default goal explicitly (included makefiles define targets before this)
.DEFAULT_GOAL := all

# Default target builds scaffold, libagent, plugins, and all tests
all: $(BUILDDIR)/.scaffold-linked embed-python libagent plugins $(ALL_TEST_TARGETS)

# Alias for scaffold binary
scaffold: $(BUILDDIR)/.scaffold-linked

# Linking step for scaffold - produces base binary and saves it for embedding
$(BUILDDIR)/.scaffold-linked: $(OBJECTS) $(ALL_LIBS) $(LIBAGENT) $(HNSWLIB_DIR)/hnswlib/hnswlib.h
	@mkdir -p $(OUTDIR)
	@echo "Linking scaffold"
	$(CXX) $(LDFLAGS) -o $(TARGET) $(OBJECTS) $(LIB_OBJECTS) $(LIBS) -lpthread
	@echo "Saving scaffold base binary for smart embedding..."
	@uv run scripts/embed_python.py --save-base --target scaffold
	@touch $@

# Embed Python stdlib into scaffold
embed-python: $(BUILDDIR)/.scaffold-linked
	@uv run scripts/embed_python.py --target scaffold

python: $(PYTHON_LIB)

dependencies: $(ALL_LIBS) $(HNSWLIB_DIR)/hnswlib/hnswlib.h

# =============================================================================
# COMPILATION RULES
# =============================================================================

# COMPILE_DEPS is defined in mk/config.mk (must be before lib.mk is included)

$(SRCDIR)/%.o: $(SRCDIR)/%.c | $(COMPILE_DEPS)
	$(CC) $(CFLAGS) $(NO_STDIO) $(INCLUDES) -c $< -o $@

$(SRCDIR)/%.o: $(SRCDIR)/%.cpp | $(COMPILE_DEPS)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -c $< -o $@

$(TESTDIR)/%.o: $(TESTDIR)/%.c | $(COMPILE_DEPS)
	$(CC) $(CFLAGS) $(TEST_INCLUDES) -c $< -o $@

$(TESTDIR)/%.o: $(TESTDIR)/%.cpp | $(COMPILE_DEPS)
	$(CXX) $(CXXFLAGS_TUI) $(TEST_INCLUDES) -I$(LIBDIR) -c $< -o $@

# Plugin objects wait only for the libraries whose headers they include, so
# `make plugins` never builds scaffold's own dependencies.
plugins/voice-capture/%.o: plugins/voice-capture/%.c | $(CJSON_LIB) $(LIBS_MBEDTLS) $(ZLIB_LIB)
	$(CC) $(CFLAGS) -I$(CJSON_DIR) -I$(CURL_DIR)/include -c $< -o $@

plugins/speak/%.o: plugins/speak/%.c | $(CJSON_LIB) $(LIBS_MBEDTLS) $(ZLIB_LIB)
	$(CC) $(CFLAGS) $(TEST_INCLUDES) -c $< -o $@

$(TESTDIR)/unity/%.o: $(TESTDIR)/unity/%.c
	$(CC) $(CFLAGS) $(TEST_INCLUDES) -c $< -o $@

# =============================================================================
# CLEAN TARGETS
# =============================================================================

clean:
	rm -rf $(OUTDIR)
	@$(MAKE) -C plugins/session-transcript clean 2>/dev/null || true
	@$(MAKE) -C plugins/herdr-state clean 2>/dev/null || true
	@$(MAKE) -C plugins/voice-capture clean 2>/dev/null || true
	@$(MAKE) -C plugins/speak clean 2>/dev/null || true
	rm -f $(OBJECTS) $(ALL_TEST_TARGETS)
	rm -f test/plugin/fixtures/media/fake_tg test/plugin/fixtures/media/fake_tg.aarch64.elf test/plugin/fixtures/media/fake_tg.com.dbg
	rm -f src/*.o src/*/*.o src/*/*/*.o test/*.o test/*/*.o test/unity/*.o
	rm -f src/*.o.d src/*/*.o.d src/*/*/*.o.d test/*.o.d test/*/*.o.d test/unity/*.o.d lib/*.o.d lib/*/*.o.d lib/*/*/*.o.d
	rm -f plugins/*/*.o plugins/*/*.o.d plugins/*/.aarch64/*.o plugins/*/.aarch64/*.o.d
	rm -f *.aarch64.elf *.com.dbg *.dbg
	rm -f src/*.aarch64.elf src/*/*.aarch64.elf src/*.com.dbg src/*/*.com.dbg src/*.dbg src/*/*.dbg
	rm -f test/*.aarch64.elf test/*/*.aarch64.elf test/*.com.dbg test/*/*.com.dbg test/*.dbg test/*/*.dbg
	rm -f test/*.log test/*.trs test/test-suite.log
	rm -f $(BUILDDIR)/.scaffold-linked
	find build -type f ! -name 'libpython*.a' ! -path 'build/python-include/*' ! -path '$(PYTHON_DIR)/cpython-build/*' -delete 2>/dev/null || true

clean-python:
	rm -f $(PYTHON_LIB)
	rm -rf $(PYTHON_INCLUDE)
	$(MAKE) -C python PYTHON_DIR="$(abspath $(PYTHON_DIR))" clean

distclean: clean
	rm -rf $(DEPDIR)
	rm -f *.tar.gz
	$(MAKE) -C python distclean

# =============================================================================
# PHONY TARGETS
# =============================================================================

# =============================================================================
# AUTOMATIC DEPENDENCY TRACKING
# =============================================================================

# .mk file changes trigger rebuilds (no more "rm stale binary" workaround)
$(OBJECTS): Makefile mk/config.mk mk/sources.mk
$(LIB_OBJECTS): Makefile mk/config.mk mk/lib.mk
$(ALL_TEST_TARGETS): mk/tests.mk mk/config.mk

# Include compiler-generated header dependencies (.o.d files from -MMD -MP)
-include $(wildcard src/*.o.d src/*/*.o.d src/*/*/*.o.d lib/*.o.d lib/*/*.o.d lib/*/*/*.o.d lib/*/*/*/*.o.d \
    test/*.o.d test/*/*.o.d test/*/*/*.o.d test/unity/*.o.d \
    src/*/.aarch64/*.o.d lib/*/.aarch64/*.o.d lib/*/*/.aarch64/*.o.d lib/*/*/*/.aarch64/*.o.d \
    test/*/.aarch64/*.o.d test/*/*/.aarch64/*.o.d test/unity/.aarch64/*.o.d \
    plugins/*/*.o.d plugins/*/.aarch64/*.o.d)

# =============================================================================
# PLUGINS
# =============================================================================

VOICE_CAPTURE_OBJECTS := $(addprefix plugins/voice-capture/,capture.o capture_macos.o capture_linux.o voice.o transcribe.o)
SPEAK_OBJECTS := $(addprefix plugins/speak/,speak.o speaker.o)

plugins: $(CJSON_LIB) $(LIBS_MBEDTLS) $(ZLIB_LIB) $(CACERT_SOURCE) $(VOICE_CAPTURE_OBJECTS) $(SPEAK_OBJECTS)
	@$(MAKE) -C plugins/session-transcript CJSON_DIR="$(abspath $(CJSON_DIR))"
	@$(MAKE) -C plugins/herdr-state CJSON_DIR="$(abspath $(CJSON_DIR))"
	@$(MAKE) -C plugins/media CJSON_DIR="$(abspath $(CJSON_DIR))"
	@$(MAKE) -C plugins/voice-capture CJSON_DIR="$(abspath $(CJSON_DIR))" \
	    OBJECTS="$(abspath $(VOICE_CAPTURE_OBJECTS))" CACERT_SOURCE="$(abspath $(CACERT_SOURCE))" \
	    NET_LIBS="$(abspath $(CJSON_LIB) $(LIBS_MBEDTLS) $(ZLIB_LIB))"
	@$(MAKE) -C plugins/speak CJSON_DIR="$(abspath $(CJSON_DIR))" \
	    OBJECTS="$(abspath $(SPEAK_OBJECTS))" CACERT_SOURCE="$(abspath $(CACERT_SOURCE))" \
	    NET_LIBS="$(abspath $(CJSON_LIB) $(LIBS_MBEDTLS) $(ZLIB_LIB))"

# =============================================================================
# PHONY
# =============================================================================

.PHONY: dependencies all test check check-no-stdio check-valgrind clean clean-python distclean python embed-python update-cacert scaffold plugins
