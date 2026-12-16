#include "aura3ds/renderer.hpp"
#include "aura/backdrop_fx.hpp"
#include "aura/color.hpp"
#include "aura/i18n.hpp"
#include "aura/metadata.hpp"
#include "aura/nds_banner.hpp"
#include "aura/physics.hpp"
#include "aura/theme.hpp"
#include "aura3ds/logger.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#ifdef __3DS__
#include <3ds.h>
#include <citro2d.h>
#endif

namespace aura3ds {
namespace {

std::string FormatSaveSlotLabel(uint8_t slot) {
    if (slot == 0) return ".sav (0)";
    return ".sav" + std::to_string(static_cast<unsigned>(slot)) + " (" + std::to_string(static_cast<unsigned>(slot)) + ")";
}

#ifdef __3DS__
inline u32 ToC2D(aura::Rgb8 c, u8 alpha = 255) {
    return C2D_Color32(c.r, c.g, c.b, alpha);
}

inline void DrawRoundedRect(float x, float y, float w, float h, float r, u32 clr) {
    r = std::min(r, std::min(w, h) * 0.5f);
    if (r <= 0.5f) {
        C2D_DrawRectSolid(x, y, 0.5f, w, h, clr);
        return;
    }
    C2D_DrawRectSolid(x + r, y, 0.5f, w - 2.0f * r, h, clr);
    C2D_DrawRectSolid(x, y + r, 0.5f, r, h - 2.0f * r, clr);
    C2D_DrawRectSolid(x + w - r, y + r, 0.5f, r, h - 2.0f * r, clr);
    C2D_DrawCircleSolid(x + r, y + r, 0.5f, r, clr);
    C2D_DrawCircleSolid(x + w - r, y + r, 0.5f, r, clr);
    C2D_DrawCircleSolid(x + r, y + h - r, 0.5f, r, clr);
    C2D_DrawCircleSolid(x + w - r, y + h - r, 0.5f, r, clr);
}

inline void DrawRoundedOutline(float x, float y, float w, float h, float r, float thickness, u32 clr) {
    C2D_DrawRectSolid(x + r, y, 0.5f, w - 2.0f * r, thickness, clr);
    C2D_DrawRectSolid(x + r, y + h - thickness, 0.5f, w - 2.0f * r, thickness, clr);
    C2D_DrawRectSolid(x, y + r, 0.5f, thickness, h - 2.0f * r, clr);
    C2D_DrawRectSolid(x + w - thickness, y + r, 0.5f, thickness, h - 2.0f * r, clr);
}

inline void DrawRadialGlow(float cx, float cy, float maxRadius, aura::Rgb8 col, u8 maxAlpha, int rings = 5) {
    int count = std::max(1, rings);
    for (int ring = count; ring >= 1; --ring) {
        float frac = static_cast<float>(ring) / static_cast<float>(count);
        float rad = maxRadius * frac;
        u8 a = static_cast<u8>((static_cast<float>(maxAlpha) * (1.0f - frac * 0.72f)) / 2.2f);
        C2D_DrawCircleSolid(cx, cy, 0.5f, rad, ToC2D(col, a));
    }
}

void DrawTextC2D(C2D_TextBuf buf, C2D_Font font, float x, float y, float scale, u32 color, u32 alignFlags, const char* str) {
    if (!buf || !str || str[0] == '\0') return;
    C2D_Text txt{};
    C2D_TextBufClear(buf);
    if (C2D_TextFontParse(&txt, font, buf, str) != nullptr) {
        C2D_TextOptimize(&txt);
        C2D_DrawText(&txt, C2D_WithColor | alignFlags, x, y, 0.5f, scale, scale, color);
    }
}

void DrawHeartGlyph(float cx, float cy, float r, u32 clr) {
    C2D_DrawCircleSolid(cx - r * 0.42f, cy - r * 0.15f, 0.5f, r * 0.55f, clr);
    C2D_DrawCircleSolid(cx + r * 0.42f, cy - r * 0.15f, 0.5f, r * 0.55f, clr);
    C2D_DrawTriangle(
        cx - r * 0.92f, cy, clr,
        cx + r * 0.92f, cy, clr,
        cx, cy + r * 1.05f, clr,
        0.5f);
}

struct CachedNdsAnim {
    const TitleEntry* owner = nullptr;
    size_t rawSize = 0;
    aura::NdsBannerAnim anim{};
};

static CachedNdsAnim sNdsAnimCache[8]{};
static size_t sNdsAnimCursor = 0;

const aura::NdsBannerAnim* LookupOrDecodeNdsBanner(const TitleEntry& item) {
    if (item.ndsBannerRaw.size() < 0x0240) return nullptr;
    for (const auto& c : sNdsAnimCache) {
        if (c.owner == &item && c.rawSize == item.ndsBannerRaw.size() && c.anim.valid) {
            return &c.anim;
        }
    }
    CachedNdsAnim& slot = sNdsAnimCache[sNdsAnimCursor % 8];
    ++sNdsAnimCursor;
    slot.owner = &item;
    slot.rawSize = item.ndsBannerRaw.size();
    if (!aura::DecodeNdsBanner32(item.ndsBannerRaw.data(), item.ndsBannerRaw.size(), slot.anim)) {
        slot.anim.valid = false;
        return nullptr;
    }
    return &slot.anim;
}

void DrawIconTileContent(const TitleEntry& item, float x, float y, float sz,
                         GpuIconCache* iconCache, C2D_TextBuf buf, C2D_Font font, float floatTimeSec = 0.0f) {
    if (iconCache && !item.smdhIcon48.empty()) {
        C2D_Image img{};
        if (iconCache->GetOrUpload(item.titleId, item.smdhIcon48, img)) {
            float sc = sz / 48.0f;
            C2D_DrawImageAt(img, x, y, 0.5f, nullptr, sc, sc);
            return;
        }
    }
    if (iconCache && !item.ndsBannerRaw.empty()) {
        if (const aura::NdsBannerAnim* anim = LookupOrDecodeNdsBanner(item)) {
            uint32_t tick = static_cast<uint32_t>(floatTimeSec * 60.0f);
            uint8_t frameIdx = anim->FrameIndexAtTick(tick);
            uint64_t hash = 14695981039346656037ULL ^ (static_cast<uint64_t>(frameIdx) << 56);
            for (char c : item.ndsPath) hash = (hash ^ static_cast<uint8_t>(c)) * 1099511628211ULL;
            C2D_Image img{};
            if (iconCache->GetOrUploadRgb565_32(hash, anim->frames[frameIdx].data(), img)) {
                float sc = sz / 32.0f;
                C2D_DrawImageAt(img, x, y, 0.5f, nullptr, sc, sc);
                return;
            }
        }
    }
    aura::Rgb8 topC = aura::MixColor(item.coverAccent, aura::Rgb8(255, 255, 255), 0.12f);
    aura::Rgb8 botC = aura::MixColor(item.coverAccent, aura::Rgb8(24, 16, 38), 0.58f);
    DrawRoundedRect(x, y, sz, sz, sz * 0.24f, ToC2D(botC, 255));
    C2D_DrawRectangle(x + 2, y + 2, 0.5f, sz - 4, sz * 0.45f,
        ToC2D(topC, 220), ToC2D(topC, 220), ToC2D(botC, 90), ToC2D(botC, 90));

    // Inner clean monogram / platform glyph
    char mono[3] = {
        item.name.empty() ? 'A' : item.name[0],
        '\0',
        '\0',
    };
    float fontSc = sz / 56.0f;
    DrawTextC2D(buf, font, x + sz * 0.5f, y + sz * 0.25f, fontSc, C2D_Color32(255, 255, 255, 245), C2D_AlignCenter, mono);
}

/// @brief Renders the cover-tinted 3D beveled Glass Prism Case with moving specular edge highlights.
void DrawGlassPrismCase(
    const TitleEntry& item,
    float cx, float cy,
    float caseW, float caseH,
    bool isLightTheme,
    float floatTimeSec,
    float tiltX, float tiltY,
    bool drawCaustic,
    GpuIconCache* iconCache,
    C2D_TextBuf buf, C2D_Font font) {

    const aura::GlassPrismPalette prism = aura::DeriveGlassPrismPalette(item.coverAccent, isLightTheme);
    const aura::GlassEdgeHighlight edge = aura::SolveGlassEdgeHighlight(floatTimeSec, tiltX, tiltY);

    const float pad = 5.0f;
    const float depth = 5.5f;
    const float gw = caseW + pad * 2.0f;
    const float gh = caseH + pad * 2.0f;
    const float gx = cx - gw * 0.5f;
    const float gy = cy - gh * 0.5f;

    // 1. Dual-layer cover-tinted caustic glow + contact shadow beneath floating prism
    if (drawCaustic) {
        DrawRadialGlow(cx, cy + gh * 0.5f + 12.0f, caseW * 0.62f, prism.causticPool, prism.causticAlpha);
        C2D_DrawEllipseSolid(cx - caseW * 0.36f, cy + gh * 0.5f + 9.0f, 0.5f, caseW * 0.72f, 5.5f, C2D_Color32(0, 0, 0, 105));
    }

    // 2. Extruded glass thickness slabs (right + bottom) taking on cover hue
    DrawRoundedRect(gx + depth, gy + depth, gw, gh, 9.0f, ToC2D(prism.bevelEdgeTint, 128));
    DrawRoundedRect(gx + depth * 0.5f, gy + depth * 0.5f, gw, gh, 9.0f, ToC2D(prism.baseTint, 110));

    // 3. Outer translucent glass shell + soft internal glow rim
    DrawRoundedRect(gx, gy, gw, gh, 9.0f, ToC2D(prism.baseTint, prism.bodyAlpha));
    DrawRoundedOutline(gx, gy, gw, gh, 9.0f, 1.5f, ToC2D(prism.specularRim, static_cast<u8>(145 + edge.specularAlpha01 * 90)));

    // 4. Moving edge specular highlights synced with pointer tilt & float wave
    float topStreakX = std::clamp(gx + gw * 0.35f + edge.topRimOffsetPx, gx + 8.0f, gx + gw - 30.0f);
    C2D_DrawRectSolid(topStreakX, gy, 0.5f, 24.0f, 2.0f, C2D_Color32(255, 255, 255, 225));
    float sideStreakY = std::clamp(gy + gh * 0.35f + edge.sideRimOffsetPx, gy + 8.0f, gy + gh - 26.0f);
    C2D_DrawRectSolid(gx + gw - 2.0f, sideStreakY, 0.5f, 2.0f, 20.0f, ToC2D(prism.specularRim, 215));

    // 5. Inner game jewel case with authentic 3DS/DS/VC spine
    float ix = gx + pad;
    float iy = gy + pad;
    aura::Rgb8 cTop = aura::MixColor(item.coverAccent, aura::Rgb8(255, 255, 255), 0.16f);
    aura::Rgb8 cBot = aura::MixColor(item.coverAccent, aura::Rgb8(20, 14, 34), 0.62f);
    C2D_DrawRectangle(ix, iy, 0.5f, caseW, caseH,
        ToC2D(cTop, 255), ToC2D(cTop, 255), ToC2D(cBot, 255), ToC2D(cBot, 255));

    bool is3ds = (item.platform == PlatformKind::Ctr3ds);
    float spineW = is3ds ? 9.0f : 7.0f;
    u32 spineCol = is3ds ? C2D_Color32(250, 250, 254, 255)
                         : (item.platform == PlatformKind::VirtualConsole ? C2D_Color32(36, 30, 52, 255) : C2D_Color32(236, 232, 244, 255));
    float spineX = is3ds ? (ix + caseW - spineW) : ix;
    C2D_DrawRectSolid(spineX, iy, 0.5f, spineW, caseH, spineCol);

    // Render full SD box art inside jewel case artwork area if available, falling back to title icon.
    const float artW = std::max(8.0f, caseW - spineW);
    const float artX = is3ds ? ix : (ix + spineW);
    uint64_t coverKey = item.titleId;
    if (coverKey == 0) {
        uint64_t h = 14695981039346656037ULL;
        const std::string& src = !item.ndsPath.empty() ? item.ndsPath : item.name;
        for (char c : src) h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ULL;
        coverKey = (h & 0x3FFFFFFFFFFFFFFFULL) | 1ULL;
    }
    C2D_Image coverImg{};
    if (iconCache &&
        iconCache->GetOrLoadSdCover(coverKey, item.productCode, item.titleId, coverImg) &&
        coverImg.subtex && coverImg.subtex->width > 0 && coverImg.subtex->height > 0) {
        const float sx = artW / static_cast<float>(coverImg.subtex->width);
        const float sy = caseH / static_cast<float>(coverImg.subtex->height);
        C2D_DrawImageAt(coverImg, artX, iy, 0.5f, nullptr, sx, sy);
    } else {
        float artCx = is3ds ? (ix + artW * 0.5f) : (ix + spineW + artW * 0.5f);
        float artSz = std::min(caseW, caseH) * 0.52f;
        DrawIconTileContent(item, artCx - artSz * 0.5f, cy - artSz * 0.5f, artSz, iconCache, buf, font, floatTimeSec);
    }

    // Sweeping specular sheen across inner acrylic face
    float sheenX = ix + std::fmod(floatTimeSec * 28.0f, caseW + 30.0f) - 18.0f;
    if (sheenX >= ix && sheenX + 10.0f <= ix + caseW) {
        C2D_DrawRectSolid(sheenX, iy, 0.5f, 8.0f, caseH, C2D_Color32(255, 255, 255, 38));
    }
}

inline void ComputeHeroCaseGeometry(
    const AuraAppState& st,
    const aura::Parallax3DState& px,
    float& outCx, float& outCy, float& outGw, float& outGh, bool& outVisible) {
    outVisible = false;
    if (st.filteredIndices.empty()) return;
    if (st.view == AppView::CoverFlow) {
        outCx = 200.0f + px.heroShiftX;
        outCy = 92.0f + px.heroShiftY + (st.settings.reducedMotion ? 0.0f : std::sin(st.floatTimeSec * 2.2f) * 3.0f);
        outGw = 98.0f;
        outGh = 88.0f;
        outVisible = true;
        return;
    }
    if (st.view == AppView::GiftUnwrap) {
        aura::GiftFrameState gf = st.giftSeq.Evaluate();
        if (gf.beat == aura::GiftBeat::Reveal || gf.beat == aura::GiftBeat::Done) {
            float sc = std::clamp(gf.revealScale, 0.25f, 1.2f);
            outCx = 200.0f + px.heroShiftX;
            outCy = 94.0f + px.heroShiftY;
            outGw = 86.0f * sc + 10.0f;
            outGh = 76.0f * sc + 10.0f;
            outVisible = true;
        }
        return;
    }
    if (st.view == AppView::AuraInstaller || st.view == AppView::LibraryManager ||
        st.view == AppView::ActivityLog || st.view == AppView::GameNotes ||
        st.view == AppView::SystemSheet || st.view == AppView::Memories ||
        st.view == AppView::ProfilePicker || st.view == AppView::QuarantinePicker) {
        return;
    }
    float bob = st.settings.reducedMotion ? 0.0f : (std::sin(st.floatTimeSec * 2.2f) * 3.5f);
    outCx = 200.0f + px.heroShiftX;
    outCy = 74.0f + bob + px.heroShiftY;
    outGw = 94.0f;
    outGh = 84.0f;
    outVisible = true;
}

void DrawCaseRefractionLayer(
    const aura::FxLayerSpec& layer,
    const aura::FxTierCaps& caps,
    const AuraAppState& st,
    const aura::Parallax3DState& px,
    aura::Rgb8 themeBg,
    aura::Rgb8 themeAccent,
    aura::Rgb8 coverAccent,
    bool light) {

    if (caps.count == 0) return;
    float cx = 200.0f, cy = 74.0f, gw = 94.0f, gh = 84.0f;
    bool hasCase = false;
    ComputeHeroCaseGeometry(st, px, cx, cy, gw, gh, hasCase);
    if (!hasCase) {
        cx = 200.0f + px.heroShiftX;
        cy = 96.0f + px.heroShiftY;
        gw = 92.0f;
        gh = 82.0f;
    }

    const float gx = cx - gw * 0.5f;
    const float gy = cy - gh * 0.5f;
    const aura::Rgb8 coreCol = aura::MixColor(layer.primaryColor.Resolve(themeBg, themeAccent, coverAccent),
                                              aura::Rgb8(255, 255, 255), light ? 0.14f : 0.24f);
    const aura::Rgb8 outerCol = layer.secondaryColor.Resolve(themeBg, themeAccent, coverAccent);

    const float speed = st.settings.reducedMotion ? 0.0f : layer.speed;
    const float tiltBias = st.tiltX * 0.20f + st.tiltY * 0.12f;
    const float timeSweep = std::sin(st.floatTimeSec * (0.85f * speed + 0.05f)) * 0.10f;
    const float lightAtten = light ? 0.72f : 1.0f;

    // Soft theme-tinted grazing key-light catching top-left bevel of the glass case
    {
        u8 keyAlpha = static_cast<u8>(std::clamp(layer.opacity * caps.opacityScale * 140.0f * lightAtten, 10.0f, 92.0f));
        u32 cApex = ToC2D(outerCol, 0);
        u32 cBevel = ToC2D(aura::MixColor(outerCol, aura::Rgb8(255, 255, 255), 0.35f), keyAlpha);
        C2D_DrawTriangle(
            gx - 85.0f + px.bgShiftX, gy - 58.0f + px.bgShiftY, cApex,
            gx + gw * 0.42f, gy + 1.0f, cBevel,
            gx + 1.0f, gy + gh * 0.48f, cBevel,
            0.5f);
    }

    // Exiting dispersion fan sheets from right & bottom bevels (Vercel "Rays -> Meshes" style)
    const int sheetCount = std::clamp<int>(caps.count, 1, 6);
    for (int i = 0; i < sheetCount; ++i) {
        float frac = (sheetCount > 1)
            ? (static_cast<float>(i) / static_cast<float>(sheetCount - 1))
            : 0.0f;
        // Core sheets carry cover color bleed; outer sheets dissolve smoothly into theme tint
        aura::Rgb8 sheetCol = aura::MixColor(coreCol, outerCol, frac);
        float baseAlphaF = (layer.opacity * caps.opacityScale) * (1.0f - frac * 0.34f) * lightAtten;
        u8 aNear = static_cast<u8>(std::clamp(baseAlphaF * 255.0f, 8.0f, 118.0f));
        u8 aMid = static_cast<u8>(aNear / 3);
        u32 colOrigin0 = ToC2D(sheetCol, aNear);
        u32 colOrigin1 = ToC2D(sheetCol, aMid);
        u32 colTip = ToC2D(outerCol, 0);

        // Anchor each sheet along the right/bottom bevel perimeter of the glass case
        float anchorT = 0.14f + frac * 0.74f;
        float ox0 = (i % 2 == 0) ? (gx + gw - 2.0f) : (gx + gw * (0.28f + anchorT * 0.65f));
        float oy0 = (i % 2 == 0) ? (gy + gh * anchorT) : (gy + gh - 2.0f);
        float ox1 = (i % 2 == 0) ? (ox0 - 1.5f) : (ox0 + 14.0f);
        float oy1 = (i % 2 == 0) ? (oy0 + 14.0f) : (oy0 - 1.5f);

        float ang = (0.18f + (frac - 0.5f) * (0.58f + layer.spread * 0.42f)) + tiltBias + timeSweep;
        float len = 135.0f + (1.0f - frac) * 65.0f + (caps.extraCaustic ? 24.0f : 0.0f);
        float halfFan = 18.0f + frac * 22.0f;

        float tipX0 = ox0 + std::cos(ang - 0.08f) * len + px.bgShiftX * 0.7f;
        float tipY0 = oy0 + std::sin(ang - 0.08f) * len + px.bgShiftY * 0.7f;
        float tipX1 = ox1 + std::cos(ang + 0.08f) * (len + halfFan * 0.35f) + px.bgShiftX * 0.7f;
        float tipY1 = oy1 + std::sin(ang + 0.08f) * (len + halfFan * 0.35f) + px.bgShiftY * 0.7f;

        C2D_DrawTriangle(ox0, oy0, colOrigin0, tipX0, tipY0, colTip, tipX1, tipY1, colTip, 0.5f);
        C2D_DrawTriangle(ox0, oy0, colOrigin0, ox1, oy1, colOrigin1, tipX1, tipY1, colTip, 0.5f);
    }

    // Subtle bevel caustic highlight on New 3DS tier
    if (caps.extraCaustic) {
        u8 cAlpha = static_cast<u8>(std::clamp(layer.crestOpacity * 210.0f * lightAtten, 18.0f, 128.0f));
        u32 edgeGlow = ToC2D(aura::MixColor(coreCol, aura::Rgb8(255, 255, 255), 0.45f), cAlpha);
        C2D_DrawLine(gx + gw - 1.0f, gy + 8.0f, edgeGlow, gx + gw - 1.0f, gy + gh - 8.0f, edgeGlow, 1.8f, 0.5f);
        C2D_DrawLine(gx + 10.0f, gy + gh - 1.0f, edgeGlow, gx + gw - 8.0f, gy + gh - 1.0f, edgeGlow, 1.8f, 0.5f);
    }
}

void DrawRibbonsLayer(
    const aura::FxLayerSpec& layer,
    const aura::FxTierCaps& caps,
    const AuraAppState& st,
    const aura::Parallax3DState& px,
    aura::Rgb8 themeBg,
    aura::Rgb8 themeAccent,
    aura::Rgb8 coverAccent,
    bool light) {

    const int ribbonCount = std::clamp<int>(caps.count, 0, 4);
    const int segs = std::clamp<int>(caps.secondary > 0 ? caps.secondary : 24, 8, 64);
    if (ribbonCount == 0) return;

    const float amp = std::clamp(caps.amplitude > 0.0f ? caps.amplitude : layer.amplitude, 2.0f, 18.0f);
    const float t = st.settings.reducedMotion ? 0.0f : (st.floatTimeSec * std::max(0.05f, layer.speed));
    const float lightScale = light ? 0.85f : 1.0f;

    const aura::Rgb8 backCol = layer.primaryColor.Resolve(themeBg, themeAccent, coverAccent);
    const aura::Rgb8 frontCol = layer.secondaryColor.Resolve(themeBg, themeAccent, coverAccent);

    for (int r = 0; r < ribbonCount; ++r) {
        float rf = (ribbonCount > 1) ? (static_cast<float>(r) / static_cast<float>(ribbonCount - 1)) : 0.0f;
        aura::Rgb8 col = aura::MixColor(backCol, frontCol, rf);
        float baseY = 166.0f + static_cast<float>(r) * 18.0f + px.bgShiftY * (0.4f + 0.35f * rf);
        float xShift = px.bgShiftX * (0.4f + 0.35f * rf);

        u8 fillA = static_cast<u8>(std::clamp(layer.opacity * caps.opacityScale * lightScale * 255.0f, 6.0f, 36.0f));
        u8 crestA = static_cast<u8>(std::clamp(layer.crestOpacity * caps.opacityScale * lightScale * 255.0f, 16.0f, 76.0f));
        u32 fillTop = ToC2D(col, fillA);
        u32 fillBot = ToC2D(col, 0);
        u32 crestClr = ToC2D(aura::MixColor(col, aura::Rgb8(255, 255, 255), 0.32f), crestA);

        float prevX = 0.0f;
        float prevY = baseY + std::sin(t + r * 1.4f) * amp;
        const float dx = 400.0f / static_cast<float>(segs);

        for (int s = 1; s <= segs; ++s) {
            float x = static_cast<float>(s) * dx;
            float phase = (static_cast<float>(s) / static_cast<float>(segs)) * 6.28318f * (1.25f + 0.25f * r);
            float y = baseY + std::sin(phase + t * (0.9f + 0.2f * r) + r * 1.3f + xShift * 0.02f) * amp;
            float botY = std::min(240.0f, y + 48.0f);
            float prevBotY = std::min(240.0f, prevY + 48.0f);

            C2D_DrawTriangle(prevX, prevY, fillTop, x, y, fillTop, x, botY, fillBot, 0.5f);
            C2D_DrawTriangle(prevX, prevY, fillTop, x, botY, fillBot, prevX, prevBotY, fillBot, 0.5f);
            C2D_DrawLine(prevX, prevY, crestClr, x, y, crestClr, 1.2f, 0.5f);

            prevX = x;
            prevY = y;
        }
    }
}

void DrawMeshGridLayer(
    const aura::FxLayerSpec& layer,
    const aura::FxTierCaps& caps,
    const AuraAppState& st,
    const aura::Parallax3DState& px,
    aura::Rgb8 themeBg,
    aura::Rgb8 themeAccent,
    aura::Rgb8 coverAccent,
    bool light) {

    const int cols = std::clamp<int>(caps.count, 0, 10);
    const int rows = std::clamp<int>(caps.secondary > 0 ? caps.secondary : 4, 0, 8);
    if (cols < 2 || rows < 2) return;

    const float t = st.settings.reducedMotion ? 0.0f : (st.floatTimeSec * std::max(0.05f, layer.speed));
    const aura::Rgb8 c0 = layer.primaryColor.Resolve(themeBg, themeAccent, coverAccent);
    const aura::Rgb8 c1 = layer.secondaryColor.Resolve(themeBg, themeAccent, coverAccent);
    const float alphaScale = layer.opacity * caps.opacityScale * (light ? 0.72f : 1.0f);

    float vx[11][9]{};
    float vy[11][9]{};
    u32 vc[11][9]{};

    for (int gy = 0; gy <= rows; ++gy) {
        float v = static_cast<float>(gy) / static_cast<float>(rows);
        for (int gx = 0; gx <= cols; ++gx) {
            float u = static_cast<float>(gx) / static_cast<float>(cols);
            float orbitX = std::sin(t * 0.85f + u * 4.2f + v * 2.4f) * (layer.amplitude * 1.1f);
            float orbitY = std::cos(t * 0.72f + v * 3.8f + u * 2.0f) * (layer.amplitude * 0.9f);
            vx[gx][gy] = u * 400.0f + orbitX + px.bgShiftX * (0.3f + v * 0.4f);
            vy[gx][gy] = v * 210.0f + orbitY + px.bgShiftY * 0.4f;

            float wave = 0.5f + 0.5f * std::sin(t + u * 3.4f - v * 2.7f);
            aura::Rgb8 rgb = aura::MixColor(c0, c1, wave);
            float edgeFade = std::sin(v * 3.14159f) * (0.45f + 0.55f * std::sin(u * 3.14159f));
            u8 a = static_cast<u8>(std::clamp(alphaScale * edgeFade * 255.0f, 0.0f, 110.0f));
            vc[gx][gy] = ToC2D(rgb, a);
        }
    }

    for (int gy = 0; gy < rows; ++gy) {
        for (int gx = 0; gx < cols; ++gx) {
            C2D_DrawTriangle(
                vx[gx][gy], vy[gx][gy], vc[gx][gy],
                vx[gx + 1][gy], vy[gx + 1][gy], vc[gx + 1][gy],
                vx[gx + 1][gy + 1], vy[gx + 1][gy + 1], vc[gx + 1][gy + 1],
                0.5f);
            C2D_DrawTriangle(
                vx[gx][gy], vy[gx][gy], vc[gx][gy],
                vx[gx + 1][gy + 1], vy[gx + 1][gy + 1], vc[gx + 1][gy + 1],
                vx[gx][gy + 1], vy[gx][gy + 1], vc[gx][gy + 1],
                0.5f);
        }
    }
}

void DrawParticlesLayer(
    const aura::FxLayerSpec& layer,
    const aura::FxTierCaps& caps,
    const LoadedBackdropEffect* fx,
    const AuraAppState& st,
    const aura::Parallax3DState& px,
    aura::Rgb8 themeBg,
    aura::Rgb8 themeAccent,
    aura::Rgb8 coverAccent,
    bool light,
    GpuIconCache* iconCache) {

    if (st.settings.reducedMotion || caps.count == 0) return;
    const int count = static_cast<int>(caps.count);
    const aura::Rgb8 c0 = layer.primaryColor.Resolve(themeBg, themeAccent, coverAccent);
    const aura::Rgb8 c1 = layer.secondaryColor.Resolve(themeBg, themeAccent, coverAccent);
    const float speed = std::max(0.08f, layer.speed);
    const float amp = (caps.amplitude > 0.0f) ? caps.amplitude : layer.amplitude;
    const float breeze = st.switchGustVel * 14.0f * layer.gustReactivity;

    if (layer.shape == aura::FxParticleShape::Sprite && fx && fx->spriteW > 0 && fx->spriteH > 0 && iconCache) {
        uint64_t key = 0x5350525400000000ULL;
        for (char c : fx->spec.id) key = (key ^ static_cast<uint8_t>(c)) * 1099511628211ULL;
        C2D_Image img{};
        if (iconCache->GetOrUploadSprite64(key, fx->spriteRgba4444.data(), fx->spriteW, fx->spriteH, img)) {
            for (int i = 0; i < count; ++i) {
                bool nearPlane = (i % 2 == 1);
                float planeScale = nearPlane ? 0.55f : 0.35f;
                float y = std::fmod(st.floatTimeSec * (18.0f * speed + (i % 5) * 4.5f) + i * 37.0f, 256.0f) - 12.0f;
                float x = std::fmod(22.0f + i * 43.0f + std::sin(st.floatTimeSec * speed + i) * amp + breeze * (nearPlane ? 1.0f : 0.5f) + 800.0f, 412.0f) - 6.0f;
                float shiftX = nearPlane ? px.petalShiftX : px.bgShiftX;
                float shiftY = nearPlane ? px.petalShiftY : px.bgShiftY;
                C2D_DrawImageAt(img, x + shiftX, y + shiftY, 0.5f, nullptr, planeScale, planeScale);
            }
            return;
        }
    }

    if (layer.shape == aura::FxParticleShape::BokehOrb) {
        for (int i = 0; i < count; ++i) {
            int plane = i % 3;
            float riseRate = (12.0f + plane * 7.0f) * speed;
            float y = 252.0f - std::fmod(st.floatTimeSec * riseRate + i * 31.0f, 268.0f);
            float baseX = std::fmod(24.0f + i * 49.0f + std::sin(st.floatTimeSec * 0.6f + i * 0.7f) * amp + breeze * 0.4f + 800.0f, 396.0f);
            float shiftX = (plane == 0) ? px.bgShiftX : ((plane == 1) ? px.petalShiftX * 0.6f : px.petalShiftX);
            float shiftY = (plane == 0) ? px.bgShiftY : px.petalShiftY * 0.6f;
            float rad = (plane == 0) ? 7.0f : ((plane == 1) ? 11.0f : 16.0f);
            aura::Rgb8 col = (i % 3 == 0) ? c1 : c0;
            float aScale = (layer.opacity * caps.opacityScale) * (light ? 0.68f : 1.0f);
            u8 aOuter = static_cast<u8>(std::clamp(aScale * 95.0f, 6.0f, 52.0f));
            u8 aInner = static_cast<u8>(std::clamp(aScale * 180.0f, 12.0f, 92.0f));
            C2D_DrawCircleSolid(baseX + shiftX, y + shiftY, 0.5f, rad, ToC2D(col, aOuter / 2));
            C2D_DrawCircleSolid(baseX + shiftX, y + shiftY, 0.5f, rad * 0.65f, ToC2D(col, aOuter));
            C2D_DrawCircleSolid(baseX + shiftX, y + shiftY, 0.5f, rad * 0.30f, ToC2D(aura::MixColor(col, aura::Rgb8(255, 255, 255), 0.35f), aInner));
        }
        return;
    }

    if (layer.shape == aura::FxParticleShape::Starlight) {
        for (int i = 0; i < count; ++i) {
            bool leftSide = (i % 2 == 0);
            float mx = leftSide ? (14.0f + (i * 19) % 62) : (324.0f + (i * 23) % 62);
            float my = 28.0f + std::fmod(i * 39.0f + st.floatTimeSec * 4.0f * speed, 188.0f);
            float pulse = 0.45f + 0.55f * std::sin(st.floatTimeSec * 2.1f + i * 1.7f);
            float arm = 2.6f + pulse * 3.0f;
            u8 a = static_cast<u8>(std::clamp(layer.opacity * caps.opacityScale * pulse * 255.0f, 16.0f, 175.0f));
            u32 clr = ToC2D(aura::MixColor(c0, aura::Rgb8(255, 255, 255), 0.40f), a);
            float sx = mx + px.bgShiftX * 0.6f + breeze * 0.2f;
            float sy = my + px.bgShiftY * 0.6f;
            C2D_DrawLine(sx - arm, sy, clr, sx + arm, sy, clr, 1.1f, 0.5f);
            C2D_DrawLine(sx, sy - arm, clr, sx, sy + arm, clr, 1.1f, 0.5f);
        }
        return;
    }

    // Default: Dual stereoscopic Z-plane drifting sakura petals
    aura::Rgb8 petalLight = light ? aura::Rgb8(224, 82, 136) : c0;
    aura::Rgb8 petalAlt = light ? aura::MixColor(c1, aura::Rgb8(236, 98, 154), 0.45f) : c1;
    for (int i = 0; i < count; ++i) {
        bool nearPlane = (i % 3 == 0);
        float y = std::fmod(st.floatTimeSec * ((nearPlane ? 28.0f : 18.0f) * speed + (i % 5) * 3.2f) + i * 31.0f, 252.0f) - 6.0f;
        float x = std::fmod(18.0f + i * 37.0f + std::sin(st.floatTimeSec * speed + i * 0.8f) * amp + breeze * (nearPlane ? 1.1f : 0.65f) + 800.0f, 404.0f) - 2.0f;
        float shiftX = nearPlane ? px.petalShiftX : px.bgShiftX;
        float shiftY = nearPlane ? px.petalShiftY : px.bgShiftY;
        float w = nearPlane ? 7.0f : 4.8f;
        float h = nearPlane ? 4.0f : 2.8f;
        u8 a = static_cast<u8>(std::clamp(layer.opacity * caps.opacityScale * (nearPlane ? 220.0f : 145.0f), 20.0f, 210.0f));
        aura::Rgb8 pCol = (i % 4 == 0) ? petalAlt : petalLight;
        C2D_DrawEllipseSolid(x + shiftX, y + shiftY, 0.5f, w, h, ToC2D(pCol, a));
    }
}

void DrawBackdropFxForEye(
    const AuraController& controller,
    const aura::Parallax3DState& px,
    aura::Rgb8 bg0,
    aura::Rgb8 bg1,
    aura::Rgb8 themeAccent,
    aura::Rgb8 coverGlow,
    bool light,
    GpuIconCache* iconCache) {

    const auto& st = controller.State();
    const LoadedBackdropEffect* fx = controller.ActiveBackdropEffect();
    const aura::FxTarget target = st.hw.isNew3ds ? aura::FxTarget::N3ds : aura::FxTarget::O3ds;

    if (!fx || fx->spec.layers.empty()) {
        C2D_DrawRectangle(0, 0, 0.5f, 400, 240, ToC2D(bg0), ToC2D(bg0), ToC2D(bg1), ToC2D(bg1));
        DrawRadialGlow(200.0f + px.bgShiftX, 102.0f + px.bgShiftY, 136.0f, coverGlow, light ? 80 : 112, st.hw.glowRings);
        return;
    }

    bool drewGradient = false;
    for (const auto& layer : fx->spec.layers) {
        const aura::FxTierCaps& caps = layer.CapsFor(target);
        if (layer.kind == aura::FxLayerKind::Gradient) {
            C2D_DrawRectangle(0, 0, 0.5f, 400, 240, ToC2D(bg0), ToC2D(bg0), ToC2D(bg1), ToC2D(bg1));
            aura::Rgb8 bloom = layer.secondaryColor.Resolve(bg0, themeAccent, coverGlow);
            int rings = std::max<int>(2, std::min<int>(caps.count > 0 ? caps.count : st.hw.glowRings, st.hw.glowRings));
            u8 glowA = static_cast<u8>(std::clamp((light ? 84.0f : 116.0f) * caps.opacityScale, 20.0f, 135.0f));
            DrawRadialGlow(200.0f + px.bgShiftX, 102.0f + px.bgShiftY, 136.0f, bloom, glowA, rings);
            drewGradient = true;
            break;
        }
    }
    if (!drewGradient) {
        C2D_DrawRectangle(0, 0, 0.5f, 400, 240, ToC2D(bg0), ToC2D(bg0), ToC2D(bg1), ToC2D(bg1));
    }

    for (const auto& layer : fx->spec.layers) {
        const aura::FxTierCaps& caps = layer.CapsFor(target);
        switch (layer.kind) {
            case aura::FxLayerKind::Gradient:
                break;
            case aura::FxLayerKind::MeshGrid:
                DrawMeshGridLayer(layer, caps, st, px, bg0, themeAccent, coverGlow, light);
                break;
            case aura::FxLayerKind::Ribbons:
                DrawRibbonsLayer(layer, caps, st, px, bg0, themeAccent, coverGlow, light);
                break;
            case aura::FxLayerKind::CaseRefraction:
                DrawCaseRefractionLayer(layer, caps, st, px, bg0, themeAccent, coverGlow, light);
                break;
            case aura::FxLayerKind::Particles:
                DrawParticlesLayer(layer, caps, fx, st, px, bg0, themeAccent, coverGlow, light, iconCache);
                break;
        }
    }
}

void DrawTopScreenForEye(
    const AuraController& controller,
    float eyeSign,  // -1.0 left eye, +1.0 right eye, 0.0 2D
    const uint16_t* cameraRgb565,
    GpuIconCache* iconCache,
    C2D_TextBuf buf, C2D_Font font) {

    const auto& st = controller.State();
    bool light = controller.IsLightTheme();
    const aura::Rgb8 bg0 = st.theme.BackgroundTop();
    const aura::Rgb8 bg1 = st.theme.BackgroundBottom();
    const aura::Rgb8 txt = st.theme.TextPrimary();
    const aura::Rgb8 sub = st.theme.TextSecondary();
    const aura::Rgb8 accInk = controller.EffectiveAccentInk();
    const aura::Rgb8 coverGlow = controller.EffectiveAccent();
    const bool hc = st.settings.highContrast;
    const u32 cardBg = hc
        ? (light ? C2D_Color32(255, 255, 255, 252) : C2D_Color32(14, 10, 22, 248))
        : (light ? C2D_Color32(255, 255, 255, 218) : C2D_Color32(36, 27, 56, 198));
    const u32 cardBorder = hc
        ? ToC2D(accInk, 235)
        : (light ? C2D_Color32(120, 72, 102, 54) : C2D_Color32(255, 255, 255, 42));
    const u32 pillBg = light ? C2D_Color32(110, 62, 92, 28) : C2D_Color32(255, 255, 255, 28);

    const float slider01 = static_cast<float>(st.settings.depth3dPercent) / 100.0f * st.slider3d;
    const aura::Parallax3DState px = aura::SolveParallax3D(slider01, st.tiltX + eyeSign * 0.45f, st.tiltY);

    // Z-Plane 0 & 1: Modular Backdrop FX (Gradient / Case Refraction / Ribbons / Mesh / Particles)
    DrawBackdropFxForEye(controller, px, bg0, bg1, st.theme.primaryColor, coverGlow, light, iconCache);

    // Status bar (y=0..24)
    char headerTitle[48];
    std::snprintf(headerTitle, sizeof(headerTitle), "Aura · %zu Titles", st.library.size());
    C2D_DrawCircleSolid(16, 12, 0.5f, 4.5f, ToC2D(accInk, 245));
    DrawTextC2D(buf, font, 26, 4, 0.44f, ToC2D(txt), C2D_AlignLeft, headerTitle);

    bool is3dActive = (slider01 > 0.05f);
    DrawRoundedRect(306, 4, 24, 14, 4, is3dActive ? ToC2D(accInk, 48) : pillBg);
    DrawTextC2D(buf, font, 318, 4, 0.36f, is3dActive ? ToC2D(accInk) : ToC2D(sub), C2D_AlignCenter, is3dActive ? "3D" : "2D");

    char clockStr[16];
    std::snprintf(clockStr, sizeof(clockStr), "%02d:%02d", st.clockHour, st.clockMin);
    DrawTextC2D(buf, font, 368, 4, 0.40f, ToC2D(sub), C2D_AlignRight, clockStr);

    // 4-bar emerald battery icon
    C2D_DrawRectSolid(374, 6, 0.5f, 18, 10, ToC2D(sub, 160));
    C2D_DrawRectSolid(375, 7, 0.5f, 16, 8, ToC2D(bg0, 255));
    u32 batCol = light ? C2D_Color32(21, 122, 79, 255) : C2D_Color32(110, 227, 174, 255);
    for (int b = 0; b < std::min<int>(4, st.batteryLevel); ++b) {
        C2D_DrawRectSolid(376.5f + b * 3.5f, 8.0f, 0.5f, 2.5f, 6.0f, batCol);
    }

    // Z-Plane 2: View-specific 400x240 stage
    const TitleEntry* sel = controller.SelectedTitle();

    if (st.view == AppView::CoverFlow && !st.filteredIndices.empty()) {
        int n = static_cast<int>(st.filteredIndices.size());
        int cur = static_cast<int>(st.selectedFilteredIdx);
        for (int pass = 2; pass >= 0; --pass) {
            for (int sign = -1; sign <= 1; sign += 2) {
                int off = (pass == 0) ? 0 : sign * pass;
                if (pass == 0 && sign == 1) continue;
                int idx = (cur + off + n * 4) % n;
                const auto& g = st.library[st.filteredIndices[idx]];
                float w = (pass == 0) ? 88.0f : ((pass == 1) ? 66.0f : 48.0f);
                float h = (pass == 0) ? 78.0f : ((pass == 1) ? 58.0f : 44.0f);
                float cx = 200.0f + off * 78.0f + (pass == 0 ? px.heroShiftX : px.petalShiftX);
                float cy = 92.0f + (pass == 0 ? px.heroShiftY + std::sin(st.floatTimeSec * 2.2f) * 3.0f : 4.0f);
                DrawGlassPrismCase(g, cx, cy, w, h, light, st.floatTimeSec, st.tiltX, st.tiltY, pass == 0, iconCache, buf, font);
            }
        }
        if (sel) {
            DrawTextC2D(buf, font, 200, 172, 0.52f, ToC2D(txt), C2D_AlignCenter, sel->name.c_str());
            std::string subLine = sel->publisher + " · " + AuraController::FormatPlayHours(sel->playMinutes);
            DrawTextC2D(buf, font, 200, 194, 0.40f, ToC2D(sub), C2D_AlignCenter, subLine.c_str());
        }
    } else if (st.view == AppView::AuraInstaller) {
        if (st.installProgress.active || st.installProgress.done || st.installProgress.failed) {
            DrawRoundedRect(36, 56, 328, 128, 16, cardBg);
            DrawRoundedOutline(36, 56, 328, 128, 16, 1.0f, cardBorder);
            DrawRadialGlow(92, 120, 42, st.theme.primaryColor, 95);
            C2D_DrawCircleSolid(92, 120, 0.5f, 32, pillBg);
            C2D_DrawCircleSolid(92, 120, 0.5f, 24, ToC2D(bg0, 240));
            char pctStr[16];
            std::snprintf(pctStr, sizeof(pctStr), "%u%%", static_cast<unsigned>(st.installProgress.percent));
            DrawTextC2D(buf, font, 92, 110, 0.52f, ToC2D(txt), C2D_AlignCenter, pctStr);
            DrawTextC2D(buf, font, 142, 74, 0.42f, ToC2D(accInk), C2D_AlignLeft, st.installProgress.statusLine.c_str());
            DrawTextC2D(buf, font, 142, 98, 0.48f, ToC2D(txt), C2D_AlignLeft, st.installProgress.title.c_str());
            DrawRoundedRect(142, 134, 200, 10, 5, pillBg);
            float fillW = std::max(10.0f, 200.0f * (static_cast<float>(st.installProgress.percent) / 100.0f));
            DrawRoundedRect(142, 134, fillW, 10, 5, ToC2D(accInk));
        } else if (st.installerTab == InstallerTab::QrUrl && st.qrCameraActive) {
            // Live QR Camera Viewfinder with sampled preview + glowing corner reticle + laser beam
            const float vx = 90.0f, vy = 44.0f, vw = 220.0f, vh = 148.0f;
            DrawRoundedRect(vx, vy, vw, vh, 14, C2D_Color32(12, 14, 22, 235));
            if (cameraRgb565) {
                const int step = 4;
                for (int sy = 0; sy < 144; sy += step) {
                    int cy = (sy * 240) / 144;
                    for (int sx = 0; sx < 216; sx += step) {
                        int cx = (sx * 400) / 216;
                        uint16_t p = cameraRgb565[cy * 400 + cx];
                        u8 r = static_cast<u8>(((p >> 11) & 0x1F) << 3);
                        u8 g = static_cast<u8>(((p >> 5) & 0x3F) << 2);
                        u8 b = static_cast<u8>((p & 0x1F) << 3);
                        C2D_DrawRectSolid(vx + 2.0f + sx, vy + 2.0f + sy, 0.5f, step, step, C2D_Color32(r, g, b, 255));
                    }
                }
            }
            // Corner Reticle & Sweeping Scan Laser
            const float rx = 148.0f, ry = 66.0f, rsz = 104.0f;
            u32 retCol = ToC2D(accInk);
            C2D_DrawRectSolid(rx, ry, 0.5f, 18, 2.5f, retCol);
            C2D_DrawRectSolid(rx, ry, 0.5f, 2.5f, 18, retCol);
            C2D_DrawRectSolid(rx + rsz - 18, ry, 0.5f, 18, 2.5f, retCol);
            C2D_DrawRectSolid(rx + rsz - 2.5f, ry, 0.5f, 2.5f, 18, retCol);
            C2D_DrawRectSolid(rx, ry + rsz - 2.5f, 0.5f, 18, 2.5f, retCol);
            C2D_DrawRectSolid(rx, ry + rsz - 18, 0.5f, 2.5f, 18, retCol);
            C2D_DrawRectSolid(rx + rsz - 18, ry + rsz - 2.5f, 0.5f, 18, 2.5f, retCol);
            C2D_DrawRectSolid(rx + rsz - 2.5f, ry + rsz - 18, 0.5f, 2.5f, 18, retCol);
            float beamY = ry + 12.0f + (0.5f + 0.5f * std::sin(st.floatTimeSec * 3.2f)) * (rsz - 24.0f);
            C2D_DrawRectSolid(rx + 6.0f, beamY, 0.5f, rsz - 12.0f, 2.0f, retCol);
            DrawTextC2D(buf, font, 200, 198, 0.38f, ToC2D(sub), C2D_AlignCenter, "Point outer camera at any .cia QR code (B: Stop)");
        } else {
            DrawRoundedRect(46, 54, 308, 134, 16, cardBg);
            DrawRoundedOutline(46, 54, 308, 134, 16, 1.0f, cardBorder);
            const char* modeTitle = (st.installerTab == InstallerTab::SdCia)
                ? "Aura Installer (.cia)"
                : (st.installerTab == InstallerTab::QrUrl ? "Pinned HTTPS QR Installer" : "Aura Lens Wi-Fi Push v2");
            DrawTextC2D(buf, font, 200, 72, 0.54f, ToC2D(txt), C2D_AlignCenter, modeTitle);
            std::string line2;
            if (st.installerTab == InstallerTab::MacPush) {
                if (st.pendingPushConfirm.has_value()) {
                    line2 = "Incoming: " + st.pendingPushConfirm->filename + " (" +
                            AuraController::FormatBytesHuman(st.pendingPushConfirm->payloadSize) + ")";
                } else if (st.receiveSheetOpen) {
                    line2 = "Listening " + st.localIp + ":" + std::to_string(st.macPushPort) +
                            " · Code " + st.pairingCode;
                } else {
                    line2 = "Receiver OFF (tap Open Receive Sheet below to pair)";
                }
            } else if (st.installerTab == InstallerTab::QrUrl && st.pendingQrConfirm.has_value()) {
                line2 = "Confirm HTTPS: " + st.pendingQrConfirm->displayHost + " / " + st.pendingQrConfirm->filename;
            } else if (!st.pendingRecoveryTitles.empty()) {
                line2 = "Found " + std::to_string(st.pendingRecoveryTitles.size()) + " interrupted import(s) — tap to clear";
            } else {
                line2 = "Worker-thread CIA installer with battery gate & TLS pinning.";
            }
            DrawTextC2D(buf, font, 200, 110, 0.38f, ToC2D(sub), C2D_AlignCenter, line2.c_str());
        }
    } else if (st.view == AppView::LibraryManager) {
        DrawRoundedRect(32, 48, 336, 76, 14, cardBg);
        DrawRoundedOutline(32, 48, 336, 76, 14, 1.0f, cardBorder);
        std::string capStr = "Free " + AuraController::FormatBytesHuman(st.storage.freeBytes) +
                             " / " + AuraController::FormatBytesHuman(st.storage.totalBytes);
        DrawTextC2D(buf, font, 46, 58, 0.44f, ToC2D(txt), C2D_AlignLeft, "SD Storage Breakdown");
        DrawTextC2D(buf, font, 354, 58, 0.40f, ToC2D(accInk), C2D_AlignRight, capStr.c_str());
        DrawRoundedRect(46, 86, 308, 12, 6, pillBg);
        DrawRoundedRect(46, 86, 130, 12, 6, C2D_Color32(255, 142, 184, 240));
        C2D_DrawRectSolid(178, 86, 0.5f, 52, 12, C2D_Color32(108, 184, 255, 240));
        C2D_DrawRectSolid(232, 86, 0.5f, 22, 12, C2D_Color32(110, 227, 174, 240));

        // 3 quick stat cards
        struct StatCard { const char* label; std::string val; };
        StatCard cards[3] = {
            {"Titles", std::to_string(st.storage.installedCount)},
            {"Tickets", std::to_string(st.storage.ticketCount)},
            {"3DS Data", AuraController::FormatBytesHuman(st.storage.ctr3dsBytes)},
        };
        for (int i = 0; i < 3; ++i) {
            float cx = 32.0f + i * 116.0f;
            DrawRoundedRect(cx, 138, 104, 58, 12, cardBg);
            DrawTextC2D(buf, font, cx + 52, 148, 0.52f, ToC2D(accInk), C2D_AlignCenter, cards[i].val.c_str());
            DrawTextC2D(buf, font, cx + 52, 172, 0.38f, ToC2D(sub), C2D_AlignCenter, cards[i].label);
        }
    } else if (st.view == AppView::ActivityLog) {
        // Glowing 14-day play chart + 3 summary stat cards
        DrawRoundedRect(26, 42, 348, 108, 14, cardBg);
        DrawRoundedOutline(26, 42, 348, 108, 14, 1.0f, cardBorder);
        DrawTextC2D(buf, font, 40, 50, 0.42f, ToC2D(txt), C2D_AlignLeft, "14-Day Activity Chart");

        uint32_t totalMins = 0;
        size_t favCount = 0;
        for (const auto& t : st.library) {
            totalMins += t.playMinutes;
            if (t.favorite) ++favCount;
        }
        static constexpr float kBars[14] = {0.22f, 0.45f, 0.18f, 0.68f, 0.85f, 0.40f, 0.55f, 0.92f, 0.62f, 0.35f, 0.78f, 1.0f, 0.64f, 0.48f};
        for (int b = 0; b < 14; ++b) {
            float bh = std::max(8.0f, 58.0f * kBars[b]);
            float bx = 42.0f + b * 23.0f;
            float by = 136.0f - bh;
            DrawRoundedRect(bx, by, 14.0f, bh, 4.0f, (b >= 11) ? ToC2D(accInk) : ToC2D(st.theme.primaryColor, 165));
        }

        char totH[32];
        std::snprintf(totH, sizeof(totH), "%u hrs", static_cast<unsigned>(totalMins / 60));
        struct SCard { const char* lbl; std::string v; };
        SCard cards[3] = {
            {"Total Time", totH},
            {"Library", std::to_string(st.library.size())},
            {"Favorites", std::to_string(favCount)},
        };
        for (int i = 0; i < 3; ++i) {
            float cx = 26.0f + i * 120.0f;
            DrawRoundedRect(cx, 160, 108, 56, 12, cardBg);
            DrawTextC2D(buf, font, cx + 54, 168, 0.48f, ToC2D(accInk), C2D_AlignCenter, cards[i].v.c_str());
            DrawTextC2D(buf, font, cx + 54, 192, 0.36f, ToC2D(sub), C2D_AlignCenter, cards[i].lbl);
        }
    } else if (st.view == AppView::GameNotes) {
        DrawRoundedRect(32, 42, 336, 168, 16, cardBg);
        DrawRoundedOutline(32, 42, 336, 168, 16, 1.0f, cardBorder);
        // Dot-grid paper preview + strokes scaled cleanly into Top Screen overview
        for (int dy = 56; dy < 196; dy += 14) {
            for (int dx = 48; dx < 356; dx += 14) {
                C2D_DrawCircleSolid(static_cast<float>(dx), static_cast<float>(dy), 0.5f, 1.0f, pillBg);
            }
        }
        static constexpr u32 kPenCols[5] = {
            C2D_Color32(255, 142, 184, 255), C2D_Color32(108, 184, 255, 255),
            C2D_Color32(110, 227, 174, 255), C2D_Color32(255, 197, 107, 255), C2D_Color32(248, 242, 252, 255)
        };
        const auto& strokes = st.notePages[st.activeNotePage % 8];
        for (const auto& s : strokes) {
            u32 col = kPenCols[s.colorIdx % 5];
            for (size_t i = 1; i < s.pts.size(); ++i) {
                float x0 = 40.0f + static_cast<float>(s.pts[i - 1].first);
                float y0 = 18.0f + static_cast<float>(s.pts[i - 1].second) * 0.9f;
                float x1 = 40.0f + static_cast<float>(s.pts[i].first);
                float y1 = 18.0f + static_cast<float>(s.pts[i].second) * 0.9f;
                C2D_DrawLine(x0, y0, col, x1, y1, col, 2.2f, 0.5f);
            }
        }
        char pgStr[32];
        std::snprintf(pgStr, sizeof(pgStr), "Aura Game Notes · Page %u / 8", static_cast<unsigned>(st.activeNotePage + 1));
        DrawTextC2D(buf, font, 200, 214, 0.38f, ToC2D(sub), C2D_AlignCenter, pgStr);
    } else if (st.view == AppView::GiftUnwrap && sel) {
        aura::GiftFrameState gf = st.giftSeq.Evaluate();
        if (gf.shockwaveAlpha01 > 0.02f) {
            DrawRadialGlow(200.0f + px.heroShiftX, 102.0f + px.heroShiftY, 54.0f * gf.shockwaveScale, accInk, static_cast<u8>(gf.shockwaveAlpha01 * 180));
        }
        if (gf.beat == aura::GiftBeat::Reveal || gf.beat == aura::GiftBeat::Done) {
            auto parts = aura::GiftUnwrapSequence::BurstParticles(sel->coverAccent);
            if (gf.beat == aura::GiftBeat::Reveal) {
                for (const auto& pt : parts) {
                    C2D_DrawCircleSolid(200.0f + pt.vx * 0.7f, 102.0f + pt.vy * 0.7f, 0.5f, 4.0f, ToC2D(pt.color, 210));
                }
            }
            float sc = std::clamp(gf.revealScale, 0.25f, 1.2f);
            DrawGlassPrismCase(*sel, 200.0f + px.heroShiftX, 94.0f + px.heroShiftY, 86.0f * sc, 76.0f * sc, light, st.floatTimeSec, st.tiltX, st.tiltY, true, iconCache, buf, font);
            DrawTextC2D(buf, font, 200, 170, 0.54f, ToC2D(txt), C2D_AlignCenter, sel->name.c_str());
            DrawTextC2D(buf, font, 200, 194, 0.42f, ToC2D(accInk), C2D_AlignCenter, "Unwrapped & ready to play!");
        } else {
            float gw = 68.0f * gf.scaleX;
            float gh = 64.0f * gf.scaleY;
            DrawRoundedRect(200.0f - gw * 0.5f + px.heroShiftX, 94.0f - gh * 0.5f + px.heroShiftY, gw, gh, 12, C2D_Color32(255, 224, 240, 255));
            C2D_DrawRectSolid(200.0f - 5.0f + px.heroShiftX, 94.0f - gh * 0.5f + px.heroShiftY, 0.5f, 10, gh, C2D_Color32(255, 111, 168, 255));
            C2D_DrawRectSolid(200.0f - gw * 0.5f + px.heroShiftX, 94.0f - 4.0f + px.heroShiftY, 0.5f, gw, 8, C2D_Color32(255, 111, 168, 255));
            DrawTextC2D(buf, font, 200, 168, 0.52f, ToC2D(txt), C2D_AlignCenter, "A New Gift Awaits!");
            DrawTextC2D(buf, font, 200, 192, 0.40f, ToC2D(sub), C2D_AlignCenter, "Tap below to unwrap with Aura particles");
        }
    } else if (st.view == AppView::SystemSheet) {
        DrawRoundedRect(24, 38, 352, 184, 16, cardBg);
        DrawRoundedOutline(24, 38, 352, 184, 16, 1.2f, cardBorder);
        DrawTextC2D(buf, font, 40, 48, 0.48f, ToC2D(txt), C2D_AlignLeft, aura::Tr(controller.CurrentLocale(), aura::UiStr::System));

        std::string modelLine = std::string("Hardware: ") +
            (st.hw.isNew3ds ? "New 3DS / 2DS XL (804 MHz)" : "Old 3DS / 2DS (268 MHz)") +
            " · Icons LRU " + std::to_string(st.hw.iconCacheBudget);
        DrawTextC2D(buf, font, 40, 76, 0.36f, ToC2D(accInk), C2D_AlignLeft, modelLine.c_str());

        std::string pwrLine = "Power: " + std::to_string(st.batteryLevel) + "/4" +
            (st.isCharging ? " (Charging)" : " (Battery)") +
            " · Wi-Fi: " + (st.wifiConnected ? st.localIp : "Offline");
        DrawTextC2D(buf, font, 40, 100, 0.36f, ToC2D(sub), C2D_AlignLeft, pwrLine.c_str());

        std::string sdLine = "SD Card: Free " + AuraController::FormatBytesHuman(st.storage.freeBytes) +
            " / " + AuraController::FormatBytesHuman(st.storage.totalBytes) +
            (st.sdClusterSize > 0 ? (" · Cluster " + std::to_string(st.sdClusterSize / 1024) + "K") : "");
        DrawTextC2D(buf, font, 40, 124, 0.36f, ToC2D(sub), C2D_AlignLeft, sdLine.c_str());

        std::string cfwLine = std::string("CFW / Loader: ") +
            (st.hasHbldr ? "Luma3DS hb:ldr Active (.3dsx Ready)" : "APT Chainloader Only (hb:ldr inactive)");
        DrawTextC2D(buf, font, 40, 148, 0.36f, ToC2D(sub), C2D_AlignLeft, cfwLine.c_str());

        std::string titleLine = "Library Cache: " + std::to_string(st.library.size()) +
            " titles · Orphans: " + std::to_string(st.lastOrphanReport.orphanUserTickets);
        DrawTextC2D(buf, font, 40, 172, 0.36f, ToC2D(sub), C2D_AlignLeft, titleLine.c_str());

        DrawTextC2D(buf, font, 40, 196, 0.33f,
            st.settings.kioskMode ? C2D_Color32(235, 168, 52, 255) : ToC2D(sub), C2D_AlignLeft,
            st.settings.kioskMode
                ? "Guest Lock: ON (convenience only — unlockable locally)"
                : "Guest Lock: OFF (convenience only — local toggle)");
    } else if (st.view == AppView::QuarantinePicker) {
        DrawRoundedRect(26, 36, 348, 170, 16, cardBg);
        DrawRoundedOutline(26, 36, 348, 170, 16, 1.5f, C2D_Color32(245, 168, 48, 240));
        DrawTextC2D(buf, font, 200, 48, 0.50f, ToC2D(txt), C2D_AlignCenter, "Quarantined 3DS Save");
        DrawTextC2D(buf, font, 200, 72, 0.35f, C2D_Color32(245, 168, 48, 255), C2D_AlignCenter,
            "Save changed outside Aura (HOME Menu)");
        if (!st.quarantinedSaves.empty()) {
            const auto& q = st.quarantinedSaves.front();
            std::string titleName = q.titleIdHex;
            for (const auto& t : st.library) {
                if (t.titleId == q.titleId) {
                    titleName = t.name;
                    break;
                }
            }
            DrawTextC2D(buf, font, 200, 100, 0.44f, ToC2D(txt), C2D_AlignCenter, titleName.c_str());
            DrawTextC2D(buf, font, 200, 124, 0.34f, ToC2D(sub), C2D_AlignCenter,
                ("Title ID: " + q.titleIdHex + (q.timestamp.empty() ? "" : (" · " + q.timestamp))).c_str());
        }
        DrawTextC2D(buf, font, 200, 154, 0.34f, ToC2D(accInk), C2D_AlignCenter,
            "Pick which profile owns this save (zero overwrite)");
        DrawTextC2D(buf, font, 200, 176, 0.32f, ToC2D(sub), C2D_AlignCenter,
            "Other profiles remain safely isolated.");
    } else if (sel) {
        // Default Hero Stage: Floating Glass Prism Case + Frosted Widescreen Metadata Card
        float bob = st.settings.reducedMotion ? 0.0f : (std::sin(st.floatTimeSec * 2.2f) * 3.5f);
        DrawGlassPrismCase(*sel, 200.0f + px.heroShiftX, 74.0f + bob + px.heroShiftY, 84.0f, 74.0f, light, st.floatTimeSec, st.tiltX, st.tiltY, true, iconCache, buf, font);

        DrawRoundedRect(24, 146, 352, 74, 14, cardBg);
        DrawRoundedOutline(24, 146, 352, 74, 14, hc ? 1.8f : 1.0f, cardBorder);
        DrawIconTileContent(*sel, 36, 160, 46, iconCache, buf, font, st.floatTimeSec);

        DrawTextC2D(buf, font, 94, 154, 0.50f, ToC2D(txt), C2D_AlignLeft, sel->name.c_str());
        DrawRoundedRect(326, 154, 38, 16, 8, ToC2D(accInk, 45));
        DrawTextC2D(buf, font, 345, 154, 0.36f, ToC2D(accInk), C2D_AlignCenter, PlatformLabel(sel->platform));

        std::string linePub = sel->publisher + " · " + AuraController::FormatBytesHuman(sel->sizeBytes);
        DrawTextC2D(buf, font, 94, 176, 0.38f, ToC2D(sub), C2D_AlignLeft, linePub.c_str());

        char stats[96];
        std::snprintf(stats, sizeof(stats), "%u× played · %s · %s",
            static_cast<unsigned>(sel->playCount),
            AuraController::FormatPlayHours(sel->playMinutes).c_str(),
            FormatSaveSlotLabel(sel->saveSlot).c_str());
        DrawRoundedRect(94, 196, 178, 16, 8, pillBg);
        DrawTextC2D(buf, font, 102, 196, 0.35f, ToC2D(sub), C2D_AlignLeft, stats);
        if (sel->favorite) {
            DrawHeartGlyph(314, 162, 5.5f, ToC2D(accInk));
        }
        if (sel->ribbon != aura::BacklogRibbon::None) {
            DrawRoundedRect(278, 196, 86, 16, 8, ToC2D(accInk, 48));
            DrawTextC2D(buf, font, 321, 196, 0.34f, ToC2D(accInk), C2D_AlignCenter, aura::BacklogRibbonLabel(sel->ribbon));
        }
        if (st.settings.kioskMode) {
            DrawRoundedRect(24, 28, 78, 15, 7, C2D_Color32(235, 168, 52, 225));
            DrawTextC2D(buf, font, 63, 28, 0.31f, C2D_Color32(28, 18, 8, 255), C2D_AlignCenter, "GUEST LOCK");
        }
        if (st.activeShelfIndex >= 0 && static_cast<size_t>(st.activeShelfIndex) < st.shelves.size()) {
            const auto& sh = st.shelves[static_cast<size_t>(st.activeShelfIndex)];
            float sx = st.settings.kioskMode ? 108.0f : 24.0f;
            DrawRoundedRect(sx, 28, 128, 15, 7, ToC2D(sh.accent, 65));
            DrawTextC2D(buf, font, sx + 64, 28, 0.31f, ToC2D(accInk), C2D_AlignCenter, ("Shelf: " + sh.name).c_str());
        }
    } else if (st.view == AppView::Memories) {
        DrawRoundedRect(44, 30, 312, 178, 14, cardBg);
        DrawRoundedOutline(44, 30, 312, 178, 14, 1.2f, cardBorder);
        if (st.memories.empty()) {
            DrawTextC2D(buf, font, 200, 108, 0.44f, ToC2D(sub), C2D_AlignCenter, "No Rosalina screenshots found in /luma/screenshots");
        } else {
            const auto& pair = st.memories[st.memoryIndex % st.memories.size()];
            C2D_Image topImg{};
            if (!st.memoryTopRgb565.empty() && iconCache &&
                iconCache->GetOrUploadRgb565_128(0xAE010000ULL ^ st.memoryIndex, st.memoryTopRgb565.data(), 128, 76, topImg)) {
                C2D_ImageTint tint{};
                C2D_PlainImageTint(&tint, C2D_Color32(255, 255, 255, 255), 0.0f);
                C2D_DrawImageAt(topImg, 52.0f, 38.0f, 0.5f, &tint, 296.0f / 128.0f, 162.0f / 76.0f);
            } else {
                DrawTextC2D(buf, font, 200, 108, 0.42f, ToC2D(sub), C2D_AlignCenter, "Missing *_top.bmp");
            }
            DrawTextC2D(buf, font, 200, 212, 0.36f, ToC2D(txt), C2D_AlignCenter,
                ("Memory " + std::to_string(st.memoryIndex + 1) + "/" + std::to_string(st.memories.size()) + " · " + pair.stem).c_str());
        }
    } else if (st.view == AppView::ProfilePicker) {
        DrawRoundedRect(36, 36, 328, 168, 16, cardBg);
        DrawRoundedOutline(36, 36, 328, 168, 16, 1.4f, ToC2D(accInk));
        DrawTextC2D(buf, font, 200, 46, 0.50f, ToC2D(txt), C2D_AlignCenter, "Who's playing?");
        DrawTextC2D(buf, font, 200, 68, 0.34f, ToC2D(sub), C2D_AlignCenter,
            "Isolated themes, favorites, playtime & DS saves");

        if (!st.profilesManifest.profiles.empty()) {
            size_t idx = std::min(st.profilePickerCursor, st.profilesManifest.profiles.size() - 1);
            const auto& prof = st.profilesManifest.profiles[idx];
            DrawRadialGlow(92, 134, 34, prof.accentColor, 95);
            C2D_DrawCircleSolid(92, 134, 0.5f, 24, ToC2D(prof.accentColor, 255));
            char initStr[2] = { prof.displayName.empty() ? 'P' : prof.displayName[0], '\0' };
            DrawTextC2D(buf, font, 92, 122, 0.62f, ToC2D(aura::ContrastOnAccentFill(prof.accentColor)), C2D_AlignCenter, initStr);

            std::string roleTag = prof.displayName + (prof.isOwner ? " (Owner)" : " (Player)");
            DrawTextC2D(buf, font, 132, 108, 0.46f, ToC2D(txt), C2D_AlignLeft, roleTag.c_str());
            std::string thName = prof.themeId;
            if (auto th = aura::FindCanonicalTheme(prof.themeId)) thName = th->name;
            DrawTextC2D(buf, font, 132, 130, 0.35f, ToC2D(sub), C2D_AlignLeft,
                ("Theme: " + thName + " · FX: " + prof.backdropFxId).c_str());
            DrawTextC2D(buf, font, 132, 150, 0.32f,
                prof.pinCombo.empty() ? ToC2D(sub) : ToC2D(accInk),
                C2D_AlignLeft,
                prof.pinCombo.empty() ? "Kid-Lock PIN: Off (convenience)" : "Kid-Lock PIN: Set (clearable locally)");
            DrawTextC2D(buf, font, 200, 184, 0.31f, ToC2D(sub), C2D_AlignCenter,
                "Kid-Lock PIN (convenience only — clearable locally)");
        }
    }

    // Floating Toast Banner
    if (!st.toastText.empty()) {
        DrawRoundedRect(46, 212, 308, 22, 11, light ? C2D_Color32(255, 250, 254, 245) : C2D_Color32(22, 16, 36, 240));
        DrawRoundedOutline(46, 212, 308, 22, 11, 1.2f, ToC2D(accInk));
        DrawTextC2D(buf, font, 200, 215, 0.40f, ToC2D(txt), C2D_AlignCenter, st.toastText.c_str());
    }
}

void DrawBottomScreen(const AuraController& controller, GpuIconCache* iconCache, C2D_TextBuf buf, C2D_Font font) {
    const auto& st = controller.State();
    bool light = controller.IsLightTheme();
    const aura::Rgb8 bg0 = st.theme.BackgroundTop();
    const aura::Rgb8 bg1 = st.theme.BackgroundBottom();
    const aura::Rgb8 txt = st.theme.TextPrimary();
    const aura::Rgb8 sub = st.theme.TextSecondary();
    const aura::Rgb8 accInk = controller.EffectiveAccentInk();
    const aura::Rgb8 onAcc = aura::ContrastOnAccentFill(accInk);
    const u32 cardBg = light ? C2D_Color32(255, 255, 255, 224) : C2D_Color32(36, 27, 56, 215);
    const u32 cardBorder = light ? C2D_Color32(120, 72, 102, 56) : C2D_Color32(255, 255, 255, 42);
    const u32 pillBg = light ? C2D_Color32(110, 62, 92, 28) : C2D_Color32(255, 255, 255, 28);

    C2D_DrawRectangle(0, 0, 0.5f, 320, 240, ToC2D(bg0), ToC2D(bg0), ToC2D(bg1), ToC2D(bg1));
    const TitleEntry* sel = controller.SelectedTitle();

    const aura::Locale loc = controller.CurrentLocale();
    auto drawTopLeftAvatarBadge = [&]() {
        const auto& prof = controller.ActiveProfile();
        DrawRoundedRect(8, 4, 76, 20, 10, cardBg);
        DrawRoundedOutline(8, 4, 76, 20, 10, 1.1f, ToC2D(prof.accentColor, 195));
        C2D_DrawCircleSolid(18, 14, 0.5f, 6.0f, ToC2D(prof.accentColor, 255));
        std::string shortName = prof.displayName;
        if (shortName.size() > 7) {
            shortName.resize(6);
            shortName.push_back('.');
        }
        DrawTextC2D(buf, font, 27, 7, 0.32f, ToC2D(txt), C2D_AlignLeft, shortName.c_str());
    };
    auto drawBottomDock = [&]() {
        const char* cta = (sel && sel->giftWrapped) ? "Unwrap Gift" : aura::Tr(loc, aura::UiStr::Launch);
        DrawRoundedRect(12, 206, 134, 26, 13, ToC2D(accInk));
        DrawTextC2D(buf, font, 79, 211, 0.42f, ToC2D(onAcc), C2D_AlignCenter, cta);

        bool hasSearch = !st.searchQuery.empty();
        DrawRoundedRect(152, 206, 46, 26, 13, hasSearch ? ToC2D(accInk, 55) : cardBg);
        DrawRoundedOutline(152, 206, 46, 26, 13, 1.0f, cardBorder);
        DrawTextC2D(buf, font, 175, 211, 0.35f, hasSearch ? ToC2D(accInk) : ToC2D(txt), C2D_AlignCenter, hasSearch ? "Clr" : "Find");

        bool hasShelf = (st.activeShelfIndex >= 0);
        DrawRoundedRect(204, 206, 48, 26, 13, hasShelf ? ToC2D(accInk, 55) : cardBg);
        DrawRoundedOutline(204, 206, 48, 26, 13, 1.0f, cardBorder);
        DrawTextC2D(buf, font, 228, 211, 0.35f, hasShelf ? ToC2D(accInk) : ToC2D(txt), C2D_AlignCenter, "Shelf");

        DrawRoundedRect(258, 206, 50, 26, 13, cardBg);
        DrawRoundedOutline(258, 206, 50, 26, 13, st.settings.highContrast ? 1.8f : 1.0f, cardBorder);
        DrawTextC2D(buf, font, 283, 211, 0.35f, ToC2D(txt), C2D_AlignCenter, aura::Tr(loc, aura::UiStr::Options));
    };

    if (st.view == AppView::HomeGrid) {
        drawTopLeftAvatarBadge();
        // Filter chips (All, 3DS, DS, Fav, Ply, Log)
        const char* fLabels[6] = {"All", "3DS", "DS", "Fav", "Ply", "Log"};
        for (int i = 0; i < 6; ++i) {
            bool active = (static_cast<int>(st.filter) == i);
            float fx = 88.0f + i * 23.0f;
            DrawRoundedRect(fx, 4, 21, 20, 9, active ? ToC2D(accInk, 60) : pillBg);
            DrawTextC2D(buf, font, fx + 10.5f, 8, 0.28f, active ? ToC2D(accInk) : ToC2D(sub), C2D_AlignCenter, fLabels[i]);
        }
        // Right borderless shortcuts: Install | Tools | Studio
        DrawRoundedRect(229, 4, 26, 20, 9, pillBg);
        DrawTextC2D(buf, font, 242, 8, 0.31f, ToC2D(txt), C2D_AlignCenter, "CIA");
        DrawRoundedRect(258, 4, 26, 20, 9, pillBg);
        DrawTextC2D(buf, font, 271, 8, 0.31f, ToC2D(txt), C2D_AlignCenter, "Hub");
        DrawRoundedRect(287, 4, 26, 20, 9, pillBg);
        DrawTextC2D(buf, font, 300, 8, 0.31f, ToC2D(txt), C2D_AlignCenter, "UI");

        // 4x3 borderless icon grid
        float scrollY = st.scroller.Offset();
        for (size_t fi = 0; fi < st.filteredIndices.size(); ++fi) {
            size_t col = fi % 4;
            size_t row = fi / 4;
            float ix = 22.0f + col * 72.0f;
            float iy = 36.0f + static_cast<float>(row) * 56.0f - scrollY;
            if (iy < 26.0f || iy > 198.0f) continue;

            const auto& item = st.library[st.filteredIndices[fi]];
            bool focused = (fi == st.selectedFilteredIdx);
            if (focused) {
                iy -= 2.0f;
                DrawRadialGlow(ix + 23.0f, iy + 23.0f, 30.0f, accInk, 95);
                DrawRoundedRect(ix - 3, iy - 3, 52, 52, 13, ToC2D(accInk));
            }
            if (item.giftWrapped) {
                DrawRoundedRect(ix, iy, 46, 46, 11, C2D_Color32(60, 32, 56, 255));
                C2D_DrawRectSolid(ix + 19, iy, 0.5f, 8, 46, C2D_Color32(255, 111, 168, 255));
                C2D_DrawRectSolid(ix, iy + 19, 0.5f, 46, 8, C2D_Color32(255, 111, 168, 255));
            } else {
                DrawIconTileContent(item, ix, iy, 46, iconCache, buf, font, st.floatTimeSec);
            }
            if (item.favorite) {
                C2D_DrawCircleSolid(ix + 39, iy + 39, 0.5f, 6.5f, ToC2D(bg1, 245));
                DrawHeartGlyph(ix + 39, iy + 39, 4.2f, ToC2D(accInk));
            }
            if (item.ribbon != aura::BacklogRibbon::None) {
                u32 ribCol = (item.ribbon == aura::BacklogRibbon::Playing)
                    ? C2D_Color32(110, 227, 174, 245)
                    : (item.ribbon == aura::BacklogRibbon::Completed100
                           ? C2D_Color32(255, 204, 88, 245)
                           : (item.ribbon == aura::BacklogRibbon::Beaten
                                  ? C2D_Color32(108, 184, 255, 245)
                                  : C2D_Color32(255, 142, 184, 245)));
                DrawRoundedRect(ix + 2, iy + 2, 16, 10, 4, ribCol);
                const char* tag = (item.ribbon == aura::BacklogRibbon::Completed100)
                    ? "100"
                    : (item.ribbon == aura::BacklogRibbon::Playing ? "PLY"
                       : (item.ribbon == aura::BacklogRibbon::Beaten ? "WIN" : "LOG"));
                DrawTextC2D(buf, font, ix + 10, iy + 2, 0.25f, C2D_Color32(20, 16, 28, 255), C2D_AlignCenter, tag);
            }
        }
        drawBottomDock();
    } else if (st.view == AppView::CoverFlow) {
        drawTopLeftAvatarBadge();
        DrawRoundedRect(90, 4, 222, 20, 10, pillBg);
        DrawTextC2D(buf, font, 201, 7, 0.33f, ToC2D(sub), C2D_AlignCenter, "D-Pad / Touch · SELECT Layout");
        DrawRoundedRect(20, 74, 280, 96, 14, cardBg);
        DrawRoundedOutline(20, 74, 280, 96, 14, 1.0f, cardBorder);
        if (sel) {
            DrawTextC2D(buf, font, 160, 88, 0.48f, ToC2D(txt), C2D_AlignCenter, sel->name.c_str());
        }
        DrawRoundedRect(36, 124, 96, 28, 14, pillBg);
        DrawTextC2D(buf, font, 84, 130, 0.44f, ToC2D(txt), C2D_AlignCenter, "< Prev");
        DrawRoundedRect(188, 124, 96, 28, 14, pillBg);
        DrawTextC2D(buf, font, 236, 130, 0.44f, ToC2D(txt), C2D_AlignCenter, "Next >");
        drawBottomDock();
    } else if (st.view == AppView::BannerList) {
        drawTopLeftAvatarBadge();
        DrawRoundedRect(90, 4, 222, 20, 10, pillBg);
        DrawTextC2D(buf, font, 201, 7, 0.33f, ToC2D(sub), C2D_AlignCenter, "Tap badge to switch profile");
        size_t start = (st.selectedFilteredIdx / 4) * 4;
        for (size_t r = 0; r < 4 && (start + r) < st.filteredIndices.size(); ++r) {
            size_t fi = start + r;
            const auto& item = st.library[st.filteredIndices[fi]];
            bool focused = (fi == st.selectedFilteredIdx);
            float ry = 30.0f + r * 43.0f;
            DrawRoundedRect(12, ry, 296, 39, 11, focused ? ToC2D(accInk, 48) : cardBg);
            if (focused) DrawRoundedOutline(12, ry, 296, 39, 11, 1.5f, ToC2D(accInk));
            DrawIconTileContent(item, 18, ry + 3.5f, 32, iconCache, buf, font, st.floatTimeSec);
            DrawTextC2D(buf, font, 58, ry + 4, 0.42f, ToC2D(txt), C2D_AlignLeft, item.name.c_str());
            DrawTextC2D(buf, font, 58, ry + 21, 0.34f, ToC2D(sub), C2D_AlignLeft, item.publisher.c_str());
            DrawTextC2D(buf, font, 296, ry + 12, 0.34f, ToC2D(accInk), C2D_AlignRight, PlatformLabel(item.platform));
        }
        drawBottomDock();
    } else if (st.view == AppView::GameDrawer && sel) {
        DrawRoundedRect(38, 10, 272, 220, 14, cardBg);
        DrawRoundedOutline(38, 10, 272, 220, 14, 1.0f, cardBorder);
        DrawTextC2D(buf, font, 52, 20, 0.44f, ToC2D(txt), C2D_AlignLeft, sel->name.c_str());
        if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::Eligible) {
            std::string ownerShort = st.selectedCtrSaveInfo.ownerDisplay;
            if (ownerShort.size() > 8) {
                ownerShort.resize(7);
                ownerShort.push_back('.');
            }
            std::string badge = "Save: " + ownerShort;
            DrawRoundedRect(188, 18, 92, 16, 8, ToC2D(accInk, 48));
            DrawRoundedOutline(188, 18, 92, 16, 8, 1.0f, ToC2D(accInk, 190));
            DrawTextC2D(buf, font, 234, 20, 0.28f, ToC2D(accInk), C2D_AlignCenter, badge.c_str());
        } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::DuplicateUnsupported) {
            DrawRoundedRect(172, 18, 110, 16, 8, pillBg);
            DrawRoundedOutline(172, 18, 110, 16, 8, 1.0f, cardBorder);
            DrawTextC2D(buf, font, 227, 20, 0.26f, ToC2D(sub), C2D_AlignCenter, "3DS Swap Unsupported");
        } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::UninitializedSave) {
            DrawRoundedRect(180, 18, 102, 16, 8, pillBg);
            DrawRoundedOutline(180, 18, 102, 16, 8, 1.0f, cardBorder);
            DrawTextC2D(buf, font, 231, 20, 0.26f, ToC2D(sub), C2D_AlignCenter, "Save Uninitialized");
        } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::AccessOrStorageError) {
            DrawRoundedRect(180, 18, 102, 16, 8, C2D_Color32(215, 72, 96, 55));
            DrawRoundedOutline(180, 18, 102, 16, 8, 1.0f, C2D_Color32(235, 72, 96, 220));
            DrawTextC2D(buf, font, 231, 20, 0.26f, C2D_Color32(255, 130, 145, 255), C2D_AlignCenter, "Save Access Error");
        } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::RecoveryPending) {
            DrawRoundedRect(180, 18, 102, 16, 8, C2D_Color32(245, 168, 48, 55));
            DrawRoundedOutline(180, 18, 102, 16, 8, 1.0f, C2D_Color32(245, 168, 48, 220));
            DrawTextC2D(buf, font, 231, 20, 0.26f, C2D_Color32(245, 188, 88, 255), C2D_AlignCenter, "Recovery Pending");
        } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::CartOrSharedSave ||
                   AuraController::IsSharedSaveTitle(*sel)) {
            const char* lbl = (sel->platform == PlatformKind::Slot1Cart || sel->mediaType == 2 || sel->mediaType == 0)
                ? "Cart / Shared Save"
                : "Shared Save";
            DrawRoundedRect(184, 18, 96, 16, 8, pillBg);
            DrawRoundedOutline(184, 18, 96, 16, 8, 1.0f, cardBorder);
            DrawTextC2D(buf, font, 232, 20, 0.26f, ToC2D(sub), C2D_AlignCenter, lbl);
        }
        DrawTextC2D(buf, font, 296, 20, 0.40f, ToC2D(sub), C2D_AlignRight, "B");

        if (!st.drawerDetailsOpen) {
            DrawRoundedRect(50, 44, 248, 24, 11, ToC2D(accInk));
            DrawTextC2D(buf, font, 174, 49, 0.40f, ToC2D(onAcc), C2D_AlignCenter, "Launch Title (A)");

            const char* rows[5] = {
                sel->favorite ? "Favorite: Pinned (X)" : "Favorite: Off (X)",
                nullptr,
                nullptr,
                (sel->platform == PlatformKind::NdsSd)
                    ? (sel->lumaPatchOrWide ? "nds-bootstrap Wide: On" : "nds-bootstrap Wide: Off")
                    : (sel->lumaPatchOrWide ? "Luma Game Patch: On" : "Luma Game Patch: Off"),
                "(i) Saves, IDs & Uninstall >",
            };
            char ribLine[48];
            std::snprintf(ribLine, sizeof(ribLine), "Ribbon: %s (Tap to cycle)", aura::BacklogRibbonLabel(sel->ribbon));
            rows[1] = ribLine;
            std::string shelfRow = "Shelf: " + controller.SelectedShelfLabel();
            rows[2] = shelfRow.c_str();

            for (int r = 0; r < 5; ++r) {
                float ry = 74.0f + r * 28.0f;
                if (r == 2) {
                    DrawRoundedRect(50, ry, 184, 24, 9, pillBg);
                    DrawTextC2D(buf, font, 60, ry + 5, 0.36f, ToC2D(txt), C2D_AlignLeft, rows[r]);
                    DrawRoundedRect(240, ry, 58, 24, 9, ToC2D(accInk, 48));
                    DrawTextC2D(buf, font, 269, ry + 5, 0.34f, ToC2D(accInk), C2D_AlignCenter, "+New");
                } else {
                    DrawRoundedRect(50, ry, 248, 24, 9, pillBg);
                    DrawTextC2D(buf, font, 60, ry + 5, 0.36f, (r == 4 ? ToC2D(accInk) : ToC2D(txt)), C2D_AlignLeft, rows[r]);
                }
            }
        } else {
            bool canTransferDsSave = (sel->platform == PlatformKind::NdsSd && st.profilesManifest.profiles.size() >= 2);
            if (canTransferDsSave) {
                DrawTextC2D(buf, font, 52, 44, 0.38f, ToC2D(accInk), C2D_AlignLeft, "< Back to Options");
                std::string tidHex = aura::FormatTitleIdHex(sel->titleId);
                DrawTextC2D(buf, font, 52, 64, 0.33f, ToC2D(sub), C2D_AlignLeft, ("Title ID: " + tidHex).c_str());
                DrawTextC2D(buf, font, 52, 80, 0.33f, ToC2D(sub), C2D_AlignLeft, ("Code: " + sel->productCode + " · " + FormatSaveSlotLabel(sel->saveSlot)).c_str());
                DrawTextC2D(buf, font, 52, 96, 0.33f, ToC2D(sub), C2D_AlignLeft, ("Size: " + AuraController::FormatBytesHuman(sel->sizeBytes)).c_str());

                DrawRoundedRect(52, 116, 114, 22, 9, ToC2D(accInk));
                DrawTextC2D(buf, font, 109, 120, 0.33f, ToC2D(onAcc), C2D_AlignCenter, "Backup Save");
                DrawRoundedRect(178, 116, 114, 22, 9, pillBg);
                DrawTextC2D(buf, font, 235, 120, 0.33f, ToC2D(txt), C2D_AlignCenter, "Restore Save...");

                DrawRoundedRect(52, 142, 240, 22, 9, ToC2D(accInk, 48));
                DrawTextC2D(buf, font, 172, 146, 0.34f, ToC2D(accInk), C2D_AlignCenter, "Copy Save -> Next Profile");
                DrawRoundedRect(52, 168, 240, 22, 9, pillBg);
                DrawTextC2D(buf, font, 172, 172, 0.34f, ToC2D(txt), C2D_AlignCenter, "Move Save -> Next Profile");

                u32 delCol = C2D_Color32(215, 72, 96, 215);
                DrawRoundedRect(52, 194, 240, 22, 9, delCol);
                DrawTextC2D(buf, font, 172, 198, 0.33f, C2D_Color32(255, 255, 255, 255), C2D_AlignCenter,
                    "Uninstall Title");
            } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::Eligible) {
                DrawTextC2D(buf, font, 52, 44, 0.38f, ToC2D(accInk), C2D_AlignLeft, "< Back to Options");
                std::string tidHex = aura::FormatTitleIdHex(sel->titleId);
                DrawTextC2D(buf, font, 52, 64, 0.33f, ToC2D(sub), C2D_AlignLeft, ("Title ID: " + tidHex).c_str());
                DrawTextC2D(buf, font, 52, 80, 0.33f, ToC2D(sub), C2D_AlignLeft, ("Code: " + sel->productCode + " · " + FormatSaveSlotLabel(sel->saveSlot)).c_str());
                std::string sizeOwner = "Size: " + AuraController::FormatBytesHuman(sel->sizeBytes) +
                    " · Save: " + st.selectedCtrSaveInfo.ownerDisplay;
                DrawTextC2D(buf, font, 52, 96, 0.33f, ToC2D(accInk), C2D_AlignLeft, sizeOwner.c_str());

                DrawRoundedRect(52, 116, 114, 22, 9, ToC2D(accInk));
                DrawTextC2D(buf, font, 109, 120, 0.33f, ToC2D(onAcc), C2D_AlignCenter, "Backup Save");
                DrawRoundedRect(178, 116, 114, 22, 9, pillBg);
                DrawTextC2D(buf, font, 235, 120, 0.33f, ToC2D(txt), C2D_AlignCenter, "Restore Save...");

                const auto& actProf = controller.ActiveProfile();
                std::string swapLbl = (st.selectedCtrSaveInfo.ownerUid == actProf.uid8)
                    ? ("Swap 3DS Save (" + actProf.displayName + ")")
                    : ("Swap 3DS Save -> " + actProf.displayName);
                DrawRoundedRect(52, 144, 240, 24, 9, ToC2D(accInk, 54));
                DrawRoundedOutline(52, 144, 240, 24, 9, 1.0f, ToC2D(accInk, 210));
                DrawTextC2D(buf, font, 172, 149, 0.34f, ToC2D(accInk), C2D_AlignCenter, swapLbl.c_str());

                u32 delCol = C2D_Color32(215, 72, 96, 215);
                DrawRoundedRect(52, 176, 240, 24, 9, delCol);
                DrawTextC2D(buf, font, 172, 181, 0.34f, C2D_Color32(255, 255, 255, 255), C2D_AlignCenter,
                    "Uninstall Title");
            } else {
                DrawTextC2D(buf, font, 52, 48, 0.40f, ToC2D(accInk), C2D_AlignLeft, "< Back to Options");
                std::string tidHex = aura::FormatTitleIdHex(sel->titleId);
                DrawTextC2D(buf, font, 52, 74, 0.34f, ToC2D(sub), C2D_AlignLeft, ("Title ID: " + tidHex).c_str());
                DrawTextC2D(buf, font, 52, 92, 0.34f, ToC2D(sub), C2D_AlignLeft, ("Code: " + sel->productCode + " · " + FormatSaveSlotLabel(sel->saveSlot)).c_str());
                DrawTextC2D(buf, font, 52, 110, 0.34f, ToC2D(sub), C2D_AlignLeft, ("Size: " + AuraController::FormatBytesHuman(sel->sizeBytes)).c_str());
                if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::CartOrSharedSave) {
                    DrawTextC2D(buf, font, 52, 126, 0.31f, ToC2D(sub), C2D_AlignLeft, "Cart / Shared Save (3DS swap N/A)");
                } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::DuplicateUnsupported) {
                    DrawTextC2D(buf, font, 52, 126, 0.31f, ToC2D(sub), C2D_AlignLeft, "3DS Swap Unsupported (duplicateData=off)");
                } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::UninitializedSave) {
                    DrawTextC2D(buf, font, 52, 126, 0.31f, ToC2D(sub), C2D_AlignLeft, "Save uninitialized (launch title once first)");
                } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::AccessOrStorageError) {
                    DrawTextC2D(buf, font, 52, 126, 0.31f, C2D_Color32(255, 130, 145, 255), C2D_AlignLeft, "Save archive access error (swap blocked)");
                } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::RecoveryPending) {
                    DrawTextC2D(buf, font, 52, 126, 0.31f, C2D_Color32(245, 188, 88, 255), C2D_AlignLeft, "Save recovery pending — resolve first");
                }
                DrawRoundedRect(52, 144, 114, 24, 10, ToC2D(accInk));
                DrawTextC2D(buf, font, 109, 149, 0.35f, ToC2D(onAcc), C2D_AlignCenter, "Backup Save");
                DrawRoundedRect(178, 144, 114, 24, 10, pillBg);
                DrawTextC2D(buf, font, 235, 149, 0.35f, ToC2D(txt), C2D_AlignCenter, "Restore Save...");
                u32 delCol = C2D_Color32(215, 72, 96, 215);
                DrawRoundedRect(52, 176, 240, 24, 10, delCol);
                DrawTextC2D(buf, font, 172, 181, 0.35f, C2D_Color32(255, 255, 255, 255), C2D_AlignCenter,
                    "Uninstall Title");
            }
        }
    } else if (st.view == AppView::AuraInstaller) {
        const char* tabs[3] = {"SD .cia", "QR & URL", "Mac Push"};
        for (int i = 0; i < 3; ++i) {
            bool on = static_cast<int>(st.installerTab) == i;
            DrawRoundedRect(12.0f + i * 80.0f, 8, 74, 22, 11, on ? ToC2D(accInk) : pillBg);
            DrawTextC2D(buf, font, 49.0f + i * 80.0f, 12, 0.38f, on ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, tabs[i]);
        }
        DrawRoundedRect(262, 8, 46, 22, 11, pillBg);
        DrawTextC2D(buf, font, 285, 12, 0.38f, ToC2D(txt), C2D_AlignCenter, "Done");

        if (st.installerTab == InstallerTab::SdCia) {
            if (!st.pendingRecoveryTitles.empty()) {
                DrawRoundedRect(12, 36, 296, 22, 9, C2D_Color32(245, 168, 48, 220));
                std::string recMsg = "Interrupted import (" + std::to_string(st.pendingRecoveryTitles.size()) + ") — Tap to clear";
                DrawTextC2D(buf, font, 160, 40, 0.35f, C2D_Color32(28, 18, 8, 255), C2D_AlignCenter, recMsg.c_str());
            }
            float yStart = st.pendingRecoveryTitles.empty() ? 42.0f : 64.0f;
            if (st.ciaFiles.empty()) {
                DrawRoundedRect(16, yStart, 288, 140, 12, cardBg);
                DrawTextC2D(buf, font, 160, yStart + 60, 0.42f, ToC2D(sub), C2D_AlignCenter, "No .cia files in sdmc:/cias/");
            } else {
                for (size_t i = 0; i < std::min<size_t>(3, st.ciaFiles.size()); ++i) {
                    const auto& cf = st.ciaFiles[i];
                    float ry = yStart + i * 52.0f;
                    if (ry + 46.0f > 236.0f) break;
                    DrawRoundedRect(12, ry, 296, 46, 11, cardBg);
                    DrawRoundedOutline(12, ry, 296, 46, 11, 1.0f, cardBorder);
                    DrawTextC2D(buf, font, 22, ry + 6, 0.42f, ToC2D(txt), C2D_AlignLeft, cf.displayName.c_str());
                    DrawTextC2D(buf, font, 22, ry + 25, 0.36f, ToC2D(sub), C2D_AlignLeft, AuraController::FormatBytesHuman(cf.sizeBytes).c_str());
                    DrawRoundedRect(184, ry + 10, 56, 24, 12, ToC2D(accInk));
                    DrawTextC2D(buf, font, 212, ry + 14, 0.36f, ToC2D(onAcc), C2D_AlignCenter, "Install");
                    DrawRoundedRect(246, ry + 10, 54, 24, 12, pillBg);
                    DrawTextC2D(buf, font, 273, ry + 14, 0.36f, ToC2D(txt), C2D_AlignCenter, "+Del");
                }
            }
        } else if (st.installerTab == InstallerTab::QrUrl) {
            DrawRoundedRect(16, 46, 288, 140, 14, cardBg);
            DrawTextC2D(buf, font, 160, 68, 0.44f, ToC2D(txt), C2D_AlignCenter, "Pinned HTTPS QR Installer");
            DrawTextC2D(buf, font, 160, 96, 0.36f, ToC2D(sub), C2D_AlignCenter,
                st.qrCameraActive ? "Scanning live with outer 3DS camera..." : "Requires HTTPS + SHA-256 + RomFS CA");
            DrawRoundedRect(56, 134, 208, 30, 15, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 141, 0.42f, ToC2D(onAcc), C2D_AlignCenter,
                st.qrCameraActive ? "Stop QR Camera" : "Start QR Camera");
        } else {
            if (!st.receiveSheetOpen) {
                DrawRoundedRect(16, 46, 288, 150, 14, cardBg);
                DrawTextC2D(buf, font, 160, 68, 0.44f, ToC2D(txt), C2D_AlignCenter, "Push v2 Receiver (Off)");
                DrawTextC2D(buf, font, 160, 98, 0.36f, ToC2D(sub), C2D_AlignCenter, "Socket stays closed until you open Receive");
                DrawRoundedRect(50, 138, 220, 32, 16, ToC2D(accInk));
                DrawTextC2D(buf, font, 160, 146, 0.42f, ToC2D(onAcc), C2D_AlignCenter, "Open Receive Sheet");
            } else {
                DrawRoundedRect(16, 44, 288, 168, 14, cardBg);
                DrawRoundedOutline(16, 44, 288, 168, 14, 1.0f, cardBorder);
                DrawTextC2D(buf, font, 160, 56, 0.44f, ToC2D(txt), C2D_AlignCenter, "Receive Sheet Active (v2)");
                std::string addr = st.localIp + ":" + std::to_string(st.macPushPort) + " (UDP Discovery ON)";
                DrawTextC2D(buf, font, 160, 82, 0.36f, ToC2D(sub), C2D_AlignCenter, addr.c_str());
                std::string codeSpaced = st.pairingCode.size() == 6
                    ? (st.pairingCode.substr(0, 3) + " " + st.pairingCode.substr(3, 3))
                    : st.pairingCode;
                DrawRoundedRect(64, 106, 192, 36, 12, ToC2D(accInk, 45));
                DrawTextC2D(buf, font, 160, 114, 0.58f, ToC2D(accInk), C2D_AlignCenter, codeSpaced.c_str());
                DrawRoundedRect(64, 158, 192, 32, 16, pillBg);
                DrawTextC2D(buf, font, 160, 166, 0.40f, ToC2D(txt), C2D_AlignCenter, "Close Receiver");
            }
        }
    } else if (st.view == AppView::LibraryManager) {
        const char* tabs[4] = {"Titles", "Saves", "Tickets", "Space"};
        for (int i = 0; i < 4; ++i) {
            bool on = static_cast<int>(st.libraryTab) == i;
            DrawRoundedRect(10.0f + i * 58.0f, 8, 54, 22, 11, on ? ToC2D(accInk) : pillBg);
            DrawTextC2D(buf, font, 37.0f + i * 58.0f, 12, 0.36f, on ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, tabs[i]);
        }
        DrawRoundedRect(250, 8, 58, 22, 11, st.showTechIds ? ToC2D(accInk, 55) : pillBg);
        DrawTextC2D(buf, font, 279, 12, 0.36f, st.showTechIds ? ToC2D(accInk) : ToC2D(txt), C2D_AlignCenter, "(i) IDs");

        if (st.libraryTab == LibraryTab::Tickets) {
            DrawRoundedRect(12, 42, 296, 152, 12, cardBg);
            DrawTextC2D(buf, font, 24, 54, 0.42f, ToC2D(txt), C2D_AlignLeft, "Read-Only Orphan Ticket Audit");
            std::string l1 = st.lastOrphanReport.amError
                ? st.lastOrphanReport.errorMessage
                : ("Total tickets: " + std::to_string(st.lastOrphanReport.totalTickets) +
                   " · Orphans: " + std::to_string(st.lastOrphanReport.orphanUserTickets));
            DrawTextC2D(buf, font, 24, 82, 0.36f, ToC2D(accInk), C2D_AlignLeft, l1.c_str());
            DrawTextC2D(buf, font, 24, 110, 0.35f, ToC2D(sub), C2D_AlignLeft, "Safe read-only mode (no tickets deleted)");
        } else {
            for (size_t i = 0; i < std::min<size_t>(3, st.library.size()); ++i) {
                const auto& r = st.library[i];
                float ry = 42.0f + i * 50.0f;
                DrawRoundedRect(12, ry, 296, 44, 11, cardBg);
                DrawTextC2D(buf, font, 22, ry + 6, 0.42f, ToC2D(txt), C2D_AlignLeft, r.name.c_str());
                std::string subL = st.showTechIds
                    ? (aura::FormatTitleIdHex(r.titleId) + " · " + r.productCode)
                    : (std::string(PlatformLabel(r.platform)) + " · " + AuraController::FormatBytesHuman(r.sizeBytes));
                DrawTextC2D(buf, font, 22, ry + 24, 0.36f, ToC2D(sub), C2D_AlignLeft, subL.c_str());
            }
        }
        DrawRoundedRect(12, 206, 296, 24, 12, pillBg);
        DrawTextC2D(buf, font, 160, 210, 0.38f, ToC2D(txt), C2D_AlignCenter, "Inspect Orphan Tickets (Read-Only)");
    } else if (st.view == AppView::GiftUnwrap) {
        bool unwrapped = (st.giftSeq.Beat() == aura::GiftBeat::Done);
        DrawRoundedRect(50, 92, 220, 44, 22, ToC2D(accInk));
        DrawTextC2D(buf, font, 160, 105, 0.50f, ToC2D(onAcc), C2D_AlignCenter, unwrapped ? "Wrap Again" : "Tap to Unwrap Gift");
        DrawRoundedRect(80, 196, 160, 26, 13, pillBg);
        DrawTextC2D(buf, font, 160, 202, 0.40f, ToC2D(txt), C2D_AlignCenter, "Return to Home (B)");
    } else if (st.view == AppView::ToolsHub) {
        DrawTextC2D(buf, font, 16, 12, 0.46f, ToC2D(txt), C2D_AlignLeft, "Utilities");
        DrawRoundedRect(114, 10, 66, 20, 10, pillBg);
        DrawTextC2D(buf, font, 147, 13, 0.34f, ToC2D(txt), C2D_AlignCenter, "Memories");
        DrawRoundedRect(184, 10, 64, 20, 10, ToC2D(accInk, 48));
        DrawTextC2D(buf, font, 216, 13, 0.34f, ToC2D(accInk), C2D_AlignCenter, aura::Tr(loc, aura::UiStr::System));
        DrawRoundedRect(254, 10, 54, 20, 10, pillBg);
        DrawTextC2D(buf, font, 281, 13, 0.35f, ToC2D(sub), C2D_AlignCenter, "Close");

        struct HubTile { const char* title; aura::Rgb8 col; };
        static constexpr HubTile kTiles[6] = {
            {"Installer",    aura::Rgb8(255, 142, 184)},
            {"Library Data", aura::Rgb8(108, 184, 255)},
            {"Activity Log", aura::Rgb8(110, 227, 174)},
            {"Game Notes",   aura::Rgb8(255, 197, 107)},
            {"Surprise Me",  aura::Rgb8(184, 146, 255)},
            {"Display UI",   aura::Rgb8(255, 158, 138)},
        };
        for (int i = 0; i < 6; ++i) {
            int col = i % 3;
            int row = i / 3;
            float cx = 62.0f + col * 98.0f;
            float cy = 74.0f + row * 72.0f;
            C2D_DrawCircleSolid(cx, cy, 0.5f, 18.0f, ToC2D(kTiles[i].col, 64));
            C2D_DrawCircleSolid(cx, cy, 0.5f, 10.0f, ToC2D(kTiles[i].col, 240));
            DrawTextC2D(buf, font, cx, cy + 22, 0.38f, ToC2D(txt), C2D_AlignCenter, kTiles[i].title);
        }
    } else if (st.view == AppView::ActivityLog) {
        DrawTextC2D(buf, font, 16, 10, 0.46f, ToC2D(txt), C2D_AlignLeft, "Top Ranked Titles");
        DrawRoundedRect(256, 8, 52, 20, 10, pillBg);
        DrawTextC2D(buf, font, 282, 11, 0.36f, ToC2D(sub), C2D_AlignCenter, "Back");

        auto ranked = controller.GetRankedTitles();
        for (size_t r = 0; r < 4 && r < ranked.size(); ++r) {
            const auto& item = st.library[ranked[r]];
            float ry = 36.0f + r * 43.0f;
            DrawRoundedRect(12, ry, 296, 38, 10, cardBg);
            DrawIconTileContent(item, 18, ry + 5, 28, iconCache, buf, font, st.floatTimeSec);
            DrawTextC2D(buf, font, 52, ry + 5, 0.40f, ToC2D(txt), C2D_AlignLeft, item.name.c_str());
            DrawTextC2D(buf, font, 52, ry + 21, 0.34f, ToC2D(sub), C2D_AlignLeft,
                (AuraController::FormatPlayHours(item.playMinutes) + " · " + std::to_string(item.playCount) + "x").c_str());
        }
        DrawRoundedRect(12, 210, 296, 22, 11, pillBg);
        DrawTextC2D(buf, font, 160, 213, 0.36f, ToC2D(sub), C2D_AlignCenter, "Press B to Return");
    } else if (st.view == AppView::GameNotes) {
        // Page pills 1..8 + Undo + Clr + Done
        for (int p = 0; p < 8; ++p) {
            bool on = (st.activeNotePage == p);
            float px = 8.0f + p * 24.0f;
            DrawRoundedRect(px, 6, 21, 20, 10, on ? ToC2D(accInk) : pillBg);
            char pNum[4];
            std::snprintf(pNum, sizeof(pNum), "%d", p + 1);
            DrawTextC2D(buf, font, px + 10.5f, 9, 0.36f, on ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, pNum);
        }
        DrawRoundedRect(204, 6, 34, 20, 10, pillBg);
        DrawTextC2D(buf, font, 221, 9, 0.34f, ToC2D(txt), C2D_AlignCenter, "Und");
        DrawRoundedRect(242, 6, 32, 20, 10, pillBg);
        DrawTextC2D(buf, font, 258, 9, 0.34f, ToC2D(txt), C2D_AlignCenter, "Clr");
        DrawRoundedRect(278, 6, 34, 20, 10, pillBg);
        DrawTextC2D(buf, font, 295, 9, 0.34f, ToC2D(accInk), C2D_AlignCenter, "OK");

        // Dot-grid stylus canvas y=34..202
        DrawRoundedRect(10, 32, 300, 172, 12, cardBg);
        DrawRoundedOutline(10, 32, 300, 172, 12, 1.0f, cardBorder);
        for (int dy = 44; dy < 198; dy += 12) {
            for (int dx = 22; dx < 302; dx += 12) {
                C2D_DrawCircleSolid(static_cast<float>(dx), static_cast<float>(dy), 0.5f, 1.0f, pillBg);
            }
        }
        static constexpr u32 kPenCols[5] = {
            C2D_Color32(255, 142, 184, 255), C2D_Color32(108, 184, 255, 255),
            C2D_Color32(110, 227, 174, 255), C2D_Color32(255, 197, 107, 255), C2D_Color32(248, 242, 252, 255)
        };
        const auto& strokes = st.notePages[st.activeNotePage % 8];
        for (const auto& s : strokes) {
            u32 col = kPenCols[s.colorIdx % 5];
            for (size_t i = 1; i < s.pts.size(); ++i) {
                C2D_DrawLine(
                    static_cast<float>(s.pts[i - 1].first), static_cast<float>(s.pts[i - 1].second), col,
                    static_cast<float>(s.pts[i].first), static_cast<float>(s.pts[i].second), col, 2.4f, 0.5f);
            }
        }
        // Bottom 5 circular color swatches
        for (int c = 0; c < 5; ++c) {
            float sx = 72.0f + c * 44.0f;
            if (st.activePenColor == c) {
                C2D_DrawCircleSolid(sx, 221.0f, 0.5f, 12.0f, ToC2D(accInk));
            }
            C2D_DrawCircleSolid(sx, 221.0f, 0.5f, 9.0f, kPenCols[c]);
        }
    } else if (st.view == AppView::DisplayStudio) {
        DrawRoundedRect(10, 8, 74, 22, 11, st.studioTab == StudioTab::Themes ? ToC2D(accInk) : pillBg);
        DrawTextC2D(buf, font, 47, 12, 0.35f, st.studioTab == StudioTab::Themes ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, "Themes");
        DrawRoundedRect(88, 8, 86, 22, 11, st.studioTab == StudioTab::BackdropFx ? ToC2D(accInk) : pillBg);
        DrawTextC2D(buf, font, 131, 12, 0.35f, st.studioTab == StudioTab::BackdropFx ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, "Backdrop FX");
        DrawRoundedRect(178, 8, 72, 22, 11, st.studioTab == StudioTab::Motion3D ? ToC2D(accInk) : pillBg);
        DrawTextC2D(buf, font, 214, 12, 0.35f, st.studioTab == StudioTab::Motion3D ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, "3D & UI");
        DrawRoundedRect(256, 8, 54, 22, 11, pillBg);
        DrawTextC2D(buf, font, 283, 12, 0.35f, ToC2D(txt), C2D_AlignCenter, "Done");

        if (st.studioTab == StudioTab::Themes) {
            const auto& themes = aura::CanonicalThemes();
            size_t startIdx = st.studioThemePage * 4;
            for (size_t row = 0; row < 4 && (startIdx + row) < themes.size(); ++row) {
                const auto& th = themes[startIdx + row];
                bool active = (th.id == st.theme.id);
                float ry = 36.0f + row * 43.0f;
                DrawRoundedRect(12, ry, 296, 38, 10, active ? ToC2D(accInk, 48) : cardBg);
                if (active) DrawRoundedOutline(12, ry, 296, 38, 10, 1.5f, ToC2D(accInk));
                DrawRoundedRect(20, ry + 7, 28, 24, 6, ToC2D(th.BackgroundTop(), 255));
                C2D_DrawCircleSolid(38, ry + 19, 0.5f, 5.5f, ToC2D(th.primaryColor, 255));
                DrawTextC2D(buf, font, 56, ry + 10, 0.42f, ToC2D(txt), C2D_AlignLeft, th.name.c_str());
            }
            DrawRoundedRect(12, 210, 96, 22, 11, pillBg);
            DrawTextC2D(buf, font, 60, 213, 0.36f, ToC2D(txt), C2D_AlignCenter, "< Prev");
            char pInfo[16];
            std::snprintf(pInfo, sizeof(pInfo), "Page %zu/3", st.studioThemePage + 1);
            DrawTextC2D(buf, font, 160, 213, 0.36f, ToC2D(sub), C2D_AlignCenter, pInfo);
            DrawRoundedRect(212, 210, 96, 22, 11, pillBg);
            DrawTextC2D(buf, font, 260, 213, 0.36f, ToC2D(txt), C2D_AlignCenter, "Next >");
        } else if (st.studioTab == StudioTab::BackdropFx) {
            const auto* resolvedFx = controller.ActiveBackdropEffect();
            size_t totalFx = st.backdropEffects.size();
            size_t totalPages = std::max<size_t>(1, (totalFx + 3) / 4);
            size_t startIdx = st.studioFxPage * 4;
            for (size_t row = 0; row < 4 && (startIdx + row) < totalFx; ++row) {
                const auto& fx = st.backdropEffects[startIdx + row];
                bool selected = (fx.spec.id == st.settings.backdropFxId);
                bool activeNow = (resolvedFx && resolvedFx->spec.id == fx.spec.id);
                float ry = 36.0f + row * 43.0f;
                DrawRoundedRect(12, ry, 296, 38, 10, (selected || activeNow) ? ToC2D(accInk, 48) : cardBg);
                if (selected) DrawRoundedOutline(12, ry, 296, 38, 10, 1.5f, ToC2D(accInk));
                C2D_DrawCircleSolid(28, ry + 19, 0.5f, 6.0f, ToC2D(selected ? accInk : st.theme.primaryColor, 225));
                DrawTextC2D(buf, font, 42, ry + 5, 0.39f, ToC2D(txt), C2D_AlignLeft, fx.spec.name.c_str());
                std::string meta = std::string(fx.isBuiltIn ? "Built-in" : "SD Drop-in") +
                    " · " + std::to_string(fx.spec.layers.size()) + "L" +
                    (st.settings.reducedMotion && fx.spec.id != "calm" && selected ? " (Paused)" : "");
                DrawTextC2D(buf, font, 42, ry + 21, 0.30f, ToC2D(sub), C2D_AlignLeft, meta.c_str());
            }
            DrawRoundedRect(12, 210, 96, 22, 11, pillBg);
            DrawTextC2D(buf, font, 60, 213, 0.36f, ToC2D(txt), C2D_AlignCenter, "< Prev");
            char pInfo[24];
            std::snprintf(pInfo, sizeof(pInfo), "FX %zu/%zu", st.studioFxPage + 1, totalPages);
            DrawTextC2D(buf, font, 160, 213, 0.36f, ToC2D(sub), C2D_AlignCenter, pInfo);
            DrawRoundedRect(212, 210, 96, 22, 11, pillBg);
            DrawTextC2D(buf, font, 260, 213, 0.36f, ToC2D(txt), C2D_AlignCenter, "Next >");
        } else {
            DrawRoundedRect(16, 38, 288, 26, 9, cardBg);
            DrawTextC2D(buf, font, 26, 44, 0.36f, ToC2D(txt), C2D_AlignLeft,
                light ? "Mode: Light (Tap to toggle)" : "Mode: Dark (Tap to toggle)");

            DrawRoundedRect(16, 68, 288, 26, 9, st.settings.autoDayNight ? ToC2D(accInk, 48) : cardBg);
            DrawTextC2D(buf, font, 26, 74, 0.36f, ToC2D(txt), C2D_AlignLeft,
                st.settings.autoDayNight ? "Auto Day/Night (RTC 07-19): ON" : "Auto Day/Night (RTC 07-19): OFF");

            DrawRoundedRect(16, 98, 140, 26, 9, pillBg);
            DrawTextC2D(buf, font, 86, 104, 0.33f, ToC2D(txt), C2D_AlignCenter, ("Day: " + st.settings.dayThemeId).c_str());
            DrawRoundedRect(164, 98, 140, 26, 9, pillBg);
            DrawTextC2D(buf, font, 234, 104, 0.33f, ToC2D(txt), C2D_AlignCenter, ("Night: " + st.settings.nightThemeId).c_str());

            DrawRoundedRect(16, 128, 288, 26, 9, cardBg);
            char dStr[48];
            std::snprintf(dStr, sizeof(dStr), "3D Depth Scale: %u%% (Tap to step)", static_cast<unsigned>(st.settings.depth3dPercent));
            DrawTextC2D(buf, font, 26, 134, 0.36f, ToC2D(txt), C2D_AlignLeft, dStr);

            DrawRoundedRect(16, 158, 140, 26, 9, st.settings.highContrast ? ToC2D(accInk, 48) : cardBg);
            DrawTextC2D(buf, font, 86, 164, 0.33f, ToC2D(txt), C2D_AlignCenter,
                st.settings.highContrast ? "Contrast: High" : "Contrast: Std");
            DrawRoundedRect(164, 158, 140, 26, 9, st.settings.reducedMotion ? ToC2D(accInk, 48) : cardBg);
            DrawTextC2D(buf, font, 234, 164, 0.33f, ToC2D(txt), C2D_AlignCenter,
                st.settings.reducedMotion ? "Motion: Reduced" : "Motion: Full");

            DrawRoundedRect(16, 188, 140, 26, 9, st.settings.audioMuted ? cardBg : ToC2D(accInk, 48));
            DrawTextC2D(buf, font, 86, 194, 0.33f, ToC2D(txt), C2D_AlignCenter,
                st.settings.audioMuted ? "Audio: Muted" : "Audio: Chimes ON");
            DrawRoundedRect(164, 188, 140, 26, 9, cardBg);
            DrawTextC2D(buf, font, 234, 194, 0.33f, ToC2D(accInk), C2D_AlignCenter,
                (std::string("Lang: ") + aura::LocaleDisplayName(loc)).c_str());
        }
    } else if (st.view == AppView::Memories) {
        DrawTextC2D(buf, font, 16, 10, 0.44f, ToC2D(txt), C2D_AlignLeft, "Memories (Rosalina)");
        DrawRoundedRect(254, 8, 54, 20, 10, pillBg);
        DrawTextC2D(buf, font, 281, 11, 0.35f, ToC2D(sub), C2D_AlignCenter, aura::Tr(loc, aura::UiStr::Back));

        DrawRoundedRect(60, 34, 200, 150, 12, cardBg);
        DrawRoundedOutline(60, 34, 200, 150, 12, 1.0f, cardBorder);
        C2D_Image botImg{};
        if (!st.memories.empty() && !st.memoryBotRgb565.empty() && iconCache &&
            iconCache->GetOrUploadRgb565_128(0xAE020000ULL ^ st.memoryIndex, st.memoryBotRgb565.data(), 128, 96, botImg)) {
            C2D_ImageTint tint{};
            C2D_PlainImageTint(&tint, C2D_Color32(255, 255, 255, 255), 0.0f);
            C2D_DrawImageAt(botImg, 66.0f, 40.0f, 0.5f, &tint, 188.0f / 128.0f, 138.0f / 96.0f);
        } else {
            DrawTextC2D(buf, font, 160, 102, 0.38f, ToC2D(sub), C2D_AlignCenter,
                st.memories.empty() ? "No screenshots found" : "Missing *_bot.bmp");
        }
        DrawRoundedRect(16, 196, 88, 28, 12, pillBg);
        DrawTextC2D(buf, font, 60, 203, 0.38f, ToC2D(txt), C2D_AlignCenter, "< Prev");
        DrawRoundedRect(116, 196, 88, 28, 12, pillBg);
        DrawTextC2D(buf, font, 160, 203, 0.38f, ToC2D(txt), C2D_AlignCenter, "Next >");
        DrawRoundedRect(216, 196, 88, 28, 12, ToC2D(accInk));
        DrawTextC2D(buf, font, 260, 203, 0.38f, ToC2D(onAcc), C2D_AlignCenter, "Done");
    } else if (st.view == AppView::SystemSheet) {
        DrawTextC2D(buf, font, 16, 10, 0.46f, ToC2D(txt), C2D_AlignLeft, "System & Diagnostics");
        DrawRoundedRect(256, 8, 52, 20, 10, pillBg);
        DrawTextC2D(buf, font, 282, 11, 0.36f, ToC2D(sub), C2D_AlignCenter, aura::Tr(loc, aura::UiStr::Back));

        DrawRoundedRect(12, 36, 296, 134, 12, cardBg);
        DrawTextC2D(buf, font, 22, 42, 0.36f, ToC2D(accInk), C2D_AlignLeft, "Recent /_aura/logs/aura.log");
        auto logs = AuraLogRecentLines();
        if (logs.empty()) {
            DrawTextC2D(buf, font, 22, 66, 0.34f, ToC2D(sub), C2D_AlignLeft, "No runtime log entries yet.");
        } else {
            size_t start = logs.size() > 5 ? (logs.size() - 5) : 0;
            for (size_t i = start; i < logs.size(); ++i) {
                float ly = 64.0f + static_cast<float>(i - start) * 20.0f;
                DrawTextC2D(buf, font, 22, ly, 0.31f, ToC2D(txt), C2D_AlignLeft, logs[i].c_str());
            }
        }
        DrawRoundedRect(12, 178, 104, 24, 12, ToC2D(accInk));
        DrawTextC2D(buf, font, 64, 182, 0.33f, ToC2D(onAcc), C2D_AlignCenter, "Rebuild Index");
        DrawRoundedRect(122, 178, 120, 24, 12, st.settings.kioskMode ? C2D_Color32(235, 168, 52, 225) : pillBg);
        DrawTextC2D(buf, font, 182, 183, 0.31f, st.settings.kioskMode ? C2D_Color32(28, 18, 8, 255) : ToC2D(txt), C2D_AlignCenter,
            st.settings.kioskMode ? "Unlock Guest" : "Guest Lock (Local)");
        DrawRoundedRect(248, 178, 60, 24, 12, pillBg);
        DrawTextC2D(buf, font, 278, 182, 0.33f, ToC2D(txt), C2D_AlignCenter, aura::Tr(loc, aura::UiStr::Done));
        DrawTextC2D(buf, font, 160, 210, 0.30f,
            st.settings.kioskMode ? C2D_Color32(235, 168, 52, 255) : ToC2D(sub), C2D_AlignCenter,
            "Guest Lock is convenience-only; unlockable locally here");
    } else if (st.view == AppView::ProfilePicker) {
        DrawTextC2D(buf, font, 14, 7, 0.44f, ToC2D(txt), C2D_AlignLeft, "Who's playing?");
        DrawRoundedRect(256, 5, 54, 20, 10, pillBg);
        DrawTextC2D(buf, font, 283, 8, 0.34f, ToC2D(sub), C2D_AlignCenter, aura::Tr(loc, aura::UiStr::Back));

        const auto& profs = st.profilesManifest.profiles;
        for (size_t i = 0; i < std::min<size_t>(profs.size(), 8); ++i) {
            const auto& p = profs[i];
            size_t col = i % 2;
            size_t row = i / 2;
            float px = 10.0f + static_cast<float>(col) * 152.0f;
            float py = 32.0f + static_cast<float>(row) * 40.0f;
            bool selected = (i == st.profilePickerCursor);
            bool active = (p.uid8 == st.profilesManifest.activeUid);

            DrawRoundedRect(px, py, 148, 36, 10, selected ? ToC2D(p.accentColor, 48) : cardBg);
            DrawRoundedOutline(px, py, 148, 36, 10, selected ? 1.8f : 1.0f,
                selected ? ToC2D(p.accentColor, 240) : cardBorder);

            C2D_DrawCircleSolid(px + 18, py + 18, 0.5f, 10.5f, ToC2D(p.accentColor, 255));
            char initCh[2] = { p.displayName.empty() ? 'P' : p.displayName[0], '\0' };
            DrawTextC2D(buf, font, px + 18, py + 11, 0.38f,
                ToC2D(aura::ContrastOnAccentFill(p.accentColor)), C2D_AlignCenter, initCh);

            std::string pName = p.displayName;
            if (pName.size() > 11) {
                pName.resize(10);
                pName.push_back('.');
            }
            DrawTextC2D(buf, font, px + 34, py + 5, 0.35f, ToC2D(txt), C2D_AlignLeft, pName.c_str());

            std::string meta = p.isOwner ? "Owner" : "Player";
            if (active) meta += " · Active";
            if (!p.pinCombo.empty()) meta += " · PIN";
            DrawTextC2D(buf, font, px + 34, py + 20, 0.27f, active ? ToC2D(accInk) : ToC2D(sub), C2D_AlignLeft, meta.c_str());
        }

        DrawTextC2D(buf, font, 160, 190, 0.27f, ToC2D(sub), C2D_AlignCenter,
            "Kid-Lock PIN (convenience only — clearable locally)");

        // Bottom actions: Create Profile | Set/Clr PIN | Boot Picker toggle
        bool canCreate = (profs.size() < 8);
        DrawRoundedRect(10, 202, 122, 28, 12, canCreate ? ToC2D(accInk) : pillBg);
        DrawTextC2D(buf, font, 71, 209, 0.35f, canCreate ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, "Create Profile");

        bool hasPin = !profs.empty() &&
            !profs[std::min(st.profilePickerCursor, profs.size() - 1)].pinCombo.empty();
        DrawRoundedRect(138, 202, 78, 28, 12, pillBg);
        DrawTextC2D(buf, font, 177, 209, 0.34f, ToC2D(txt), C2D_AlignCenter, hasPin ? "Clear PIN" : "Set PIN");

        DrawRoundedRect(222, 202, 88, 28, 12, st.profilesManifest.showBootPicker ? ToC2D(accInk, 48) : pillBg);
        DrawTextC2D(buf, font, 266, 209, 0.33f,
            st.profilesManifest.showBootPicker ? ToC2D(accInk) : ToC2D(sub),
            C2D_AlignCenter,
            st.profilesManifest.showBootPicker ? "Boot: ON" : "Boot: OFF");

        if (st.pinPromptOpen) {
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 170));
            DrawRoundedRect(22, 26, 276, 186, 14, cardBg);
            DrawRoundedOutline(22, 26, 276, 186, 14, 1.6f, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 34, 0.44f, ToC2D(txt), C2D_AlignCenter,
                st.pinSetupMode ? "Set Kid-Lock PIN" : "Enter Kid-Lock PIN");
            DrawTextC2D(buf, font, 160, 56, 0.29f, ToC2D(accInk), C2D_AlignCenter,
                "Kid-Lock PIN (convenience only — clearable locally)");

            for (size_t k = 0; k < 4; ++k) {
                float bx = 86.0f + static_cast<float>(k) * 38.0f;
                bool filled = k < st.pinEntryBuffer.size();
                DrawRoundedRect(bx, 78, 32, 32, 8, filled ? ToC2D(accInk, 60) : pillBg);
                DrawRoundedOutline(bx, 78, 32, 32, 8, 1.2f, filled ? ToC2D(accInk) : cardBorder);
                const char* slotStr = filled ? "*" : "_";
                DrawTextC2D(buf, font, bx + 16, 84, 0.46f, ToC2D(txt), C2D_AlignCenter, slotStr);
            }

            DrawTextC2D(buf, font, 160, 114, 0.30f, ToC2D(sub), C2D_AlignCenter, "Press D-Pad / ABXY (4 buttons)");
            const char* pinKeys[8] = {"U", "D", "L", "R", "A", "B", "X", "Y"};
            for (int k = 0; k < 8; ++k) {
                float kx = 34.0f + static_cast<float>(k) * 32.0f;
                DrawRoundedRect(kx, 134, 28, 26, 7, pillBg);
                DrawTextC2D(buf, font, kx + 14, 140, 0.36f, ToC2D(txt), C2D_AlignCenter, pinKeys[k]);
            }

            DrawRoundedRect(38, 170, 112, 28, 11, pillBg);
            DrawTextC2D(buf, font, 94, 177, 0.36f, ToC2D(txt), C2D_AlignCenter, "Clear");
            DrawRoundedRect(170, 170, 112, 28, 11, pillBg);
            DrawTextC2D(buf, font, 226, 177, 0.36f, ToC2D(sub), C2D_AlignCenter, "Cancel");
        }
    } else if (st.view == AppView::QuarantinePicker) {
        DrawTextC2D(buf, font, 14, 7, 0.42f, ToC2D(txt), C2D_AlignLeft, "Assign Save Owner");
        DrawRoundedRect(242, 5, 68, 20, 10, pillBg);
        DrawTextC2D(buf, font, 276, 8, 0.32f, ToC2D(sub), C2D_AlignCenter, "Defer (B)");

        const auto& profs = st.profilesManifest.profiles;
        for (size_t i = 0; i < std::min<size_t>(profs.size(), 8); ++i) {
            const auto& p = profs[i];
            size_t col = i % 2;
            size_t row = i / 2;
            float px = 10.0f + static_cast<float>(col) * 152.0f;
            float py = 32.0f + static_cast<float>(row) * 40.0f;
            bool selected = (i == st.quarantineProfileCursor);

            DrawRoundedRect(px, py, 148, 36, 10, selected ? ToC2D(p.accentColor, 48) : cardBg);
            DrawRoundedOutline(px, py, 148, 36, 10, selected ? 1.8f : 1.0f,
                selected ? ToC2D(p.accentColor, 240) : cardBorder);

            C2D_DrawCircleSolid(px + 18, py + 18, 0.5f, 10.5f, ToC2D(p.accentColor, 255));
            char initCh[2] = { p.displayName.empty() ? 'P' : p.displayName[0], '\0' };
            DrawTextC2D(buf, font, px + 18, py + 11, 0.38f,
                ToC2D(aura::ContrastOnAccentFill(p.accentColor)), C2D_AlignCenter, initCh);

            std::string pName = p.displayName;
            if (pName.size() > 11) {
                pName.resize(10);
                pName.push_back('.');
            }
            DrawTextC2D(buf, font, px + 34, py + 5, 0.35f, ToC2D(txt), C2D_AlignLeft, pName.c_str());
            DrawTextC2D(buf, font, px + 34, py + 20, 0.27f,
                selected ? ToC2D(accInk) : ToC2D(sub), C2D_AlignLeft,
                p.isOwner ? "Owner · Tap to assign" : "Player · Tap to assign");
        }

        DrawRoundedRect(14, 202, 292, 28, 12, ToC2D(accInk));
        DrawTextC2D(buf, font, 160, 209, 0.36f, ToC2D(onAcc), C2D_AlignCenter, "Assign Quarantine to Selected (A)");
    }

    // Modal confirmation overlays (single TopActiveModal priority source of truth, `P3-03`)
    switch (st.TopActiveModal()) {
        case ActiveModalKind::CiaConfirm: {
            const auto& c = *st.pendingCiaConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 185));
            DrawRoundedRect(10, 12, 300, 216, 14, cardBg);
            u32 outlineCol = c.titleIdMismatch ? C2D_Color32(235, 72, 96, 245) : ToC2D(accInk);
            DrawRoundedOutline(10, 12, 300, 216, 14, 1.6f, outlineCol);
            DrawTextC2D(buf, font, 160, 20, 0.42f,
                c.titleIdMismatch ? C2D_Color32(255, 120, 140, 255) : ToC2D(txt),
                C2D_AlignCenter,
                c.titleIdMismatch ? "TID Mismatch — Confirm Install" : "Confirm CIA Install");
            std::string fname = c.filename.size() > 42 ? (c.filename.substr(0, 39) + "...") : c.filename;
            DrawTextC2D(buf, font, 22, 42, 0.34f, ToC2D(txt), C2D_AlignLeft, fname.c_str());
            std::string actualLine = "Actual TID: " + aura::FormatTitleIdHex(c.actualTitleId) +
                " v" + std::to_string(static_cast<unsigned>(c.titleVersion));
            DrawTextC2D(buf, font, 22, 58, 0.31f, ToC2D(accInk), C2D_AlignLeft, actualLine.c_str());
            std::string sizeSrc = AuraController::FormatBytesHuman(c.fileSize) + " · " + c.sourceLabel;
            if (sizeSrc.size() > 44) sizeSrc.resize(44);
            DrawTextC2D(buf, font, 22, 74, 0.30f, ToC2D(sub), C2D_AlignLeft, sizeSrc.c_str());

            float nextY = 90.0f;
            if (c.titleIdMismatch) {
                std::string decLine = "Declared TID: " + aura::FormatTitleIdHex(c.declaredTitleId) + " (DIFFERS!)";
                DrawTextC2D(buf, font, 22, nextY, 0.30f, C2D_Color32(255, 130, 145, 255), C2D_AlignLeft, decLine.c_str());
                nextY += 16.0f;
            }
            if (!c.effectiveOrigin.empty()) {
                const std::string fullOrigin = "Origin: " + c.effectiveOrigin;
                std::string o1 = fullOrigin.substr(0, std::min<size_t>(44, fullOrigin.size()));
                DrawTextC2D(buf, font, 22, nextY, 0.29f, ToC2D(sub), C2D_AlignLeft, o1.c_str());
                nextY += 14.0f;
                if (fullOrigin.size() > 44) {
                    std::string o2 = fullOrigin.substr(44, std::min<size_t>(44, fullOrigin.size() - 44));
                    DrawTextC2D(buf, font, 22, nextY, 0.29f, ToC2D(sub), C2D_AlignLeft, o2.c_str());
                    nextY += 14.0f;
                }
            }
            std::string shaLine = c.sha256Hex.size() >= 16
                ? ("SHA256: " + c.sha256Hex.substr(0, 12) + "..." + c.sha256Hex.substr(c.sha256Hex.size() - 8))
                : "SHA256: verified";
            DrawTextC2D(buf, font, 22, std::min(nextY, 136.0f), 0.29f, ToC2D(sub), C2D_AlignLeft, shaLine.c_str());

            DrawRoundedRect(22, 152, 276, 22, 9, pillBg);
            DrawTextC2D(buf, font, 160, 156, 0.32f, ToC2D(txt), C2D_AlignCenter,
                c.deleteAfterInstall ? "Delete .cia after install: YES (X/Tap)" : "Keep .cia after install: YES (X/Tap)");

            DrawRoundedRect(22, 182, 130, 32, 12,
                c.titleIdMismatch ? C2D_Color32(225, 64, 88, 245) : ToC2D(accInk));
            DrawTextC2D(buf, font, 87, 190, 0.38f,
                c.titleIdMismatch ? C2D_Color32(255, 255, 255, 255) : ToC2D(onAcc),
                C2D_AlignCenter, "Install (A)");
            DrawRoundedRect(168, 182, 130, 32, 12, pillBg);
            DrawTextC2D(buf, font, 233, 190, 0.38f, ToC2D(txt), C2D_AlignCenter, "Decline (B)");
            break;
        }
        case ActiveModalKind::RestoreConfirm: {
            const auto& rp = *st.pendingRestoreConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 180));
            DrawRoundedRect(14, 18, 292, 204, 14, cardBg);
            DrawRoundedOutline(14, 18, 292, 204, 14, 1.5f, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 28, 0.43f, ToC2D(txt), C2D_AlignCenter,
                rp.manifestVerified ? "Confirm Save Restore" : "Confirm Unverified Import");
            std::string l1 = rp.titleName + " (" + std::to_string(rp.fileCount) + " file(s) · " +
                AuraController::FormatBytesHuman(rp.totalBytes) + ")";
            if (l1.size() > 44) l1.resize(44);
            DrawTextC2D(buf, font, 26, 54, 0.34f, ToC2D(txt), C2D_AlignLeft, l1.c_str());
            std::string srcProf = rp.sourceProfileUid.empty() ? "unknown" : rp.sourceProfileUid;
            std::string l2 = "Profile: " + srcProf + " · Slot: " + FormatSaveSlotLabel(rp.sourceSaveSlot);
            if (l2.size() > 44) l2.resize(44);
            DrawTextC2D(buf, font, 26, 76, 0.32f, ToC2D(accInk), C2D_AlignLeft, l2.c_str());
            if (!rp.sourceRomPath.empty()) {
                std::string l3 = "ROM: " + rp.sourceRomPath;
                if (l3.size() > 44) l3 = "ROM: ..." + l3.substr(l3.size() - 36);
                DrawTextC2D(buf, font, 26, 98, 0.30f, ToC2D(sub), C2D_AlignLeft, l3.c_str());
            } else {
                const size_t slash = rp.sourceDir.find_last_of('/');
                const std::string snapName = (slash == std::string::npos) ? rp.sourceDir : rp.sourceDir.substr(slash + 1);
                std::string l3 = "Snapshot: " + snapName;
                if (l3.size() > 44) l3.resize(44);
                DrawTextC2D(buf, font, 26, 98, 0.30f, ToC2D(sub), C2D_AlignLeft, l3.c_str());
            }
            DrawTextC2D(buf, font, 26, 122, 0.31f, ToC2D(sub), C2D_AlignLeft,
                rp.manifestVerified ? "Auto-backups current save first" : "External save (missing .meta.json)");
            DrawRoundedRect(28, 174, 124, 32, 12, ToC2D(accInk));
            DrawTextC2D(buf, font, 90, 182, 0.38f, ToC2D(onAcc), C2D_AlignCenter, "Restore (A)");
            DrawRoundedRect(168, 174, 124, 32, 12, pillBg);
            DrawTextC2D(buf, font, 230, 182, 0.38f, ToC2D(txt), C2D_AlignCenter, "Cancel (B)");
            break;
        }
        case ActiveModalKind::UninstallConfirm: {
            const auto& u = *st.pendingUninstallConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 175));
            DrawRoundedRect(20, 32, 280, 184, 14, cardBg);
            DrawRoundedOutline(20, 32, 280, 184, 14, 1.5f, C2D_Color32(235, 64, 88, 245));
            DrawTextC2D(buf, font, 160, 44, 0.44f, C2D_Color32(255, 120, 140, 255), C2D_AlignCenter, "Confirm Uninstall Title");
            DrawTextC2D(buf, font, 32, 74, 0.38f, ToC2D(txt), C2D_AlignLeft, u.name.c_str());
            std::string idLine = std::string(PlatformLabel(u.platform)) + " · " +
                (!u.ndsPath.empty() ? u.ndsPath : aura::FormatTitleIdHex(u.titleId));
            if (idLine.size() > 40) idLine.resize(40);
            DrawTextC2D(buf, font, 32, 98, 0.32f, ToC2D(sub), C2D_AlignLeft, idLine.c_str());
            DrawTextC2D(buf, font, 32, 124, 0.33f, ToC2D(sub), C2D_AlignLeft, "Removes installed title from system.");
            DrawRoundedRect(34, 174, 120, 30, 12, C2D_Color32(225, 52, 76, 245));
            DrawTextC2D(buf, font, 94, 182, 0.38f, C2D_Color32(255, 255, 255, 255), C2D_AlignCenter, "Uninstall (A)");
            DrawRoundedRect(166, 174, 120, 30, 12, pillBg);
            DrawTextC2D(buf, font, 226, 182, 0.38f, ToC2D(txt), C2D_AlignCenter, "Cancel (B)");
            break;
        }
        case ActiveModalKind::SharedLaunchConsent: {
            const auto& c = *st.pendingSharedLaunchConsent;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 175));
            DrawRoundedRect(16, 26, 288, 192, 14, cardBg);
            DrawRoundedOutline(16, 26, 288, 192, 14, 1.5f, C2D_Color32(245, 168, 48, 240));
            DrawTextC2D(buf, font, 160, 36, 0.44f, C2D_Color32(245, 188, 88, 255), C2D_AlignCenter, "Shared Save Notice");
            DrawTextC2D(buf, font, 28, 62, 0.38f, ToC2D(txt), C2D_AlignLeft, c.target.name.c_str());
            std::string ownerLine = "Save owner: " + c.ownerDisplay + " · Playing: " + controller.ActiveProfile().displayName;
            if (ownerLine.size() > 44) ownerLine.resize(44);
            DrawTextC2D(buf, font, 28, 84, 0.32f, ToC2D(accInk), C2D_AlignLeft, ownerLine.c_str());

            std::string r1 = c.reason;
            std::string r2;
            if (r1.size() > 42) {
                size_t cut = r1.rfind(' ', 42);
                if (cut == std::string::npos || cut < 18) cut = 42;
                r2 = r1.substr(cut);
                while (!r2.empty() && r2.front() == ' ') r2.erase(r2.begin());
                r1.resize(cut);
                if (r2.size() > 42) r2.resize(42);
            }
            DrawTextC2D(buf, font, 28, 110, 0.31f, ToC2D(sub), C2D_AlignLeft, r1.c_str());
            if (!r2.empty()) {
                DrawTextC2D(buf, font, 28, 128, 0.31f, ToC2D(sub), C2D_AlignLeft, r2.c_str());
            }
            DrawRoundedRect(30, 178, 124, 30, 12, ToC2D(accInk));
            DrawTextC2D(buf, font, 92, 186, 0.38f, ToC2D(onAcc), C2D_AlignCenter, "Launch (A)");
            DrawRoundedRect(166, 178, 124, 30, 12, pillBg);
            DrawTextC2D(buf, font, 228, 186, 0.38f, ToC2D(txt), C2D_AlignCenter, "Cancel (B)");
            break;
        }
        case ActiveModalKind::FreshSaveConfirm: {
            const auto& fc = *st.pendingFreshSaveConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 180));
            DrawRoundedRect(16, 28, 288, 188, 14, cardBg);
            DrawRoundedOutline(16, 28, 288, 188, 14, 1.5f, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 38, 0.43f, ToC2D(txt), C2D_AlignCenter, "Create Fresh Save?");
            DrawTextC2D(buf, font, 28, 66, 0.37f, ToC2D(txt), C2D_AlignLeft, fc.target.name.c_str());
            std::string pLine = "Profile: " + fc.profileDisplay;
            DrawTextC2D(buf, font, 28, 88, 0.33f, ToC2D(accInk), C2D_AlignLeft, pLine.c_str());
            DrawTextC2D(buf, font, 28, 114, 0.31f, ToC2D(sub), C2D_AlignLeft, "No 3DS save snapshot exists for this profile.");
            DrawTextC2D(buf, font, 28, 132, 0.31f, ToC2D(sub), C2D_AlignLeft, "Start with a fresh empty save (other saves kept)?");
            DrawRoundedRect(28, 174, 124, 30, 12, ToC2D(accInk));
            DrawTextC2D(buf, font, 90, 182, 0.37f, ToC2D(onAcc), C2D_AlignCenter, "Create (A)");
            DrawRoundedRect(168, 174, 124, 30, 12, pillBg);
            DrawTextC2D(buf, font, 230, 182, 0.37f, ToC2D(txt), C2D_AlignCenter, "Cancel (B)");
            break;
        }
        case ActiveModalKind::ExternalImportConfirm: {
            const auto& ec = *st.pendingExternalImportConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 180));
            DrawRoundedRect(16, 28, 288, 188, 14, cardBg);
            DrawRoundedOutline(16, 28, 288, 188, 14, 1.5f, C2D_Color32(245, 168, 48, 240));
            DrawTextC2D(buf, font, 160, 38, 0.43f, C2D_Color32(245, 188, 88, 255), C2D_AlignCenter, "Unverified External Save");
            DrawTextC2D(buf, font, 28, 66, 0.37f, ToC2D(txt), C2D_AlignLeft, ec.target.name.c_str());
            std::string dirLine = ec.sourceDir.size() > 42 ? ("..." + ec.sourceDir.substr(ec.sourceDir.size() - 39)) : ec.sourceDir;
            DrawTextC2D(buf, font, 28, 90, 0.30f, ToC2D(sub), C2D_AlignLeft, dirLine.c_str());
            DrawTextC2D(buf, font, 28, 116, 0.31f, ToC2D(sub), C2D_AlignLeft, "Missing Aura .meta.json manifest.");
            DrawTextC2D(buf, font, 28, 134, 0.31f, ToC2D(sub), C2D_AlignLeft, "Inspect anyway as an external import?");
            DrawRoundedRect(28, 174, 124, 30, 12, C2D_Color32(245, 168, 48, 240));
            DrawTextC2D(buf, font, 90, 182, 0.37f, C2D_Color32(24, 18, 10, 255), C2D_AlignCenter, "Import (A)");
            DrawRoundedRect(168, 174, 124, 30, 12, pillBg);
            DrawTextC2D(buf, font, 230, 182, 0.37f, ToC2D(txt), C2D_AlignCenter, "Cancel (B)");
            break;
        }
        case ActiveModalKind::CartSpotlight: {
            const auto& cart = *st.cartSpotlight;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 175));
            DrawRoundedRect(18, 26, 284, 188, 16, cardBg);
            DrawRoundedOutline(18, 26, 284, 188, 16, 1.6f, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 36, 0.42f, ToC2D(accInk), C2D_AlignCenter, "Slot-1 Cartridge Detected");
            DrawTextC2D(buf, font, 160, 62, 0.46f, ToC2D(txt), C2D_AlignCenter, cart.name.c_str());
            DrawTextC2D(buf, font, 160, 84, 0.35f, ToC2D(sub), C2D_AlignCenter, (cart.publisher + " · " + cart.productCode).c_str());
            DrawRoundedRect(34, 112, 252, 28, 12, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 119, 0.40f, ToC2D(onAcc), C2D_AlignCenter, "Launch Cartridge (A)");
            DrawRoundedRect(34, 146, 252, 26, 12, pillBg);
            DrawTextC2D(buf, font, 160, 152, 0.37f, ToC2D(txt), C2D_AlignCenter, "Back Up Cart Save (Y)");
            DrawRoundedRect(34, 178, 252, 24, 11, pillBg);
            DrawTextC2D(buf, font, 160, 183, 0.35f, ToC2D(sub), C2D_AlignCenter, "Dismiss (B)");
            break;
        }
        case ActiveModalKind::PushConfirm: {
            const auto& p = *st.pendingPushConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 175));
            DrawRoundedRect(14, 42, 292, 186, 14, cardBg);
            DrawRoundedOutline(14, 42, 292, 186, 14, 1.5f, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 50, 0.44f, ToC2D(txt), C2D_AlignCenter,
                p.replacesExisting ? "Replace Existing FX?" : "Tap-to-Accept Push v2");
            DrawTextC2D(buf, font, 26, 76, 0.38f, ToC2D(txt), C2D_AlignLeft, p.filename.c_str());
            std::string meta = (p.titleId != 0 ? ("TID " + aura::FormatTitleIdHex(p.titleId) + " · ") : "") +
                               AuraController::FormatBytesHuman(p.payloadSize) +
                               (p.replacesExisting ? " · Replaces live" : "");
            DrawTextC2D(buf, font, 26, 98, 0.35f, ToC2D(sub), C2D_AlignLeft, meta.c_str());
            DrawRoundedRect(26, 126, 268, 28, 10, pillBg);
            DrawTextC2D(buf, font, 160, 132, 0.36f, ToC2D(txt), C2D_AlignCenter,
                st.receiverDeleteCiaAfterInstall ? "Delete .cia after install: ON (Tap)" : "Delete .cia after install: OFF (Tap)");
            DrawRoundedRect(26, 174, 126, 32, 14, ToC2D(accInk));
            DrawTextC2D(buf, font, 89, 182, 0.42f, ToC2D(onAcc), C2D_AlignCenter, "Accept (A)");
            DrawRoundedRect(168, 174, 126, 32, 14, C2D_Color32(205, 68, 92, 220));
            DrawTextC2D(buf, font, 231, 182, 0.42f, C2D_Color32(255, 255, 255, 255), C2D_AlignCenter, "Decline (B)");
            break;
        }
        case ActiveModalKind::QrConfirm: {
            const auto& qr = *st.pendingQrConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 175));
            DrawRoundedRect(14, 42, 292, 182, 14, cardBg);
            DrawRoundedOutline(14, 42, 292, 182, 14, 1.4f, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 52, 0.44f, ToC2D(txt), C2D_AlignCenter, "Confirm HTTPS Download");
            DrawTextC2D(buf, font, 26, 80, 0.36f, ToC2D(sub), C2D_AlignLeft, ("Host: " + qr.displayHost).c_str());
            DrawTextC2D(buf, font, 26, 100, 0.36f, ToC2D(sub), C2D_AlignLeft, ("File: " + qr.filename).c_str());
            std::string shaShort = qr.expectedSha256Hex.size() >= 16
                ? ("SHA256: " + qr.expectedSha256Hex.substr(0, 10) + "..." + qr.expectedSha256Hex.substr(qr.expectedSha256Hex.size() - 8))
                : "SHA256: pinned";
            DrawTextC2D(buf, font, 26, 120, 0.34f, ToC2D(accInk), C2D_AlignLeft, shaShort.c_str());
            DrawRoundedRect(26, 174, 126, 30, 14, ToC2D(accInk));
            DrawTextC2D(buf, font, 89, 181, 0.40f, ToC2D(onAcc), C2D_AlignCenter, "Confirm (A)");
            DrawRoundedRect(168, 174, 126, 30, 14, pillBg);
            DrawTextC2D(buf, font, 231, 181, 0.40f, ToC2D(txt), C2D_AlignCenter, "Cancel (B)");
            break;
        }
        case ActiveModalKind::None:
            break;
    }
}
#endif

}  // namespace

