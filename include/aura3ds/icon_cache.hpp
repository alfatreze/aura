#pragma once

#include "aura/color.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

#ifdef __3DS__
#include <citro2d.h>
#endif

namespace aura3ds {

/// @brief Extracts a vibrant cover accent from a 48x48 SMDH RGB565 icon (host-testable).
aura::Rgb8 ExtractDominantAccentFromRgb565(const uint16_t* pixels, size_t count);

#ifdef __3DS__
/// @brief LRU/bounded PICA200 GPU texture cache for native 48x48 SMDH Morton-tiled icons.
class GpuIconCache {
public:
    static constexpr size_t kMaxCachedIcons = 64;

    GpuIconCache() = default;
    ~GpuIconCache() { Clear(); }

    /// @brief Uploads or fetches a cached 48x48 SMDH icon as a hardware C2D_Image.
    bool GetOrUpload(uint64_t titleId, const std::vector<uint8_t>& smdhTiled48, C2D_Image& outImg);

    void Clear();

private:
    struct Entry {
        uint64_t titleId = 0;
        C3D_Tex tex{};
        Tex3DS_SubTexture subtex{};
        bool valid = false;
    };
    std::vector<Entry> _entries;
};
#endif

}  // namespace aura3ds
