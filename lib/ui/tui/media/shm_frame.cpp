#include "shm_frame.hpp"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>

namespace tui {

namespace {

bool is_base36(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z'); }

std::string probe_name(int attempt) {
    std::string name = "/scaffold";
    name += std::to_string((long)getpid());
    name += '-';
    name += std::to_string(attempt);
    return name;
}

}  // namespace

const char* shm_result_text(ShmResult result) {
    switch (result) {
        case ShmResult::Ok: return "ok";
        case ShmResult::BadName: return "bad shm name";
        case ShmResult::BadSize: return "bad shm size";
        case ShmResult::Missing: return "shm object missing";
        case ShmResult::IoError: return "shm io error";
    }
    return "shm error";
}

bool shm_valid_name(std::string_view suffix) {
    if (suffix.size() < 17 || suffix.size() > 29) return false;
    for (char c : suffix) {
        if (!is_base36(c)) return false;
    }
    return true;
}

ShmResult shm_open_and_copy(std::string_view suffix, size_t expected_bytes, ImageBuffer* out) {
    if (!out) return ShmResult::BadName;
    out->pixels.clear();
    if (!shm_valid_name(suffix)) return ShmResult::BadName;
    if (expected_bytes == 0 || expected_bytes > kMaxShmBytes) return ShmResult::BadSize;

    std::string name = "/";
    name.append(suffix);
    const int fd = shm_open(name.c_str(), O_RDONLY, 0);
    if (fd < 0) return errno == ENOENT ? ShmResult::Missing : ShmResult::IoError;

    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        return ShmResult::IoError;
    }
    if (st.st_size < (off_t)expected_bytes || (size_t)st.st_size > kMaxShmBytes) {
        close(fd);
        return ShmResult::BadSize;
    }

    void* map = mmap(nullptr, expected_bytes, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        close(fd);
        return ShmResult::IoError;
    }
    const auto* bytes = static_cast<const uint8_t*>(map);
    out->pixels.assign(bytes, bytes + expected_bytes);
    munmap(map, expected_bytes);
    close(fd);
    return ShmResult::Ok;
}

bool shm_available_probe() {
    for (int attempt = 0; attempt < 16; attempt++) {
        const std::string name = probe_name(attempt);
        const int fd = shm_open(name.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
        if (fd < 0) {
            if (errno == EEXIST) continue;
            return false;
        }
        bool ok = ftruncate(fd, 4096) == 0;
        if (ok) {
            void* map = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (map == MAP_FAILED) {
                ok = false;
            } else {
                auto* p = static_cast<uint8_t*>(map);
                p[0] = 0x5a;
                if (p[0] != 0x5a) ok = false;
                munmap(map, 4096);
            }
        }
        close(fd);
        if (shm_unlink(name.c_str()) != 0) ok = false;
        return ok;
    }
    return false;
}

}  // namespace tui