AuraRenderer::~AuraRenderer() {
    Shutdown();
}

bool AuraRenderer::Init() {
#ifdef __3DS__
    if (_topLeft) return true;
    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) {
        AuraLog(LogLevel::Error, "Renderer init failed: C3D_Init");
        return false;
    }
    if (!C2D_Init(C2D_DEFAULT_MAX_OBJECTS)) {
        AuraLog(LogLevel::Error, "Renderer init failed: C2D_Init");
        C3D_Fini();
        return false;
    }
    C2D_Prepare();

    _topLeft = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    _topRight = C2D_CreateScreenTarget(GFX_TOP, GFX_RIGHT);
    _botTarget = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    _textBuf = C2D_TextBufNew(1024);

    u8 region = CFG_REGION_USA;
    if (R_SUCCEEDED(CFGU_SecureInfoGetRegion(&region))) {
        _sysFont = C2D_FontLoadSystem(static_cast<CFG_Region>(region));
    }
    if (!_sysFont) {
        _sysFont = C2D_FontLoadSystem(CFG_REGION_USA);
    }
    if (!_sysFont) {
        AuraLog(LogLevel::Warn, "C2D_FontLoadSystem returned null — falling back to default system font");
    }

    if (!_topLeft || !_topRight || !_botTarget || !_textBuf) {
        AuraLog(LogLevel::Error, "Renderer init failed: screen target or textBuf allocation");
        if (_sysFont) {
            C2D_FontFree(static_cast<C2D_Font>(_sysFont));
            _sysFont = nullptr;
        }
        if (_textBuf) {
            C2D_TextBufDelete(static_cast<C2D_TextBuf>(_textBuf));
            _textBuf = nullptr;
        }
        _topLeft = nullptr;
        _topRight = nullptr;
        _botTarget = nullptr;
        C2D_Fini();
        C3D_Fini();
        return false;
    }
    return true;
