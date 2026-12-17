// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <cstdio>
#include <cerrno>
#include <sys/stat.h>
#include <cstring>
#include <cstdint>
#include <dirent.h>
#include <initializer_list>

namespace probe {
enum Bits : unsigned {
    Bridge = 1, Twl = 2, SlotDriver = 4, Pico = 8, SdRoot = 16, FatRoot = 32,
    SdFirmware = 64, CartFile = 128, Distinct = 256, Stable = 512
};

inline uint8_t checksum(unsigned flags) {
    uint8_t crc = 0xD1;
    for (unsigned shift : {8u, 0u}) {
        crc ^= uint8_t(flags >> shift);
        for (int i=0; i<8; ++i)
            crc = uint8_t((crc << 1) ^ ((crc & 128) ? 7 : 0));
    }
    return crc;
}

// Read only fixed, public boot files. Names, file bytes and hashes never leave the device.
struct Sample {
    bool sd, fat;
    uint32_t firmware, loader, alternate;
    bool sdLacksLoader, cartLacksFirmware;
    unsigned flags(unsigned base) const {
        unsigned result = base | (sd ? unsigned(SdRoot) : 0u) | (fat ? unsigned(FatRoot) : 0u);
        if (sd && firmware) result |= SdFirmware;
        if (fat && (loader || alternate)) result |= CartFile;
        // A second alias for the console SD is not a second filesystem.
        if (sd && fat && firmware && loader && (base & Twl) && (base & SlotDriver) &&
            cartLacksFirmware && sdLacksLoader) result |= Distinct;
        return result;
    }
    bool matches(const Sample& b) const {
        return sd == b.sd && fat == b.fat && firmware == b.firmware &&
            loader == b.loader && alternate == b.alternate &&
            cartLacksFirmware == b.cartLacksFirmware && sdLacksLoader == b.sdLacksLoader;
    }
};
inline bool directory(const char* root) {
    DIR* dir = opendir(root);
    if (!dir) return false;
    bool ok = readdir(dir) != nullptr;
    closedir(dir);
    return ok;
}
inline uint32_t prefix(const char* path, bool firm=false) {
    FILE* file = std::fopen(path, "rb");
    if (!file) return 0;
    uint8_t bytes[64];
    bool ok = std::fread(bytes,1,sizeof(bytes),file)==sizeof(bytes);
    std::fclose(file);
    if (!ok || (firm && std::memcmp(bytes,"FIRM",4))) return 0;
    uint32_t hash=2166136261u;
    for (auto c:bytes) hash=(hash^c)*16777619u;
    return hash;
}
inline bool absent(const char* path) {
    struct stat st{};
    return stat(path,&st) != 0 && errno == ENOENT;
}
inline Sample sample(bool twl) {
    Sample v{};
    v.sd = twl && directory("sd:/");
    v.fat = directory("fat:/");
    if (v.sd) {
        v.firmware = prefix("sd:/boot.firm",true);
        v.sdLacksLoader = absent("sd:/_pico/picoLoader7.bin");
    }
    if (v.fat) {
        v.loader = prefix("fat:/_pico/picoLoader7.bin");
        v.alternate = prefix("fat:/_picoboot.nds");
        v.cartLacksFirmware = absent("fat:/boot.firm");
    }
    return v;
}
inline unsigned evaluate(unsigned base, const Sample& a, const Sample& b) {
    unsigned result=a.flags(base);
    if (a.matches(b) && (a.firmware || a.loader || a.alternate)) result |= Stable;
    else result &= ~Distinct;
    return result;
}
} // namespace probe
