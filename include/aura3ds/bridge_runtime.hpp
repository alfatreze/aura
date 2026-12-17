#pragma once
#include <cstddef>
#include <cstring>
#include <cstdint>

namespace aura_bridge {
// The console stages load the four uncompressed TWL homebrew sections and place
// argv[0] directly above ARM9/ARM9i. Validate before touching the shared INI.
inline bool CompatibleBootstrap(const uint8_t* h, size_t n, uint64_t fileSize) {
    if (!h || n < 512 || fileSize < 512 || fileSize > (16u << 20) ||
        std::memcmp(h, "NDSBOOTSTRAPKBSE", 16) || !(h[0x12] & 2)) return false;
    auto word = [h](size_t i) -> uint32_t {
        return h[i] | uint32_t(h[i+1]) << 8 | uint32_t(h[i+2]) << 16 | uint32_t(h[i+3]) << 24;
    };
    if (word(0x70) || word(0x74)) return false;
    auto valid = [&](size_t i, bool arm9, bool hasEntry) {
        const uint64_t from = word(i), len = word(i+12), dst = word(i+8), entry = word(i+4);
        const uint64_t end = dst + len;
        const bool ram = dst >= 0x02000000 && end <= 0x02ff0000 - (arm9 ? 64 : 0);
        const bool wram = !arm9 && dst >= 0x037f8000 && end <= 0x03810000;
        return len && from >= 512 && from + len <= fileSize && (ram || wram) &&
               (!hasEntry || (entry >= dst && entry < end));
    };
    return valid(0x20, true, true) && valid(0x30, false, true) &&
           valid(0x1c0, true, false) && valid(0x1d0, false, false);
}

inline bool FreshRequest(uint64_t requested, uint64_t now) {
    return requested > 0 && now >= requested && now - requested <= 90;
}
}  // namespace aura_bridge