#else
    return true;
#endif
}

void AuraRenderer::InvalidateCoverMisses() {
#ifdef __3DS__
    _iconCache.InvalidateCoverMisses();
#endif
}

void AuraRenderer::Shutdown() {
#ifdef __3DS__
    if (!_topLeft) return;
    if (_sysFont) {
        C2D_FontFree(static_cast<C2D_Font>(_sysFont));
        _sysFont = nullptr;
    }
    if (_textBuf) {
        C2D_TextBufDelete(static_cast<C2D_TextBuf>(_textBuf));
        _textBuf = nullptr;
    }
    _iconCache.Clear();
    _topLeft = nullptr;
    _topRight = nullptr;
    _botTarget = nullptr;
    C2D_Fini();
    C3D_Fini();
#endif
}

void AuraRenderer::RenderBootSplash(const char* statusLine) {
#ifdef __3DS__
    if (!_topLeft || !_botTarget || !_textBuf) return;
    C2D_TextBuf buf = static_cast<C2D_TextBuf>(_textBuf);
    C2D_Font font = static_cast<C2D_Font>(_sysFont);
    const char* msg = (statusLine && statusLine[0] != '\0') ? statusLine : "Starting Aura...";

    const u32 bgTop = C2D_Color32(22, 16, 36, 255);
    const u32 bgBot = C2D_Color32(14, 10, 24, 255);
    const u32 txtCol = C2D_Color32(248, 242, 252, 255);
    const u32 subCol = C2D_Color32(204, 190, 224, 255);
    const u32 accCol = C2D_Color32(255, 141, 184, 255);

    auto drawTopSplash = [&]() {
        C2D_DrawRectangle(0, 0, 0.5f, 400, 240, bgTop, bgTop, bgBot, bgBot);
        DrawRadialGlow(200, 96, 86, aura::Rgb8(255, 141, 184), 85, 5);
        DrawRoundedRect(92, 68, 216, 84, 18, C2D_Color32(36, 27, 56, 224));
        DrawRoundedOutline(92, 68, 216, 84, 18, 1.2f, C2D_Color32(255, 141, 184, 110));
        DrawTextC2D(buf, font, 200, 86, 0.72f, txtCol, C2D_AlignCenter, "Aura");
        DrawTextC2D(buf, font, 200, 122, 0.38f, accCol, C2D_AlignCenter, msg);
    };

    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);

    C2D_TargetClear(static_cast<C3D_RenderTarget*>(_topLeft), bgBot);
    C2D_SceneBegin(static_cast<C3D_RenderTarget*>(_topLeft));
    drawTopSplash();

    if (_topRight && osGet3DSliderState() > 0.05f) {
        C2D_TargetClear(static_cast<C3D_RenderTarget*>(_topRight), bgBot);
        C2D_SceneBegin(static_cast<C3D_RenderTarget*>(_topRight));
        drawTopSplash();
    }

    C2D_TargetClear(static_cast<C3D_RenderTarget*>(_botTarget), bgBot);
    C2D_SceneBegin(static_cast<C3D_RenderTarget*>(_botTarget));
    C2D_DrawRectangle(0, 0, 0.5f, 320, 240, bgTop, bgTop, bgBot, bgBot);
    DrawRoundedRect(32, 86, 256, 68, 16, C2D_Color32(36, 27, 56, 215));
    DrawRoundedOutline(32, 86, 256, 68, 16, 1.0f, C2D_Color32(255, 255, 255, 42));
    DrawTextC2D(buf, font, 160, 102, 0.44f, txtCol, C2D_AlignCenter, "Preparing your library...");
    DrawTextC2D(buf, font, 160, 126, 0.34f, subCol, C2D_AlignCenter, msg);

    C3D_FrameEnd(0);
