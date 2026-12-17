#pragma once
#include <cstddef>
#include <cstring>
#include <cstdint>

namespace aura_bridge {
// Relocate only the complete, NUL-terminated filenames used by the loader
// to reopen its own images. The upstream files remain unchanged on disk.
// Both prefixes have equal length, so all loader offsets stay valid.
inline bool RouteLoaderFiles(unsigned char* image, size_t size) {
    constexpr char path7[] = "/_pico/picoLoader7.bin";
    constexpr char path9[] = "/_pico/picoLoader9.bin";
    static_assert(sizeof(path7) == sizeof(path9));
    if (!image || size < sizeof(path7)) return false;
    unsigned found = 0;
    for (size_t i = 0; i <= size - sizeof(path7); ++i) {
        if (image[i] != '/') continue;
        if (!std::memcmp(image+i, path7, sizeof(path7))) found |= 1;
        else if (!std::memcmp(image+i, path9, sizeof(path9))) found |= 2;
    }
    if (found != 3) return false;
    for (size_t i = 0; i <= size - sizeof(path7); ++i) {
        if (image[i] == '/' && (!std::memcmp(image+i, path7, sizeof(path7)) ||
                                !std::memcmp(image+i, path9, sizeof(path9))))
            std::memcpy(image+i, "/_aura/", 7);
    }
    return true;
}

inline bool FreshRequest(uint64_t requested, uint64_t now) {
    return requested > 0 && now >= requested && now - requested <= 90;
}
}  // namespace aura_bridge
