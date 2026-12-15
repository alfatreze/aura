#include "aura3ds/icon_cache.hpp"

#include <algorithm>
#include <cstring>

#ifdef __3DS__
#include <3ds.h>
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

void GpuIconCache::Clear() {
    for (auto& e : _entries) {
        if (e && e->valid) C3D_TexDelete(&e->tex);
    }
    _entries.clear();
    FlushPendingDeletes();
}
#endif

}  // namespace aura3ds
