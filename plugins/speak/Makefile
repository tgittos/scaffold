# Links main.c and the CA bundle source (CACERT_SOURCE) with objects the
# top-level Makefile builds (OBJECTS) and the static cJSON/curl/mbedtls/zlib
# libraries (NET_LIBS); build through `make plugins`.
CC := cosmocc
CFLAGS := -Wall -Wextra -Werror -O2 -std=c11

CJSON_DIR := ../../deps/cJSON-1.7.18
OUTDIR := ../../out/plugins
BUILDDIR := ../../build

TARGET := $(OUTDIR)/speak
VERSION_HEADER := $(BUILDDIR)/plugin_speak_version.h

all: $(TARGET)

$(VERSION_HEADER): FORCE
	@../../scripts/gen_plugin_version.sh speak "$@"

FORCE:

$(TARGET): main.c speak.h speaker.h $(OBJECTS) $(CACERT_SOURCE) $(VERSION_HEADER)
	@mkdir -p $(OUTDIR)
	$(CC) $(CFLAGS) -I$(CJSON_DIR) -include $(VERSION_HEADER) -o $(TARGET) main.c $(CACERT_SOURCE) $(OBJECTS) $(NET_LIBS)

clean:
	rm -f $(TARGET)

.PHONY: all clean FORCE
