#pragma once

#include "aura3ds/icon_cache.hpp"
#include "aura3ds/state.hpp"

#include <cstdint>

namespace aura3ds {

class AuraRenderer {
public:
    AuraRenderer() = default;
    ~AuraRenderer();

    bool Init();
    void Shutdown();

    /// @brief Renders a minimal Aura loading frame on both screens before heavy SD/AM startup work.
    void RenderBootSplash(const char* statusLine, const char* notes = nullptr);

    /// @brief Renders Top (left + optional stereoscopic right) and Bottom screens.
    void RenderFrame(const AuraController& controller, const uint16_t* cameraRgb565 = nullptr);

    /// @brief Handles stylus tap/release on the 320x240 bottom screen with pixel-exact layout hitboxes.
    void HandleBottomTap(AuraController& controller, uint16_t tx, uint16_t ty);

    /// @brief Clears negative cover misses when library index or pushed box art updates.
    void InvalidateCoverMisses();

private:
#ifdef __3DS__
    void* _topLeft = nullptr;
    void* _topRight = nullptr;
    void* _botTarget = nullptr;
    void* _textBuf = nullptr;
    void* _sysFont = nullptr;
    GpuIconCache _iconCache;
#endif
};

}  // namespace aura3ds
