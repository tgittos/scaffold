# Builds out/plugins/media: the media plugin plus the vendored cJSON it parses
# tg serve's events with. The pty primitives compile under the plain C11 flags,
# so there is no -D, -mcosmo or -lrt here. Build through `make plugins`.
CC := cosmocc
CFLAGS := -Wall -Wextra -Werror -O2 -std=c11

CJSON_DIR := ../../deps/cJSON-1.7.18
OUTDIR := ../../out/plugins
BUILDDIR := ../../build

SOURCES := main.c tg_probe.c pty.c tg_client.c media_views.c snapshot.c chart_fit.c $(CJSON_DIR)/cJSON.c
TARGET := $(OUTDIR)/media
VERSION_HEADER := $(BUILDDIR)/plugin_media_version.h

all: $(TARGET)

$(VERSION_HEADER): FORCE
	@../../scripts/gen_plugin_version.sh media "$@"

FORCE:

$(TARGET): $(SOURCES) tg_probe.h pty.h tg_client.h media_views.h snapshot.h chart_fit.h $(CJSON_DIR)/cJSON.h $(VERSION_HEADER)
	@mkdir -p $(OUTDIR)
	$(CC) $(CFLAGS) -I$(CJSON_DIR) -include $(VERSION_HEADER) -o $(TARGET) $(SOURCES)

clean:
	rm -f $(TARGET)

.PHONY: all clean FORCE
