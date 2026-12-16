#include "aura3ds/icon_cache.hpp"
#include "aura/metadata.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>

#ifdef __3DS__
#include <3ds.h>
#include <tex3ds.h>
#endif

namespace aura3ds {

aura::Rgb8 ExtractDominantAccentFromRgb565(const uint16_t* pixels, size_t count) {
    if (!pixels || count == 0) {
        return aura::Rgb8(255, 141, 184);
    }

    uint64_t sumR = 0, sumG = 0, sumB = 0;
    uint64_t weightSum = 0;

    for (size_t i = 0; i < count; ++i) {
        uint16_t p = pixels[i];
        uint8_t r = static_cast<uint8_t>(((p >> 11) & 0x1F) * 255 / 31);
        uint8_t g = static_cast<uint8_t>(((p >> 5) & 0x3F) * 255 / 63);
        uint8_t b = static_cast<uint8_t>((p & 0x1F) * 255 / 31);

        uint8_t mx = std::max({r, g, b});
        uint8_t mn = std::min({r, g, b});
        uint8_t sat = static_cast<uint8_t>(mx - mn);

        // Skip near-black, near-white, and flat monochrome grays so accent pops cleanly.
        if (mx < 36 || (mn > 218 && sat < 24) || sat < 28) continue;

        uint64_t w = static_cast<uint64_t>(sat) * static_cast<uint64_t>(sat);
        sumR += static_cast<uint64_t>(r) * w;
        sumG += static_cast<uint64_t>(g) * w;
        sumB += static_cast<uint64_t>(b) * w;
        weightSum += w;
    }

    if (weightSum == 0) {
        return aura::Rgb8(255, 141, 184);
    }

    aura::Rgb8 avg(
        static_cast<uint8_t>(sumR / weightSum),
        static_cast<uint8_t>(sumG / weightSum),
        static_cast<uint8_t>(sumB / weightSum));
    if (aura::RelativeLuminance(avg) < 0.22) {
        avg = aura::MixColor(avg, aura::Rgb8(255, 255, 255), 0.25f);
    }
    return avg;
}

namespace {

std::string SanitizeUpperCode(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (char c : raw) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (std::isalnum(uc) || c == '-' || c == '_') {
            out.push_back(static_cast<char>(std::toupper(uc)));
        }
    }
    return out;
}

std::string ExtractShortCode4(const std::string& upperCode) {
    if (upperCode.size() == 4 &&
        std::all_of(upperCode.begin(), upperCode.end(), [](unsigned char c) { return std::isalnum(c); })) {
        return upperCode;
    }
    size_t dash = upperCode.rfind('-');
    if (dash != std::string::npos && dash + 5 == upperCode.size()) {
        std::string tail = upperCode.substr(dash + 1, 4);
        if (std::all_of(tail.begin(), tail.end(), [](unsigned char c) { return std::isalnum(c); })) {
            return tail;
        }
    }
    if ((upperCode.rfind("CTR-", 0) == 0 || upperCode.rfind("KTR-", 0) == 0 ||
         upperCode.rfind("TWL-", 0) == 0 || upperCode.rfind("NTR-", 0) == 0) &&
        upperCode.size() == 8 && upperCode[3] == '-') {
        std::string tail = upperCode.substr(4, 4);
        if (std::all_of(tail.begin(), tail.end(), [](unsigned char c) { return std::isalnum(c); })) {
            return tail;
        }
    }
    return {};
}

uint16_t ReadLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t ReadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

int32_t ReadLeS32(const uint8_t* p) {
    return static_cast<int32_t>(ReadLe32(p));
}

#ifdef __3DS__
bool ReadSdFileBounded(const std::string& path, size_t maxBytes, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    struct stat st{};
    if (stat(path.c_str(), &st) != 0 || S_ISDIR(st.st_mode) || st.st_size <= 0 ||
        static_cast<uint64_t>(st.st_size) > static_cast<uint64_t>(maxBytes)) {
        return false;
    }
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    outBytes.resize(static_cast<size_t>(st.st_size));
    size_t got = std::fread(outBytes.data(), 1, outBytes.size(), f);
    std::fclose(f);
    if (got != outBytes.size()) {
        outBytes.clear();
        return false;
    }
    return true;
}
#endif

}  // namespace

