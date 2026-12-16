#pragma once

#include "aura/color.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#ifdef __3DS__
#include <citro2d.h>
#endif

namespace aura3ds {

/// @brief Extracts a vibrant cover accent from a linear or tiled RGB565 icon (host-testable).
aura::Rgb8 ExtractDominantAccentFromRgb565(const uint16_t* pixels, size_t count);

/// @brief Builds ordered, deduplicated cover lookup codes (stripped 4-char code, full code, 16-hex Title ID).
std::vector<std::string> ExtractCoverLookupCodes(const std::string& productCode, uint64_t titleId);

/// @brief Decodes an uncompressed 8-bit indexed or 24-bit BMP into linear RGB565 pixels bounded by maxW x maxH.
bool DecodeCoverBmpToRgb565(
    const uint8_t* data,
    size_t len,
    int maxW,
    int maxH,
    int& outW,
    int& outH,
    std::vector<uint16_t>& outRgb565);

#ifdef __3DS__
/// @brief True LRU bounded PICA200 GPU texture cache for SMDH, DS banners, and SD box art covers.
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

    /// @brief Loads SD box art (front.rgb565, front.t3x, or .bmp) into the LRU GPU cache.
    bool GetOrLoadSdCover(uint64_t cacheKey, const std::string& productCode, uint64_t titleId, C2D_Image& outImg);

    /// @brief Clears negative cover lookup misses so newly pushed covers load immediately.
    void InvalidateCoverMisses();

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
    std::vector<uint64_t> _coverMissKeys;

    void EvictLruIfNeeded(size_t targetMax);
};
#endif

}  // namespace aura3ds