#else
    (void)statusLine;
#endif
}

void AuraRenderer::RenderFrame(const AuraController& controller, const uint16_t* cameraRgb565) {
#ifdef __3DS__
    _iconCache.SetMaxEntries(controller.State().hw.iconCacheBudget);
    C2D_TextBuf buf = static_cast<C2D_TextBuf>(_textBuf);
    C2D_Font font = static_cast<C2D_Font>(_sysFont);

    C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
    _iconCache.FlushPendingDeletes();

    C2D_TargetClear(static_cast<C3D_RenderTarget*>(_topLeft), C2D_Color32(16, 12, 24, 255));
    C2D_SceneBegin(static_cast<C3D_RenderTarget*>(_topLeft));
    DrawTopScreenForEye(controller, controller.State().slider3d > 0.05f ? -1.0f : 0.0f, cameraRgb565, &_iconCache, buf, font);

    if (controller.State().slider3d > 0.05f) {
        C2D_TargetClear(static_cast<C3D_RenderTarget*>(_topRight), C2D_Color32(16, 12, 24, 255));
        C2D_SceneBegin(static_cast<C3D_RenderTarget*>(_topRight));
        DrawTopScreenForEye(controller, 1.0f, cameraRgb565, &_iconCache, buf, font);
    }

    C2D_TargetClear(static_cast<C3D_RenderTarget*>(_botTarget), C2D_Color32(16, 12, 24, 255));
    C2D_SceneBegin(static_cast<C3D_RenderTarget*>(_botTarget));
    DrawBottomScreen(controller, &_iconCache, buf, font);

    C3D_FrameEnd(0);
#else
    (void)controller;
    (void)cameraRgb565;
#endif
}