std::vector<std::string> ExtractCoverLookupCodes(const std::string& productCode, uint64_t titleId) {
    std::vector<std::string> out;
    auto pushUnique = [&](const std::string& code) {
        if (code.empty()) return;
        if (std::find(out.begin(), out.end(), code) == out.end()) {
            out.push_back(code);
        }
    };

    const std::string clean = SanitizeUpperCode(productCode);
    const bool isPlaceholder =
        (clean == "CTR-3DSX" || clean == "CTR-CART" || clean == "NTR-NDS" || clean == "NTR-SLOT1");
    if (!clean.empty() && !isPlaceholder) {
        pushUnique(ExtractShortCode4(clean));
        pushUnique(clean);
    }
    if (titleId != 0) {
        pushUnique(aura::FormatTitleIdHex(titleId));
    }
    return out;
}

bool DecodeCoverBmpToRgb565(
    const uint8_t* data,
    size_t len,
    int maxW,
    int maxH,
    int& outW,
    int& outH,
    std::vector<uint16_t>& outRgb565) {

    outW = 0;
    outH = 0;
    outRgb565.clear();
    if (!data || len < 54 || maxW <= 0 || maxH <= 0) return false;
    if (data[0] != 'B' || data[1] != 'M') return false;

    const uint32_t pixelOff = ReadLe32(data + 10);
    const uint32_t dibSz = ReadLe32(data + 14);
    if (dibSz < 40 || static_cast<size_t>(14u + dibSz) > len || pixelOff >= len) return false;

    const int32_t srcW = ReadLeS32(data + 18);
    const int32_t srcHSigned = ReadLeS32(data + 22);
    const bool topDown = (srcHSigned < 0);
    const int32_t srcH = topDown ? -srcHSigned : srcHSigned;
    const uint16_t planes = ReadLe16(data + 26);
    const uint16_t bpp = ReadLe16(data + 28);
    const uint32_t comp = ReadLe32(data + 30);
    const uint32_t clrUsed = ReadLe32(data + 46);

    if (planes != 1 || comp != 0 || (bpp != 8 && bpp != 24)) return false;
    if (srcW <= 0 || srcH <= 0 || srcW > 512 || srcH > 512) return false;

    const size_t rowBytes = ((static_cast<size_t>(srcW) * static_cast<size_t>(bpp) + 31u) / 32u) * 4u;
    if (static_cast<uint64_t>(pixelOff) + static_cast<uint64_t>(rowBytes) * static_cast<uint64_t>(srcH) > len) {
        return false;
    }

    const size_t paletteOff = 14u + static_cast<size_t>(dibSz);
    size_t paletteCount = 0;
    if (bpp == 8) {
        paletteCount = (clrUsed == 0 || clrUsed > 256u) ? 256u : static_cast<size_t>(clrUsed);
        if (paletteOff + paletteCount * 4u > pixelOff) return false;
    }

    int dstW = srcW;
    int dstH = srcH;
    if (dstW > maxW) {
        dstH = std::max(1, (dstH * maxW) / dstW);
        dstW = maxW;
    }
    if (dstH > maxH) {
        dstW = std::max(1, (dstW * maxH) / dstH);
        dstH = maxH;
    }

    outW = dstW;
    outH = dstH;
    outRgb565.resize(static_cast<size_t>(dstW) * static_cast<size_t>(dstH));

    for (int y = 0; y < dstH; ++y) {
        const int syLogical = (y * srcH) / dstH;
        const int syRow = topDown ? syLogical : (srcH - 1 - syLogical);
        const uint8_t* row = data + pixelOff + static_cast<size_t>(syRow) * rowBytes;
        for (int x = 0; x < dstW; ++x) {
            const int sx = (x * srcW) / dstW;
            uint8_t r = 0, g = 0, b = 0;
            if (bpp == 8) {
                const uint8_t idx = row[sx];
                const size_t pOff = (idx < paletteCount) ? (paletteOff + static_cast<size_t>(idx) * 4u) : paletteOff;
                b = data[pOff + 0];
                g = data[pOff + 1];
                r = data[pOff + 2];
            } else {
                const uint8_t* px = row + static_cast<size_t>(sx) * 3u;
                b = px[0];
                g = px[1];
                r = px[2];
            }
            outRgb565[static_cast<size_t>(y) * static_cast<size_t>(dstW) + static_cast<size_t>(x)] =
                static_cast<uint16_t>(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
    }
    return true;
}

#ifdef __3DS__
void GpuIconCache::SetMaxEntries(size_t maxEntries) {
    _maxEntries = std::max<size_t>(16, maxEntries);
    EvictLruIfNeeded(_maxEntries);
}

void GpuIconCache::EvictLruIfNeeded(size_t targetMax) {
    while (_entries.size() > targetMax) {
        auto lruIt = std::min_element(
            _entries.begin(),
            _entries.end(),
            [](const std::unique_ptr<Entry>& a, const std::unique_ptr<Entry>& b) {
                return a->lastUsedTick < b->lastUsedTick;
            });
        if (lruIt == _entries.end()) break;
        if ((*lruIt)->valid) {
            _pendingDeletes.push_back((*lruIt)->tex);
            (*lruIt)->valid = false;
        }
        _entries.erase(lruIt);
    }
}

void GpuIconCache::FlushPendingDeletes() {
    for (auto& tex : _pendingDeletes) {
        C3D_TexDelete(&tex);
    }
    _pendingDeletes.clear();
}

bool GpuIconCache::GetOrUpload(uint64_t titleId, const std::vector<uint8_t>& smdhTiled48, C2D_Image& outImg) {
    if (smdhTiled48.size() < 48 * 48 * 2) return false;

    ++_useCounter;
    for (auto& e : _entries) {
        if (e && e->valid && e->titleId == titleId) {
            e->lastUsedTick = _useCounter;
            outImg.tex = &e->tex;
            outImg.subtex = &e->subtex;
            return true;
        }
    }

    EvictLruIfNeeded(_maxEntries > 0 ? _maxEntries - 1 : 0);

    auto entry = std::make_unique<Entry>();
    entry->titleId = titleId;
    entry->lastUsedTick = _useCounter;
    if (!C3D_TexInit(&entry->tex, 64, 64, GPU_RGB565)) {
        return false;
    }
    C3D_TexSetFilter(&entry->tex, GPU_LINEAR, GPU_LINEAR);
    std::memset(entry->tex.data, 0, entry->tex.size);

    // SMDH large icon is 6x6 blocks of 8x8 Morton-tiled RGB565 pixels (64 u16s per tile).
    const u16* src = reinterpret_cast<const u16*>(smdhTiled48.data());
    u16* dst = static_cast<u16*>(entry->tex.data);
    for (int ty = 0; ty < 6; ++ty) {
        for (int tx = 0; tx < 6; ++tx) {
            const u16* sTile = src + (ty * 6 + tx) * 64;
            u16* dTile = dst + (ty * 8 + tx) * 64;
            std::memcpy(dTile, sTile, 64 * sizeof(u16));
        }
    }
    GSPGPU_FlushDataCache(entry->tex.data, entry->tex.size);

    entry->subtex.width = 48;
    entry->subtex.height = 48;
    entry->subtex.left = 0.0f;
    entry->subtex.top = 1.0f;
    entry->subtex.right = 48.0f / 64.0f;
    entry->subtex.bottom = 1.0f - (48.0f / 64.0f);
    entry->valid = true;

    _entries.push_back(std::move(entry));
    Entry& stored = *_entries.back();
    outImg.tex = &stored.tex;
    outImg.subtex = &stored.subtex;
    return true;
}

bool GpuIconCache::GetOrUploadRgb565_32(uint64_t cacheKey, const uint16_t* linearPixels32, C2D_Image& outImg) {
    if (!linearPixels32) return false;

    ++_useCounter;
    for (auto& e : _entries) {
        if (e && e->valid && e->titleId == cacheKey) {
            e->lastUsedTick = _useCounter;
            outImg.tex = &e->tex;
            outImg.subtex = &e->subtex;
            return true;
        }
    }

    EvictLruIfNeeded(_maxEntries > 0 ? _maxEntries - 1 : 0);

    auto entry = std::make_unique<Entry>();
    entry->titleId = cacheKey;
    entry->lastUsedTick = _useCounter;
    if (!C3D_TexInit(&entry->tex, 64, 64, GPU_RGB565)) {
        return false;
    }
    C3D_TexSetFilter(&entry->tex, GPU_LINEAR, GPU_LINEAR);
    std::memset(entry->tex.data, 0, entry->tex.size);

    // Pack 32x32 linear RGB565 pixels into top-left 4x4 PICA200 8x8 Morton tiles.
    u16* dst = static_cast<u16*>(entry->tex.data);
    for (int ty = 0; ty < 4; ++ty) {
        for (int tx = 0; tx < 4; ++tx) {
            u16* dTile = dst + (ty * 8 + tx) * 64;
            for (int py = 0; py < 8; ++py) {
                for (int px = 0; px < 8; ++px) {
                    int m = (px & 1) | ((py & 1) << 1) | ((px & 2) << 1) | ((py & 2) << 2) |
                            ((px & 4) << 2) | ((py & 4) << 3);
                    dTile[m] = linearPixels32[(ty * 8 + py) * 32 + (tx * 8 + px)];
                }
            }
        }
    }
    GSPGPU_FlushDataCache(entry->tex.data, entry->tex.size);

    entry->subtex.width = 32;
    entry->subtex.height = 32;
    entry->subtex.left = 0.0f;
    entry->subtex.top = 1.0f;
    entry->subtex.right = 0.5f;
    entry->subtex.bottom = 0.5f;
    entry->valid = true;

    _entries.push_back(std::move(entry));
    Entry& stored = *_entries.back();
    outImg.tex = &stored.tex;
    outImg.subtex = &stored.subtex;
    return true;
}

bool GpuIconCache::GetOrUploadRgb565_128(
    uint64_t cacheKey, const uint16_t* linearPixels, int w, int h, C2D_Image& outImg) {

    if (!linearPixels || w <= 0 || w > 128 || h <= 0 || h > 128) return false;
    ++_useCounter;
    for (auto& e : _entries) {
        if (e && e->valid && e->titleId == cacheKey) {
            e->lastUsedTick = _useCounter;
            outImg.tex = &e->tex;
            outImg.subtex = &e->subtex;
            return true;
        }
    }

    EvictLruIfNeeded(_maxEntries > 0 ? _maxEntries - 1 : 0);

    auto entry = std::make_unique<Entry>();
    entry->titleId = cacheKey;
    entry->lastUsedTick = _useCounter;
    if (!C3D_TexInit(&entry->tex, 128, 128, GPU_RGB565)) {
        return false;
    }
    C3D_TexSetFilter(&entry->tex, GPU_LINEAR, GPU_LINEAR);
    std::memset(entry->tex.data, 0, entry->tex.size);

    u16* dst = static_cast<u16*>(entry->tex.data);
    int tilesX = (w + 7) / 8;
    int tilesY = (h + 7) / 8;
    for (int ty = 0; ty < tilesY; ++ty) {
        for (int tx = 0; tx < tilesX; ++tx) {
            u16* dTile = dst + (ty * 16 + tx) * 64;
            for (int py = 0; py < 8; ++py) {
                int sy = ty * 8 + py;
                if (sy >= h) continue;
                for (int px = 0; px < 8; ++px) {
                    int sx = tx * 8 + px;
                    if (sx >= w) continue;
                    int m = (px & 1) | ((py & 1) << 1) | ((px & 2) << 1) | ((py & 2) << 2) |
                            ((px & 4) << 2) | ((py & 4) << 3);
                    dTile[m] = linearPixels[sy * w + sx];
                }
            }
        }
    }
    GSPGPU_FlushDataCache(entry->tex.data, entry->tex.size);

    entry->subtex.width = static_cast<u16>(w);
    entry->subtex.height = static_cast<u16>(h);
    entry->subtex.left = 0.0f;
    entry->subtex.top = 1.0f;
    entry->subtex.right = static_cast<float>(w) / 128.0f;
    entry->subtex.bottom = 1.0f - (static_cast<float>(h) / 128.0f);
    entry->valid = true;

    _entries.push_back(std::move(entry));
    Entry& stored = *_entries.back();
    outImg.tex = &stored.tex;
    outImg.subtex = &stored.subtex;
    return true;
}

bool GpuIconCache::GetOrUploadSprite64(
    uint64_t cacheKey, const uint16_t* rgba4444Pixels, int w, int h, C2D_Image& outImg) {

    if (!rgba4444Pixels || w <= 0 || w > 64 || h <= 0 || h > 64) return false;
    ++_useCounter;
    for (auto& e : _entries) {
        if (e && e->valid && e->titleId == cacheKey) {
            e->lastUsedTick = _useCounter;
            outImg.tex = &e->tex;
            outImg.subtex = &e->subtex;
            return true;
        }
    }

    EvictLruIfNeeded(_maxEntries > 0 ? _maxEntries - 1 : 0);

    auto entry = std::make_unique<Entry>();
    entry->titleId = cacheKey;
    entry->lastUsedTick = _useCounter;
    if (!C3D_TexInit(&entry->tex, 64, 64, GPU_RGBA4)) {
        return false;
    }
    C3D_TexSetFilter(&entry->tex, GPU_LINEAR, GPU_LINEAR);
    std::memset(entry->tex.data, 0, entry->tex.size);

    u16* dst = static_cast<u16*>(entry->tex.data);
    int tilesX = (w + 7) / 8;
    int tilesY = (h + 7) / 8;
    for (int ty = 0; ty < tilesY; ++ty) {
        for (int tx = 0; tx < tilesX; ++tx) {
            u16* dTile = dst + (ty * 8 + tx) * 64;
            for (int py = 0; py < 8; ++py) {
                int sy = ty * 8 + py;
                if (sy >= h) continue;
                for (int px = 0; px < 8; ++px) {
                    int sx = tx * 8 + px;
                    if (sx >= w) continue;
                    int m = (px & 1) | ((py & 1) << 1) | ((px & 2) << 1) | ((py & 2) << 2) |
                            ((px & 4) << 2) | ((py & 4) << 3);
                    dTile[m] = rgba4444Pixels[sy * w + sx];
                }
            }
        }
    }
    GSPGPU_FlushDataCache(entry->tex.data, entry->tex.size);

    entry->subtex.width = static_cast<u16>(w);
    entry->subtex.height = static_cast<u16>(h);
    entry->subtex.left = 0.0f;
    entry->subtex.top = 1.0f;
    entry->subtex.right = static_cast<float>(w) / 64.0f;
    entry->subtex.bottom = 1.0f - (static_cast<float>(h) / 64.0f);
    entry->valid = true;

    _entries.push_back(std::move(entry));
    Entry& stored = *_entries.back();
    outImg.tex = &stored.tex;
    outImg.subtex = &stored.subtex;
    return true;
}

bool GpuIconCache::GetOrLoadSdCover(
    uint64_t cacheKey, const std::string& productCode, uint64_t titleId, C2D_Image& outImg) {

    const uint64_t gpuKey = cacheKey | (1ULL << 62);
    ++_useCounter;
    for (auto& e : _entries) {
        if (e && e->valid && e->titleId == gpuKey) {
            e->lastUsedTick = _useCounter;
            outImg.tex = &e->tex;
            outImg.subtex = &e->subtex;
            return true;
        }
    }
    if (std::find(_coverMissKeys.begin(), _coverMissKeys.end(), gpuKey) != _coverMissKeys.end()) {
        return false;
    }

    const std::vector<std::string> codes = ExtractCoverLookupCodes(productCode, titleId);
    for (const auto& code : codes) {
        // 1. Pre-decoded 128x128 RGB565 front cover from Aura Lens
        const std::string rgbPath = "sdmc:/_aura/covers/3ds/" + code + "/front.rgb565";
        std::vector<uint8_t> raw;
        if (ReadSdFileBounded(rgbPath, 128u * 128u * 2u, raw) && raw.size() == 128u * 128u * 2u) {
            if (GetOrUploadRgb565_128(gpuKey, reinterpret_cast<const uint16_t*>(raw.data()), 128, 128, outImg)) {
                return true;
            }
        }

        // 2. Compiled PICA200 .t3x front cover from Aura Lens
        const std::string t3xPath = "sdmc:/_aura/covers/3ds/" + code + "/front.t3x";
        if (ReadSdFileBounded(t3xPath, 512u * 1024u, raw) && !raw.empty()) {
            EvictLruIfNeeded(_maxEntries > 0 ? _maxEntries - 1 : 0);
            auto entry = std::make_unique<Entry>();
            entry->titleId = gpuKey;
            entry->lastUsedTick = _useCounter;
            Tex3DS_Texture t3x = Tex3DS_TextureImport(raw.data(), raw.size(), &entry->tex, nullptr, false);
            if (t3x != nullptr) {
                const size_t subCount = Tex3DS_GetNumSubTextures(t3x);
                const Tex3DS_SubTexture* sub = (subCount > 0) ? Tex3DS_GetSubTexture(t3x, 0) : nullptr;
                if (sub && sub->width > 0 && sub->height > 0) {
                    entry->subtex = *sub;
                    C3D_TexSetFilter(&entry->tex, GPU_LINEAR, GPU_LINEAR);
                    entry->valid = true;
                    Tex3DS_TextureFree(t3x);
                    _entries.push_back(std::move(entry));
                    Entry& stored = *_entries.back();
                    outImg.tex = &stored.tex;
                    outImg.subtex = &stored.subtex;
                    return true;
                }
                Tex3DS_TextureFree(t3x);
                C3D_TexDelete(&entry->tex);
            }
        }

        // 3. DS / shared 8-bit or 24-bit BMP covers
        const std::string bmpPaths[2] = {
            "sdmc:/_aura/covers/nds/" + code + ".bmp",
            "sdmc:/_pico/covers/nds/" + code + ".bmp",
        };
        for (const auto& bmpPath : bmpPaths) {
            if (ReadSdFileBounded(bmpPath, 512u * 1024u, raw)) {
                int cw = 0, ch = 0;
                std::vector<uint16_t> pixels;
                if (DecodeCoverBmpToRgb565(raw.data(), raw.size(), 128, 128, cw, ch, pixels)) {
                    if (GetOrUploadRgb565_128(gpuKey, pixels.data(), cw, ch, outImg)) {
                        return true;
                    }
                }
            }
        }
    }

    if (_coverMissKeys.size() >= 512) {
        _coverMissKeys.erase(_coverMissKeys.begin());
    }
    _coverMissKeys.push_back(gpuKey);
    return false;
}

void GpuIconCache::InvalidateCoverMisses() {
    _coverMissKeys.clear();
}

void GpuIconCache::Clear() {
    for (auto& e : _entries) {
        if (e && e->valid) C3D_TexDelete(&e->tex);
    }
    _entries.clear();
    _coverMissKeys.clear();
    FlushPendingDeletes();
}
#endif

}  // namespace aura3ds
