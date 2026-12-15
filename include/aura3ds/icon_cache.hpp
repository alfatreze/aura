#pragma once

#include "aura/color.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#ifdef __3DS__
#include <citro2d.h>
#endif

namespace aura3ds {

/// @brief Extracts a vibrant cover accent from a linear or tiled RGB565 icon (host-testable).
aura::Rgb8 ExtractDominantAccentFromRgb565(const uint16_t* pixels, size_t count);

#ifdef __3DS__
/// @brief True LRU bounded PICA200 GPU texture cache for 48x48 SMDH and 32x32 DS icons.
class GpuIconCache {
public:
    GpuIconCache() = default;
    ~GpuIconCache() { Clear(); }

    /// @brief Adjusts the dynamic LRU texture cap (40 on Old 3DS/2DS, 128 on New 3DS/2DS XL).
    void SetMaxEntries(size_t maxEntries);

    /// @brief Uploads or fetches an LRU-cached 48x48 SMDH icon as a hardware C2D_Image.
    bool GetOrUpload(uint64_t titleId, const std::vector<uint8_t>& smdhTiled48, C2D_Image& outImg);

    /// @brief Uploads or fetches a linear 32x32 RGB565 DS/DSi icon frame (keyed by banner + frameIdx).
    bool GetOrUploadRgb565_32(uint64_t cacheKey, const uint16_t* linearPixels32, C2D_Image& outImg);

    /// @brief Uploads or replaces a 128x128 RGB565 screenshot preview texture (e.g. Memories).
    bool GetOrUploadRgb565_128(uint64_t cacheKey, const uint16_t* linearPixels, int w, int h, C2D_Image& outImg);

    /// @brief Uploads or fetches a custom backdrop sprite <= 64x64 RGBA4444 into the LRU pool.
    bool GetOrUploadSprite64(uint64_t cacheKey, const uint16_t* rgba4444Pixels, int w, int h, C2D_Image& outImg);

    /// @brief Deletes evicted C3D textures once the prior PICA200 frame has finished.
    void FlushPendingDeletes();

    void Clear();

private:
    struct Entry {
        uint64_t titleId = 0;
        uint64_t lastUsedTick = 0;
        C3D_Tex tex{};
        Tex3DS_SubTexture subtex{};
        bool valid = false;
    };
    size_t _maxEntries = 40;
    uint64_t _useCounter = 0;
    std::vector<std::unique_ptr<Entry>> _entries;
    std::vector<C3D_Tex> _pendingDeletes;

    void EvictLruIfNeeded(size_t targetMax);
};
#endif

}  // namespace aura3ds
