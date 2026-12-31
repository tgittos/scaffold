#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tui {

/* Pixel layout of one frame. The numeric values are the kitty f= codes. */
enum class ImageFormat : int { Rgb = 24, Rgba = 32, Png = 100 };

inline int image_bpp(ImageFormat format) {
    return format == ImageFormat::Rgba ? 4 : format == ImageFormat::Rgb ? 3 : 0;
}

/* One frame's pixels: raw rgb/rgba bytes for a shm copy, or the validated PNG
 * base64 for a png frame. width/height are the image's pixel size. */
struct ImageBuffer {
    std::vector<uint8_t> pixels;
    std::string base64;
    int width = 0;
    int height = 0;
    ImageFormat format = ImageFormat::Rgb;

    bool empty() const { return pixels.empty() && base64.empty(); }
    size_t held_bytes() const { return pixels.size() + base64.size(); }
};

enum class ShmResult { Ok, BadName, BadSize, Missing, IoError };

const char* shm_result_text(ShmResult result);

/* A frame larger than this is rejected; macOS pads shm st_size to a page. */
constexpr size_t kMaxShmBytes = 32u * 1024u * 1024u;

/* Suffix only (no leading '/'): lowercase base36, 17..29 characters, so
 * "/"+suffix is 18..30 bytes and fits macOS's 31-byte shm name limit. */
bool shm_valid_name(std::string_view suffix);

/* Copies exactly expected_bytes (the frame's width*height*bpp) from the
 * shared-memory object at "/"+suffix into out->pixels. out->width, height and
 * format are set by the caller and left untouched. Validates the name, opens
 * O_RDONLY, requires st_size >= expected_bytes and <= kMaxShmBytes, and reads
 * through a read-only mmap (read() fails with ENXIO on macOS). Never unlinks:
 * the plugin owns the object's lifetime. On failure out->pixels is cleared. */
ShmResult shm_open_and_copy(std::string_view suffix, size_t expected_bytes, ImageBuffer* out);

/* True when this process can create, stat, mmap and unlink a shared-memory
 * object (throwaway name, unlinked before returning). */
bool shm_available_probe();

}  // namespace tui
