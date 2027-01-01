/*
 * The PNG frame fake_tg serves, and the pieces needed to check it arrived
 * whole.
 *
 * The default frame is 1200x12 RGBA: 1200 px wide like a real page frame, and
 * tall enough that its base64 (76,908 chars) is over TG_LINE_START (64 KiB) in
 * tg_client.c, so the plugin's line buffer has to grow to carry it. The IDAT
 * is uncompressed (stored deflate blocks), so neither side needs zlib.
 *
 * Shared by fixtures/media/fake_tg.c, which emits the frame, and
 * test/plugin/test_media_plugin.c, which decodes and checks what the plugin
 * forwarded. Every function is static inline so either side may use only some
 * of them.
 */
#ifndef FAKE_PNG_H
#define FAKE_PNG_H

#include <stddef.h>
#include <string.h>

/* fake_tg's default frame; FAKE_TG_FRAME=WxH in its environment picks another. */
#define FAKE_PNG_WIDTH 1200
#define FAKE_PNG_HEIGHT 12

/* fake_tg's snapshot answer: the PNG is a tiny 8x6 image while the event's
 * width/height report the source picture's pixels (1024x768), so a test can
 * tell the snapshot apart from the frame and tell the source dimensions from
 * the PNG's. */
#define FAKE_PNG_SNAPSHOT_WIDTH 8
#define FAKE_PNG_SNAPSHOT_HEIGHT 6
#define FAKE_PNG_SNAPSHOT_SOURCE_WIDTH 1024
#define FAKE_PNG_SNAPSHOT_SOURCE_HEIGHT 768

/* The image's own pixels in an image view's `layout` `natural` object: a
 * portrait image whose aspect is nothing like the default view box's. */
#define FAKE_IMAGE_NAT_WIDTH 390
#define FAKE_IMAGE_NAT_HEIGHT 2800

/* A stored deflate block carries at most this many bytes. */
#define FAKE_PNG_BLOCK 65535

/* One RGBA row: its filter byte then four bytes per pixel. */
static inline size_t fake_png_stride(size_t width) { return 1 + width * 4; }

static inline size_t fake_png_raw_size(size_t width, size_t height) {
    return height * fake_png_stride(width);
}

/* A PNG of `width` x `height` with one uncompressed IDAT: the signature, IHDR,
 * the IDAT (zlib header, stored-block framing, adler32) and IEND. */
static inline size_t fake_png_bytes(size_t width, size_t height) {
    const size_t raw = fake_png_raw_size(width, height);
    const size_t blocks = (raw + FAKE_PNG_BLOCK - 1) / FAKE_PNG_BLOCK;
    const size_t idat = 2 + 5 * blocks + raw + 4;
    return 8 + (12 + 13) + (12 + idat) + 12;
}

/* The base64 length of a PNG of that size. */
static inline size_t fake_png_b64_len(size_t width, size_t height) {
    return (fake_png_bytes(width, height) + 2) / 3 * 4;
}

static inline unsigned fake_png_crc32(const unsigned char *data, size_t len) {
    unsigned crc = 0xffffffffu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
        }
    }
    return crc ^ 0xffffffffu;
}

static inline unsigned long fake_png_adler32(const unsigned char *data, size_t len) {
    unsigned long a = 1, b = 0;
    for (size_t i = 0; i < len; i++) {
        a = (a + data[i]) % 65521;
        b = (b + a) % 65521;
    }
    return (b << 16) | a;
}

/* Pixel (x, y): red ramps across the row, green down the image, blue mixes
 * both, opaque. */
static inline void fake_png_pixel(int x, int y, unsigned char rgba[4]) {
    rgba[0] = (unsigned char)(x & 0xff);
    rgba[1] = (unsigned char)((y * 21) & 0xff);
    rgba[2] = (unsigned char)((x + y * 7) & 0xff);
    rgba[3] = 0xff;
}

