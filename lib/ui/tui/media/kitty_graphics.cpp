#include "kitty_graphics.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace tui {

namespace {

constexpr std::string_view kApcStart = "\x1b_G";
constexpr std::string_view kSt = "\x1b\\";

std::string apc(std::string_view control, std::string_view payload = {}) {
    std::string out;
    out.reserve(kApcStart.size() + control.size() + 1 + payload.size() + kSt.size());
    out += kApcStart;
    out += control;
    if (!payload.empty()) {
        out += ';';
        out += payload;
    }
    out += kSt;
    return out;
}

/* True when the control data (the part after the G prefix, before ';') has a
 * key `key` whose value is `value`. */
bool control_has(std::string_view control, std::string_view key, std::string_view value) {
    size_t start = 0;
    while (start <= control.size()) {
        const size_t comma = control.find(',', start);
        const std::string_view part = control.substr(start, comma == std::string_view::npos ? comma : comma - start);
        const size_t eq = part.find('=');
        if (eq != std::string_view::npos && part.substr(0, eq) == key && part.substr(eq + 1) == value) return true;
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return false;
}

}  // namespace

std::string probe_query() {
    return "\x1b_Gi=31,s=1,v=1,a=q,t=d,f=24;AAAA\x1b\\\x1b[c";
}

ProbeReply classify_probe(const ApcEvent& event) {
    const std::string_view payload = event.payload;
    if (payload.empty() || payload.front() != 'G') return ProbeReply::Ignore;
    const std::string_view body = payload.substr(1);
    const size_t semi = body.find(';');
    const std::string_view control = body.substr(0, semi);
    return control_has(control, "i", "31") ? ProbeReply::Kitty : ProbeReply::Ignore;
}

ProbeReply classify_probe(const Da1Event&) { return ProbeReply::None; }

namespace {

void encode_base64_append(std::string_view bytes, std::string& out) {
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i = 0;
    while (i + 3 <= bytes.size()) {
        const uint32_t n = (uint32_t)(uint8_t)bytes[i] << 16 | (uint32_t)(uint8_t)bytes[i + 1] << 8 |
                           (uint32_t)(uint8_t)bytes[i + 2];
        out += kTable[(n >> 18) & 63];
        out += kTable[(n >> 12) & 63];
        out += kTable[(n >> 6) & 63];
        out += kTable[n & 63];
        i += 3;
    }
    const size_t left = bytes.size() - i;
    if (left == 1) {
        const uint32_t n = (uint32_t)(uint8_t)bytes[i] << 16;
        out += kTable[(n >> 18) & 63];
        out += kTable[(n >> 12) & 63];
        out += "==";
    } else if (left == 2) {
        const uint32_t n = (uint32_t)(uint8_t)bytes[i] << 16 | (uint32_t)(uint8_t)bytes[i + 1] << 8;
        out += kTable[(n >> 18) & 63];
        out += kTable[(n >> 12) & 63];
        out += kTable[(n >> 6) & 63];
        out += '=';
    }
}

}  // namespace

std::string encode_base64(std::string_view bytes) {
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    encode_base64_append(bytes, out);
    return out;
}

std::vector<std::string> chunk_base64(std::string_view base64, size_t max_chunk) {
    std::vector<std::string> chunks;
    if (max_chunk == 0) max_chunk = 1;
    for (size_t off = 0; off < base64.size(); off += max_chunk)
        chunks.emplace_back(base64.substr(off, std::min(max_chunk, base64.size() - off)));
    return chunks;
}

int rows_per_chunk(int width, int bpp) {
    if (width <= 0 || bpp <= 0) return 1;
    return std::max(1, 3072 / (width * bpp));
}

std::string transmit_png(int image_id, std::string_view base64) {
    const std::vector<std::string> chunks = chunk_base64(base64, 4096);
    std::string out;
    for (size_t i = 0; i < chunks.size(); i++) {
        const bool more = i + 1 < chunks.size();
        if (i == 0) {
            out += apc("a=t,f=100,t=d,i=" + std::to_string(image_id) + ",q=2,m=" + (more ? "1" : "0"), chunks[i]);
        } else {
            out += apc(std::string("m=") + (more ? "1" : "0"), chunks[i]);
        }
    }
    return out;
}

void transmit_raw(Writer& writer, int image_id, int format, int width, int height, std::string_view bytes) {
    if (width <= 0 || height <= 0 || (format != 24 && format != 32)) return;
    const int bpp = format == 32 ? 4 : 3;
    const size_t need = (size_t)width * (size_t)height * (size_t)bpp;
    if (bytes.size() < need) return;

    const int per_chunk = rows_per_chunk(width, bpp);
    bool first = true;
    for (int row = 0; row < height;) {
        const int take = std::min(per_chunk, height - row);
        const bool more = row + take < height;
        const size_t off = (size_t)row * (size_t)width * (size_t)bpp;
        const size_t len = (size_t)take * (size_t)width * (size_t)bpp;
        writer.text(kApcStart);
        if (first) {
            writer.text("a=t,f=" + std::to_string(format) + ",s=" + std::to_string(width) + ",v=" +
                        std::to_string(height) + ",t=d,i=" + std::to_string(image_id) + ",q=2,m=" +
                        (more ? "1" : "0"));
            first = false;
        } else {
            writer.text(more ? "m=1" : "m=0");
        }
        writer.text(";");
        encode_base64_append(bytes.substr(off, len), writer.out());
        writer.text(kSt);
        row += take;
    }
}

std::string transmit_raw(int image_id, int format, int width, int height, std::string_view bytes) {
    Writer writer(TermStyleCaps{});
    transmit_raw(writer, image_id, format, width, height, bytes);
    return std::move(writer.out());
}

std::string delete_image(int image_id) {
    return apc("a=d,q=2,d=I,i=" + std::to_string(image_id));
}

std::string delete_all() { return apc("a=d,q=2,d=A"); }

std::string place(int image_id, int placement_id, int cols, int rows, int src_x, int src_y, int src_w, int src_h) {
    std::string control = "a=p,q=2,i=" + std::to_string(image_id) + ",p=" + std::to_string(placement_id) +
                          ",c=" + std::to_string(cols) + ",r=" + std::to_string(rows);
    if (src_w > 0 && src_h > 0) {
        control += ",x=" + std::to_string(src_x) + ",y=" + std::to_string(src_y) + ",w=" + std::to_string(src_w) +
                   ",h=" + std::to_string(src_h);
    }
    return apc(control);
}

}  // namespace tui
