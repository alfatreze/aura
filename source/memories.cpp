#include "aura3ds/memories.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <map>
#include <vector>

namespace aura3ds {
namespace {

bool EndsWithInsensitive(const std::string& s, const char* suffix) {
    size_t slen = std::strlen(suffix);
    if (s.size() < slen) return false;
    size_t off = s.size() - slen;
    for (size_t i = 0; i < slen; ++i) {
        if (std::tolower(static_cast<unsigned char>(s[off + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

uint16_t ReadU16Le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t ReadU32Le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

int32_t ReadS32Le(const uint8_t* p) {
    return static_cast<int32_t>(ReadU32Le(p));
}

}  // namespace

std::vector<MemoryPair> ScanRosalinaScreenshots(const std::string& dirPath) {
    std::vector<MemoryPair> out;
    DIR* dir = opendir(dirPath.c_str());
    if (!dir) return out;

    struct Found {
        std::string top;
        std::string bot;
    };
    std::map<std::string, Found> grouped;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (ent->d_name[0] == '.') continue;
        std::string name = ent->d_name;
        if (EndsWithInsensitive(name, "_top.bmp")) {
            std::string stem = name.substr(0, name.size() - 8);
            grouped[stem].top = dirPath + "/" + name;
        } else if (EndsWithInsensitive(name, "_bot.bmp")) {
            std::string stem = name.substr(0, name.size() - 8);
            grouped[stem].bot = dirPath + "/" + name;
        }
    }
    closedir(dir);

    for (const auto& kv : grouped) {
        if (!kv.second.top.empty() || !kv.second.bot.empty()) {
            out.push_back(MemoryPair{kv.first, kv.second.top, kv.second.bot});
        }
    }
    std::sort(out.begin(), out.end(), [](const MemoryPair& a, const MemoryPair& b) {
        return a.stem > b.stem;
    });
    return out;
}

bool DecodeBmp24ToRgb565(const std::string& path, int dstW, int dstH, std::vector<uint16_t>& outPixels) {
    outPixels.clear();
    if (dstW <= 0 || dstH <= 0) return false;

    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    uint8_t hdr[54]{};
    if (std::fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || hdr[0] != 'B' || hdr[1] != 'M') {
        std::fclose(f);
        return false;
    }

    uint32_t dataOff = ReadU32Le(hdr + 10);
    int32_t srcW = ReadS32Le(hdr + 18);
    int32_t srcHSigned = ReadS32Le(hdr + 22);
    uint16_t bpp = ReadU16Le(hdr + 28);
    uint32_t comp = ReadU32Le(hdr + 30);
    if (srcW <= 0 || srcW > 1024 || srcHSigned == 0 || std::abs(srcHSigned) > 1024 ||
        comp != 0 || (bpp != 24 && bpp != 32)) {
        std::fclose(f);
        return false;
    }

    int srcH = std::abs(srcHSigned);
    bool topDown = (srcHSigned < 0);
    size_t rowStride = ((static_cast<size_t>(srcW) * bpp + 31) / 32) * 4;
    std::vector<uint8_t> raw(rowStride * static_cast<size_t>(srcH), 0);
    if (std::fseek(f, static_cast<long>(dataOff), SEEK_SET) != 0 ||
        std::fread(raw.data(), 1, raw.size(), f) != raw.size()) {
        std::fclose(f);
        return false;
    }
    std::fclose(f);

    outPixels.resize(static_cast<size_t>(dstW) * static_cast<size_t>(dstH));
    size_t bytesPerPx = bpp / 8;
    for (int dy = 0; dy < dstH; ++dy) {
        int sy = (dy * srcH) / dstH;
        int fileY = topDown ? sy : (srcH - 1 - sy);
        const uint8_t* row = raw.data() + static_cast<size_t>(fileY) * rowStride;
        for (int dx = 0; dx < dstW; ++dx) {
            int sx = (dx * srcW) / dstW;
            const uint8_t* p = row + static_cast<size_t>(sx) * bytesPerPx;
            uint8_t b = p[0];
            uint8_t g = p[1];
            uint8_t r = p[2];
            outPixels[static_cast<size_t>(dy * dstW + dx)] =
                static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
    }
    return true;
}

}  // namespace aura3ds