/* The uncompressed scanlines: one filter byte (0 = none) then RGBA pixels. */
static inline void fake_png_raw(unsigned char *out, size_t width, size_t height) {
    for (size_t y = 0; y < height; y++) {
        unsigned char *row = out + y * fake_png_stride(width);
        row[0] = 0;
        for (size_t x = 0; x < width; x++) {
            fake_png_pixel((int)x, (int)y, row + 1 + x * 4);
        }
    }
}

static inline unsigned fake_png_u32(const unsigned char *p) {
    return ((unsigned)p[0] << 24) | ((unsigned)p[1] << 16) | ((unsigned)p[2] << 8) | (unsigned)p[3];
}

static inline void fake_png_put_u32(unsigned char *p, unsigned v) {
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

/* Writes one chunk (length, type, data, CRC over type and data) at `at` and
 * returns the offset just past it. */
static inline size_t fake_png_put_chunk(unsigned char *out, size_t at, const char *type,
                                        const unsigned char *data, size_t len) {
    fake_png_put_u32(out + at, (unsigned)len);
    memcpy(out + at + 4, type, 4);
    if (len > 0) memcpy(out + at + 8, data, len);
    fake_png_put_u32(out + at + 8 + len, fake_png_crc32(out + at + 4, 4 + len));
    return at + 12 + len;
}

/* Builds the whole PNG from `raw` (fake_png_raw_size() bytes, from
 * fake_png_raw()). Returns the byte count, or 0 if `cap` is too small. */
static inline size_t fake_png_build(unsigned char *out, size_t cap, const unsigned char *raw, size_t width,
                                    size_t height) {
    const size_t total = fake_png_bytes(width, height);
    const size_t raw_size = fake_png_raw_size(width, height);
    if (cap < total) return 0;
    static const unsigned char signature[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    memcpy(out, signature, 8);
    unsigned char ihdr[13];
    fake_png_put_u32(ihdr, (unsigned)width);
    fake_png_put_u32(ihdr + 4, (unsigned)height);
    ihdr[8] = 8;  /* bit depth */
    ihdr[9] = 6;  /* colour type: RGBA */
    ihdr[10] = 0; /* deflate */
    ihdr[11] = 0; /* adaptive filtering */
    ihdr[12] = 0; /* not interlaced */
    size_t at = fake_png_put_chunk(out, 8, "IHDR", ihdr, sizeof(ihdr));

    /* IDAT: a zlib stream of stored (uncompressed) deflate blocks. */
    const size_t idat_size = total - at - 12 - 12;
    fake_png_put_u32(out + at, (unsigned)idat_size);
    memcpy(out + at + 4, "IDAT", 4);
    unsigned char *idat = out + at + 8;
    idat[0] = 0x78; /* CM 8, CINFO 7 */
    idat[1] = 0x01; /* FCHECK: 0x7801 is a multiple of 31; no preset dictionary */
    size_t i = 2, off = 0;
    do {
        size_t n = raw_size - off;
        if (n > FAKE_PNG_BLOCK) n = FAKE_PNG_BLOCK;
        const int final = off + n == raw_size;
        idat[i++] = (unsigned char)(final ? 1 : 0); /* BFINAL, BTYPE 00 (stored) */
        idat[i++] = (unsigned char)(n & 0xff);
        idat[i++] = (unsigned char)((n >> 8) & 0xff);
        idat[i++] = (unsigned char)(~n & 0xff);
        idat[i++] = (unsigned char)((~n >> 8) & 0xff);
        memcpy(idat + i, raw + off, n);
        i += n;
        off += n;
    } while (off < raw_size);
    fake_png_put_u32(idat + i, (unsigned)fake_png_adler32(raw, raw_size));
    i += 4;
    if (i != idat_size) return 0; /* the IDAT layout and the size disagree */
    fake_png_put_u32(out + at + 8 + idat_size, fake_png_crc32(out + at + 4, 4 + idat_size));
    at = fake_png_put_chunk(out, at + 12 + idat_size, "IEND", NULL, 0);
    return at == total ? at : 0;
}

#endif /* FAKE_PNG_H */
