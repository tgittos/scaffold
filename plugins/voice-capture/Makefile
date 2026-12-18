# Links main.c and the CA bundle (CACERT_SOURCE) with objects the top-level
# Makefile builds (OBJECTS) and the static curl/mbedtls/zlib/cJSON libraries
# (NET_LIBS); build through `make plugins`.
CC := cosmocc
CFLAGS := -Wall -Wextra -Werror -O2 -std=c11

CJSON_DIR := ../../deps/cJSON-1.7.18
OUTDIR := ../../out/plugins
BUILDDIR := ../../build

TARGET := $(OUTDIR)/voice-capture
VERSION_HEADER := $(BUILDDIR)/plugin_voice_capture_version.h

all: $(TARGET)

$(VERSION_HEADER): FORCE
	@../../scripts/gen_plugin_version.sh voice-capture "$@"

FORCE:

$(TARGET): main.c capture.h voice.h transcribe.h $(CACERT_SOURCE) $(OBJECTS) $(VERSION_HEADER)
	@mkdir -p $(OUTDIR)
	$(CC) $(CFLAGS) -I$(CJSON_DIR) -include $(VERSION_HEADER) -o $(TARGET) main.c $(CACERT_SOURCE) $(OBJECTS) $(NET_LIBS) -lm

clean:
	rm -f $(TARGET)

.PHONY: all clean FORCE
