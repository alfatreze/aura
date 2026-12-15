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

struct StagedEffectSprite {
    std::string filename;
    std::string sha256Hex;
};

/// @brief Probes sprite image header dimensions/bytes without allocating pixel buffers (`P1-08`).
bool ProbeSpriteDims(const std::string& path, int& outW, int& outH);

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

/// @brief Validates a per-generation staging directory (`stagingDir`) against explicit sprite SHA-256 manifests (`P1-12`).
bool CommitStagedEffectBundleGen(
    const std::string& effectsRoot,
    const std::string& effectId,
    const std::string& stagingDir,
    const std::vector<StagedEffectSprite>& stagedSprites,
    std::string& outError);

/// @brief Validates .staging/<effectId> (effect.json + complete <=64x64 sprites in staging; never pulls unverified live sprites).
bool CommitStagedEffectBundle(
    const std::string& effectsRoot,
    const std::string& effectId,
    std::string& outError);

}  // namespace aura3ds