void AuraRenderer::HandleBottomTap(AuraController& controller, uint16_t tx, uint16_t ty) {
    const auto& st = controller.State();

    // Topmost blocking modal touch dispatch (identical TopActiveModal priority order, `P3-03`).
    switch (st.TopActiveModal()) {
        case ActiveModalKind::CiaConfirm:
            if (ty >= 150 && ty <= 176 && tx >= 20 && tx <= 300) {
                if (controller.State().pendingCiaConfirm.has_value()) {
                    controller.State().pendingCiaConfirm->deleteAfterInstall =
                        !controller.State().pendingCiaConfirm->deleteAfterInstall;
                }
                return;
            }
            if (ty >= 178 && ty <= 216) {
                if (tx >= 20 && tx <= 156) {
                    controller.State().requestApproveCiaInstall = true;
                    return;
                }
                if (tx >= 164 && tx <= 300) {
                    controller.State().requestDeclineCiaInstall = true;
                    return;
                }
            }
            return;
        case ActiveModalKind::RestoreConfirm:
            if (ty >= 170 && ty <= 210) {
                if (tx >= 24 && tx <= 156) {
                    controller.State().requestConfirmRestore = true;
                    return;
                }
                if (tx >= 164 && tx <= 296) {
                    controller.State().pendingRestoreConfirm.reset();
                    controller.ShowToast("Restore cancelled");
                    return;
                }
            }
            return;
        case ActiveModalKind::UninstallConfirm:
            if (ty >= 170 && ty <= 208) {
                if (tx >= 32 && tx <= 156) {
                    controller.State().requestUninstallSelected = true;
                    return;
                }
                if (tx >= 164 && tx <= 288) {
                    controller.State().pendingUninstallConfirm.reset();
                    return;
                }
            }
            return;
        case ActiveModalKind::SharedLaunchConsent:
            if (ty >= 174 && ty <= 212) {
                if (tx >= 28 && tx <= 156) {
                    controller.State().sharedLaunchConsented = true;
                    controller.State().pendingLaunch = st.pendingSharedLaunchConsent->target;
                    controller.State().pendingSharedLaunchConsent.reset();
                    return;
                }
                if (tx >= 164 && tx <= 292) {
                    controller.State().pendingSharedLaunchConsent.reset();
                    controller.State().sharedLaunchConsented = false;
                    controller.ShowToast("Launch cancelled");
                    return;
                }
            }
            return;
        case ActiveModalKind::FreshSaveConfirm:
            if (ty >= 170 && ty <= 208) {
                if (tx >= 24 && tx <= 156) {
                    auto fc = *st.pendingFreshSaveConfirm;
                    controller.State().pendingFreshSaveConfirm.reset();
                    controller.State().freshSaveConsented = true;
                    if (fc.isDrawerSwap) {
                        controller.State().requestSwapCtrSave = true;
                    } else {
                        controller.State().pendingLaunch = fc.target;
                    }
                    return;
                }
                if (tx >= 164 && tx <= 296) {
                    controller.State().pendingFreshSaveConfirm.reset();
                    controller.State().freshSaveConsented = false;
                    controller.ShowToast("Fresh save creation cancelled");
                    return;
                }
            }
            return;
        case ActiveModalKind::ExternalImportConfirm:
            if (ty >= 170 && ty <= 208) {
                if (tx >= 24 && tx <= 156) {
                    auto ec = *st.pendingExternalImportConfirm;
                    controller.State().pendingExternalImportConfirm.reset();
                    if (!st.profilesManifestCorrupt) {
                        const auto& actProf = controller.ActiveProfile();
                        auto prev = PrepareLatestRestorePreview(
                            ec.target,
                            actProf.uid8,
                            actProf.isOwner,
                            st.profileSdRoot,
                            true,
                            st.hw.maxSaveTreeBytes);
                        if (prev.valid) {
                            controller.State().pendingRestoreConfirm = std::move(prev);
                        } else {
                            controller.ShowToast(prev.error.empty() ? "External import preview failed" : prev.error);
                        }
                    }
                    return;
                }
                if (tx >= 164 && tx <= 296) {
                    controller.State().pendingExternalImportConfirm.reset();
                    controller.ShowToast("External save import cancelled");
                    return;
                }
            }
            return;
        case ActiveModalKind::CartSpotlight:
            if (ty >= 110 && ty <= 140 && tx >= 32 && tx <= 288) {
                controller.State().sharedLaunchConsented = false;
                controller.State().pendingLaunch = *st.cartSpotlight;
                controller.State().cartSpotlight.reset();
                return;
            }
            if (ty >= 144 && ty <= 174 && tx >= 32 && tx <= 288) {
                controller.SetFilter(FilterMode::All);
                controller.SetSearchQuery("");
                for (size_t fi = 0; fi < controller.State().filteredIndices.size(); ++fi) {
                    if (controller.State().library[controller.State().filteredIndices[fi]].platform == PlatformKind::Slot1Cart) {
                        controller.SelectFilteredIndex(fi);
                        break;
                    }
                }
                controller.State().customBackupLabel = "cart1";
                controller.State().requestCustomBackupLabel = true;
                controller.State().cartSpotlight.reset();
                return;
            }
            if (ty >= 176 && ty <= 206) {
                controller.State().cartSpotlight.reset();
                return;
            }
            return;
        case ActiveModalKind::PushConfirm:
            if (ty >= 122 && ty <= 156 && tx >= 24 && tx <= 296) {
                controller.State().receiverDeleteCiaAfterInstall = !controller.State().receiverDeleteCiaAfterInstall;
                return;
            }
            if (ty >= 170 && ty <= 210) {
                if (tx >= 24 && tx <= 154) { controller.State().requestApprovePush = true; return; }
                if (tx >= 166 && tx <= 296) { controller.State().requestDeclinePush = true; return; }
            }
            return;
        case ActiveModalKind::QrConfirm:
            if (ty >= 170 && ty <= 210) {
                if (tx >= 24 && tx <= 154) {
                    controller.State().approvedQrDownload = controller.State().pendingQrConfirm;
                    controller.State().pendingQrConfirm.reset();
                    return;
                }
                if (tx >= 166 && tx <= 296) {
                    controller.State().pendingQrConfirm.reset();
                    controller.ShowToast("QR download cancelled");
                    return;
                }
            }
            return;
        case ActiveModalKind::None:
            break;
    }

    // Bottom Dock & Top-Left Avatar Badge hitboxes (Home / CoverFlow / BannerList)
    if (st.view == AppView::HomeGrid || st.view == AppView::CoverFlow || st.view == AppView::BannerList) {
        if (tx >= 6 && tx <= 86 && ty <= 28) {
            controller.OpenView(AppView::ProfilePicker);
            return;
        }
        if (ty >= 204 && ty <= 236) {
            if (tx >= 10 && tx <= 148) {
                controller.RequestLaunchSelected();
                return;
            }
            if (tx >= 150 && tx <= 200) {
                if (!st.searchQuery.empty()) controller.SetSearchQuery("");
                else controller.State().requestSearchKeyboard = true;
                return;
            }
            if (tx >= 202 && tx <= 254) {
                controller.CycleActiveShelf();
                return;
            }
            if (tx >= 256 && tx <= 310) {
                controller.OpenView(AppView::GameDrawer);
                return;
            }
        }
    }

    if (st.view == AppView::HomeGrid) {
        if (ty <= 28) {
            if (tx >= 88 && tx < 110) { controller.SetFilter(FilterMode::All); return; }
            if (tx >= 111 && tx < 133) { controller.SetFilter(FilterMode::Only3ds); return; }
            if (tx >= 134 && tx < 156) { controller.SetFilter(FilterMode::OnlyDs); return; }
            if (tx >= 157 && tx < 179) { controller.SetFilter(FilterMode::Favorites); return; }
            if (tx >= 180 && tx < 202) { controller.SetFilter(FilterMode::Playing); return; }
            if (tx >= 203 && tx < 226) { controller.SetFilter(FilterMode::Backlog); return; }
            if (tx >= 229 && tx <= 256) { controller.OpenView(AppView::AuraInstaller); return; }
            if (tx >= 258 && tx <= 285) { controller.OpenView(AppView::ToolsHub); return; }
            if (tx >= 287 && tx <= 315) { controller.OpenView(AppView::DisplayStudio); return; }
        }

        // 4x3 Icon Grid
        if (ty >= 34 && ty <= 198) {
            float scrollY = st.scroller.Offset();
            for (size_t fi = 0; fi < st.filteredIndices.size(); ++fi) {
                size_t col = fi % 4;
                size_t row = fi / 4;
                float ix = 22.0f + col * 72.0f;
                float iy = 36.0f + static_cast<float>(row) * 56.0f - scrollY;
                if (tx >= ix && tx <= ix + 48 && ty >= iy && ty <= iy + 48) {
                    if (fi == st.selectedFilteredIdx) {
                        controller.RequestLaunchSelected();
                    } else {
                        controller.SelectFilteredIndex(fi);
                    }
                    return;
                }
            }
        }
    } else if (st.view == AppView::CoverFlow) {
        if (ty >= 120 && ty <= 156) {
            if (tx >= 34 && tx <= 136) { controller.MoveSelection(-1); return; }
            if (tx >= 186 && tx <= 286) { controller.MoveSelection(1); return; }
        }
    } else if (st.view == AppView::BannerList) {
        size_t start = (st.selectedFilteredIdx / 4) * 4;
        for (size_t r = 0; r < 4 && (start + r) < st.filteredIndices.size(); ++r) {
            float ry = 30.0f + r * 43.0f;
            if (tx >= 12 && tx <= 308 && ty >= ry && ty <= ry + 39) {
                if ((start + r) == st.selectedFilteredIdx) controller.RequestLaunchSelected();
                else controller.SelectFilteredIndex(start + r);
                return;
            }
        }
    } else if (st.view == AppView::GameDrawer) {
        if (tx >= 268 && ty <= 44) { controller.GoBack(); return; }
        if (!st.drawerDetailsOpen) {
            if (tx >= 50 && tx <= 298) {
                if (ty >= 44 && ty <= 68) { controller.RequestLaunchSelected(); return; }
                if (ty >= 74 && ty <= 98) { controller.ToggleFavorite(); return; }
                if (ty >= 102 && ty <= 126) { controller.CycleRibbon(); return; }
                if (ty >= 130 && ty <= 154) {
                    if (tx >= 240) controller.State().requestNewShelfKeyboard = true;
                    else controller.ToggleSelectedInActiveShelf();
                    return;
                }
                if (ty >= 158 && ty <= 182) { controller.TogglePatchOrWide(); return; }
                if (ty >= 186 && ty <= 212) { controller.ToggleDrawerDetails(); return; }
            }
        } else {
            const TitleEntry* sel = controller.SelectedTitle();
            bool canTransferDsSave = (sel && sel->platform == PlatformKind::NdsSd &&
                                      st.profilesManifest.profiles.size() >= 2);
            if (ty >= 40 && ty <= 64) { controller.ToggleDrawerDetails(); return; }
            if (canTransferDsSave) {
                if (ty >= 114 && ty <= 139) {
                    if (tx >= 52 && tx <= 166) {
                        controller.State().requestCustomBackupLabel = true;
                        return;
                    }
                    if (tx >= 178 && tx <= 292) {
                        std::string lockReason;
                        if (!controller.CanAccessAdminAction(lockReason)) {
                            controller.ShowToast(lockReason);
                        } else {
                            controller.State().requestPrepareRestore = true;
                        }
                        return;
                    }
                }
                if (ty >= 140 && ty <= 165 && tx >= 52 && tx <= 292) {
                    controller.TransferSelectedDsSaveToNextProfile(false);
                    return;
                }
                if (ty >= 166 && ty <= 191 && tx >= 52 && tx <= 292) {
                    controller.TransferSelectedDsSaveToNextProfile(true);
                    return;
                }
                if (ty >= 192 && ty <= 218 && tx >= 52 && tx <= 292) {
                    std::string lockReason;
                    if (!controller.CanAccessAdminAction(lockReason)) {
                        controller.ShowToast(lockReason);
                        return;
                    }
                    if (const TitleEntry* cur = controller.SelectedTitle()) {
                        AuraAppState::PendingUninstallTarget tgt;
                        tgt.titleId = cur->titleId;
                        tgt.mediaType = cur->mediaType;
                        tgt.platform = cur->platform;
                        tgt.name = cur->name;
                        tgt.ndsPath = cur->ndsPath;
                        controller.State().pendingUninstallConfirm = std::move(tgt);
                    }
                    return;
                }
            } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::Eligible) {
                if (ty >= 114 && ty <= 139) {
                    if (tx >= 52 && tx <= 166) {
                        controller.State().requestCustomBackupLabel = true;
                        return;
                    }
                    if (tx >= 178 && tx <= 292) {
                        std::string lockReason;
                        if (!controller.CanAccessAdminAction(lockReason)) {
                            controller.ShowToast(lockReason);
                        } else {
                            controller.State().requestPrepareRestore = true;
                        }
                        return;
                    }
                }
                if (ty >= 142 && ty <= 170 && tx >= 52 && tx <= 292) {
                    controller.State().requestSwapCtrSave = true;
                    return;
                }
                if (ty >= 174 && ty <= 204 && tx >= 52 && tx <= 292) {
                    std::string lockReason;
                    if (!controller.CanAccessAdminAction(lockReason)) {
                        controller.ShowToast(lockReason);
                        return;
                    }
                    if (const TitleEntry* cur = controller.SelectedTitle()) {
                        AuraAppState::PendingUninstallTarget tgt;
                        tgt.titleId = cur->titleId;
                        tgt.mediaType = cur->mediaType;
                        tgt.platform = cur->platform;
                        tgt.name = cur->name;
                        tgt.ndsPath = cur->ndsPath;
                        controller.State().pendingUninstallConfirm = std::move(tgt);
                    }
                    return;
                }
            } else {
                if (ty >= 142 && ty <= 170) {
                    if (tx >= 52 && tx <= 166) {
                        controller.State().requestCustomBackupLabel = true;
                        return;
                    }
                    if (tx >= 178 && tx <= 292) {
                        std::string lockReason;
                        if (!controller.CanAccessAdminAction(lockReason)) {
                            controller.ShowToast(lockReason);
                        } else {
                            controller.State().requestPrepareRestore = true;
                        }
                        return;
                    }
                }
                if (ty >= 174 && ty <= 204 && tx >= 52 && tx <= 292) {
                    std::string lockReason;
                    if (!controller.CanAccessAdminAction(lockReason)) {
                        controller.ShowToast(lockReason);
                        return;
                    }
                    if (const TitleEntry* cur = controller.SelectedTitle()) {
                        AuraAppState::PendingUninstallTarget tgt;
                        tgt.titleId = cur->titleId;
                        tgt.mediaType = cur->mediaType;
                        tgt.platform = cur->platform;
                        tgt.name = cur->name;
                        tgt.ndsPath = cur->ndsPath;
                        controller.State().pendingUninstallConfirm = std::move(tgt);
                    }
                    return;
                }
            }
        }
    } else if (st.view == AppView::AuraInstaller) {
        if (ty <= 34) {
            if (tx >= 12 && tx < 86) { controller.State().installerTab = InstallerTab::SdCia; controller.State().requestStopQr = st.qrCameraActive; controller.State().receiveSheetOpen = false; return; }
            if (tx >= 92 && tx < 166) { controller.State().installerTab = InstallerTab::QrUrl; controller.State().receiveSheetOpen = false; return; }
            if (tx >= 172 && tx < 246) { controller.State().installerTab = InstallerTab::MacPush; controller.State().requestStopQr = st.qrCameraActive; return; }
            if (tx >= 260) { controller.State().receiveSheetOpen = false; controller.GoBack(); return; }
        }
        if (st.installerTab == InstallerTab::SdCia) {
            if (!st.pendingRecoveryTitles.empty() && ty >= 34 && ty <= 60) {
                controller.State().requestClearPendingRecovery = true;
                return;
            }
            float yStart = st.pendingRecoveryTitles.empty() ? 42.0f : 64.0f;
            for (size_t i = 0; i < std::min<size_t>(3, st.ciaFiles.size()); ++i) {
                float ry = yStart + i * 52.0f;
                if (ty >= ry + 10 && ty <= ry + 36) {
                    controller.State().selectedCiaIdx = i;
                    if (tx >= 184 && tx <= 240) { controller.RequestInstallSelectedCia(false); return; }
                    if (tx >= 246 && tx <= 300) { controller.RequestInstallSelectedCia(true); return; }
                }
            }
        } else if (st.installerTab == InstallerTab::QrUrl) {
            if (ty >= 130 && ty <= 168 && tx >= 54 && tx <= 266) {
                if (st.qrCameraActive) controller.State().requestStopQr = true;
                else controller.State().requestStartQr = true;
                return;
            }
        } else {
            if (!st.receiveSheetOpen) {
                if (ty >= 134 && ty <= 174 && tx >= 48 && tx <= 272) {
                    controller.State().receiveSheetOpen = true;
                    return;
                }
            } else if (ty >= 154 && ty <= 194 && tx >= 60 && tx <= 260) {
                controller.State().receiveSheetOpen = false;
                return;
            }
        }
    } else if (st.view == AppView::LibraryManager) {
        if (ty <= 34) {
            if (tx >= 10 && tx < 64) { controller.State().libraryTab = LibraryTab::Titles; return; }
            if (tx >= 68 && tx < 122) { controller.State().libraryTab = LibraryTab::Saves; return; }
            if (tx >= 126 && tx < 180) { controller.State().libraryTab = LibraryTab::Tickets; controller.State().requestInspectOrphans = true; return; }
            if (tx >= 184 && tx < 238) { controller.State().libraryTab = LibraryTab::Storage; return; }
            if (tx >= 248) { controller.State().showTechIds = !st.showTechIds; return; }
        }
        if (ty >= 204) {
            controller.State().libraryTab = LibraryTab::Tickets;
            controller.State().requestInspectOrphans = true;
            return;
        }
    } else if (st.view == AppView::GiftUnwrap) {
        if (ty >= 88 && ty <= 140 && tx >= 48 && tx <= 272) { controller.TriggerGiftUnwrap(); return; }
        if (ty >= 194) { controller.GoBack(); return; }
    } else if (st.view == AppView::ToolsHub) {
        if (tx >= 112 && tx <= 180 && ty <= 34) { controller.State().requestOpenMemories = true; return; }
        if (tx >= 182 && tx <= 248 && ty <= 34) { controller.OpenView(AppView::SystemSheet); return; }
        if (tx >= 252 && ty <= 34) { controller.GoBack(); return; }
        for (int i = 0; i < 6; ++i) {
            int col = i % 3;
            int row = i / 3;
            float cx = 62.0f + col * 98.0f;
            float cy = 74.0f + row * 72.0f;
            if (std::fabs(tx - cx) <= 36.0f && std::fabs(ty - cy) <= 32.0f) {
                switch (i) {
                    case 0: controller.OpenView(AppView::AuraInstaller); break;
                    case 1: controller.OpenView(AppView::LibraryManager); break;
                    case 2: controller.OpenView(AppView::ActivityLog); break;
                    case 3: controller.OpenView(AppView::GameNotes); break;
                    case 4: controller.SurpriseMe(); break;
                    case 5: controller.OpenView(AppView::DisplayStudio); break;
                }
                return;
            }
        }
    } else if (st.view == AppView::ActivityLog) {
        if ((tx >= 252 && ty <= 32) || ty >= 208) { controller.GoBack(); return; }
    } else if (st.view == AppView::GameNotes) {
        if (ty <= 30) {
            for (int p = 0; p < 8; ++p) {
                float px = 8.0f + p * 24.0f;
                if (tx >= px && tx <= px + 22) { controller.SetNotePage(static_cast<uint8_t>(p)); return; }
            }
            if (tx >= 204 && tx <= 238) { controller.UndoNoteStroke(); return; }
            if (tx >= 242 && tx <= 274) { controller.ClearNotePage(); return; }
            if (tx >= 278) { controller.SaveNotesToSd(); controller.GoBack(); return; }
        }
        if (ty >= 206) {
            for (int c = 0; c < 5; ++c) {
                float sx = 72.0f + c * 44.0f;
                if (std::fabs(tx - sx) <= 18.0f) { controller.SetPenColor(static_cast<uint8_t>(c)); return; }
            }
        }
    } else if (st.view == AppView::DisplayStudio) {
        if (ty <= 34) {
            if (tx >= 10 && tx <= 84) { controller.State().studioTab = StudioTab::Themes; return; }
            if (tx >= 88 && tx <= 174) { controller.State().studioTab = StudioTab::BackdropFx; return; }
            if (tx >= 178 && tx <= 250) { controller.State().studioTab = StudioTab::Motion3D; return; }
            if (tx >= 256) { controller.GoBack(); return; }
        }
        if (st.studioTab == StudioTab::Themes) {
            if (ty >= 208) {
                if (tx <= 112) controller.StepStudioThemePage(-1);
                else if (tx >= 208) controller.StepStudioThemePage(1);
                return;
            }
            size_t startIdx = st.studioThemePage * 4;
            for (size_t row = 0; row < 4; ++row) {
                float ry = 36.0f + row * 43.0f;
                if (ty >= ry && ty <= ry + 38) { controller.SelectThemeByIndex(startIdx + row); return; }
            }
        } else if (st.studioTab == StudioTab::BackdropFx) {
            if (ty >= 208) {
                if (tx <= 112) controller.StepStudioFxPage(-1);
                else if (tx >= 208) controller.StepStudioFxPage(1);
                return;
            }
            size_t startIdx = st.studioFxPage * 4;
            for (size_t row = 0; row < 4; ++row) {
                float ry = 36.0f + row * 43.0f;
                if (ty >= ry && ty <= ry + 38) { controller.SelectBackdropEffectByIndex(startIdx + row); return; }
            }
        } else {
            if (ty >= 38 && ty <= 64) { controller.ToggleDarkMode(); return; }
            if (ty >= 68 && ty <= 94) { controller.ToggleAutoDayNight(); return; }
            if (ty >= 98 && ty <= 124) {
                if (tx < 160) controller.CycleDayTheme();
                else controller.CycleNightTheme();
                return;
            }
            if (ty >= 128 && ty <= 154) { controller.StepDepth3D(20); return; }
            if (ty >= 158 && ty <= 184) {
                if (tx < 160) controller.ToggleHighContrast();
                else controller.ToggleReducedMotion();
                return;
            }
            if (ty >= 188 && ty <= 216) {
                if (tx < 160) controller.ToggleAudioMute();
                else controller.CycleLocale();
                return;
            }
        }
    } else if (st.view == AppView::Memories) {
        if (tx >= 252 && ty <= 32) { controller.GoBack(); return; }
        if (ty >= 194 && ty <= 228) {
            if (tx >= 16 && tx <= 104) { controller.State().requestStepMemory = -1; return; }
            if (tx >= 116 && tx <= 204) { controller.State().requestStepMemory = 1; return; }
            if (tx >= 216) { controller.GoBack(); return; }
        }
    } else if (st.view == AppView::SystemSheet) {
        if (tx >= 252 && ty <= 32) { controller.GoBack(); return; }
        if (ty >= 174 && ty <= 206) {
            if (tx >= 12 && tx <= 116) { controller.State().requestReloadLibrary = true; return; }
            if (tx >= 122 && tx <= 242) { controller.ToggleGuestLock(); return; }
            if (tx >= 248) { controller.GoBack(); return; }
        }
    } else if (st.view == AppView::ProfilePicker) {
        if (st.pinPromptOpen) {
            if (ty >= 132 && ty <= 162) {
                static constexpr char kPinChars[8] = {'U', 'D', 'L', 'R', 'A', 'B', 'X', 'Y'};
                for (int k = 0; k < 8; ++k) {
                    float kx = 34.0f + static_cast<float>(k) * 32.0f;
                    if (tx >= kx && tx <= kx + 28.0f) {
                        controller.PushPinInput(kPinChars[k]);
                        return;
                    }
                }
            }
            if (ty >= 168 && ty <= 200) {
                if (tx >= 36 && tx <= 152) {
                    controller.State().pinEntryBuffer.clear();
                    return;
                }
                if (tx >= 168 && tx <= 284) {
                    controller.CancelPinPrompt();
                    return;
                }
            }
            return;
        }
        if (tx >= 252 && ty <= 30) { controller.GoBack(); return; }
        const auto& profs = st.profilesManifest.profiles;
        for (size_t i = 0; i < std::min<size_t>(profs.size(), 8); ++i) {
            size_t col = i % 2;
            size_t row = i / 2;
            float px = 10.0f + static_cast<float>(col) * 152.0f;
            float py = 32.0f + static_cast<float>(row) * 40.0f;
            if (tx >= px && tx <= px + 148.0f && ty >= py && ty <= py + 36.0f) {
                controller.State().profilePickerCursor = i;
                controller.BeginSwitchOrPinPrompt(profs[i].uid8);
                return;
            }
        }
        if (ty >= 198 && ty <= 234) {
            if (tx >= 10 && tx <= 132) {
                controller.State().requestCreateProfileKeyboard = true;
                return;
            }
            if (tx >= 138 && tx <= 216 && !profs.empty()) {
                size_t idx = std::min(st.profilePickerCursor, profs.size() - 1);
                if (!profs[idx].pinCombo.empty()) {
                    controller.ClearProfilePin(profs[idx].uid8);
                } else {
                    controller.BeginSetPinPrompt(profs[idx].uid8);
                }
                return;
            }
            if (tx >= 222 && tx <= 312) {
                controller.State().profilesManifest.showBootPicker = !st.profilesManifest.showBootPicker;
                controller.State().requestSaveProfiles = true;
                controller.ShowToast(controller.State().profilesManifest.showBootPicker
                    ? "Boot Profile Picker: ON"
                    : "Boot Profile Picker: OFF");
                return;
            }
        }
    } else if (st.view == AppView::QuarantinePicker) {
        if (tx >= 240 && ty <= 30) {
            controller.GoBack();
            return;
        }
        const auto& profs = st.profilesManifest.profiles;
        for (size_t i = 0; i < std::min<size_t>(profs.size(), 8); ++i) {
            size_t col = i % 2;
            size_t row = i / 2;
            float px = 10.0f + static_cast<float>(col) * 152.0f;
            float py = 32.0f + static_cast<float>(row) * 40.0f;
            if (tx >= px && tx <= px + 148.0f && ty >= py && ty <= py + 36.0f) {
                controller.State().quarantineProfileCursor = i;
                controller.State().resolveQuarantineUid = profs[i].uid8;
                controller.State().requestResolveQuarantine = true;
                return;
            }
        }
        if (ty >= 198 && ty <= 234 && !profs.empty()) {
            size_t idx = std::min(st.quarantineProfileCursor, profs.size() - 1);
            controller.State().resolveQuarantineUid = profs[idx].uid8;
            controller.State().requestResolveQuarantine = true;
            return;
        }
    }
}

}  // namespace aura3ds
