#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "../input/events.hpp"
#include "../render/writer.hpp"

namespace tui {

/* The only place kitty graphics escape sequences are built. Every function
 * returns complete APC strings (ESC _ G <control> [;<payload>] ESC \) ready
 * to append to a Writer. */

/* A primary-device-attributes reply decided nothing; a dummy-image query
 * proves the protocol is implemented. */
enum class ProbeReply { Kitty, None, Ignore };

/* The support probe: a 1x1 dummy-image query followed by DA1. No q key, so
 * both the OK and the ENOENT reply reach us; the decoder swallows both. */
std::string probe_query();

/* First match wins: a G-prefixed APC carrying i=31 means the protocol is
 * implemented; a DA1 with no prior i=31 reply means it is not; any other APC
 * keeps the probe waiting. */
ProbeReply classify_probe(const ApcEvent& event);
ProbeReply classify_probe(const Da1Event& event);

/* RFC 4648 standard base64 with padding. */
std::string encode_base64(std::string_view bytes);

/* Splits base64 into chunks of at most max_chunk characters, in order. */
std::vector<std::string> chunk_base64(std::string_view base64, size_t max_chunk = 4096);

/* Raw rows that fit in one chunk while staying within 3072 raw bytes
 * (4096 base64 characters). At least one row, even when a single row is
 * larger than the bound. */
int rows_per_chunk(int width, int bpp);

/* One a=t,f=100 transmission; m=1 on every chunk but the last. */
std::string transmit_png(int image_id, std::string_view base64);

/* One a=t,f=24|32 transmission, row-aligned; the first chunk carries the
 * image header, continuations carry only m. Writes straight into the frame
 * Writer (each chunk base64-encoded in place); nothing is emitted for an
 * invalid format or a byte count short of width*height*bpp. */
void transmit_raw(Writer& writer, int image_id, int format, int width, int height, std::string_view bytes);

/* The same output as one string, for tests and callers without a Writer. */
std::string transmit_raw(int image_id, int format, int width, int height, std::string_view bytes);

std::string delete_image(int image_id);
std::string delete_all();

/* a=p with p always present; x/y/w/h (source pixel rect) only when both
 * src_w and src_h are positive. */
std::string place(int image_id, int placement_id, int cols, int rows,
                  int src_x = 0, int src_y = 0, int src_w = 0, int src_h = 0);

}  // namespace tui
