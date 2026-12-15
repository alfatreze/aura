#pragma once

#include "aura/backdrop_fx.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace aura3ds {

struct LoadedBackdropEffect {
    aura::BackdropEffectSpec spec;
    bool isBuiltIn = false;
    std::string dirPath;
    int spriteW = 0;
    int spriteH = 0;
    std::vector<uint16_t> spriteRgba4444;
};

/// @brief Decodes a custom sprite image (.png on 3DS, or 24/32-bit uncompressed .bmp) into linear RGBA4444.
///        Strictly rejects any image whose width or height exceeds 64x64 pixels.
bool LoadSpriteRgba4444(const std::string& path, int& outW, int& outH, std::vector<uint16_t>& outPixels);

/// @brief Scans romfs built-ins first, then SD drop-in packs at sdRoot/*/effect.json.
///        SD packs with the same id cleanly override built-ins; new ids append in sorted order.
///        Enforces cumulative decoded RGBA4444 sprite RAM budget (maxSpriteBytes).
std::vector<LoadedBackdropEffect> ScanBackdropEffects(
    std::string_view romfsRoot = "romfs:/effects",
    std::string_view sdRoot = "sdmc:/_aura/effects",
    size_t maxSpriteBytes = 256u * 1024u);

/// @brief Validates .staging/<effectId> (effect.json + referenced <=64x64 sprites, copying unmodified
///        sprites from live <effectId> when needed) and atomically replaces live <effectId> via .bak swap.
bool CommitStagedEffectBundle(
    const std::string& effectsRoot,
    const std::string& effectId,
    std::string& outError);

}  // namespace aura3ds
