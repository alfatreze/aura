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
#include "version.hpp"
#include <3ds.h>
#include <citro2d.h>
#endif

namespace aura3ds {
namespace {

[[maybe_unused]] std::string FormatSaveSlotLabel(uint8_t slot) {
    if (slot == 0) return ".sav (0)";
    return ".sav" + std::to_string(static_cast<unsigned>(slot)) + " (" + std::to_string(static_cast<unsigned>(slot)) + ")";
}

bool CanAddMinutes(const AuraAppState& st, const TitleEntry* game) {
    return game && game->playCount && st.playtimeOverlayLoaded && !st.libraryIsDemo &&
           !st.libraryScanFailed && !st.profilesManifestCorrupt;
}

bool HasGameDrawerCtrBadge(const AuraAppState& st) {
    const TitleEntry* sel = (st.selectedFilteredIdx < st.filteredIndices.size() &&
                             st.filteredIndices[st.selectedFilteredIdx] < st.library.size())
        ? &st.library[st.filteredIndices[st.selectedFilteredIdx]]
        : nullptr;
    if (!sel) return false;
    switch (st.selectedCtrSaveInfo.status) {
        case CtrSaveSwapStatus::Eligible:
        case CtrSaveSwapStatus::DuplicateUnsupported:
        case CtrSaveSwapStatus::UninitializedSave:
        case CtrSaveSwapStatus::AccessOrStorageError:
        case CtrSaveSwapStatus::RecoveryPending:
        case CtrSaveSwapStatus::CartOrSharedSave:
            return true;
        case CtrSaveSwapStatus::NotApplicable:
            return AuraController::IsSharedSaveTitle(*sel);
    }
    return false;
}

struct GameDrawerLayout {
    float launchY;
    float launchH;
    float rowStartY;
    float rowH;
    float rowStep;
};

GameDrawerLayout ComputeGameDrawerLayout(bool hasStatusBadge) {
    if (hasStatusBadge) {
        return GameDrawerLayout{60.0f, 24.0f, 88.0f, 24.0f, 28.0f};
    }
    return GameDrawerLayout{40.0f, 26.0f, 72.0f, 26.0f, 31.0f};
}

void SelectLibraryTitleForDrawer(AuraController& controller, size_t libIndex) {
    auto& st = controller.State();
    if (libIndex >= st.library.size()) return;
    if (st.filter != FilterMode::All) controller.SetFilter(FilterMode::All);
    if (!st.searchQuery.empty()) controller.SetSearchQuery("");
    if (st.activeShelfIndex >= 0) {
        st.activeShelfIndex = -1;
        controller.RebuildFilter();
    }
    for (size_t fi = 0; fi < st.filteredIndices.size(); ++fi) {
        if (st.filteredIndices[fi] == libIndex) {
            controller.SelectFilteredIndex(fi);
            break;
        }
    }
    st.drawerDetailsOpen = false;
    controller.OpenView(AppView::GameDrawer);
}

#ifdef __3DS__
inline u32 ToC2D(aura::Rgb8 c, u8 alpha = 255) {
    return C2D_Color32(c.r, c.g, c.b, alpha);
}

// Quarter-circle unit vectors (0 -> pi/2 in 6 crisp segments)
constexpr int kCornerSegs = 6;
constexpr float kQuarterCos[kCornerSegs + 1] = {
    1.0f, 0.9659258f, 0.8660254f, 0.7071068f, 0.5f, 0.2588190f, 0.0f
};
constexpr float kQuarterSin[kCornerSegs + 1] = {
    0.0f, 0.2588190f, 0.5f, 0.7071068f, 0.8660254f, 0.9659258f, 1.0f
};

inline void DrawQuarterCornerFan(float cx, float cy, float r, float dirX, float dirY, u32 clr) {
    for (int i = 0; i < kCornerSegs; ++i) {
        float x1 = cx + dirX * r * kQuarterCos[i];
        float y1 = cy + dirY * r * kQuarterSin[i];
        float x2 = cx + dirX * r * kQuarterCos[i + 1];
        float y2 = cy + dirY * r * kQuarterSin[i + 1];
        C2D_DrawTriangle(cx, cy, clr, x1, y1, clr, x2, y2, clr, 0.5f);
    }
}

inline void DrawQuarterCornerArc(float cx, float cy, float rIn, float rOut, float dirX, float dirY, u32 clr) {
    for (int i = 0; i < kCornerSegs; ++i) {
        float c0 = kQuarterCos[i];
        float s0 = kQuarterSin[i];
        float c1 = kQuarterCos[i + 1];
        float s1 = kQuarterSin[i + 1];

        float ox0 = cx + dirX * rOut * c0;
        float oy0 = cy + dirY * rOut * s0;
        float ox1 = cx + dirX * rOut * c1;
        float oy1 = cy + dirY * rOut * s1;

        float ix0 = cx + dirX * rIn * c0;
        float iy0 = cy + dirY * rIn * s0;
        float ix1 = cx + dirX * rIn * c1;
        float iy1 = cy + dirY * rIn * s1;

        C2D_DrawTriangle(ox0, oy0, clr, ox1, oy1, clr, ix1, iy1, clr, 0.5f);
        if (rIn > 0.01f) {
            C2D_DrawTriangle(ox0, oy0, clr, ix1, iy1, clr, ix0, iy0, clr, 0.5f);
        }
    }
}

// Strictly non-overlapping rounded rectangle so translucent fills never double-blend at corners.
inline void DrawRoundedRect(float x, float y, float w, float h, float r, u32 clr) {
    if (w <= 0.0f || h <= 0.0f) return;
    r = std::max(0.0f, std::min(r, std::min(w, h) * 0.5f));
    if (r <= 0.5f) {
        C2D_DrawRectSolid(x, y, 0.5f, w, h, clr);
        return;
    }
    const float innerW = w - 2.0f * r;
    const float innerH = h - 2.0f * r;
    if (innerW > 0.05f) {
        C2D_DrawRectSolid(x + r, y, 0.5f, innerW, h, clr);
    }
    if (innerH > 0.05f) {
        C2D_DrawRectSolid(x, y + r, 0.5f, r, innerH, clr);
        C2D_DrawRectSolid(x + w - r, y + r, 0.5f, r, innerH, clr);
    }
    DrawQuarterCornerFan(x + r,     y + r,     r, -1.0f, -1.0f, clr);
    DrawQuarterCornerFan(x + w - r, y + r,     r,  1.0f, -1.0f, clr);
    DrawQuarterCornerFan(x + r,     y + h - r, r, -1.0f,  1.0f, clr);
    DrawQuarterCornerFan(x + w - r, y + h - r, r,  1.0f,  1.0f, clr);
}

// Continuous 360-degree rounded outline with matching non-overlapping corner arcs.
inline void DrawRoundedOutline(float x, float y, float w, float h, float r, float thickness, u32 clr) {
    if (w <= 0.0f || h <= 0.0f || thickness <= 0.0f) return;
    r = std::max(0.0f, std::min(r, std::min(w, h) * 0.5f));
    const float t = std::min(thickness, std::min(w, h) * 0.5f);
    if (r <= 0.5f) {
        C2D_DrawRectSolid(x, y, 0.5f, w, t, clr);
        C2D_DrawRectSolid(x, y + h - t, 0.5f, w, t, clr);
        if (h > 2.0f * t) {
            C2D_DrawRectSolid(x, y + t, 0.5f, t, h - 2.0f * t, clr);
            C2D_DrawRectSolid(x + w - t, y + t, 0.5f, t, h - 2.0f * t, clr);
        }
        return;
    }
    const float innerW = w - 2.0f * r;
    const float innerH = h - 2.0f * r;
    const float rIn = std::max(0.0f, r - t);
    if (innerW > 0.05f) {
        C2D_DrawRectSolid(x + r, y, 0.5f, innerW, t, clr);
        C2D_DrawRectSolid(x + r, y + h - t, 0.5f, innerW, t, clr);
    }
    if (innerH > 0.05f) {
        C2D_DrawRectSolid(x, y + r, 0.5f, t, innerH, clr);
        C2D_DrawRectSolid(x + w - t, y + r, 0.5f, t, innerH, clr);
    }
    DrawQuarterCornerArc(x + r,     y + r,     rIn, r, -1.0f, -1.0f, clr);
    DrawQuarterCornerArc(x + w - r, y + r,     rIn, r,  1.0f, -1.0f, clr);
    DrawQuarterCornerArc(x + r,     y + h - r, rIn, r, -1.0f,  1.0f, clr);
    DrawQuarterCornerArc(x + w - r, y + h - r, rIn, r,  1.0f,  1.0f, clr);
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

inline void PopUtf8Char(std::string& s) {
    if (s.empty()) return;
    while (!s.empty() && (static_cast<uint8_t>(s.back()) & 0xC0u) == 0x80u) {
        s.pop_back();
    }
    if (!s.empty()) s.pop_back();
}

void DrawTextC2D(C2D_TextBuf buf, C2D_Font font, float x, float y, float scale, u32 color, u32 alignFlags, const char* str) {
    if (!buf || !str || str[0] == '\0') return;
    C2D_Text txt{};
    C2D_TextBufClear(buf);
    if (C2D_TextFontParse(&txt, font, buf, str) != nullptr) {
        C2D_TextOptimize(&txt);
        const float sx = std::floor(x + 0.5f);
        const float sy = std::floor(y + 0.5f);
        C2D_DrawText(&txt, C2D_WithColor | alignFlags, sx, sy, 0.5f, scale, scale, color);
    }
}

void DrawTextC2DFit(C2D_TextBuf buf, C2D_Font font, float x, float y, float maxW,
                    float scale, u32 color, u32 alignFlags, const char* str) {
    if (!buf || !str || str[0] == '\0') return;
    C2D_Text txt{};
    C2D_TextBufClear(buf);
    if (C2D_TextFontParse(&txt, font, buf, str) == nullptr) return;
    float tw = 0.0f, th = 0.0f;
    C2D_TextGetDimensions(&txt, scale, scale, &tw, &th);
    if (maxW <= 0.0f || tw <= maxW) {
        C2D_TextOptimize(&txt);
        C2D_DrawText(&txt, C2D_WithColor | alignFlags, std::floor(x + 0.5f), std::floor(y + 0.5f), 0.5f, scale, scale, color);
        return;
    }
    std::string trimmed(str);
    while (!trimmed.empty()) {
        PopUtf8Char(trimmed);
        std::string cand = trimmed + "...";
        C2D_TextBufClear(buf);
        if (C2D_TextFontParse(&txt, font, buf, cand.c_str()) == nullptr) return;
        C2D_TextGetDimensions(&txt, scale, scale, &tw, &th);
        if (tw <= maxW || trimmed.empty()) {
            C2D_TextOptimize(&txt);
            C2D_DrawText(&txt, C2D_WithColor | alignFlags, std::floor(x + 0.5f), std::floor(y + 0.5f), 0.5f, scale, scale, color);
            return;
        }
    }
}

void DrawTextInBox(C2D_TextBuf buf, C2D_Font font, float rx, float ry, float rw, float rh,
                   float scale, u32 color, u32 alignFlags, const char* str, float padX = 6.0f) {
    if (!buf || !str || str[0] == '\0') return;
    const float th = 30.0f * scale;
    const float ty = ry + std::max(0.0f, (rh - th) * 0.5f) - 1.0f;
    const float maxW = std::max(8.0f, rw - 2.0f * padX);
    float tx = rx + padX;
    if (alignFlags == C2D_AlignCenter) tx = rx + rw * 0.5f;
    else if (alignFlags == C2D_AlignRight) tx = rx + rw - padX;
    DrawTextC2DFit(buf, font, tx, ty, maxW, scale, color, alignFlags, str);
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

// A name may begin with a multibyte character. Pass a complete code point to Citro2D.
std::string Initial(const std::string& name, char fallback) {
    if (name.empty()) return std::string(1, fallback);
    size_t n = 1;
    while (n < 4 && n < name.size() && (static_cast<unsigned char>(name[n]) & 0xC0) == 0x80) ++n;
    return name.substr(0, n);
}

void DrawIconTileContent(const TitleEntry& item, float x, float y, float sz,
                         GpuIconCache* iconCache, C2D_TextBuf buf, C2D_Font font, float floatTimeSec = 0.0f) {
    if (iconCache && !item.smdhIcon48.empty()) {
        C2D_Image img{};
        if (iconCache->GetOrUpload(TitleTextureKey(item), item.smdhIcon48, img)) {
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
    const auto mono = Initial(item.name, 'A');
    float fontSc = std::max(0.42f, sz / 52.0f);
    DrawTextInBox(buf, font, x, y, sz, sz, fontSc, C2D_Color32(255, 255, 255, 245), C2D_AlignCenter, mono.c_str(), 2.0f);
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

    const bool is3ds = item.platform == PlatformKind::Ctr3ds ||
                       (item.platform == PlatformKind::Slot1Cart && !IsDsCartridge(item));
    float spineW = is3ds ? 9.0f : 7.0f;
    u32 spineCol = is3ds ? C2D_Color32(250, 250, 254, 255)
                         : (item.platform == PlatformKind::VirtualConsole ? C2D_Color32(36, 30, 52, 255) : C2D_Color32(236, 232, 244, 255));
    float spineX = is3ds ? (ix + caseW - spineW) : ix;
    C2D_DrawRectSolid(spineX, iy, 0.5f, spineW, caseH, spineCol);

    // Render full SD box art inside jewel case artwork area if available, falling back to title icon.
    const float artW = std::max(8.0f, caseW - spineW);
    const float artX = is3ds ? ix : (ix + spineW);
    const uint64_t coverKey = TitleTextureKey(item);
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

bool DrawProfilePortrait(const PortraitCache& portraits, GpuIconCache* cache,
                         size_t i, const aura::UserProfile& p, float cx, float cy, float size) {
    const auto* portrait = portraits.Find(i,p);
    C2D_Image image{};
    if (!cache || !portrait || !cache->GetOrUploadRgb565_32(
            portrait->key, portrait->rgb565.data(), image)) return false;
    const float scale = size / 32.0f;
    return C2D_DrawImageAt(image, cx-size/2, cy-size/2, 0.5f, nullptr, scale, scale);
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

    // Status bar (y=0..26)
    char headerTitle[48];
    std::snprintf(headerTitle, sizeof(headerTitle), "Aura · %zu Titles", st.library.size());
    C2D_DrawCircleSolid(16, 13, 0.5f, 4.5f, ToC2D(accInk, 245));
    DrawTextC2D(buf, font, 26, 4, 0.48f, ToC2D(txt), C2D_AlignLeft, headerTitle);

    bool is3dActive = (slider01 > 0.05f);
    DrawRoundedRect(298, 4, 30, 18, 9, is3dActive ? ToC2D(accInk, 56) : pillBg);
    DrawTextInBox(buf, font, 298, 4, 30, 18, 0.40f, is3dActive ? ToC2D(accInk) : ToC2D(sub), C2D_AlignCenter, is3dActive ? "3D" : "2D", 2.0f);

    char clockStr[16];
    std::snprintf(clockStr, sizeof(clockStr), "%02d:%02d", st.clockHour, st.clockMin);
    DrawTextC2D(buf, font, 366, 4, 0.46f, ToC2D(sub), C2D_AlignRight, clockStr);

    // 4-bar emerald battery icon
    C2D_DrawRectSolid(374, 7, 0.5f, 18, 11, ToC2D(sub, 160));
    C2D_DrawRectSolid(375, 8, 0.5f, 16, 9, ToC2D(bg0, 255));
    u32 batCol = light ? C2D_Color32(21, 122, 79, 255) : C2D_Color32(110, 227, 174, 255);
    for (int b = 0; b < std::min<int>(4, st.batteryLevel); ++b) {
        C2D_DrawRectSolid(376.5f + b * 3.5f, 9.0f, 0.5f, 2.5f, 7.0f, batCol);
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
                float cy = 90.0f + (pass == 0 ? px.heroShiftY + std::sin(st.floatTimeSec * 2.2f) * 3.0f : 4.0f);
                DrawGlassPrismCase(g, cx, cy, w, h, light, st.floatTimeSec, st.tiltX, st.tiltY, pass == 0, iconCache, buf, font);
            }
        }
        if (sel) {
            DrawTextC2DFit(buf, font, 200, 168, 360.0f, 0.56f, ToC2D(txt), C2D_AlignCenter, sel->name.c_str());
            std::string subLine = sel->publisher;
            if (st.playtimeOverlayLoaded && !st.libraryIsDemo)
                subLine += " · " + AuraController::FormatPlayHours(sel->playMinutes);
            DrawTextC2DFit(buf, font, 200, 192, 360.0f, 0.44f, ToC2D(sub), C2D_AlignCenter, subLine.c_str());
        }
    } else if (st.view == AppView::AuraInstaller) {
        if (st.installProgress.active || st.installProgress.done || st.installProgress.failed) {
            DrawRoundedRect(32, 54, 336, 132, 16, cardBg);
            DrawRoundedOutline(32, 54, 336, 132, 16, 1.2f, cardBorder);
            DrawRadialGlow(90, 120, 42, st.theme.primaryColor, 95);
            C2D_DrawCircleSolid(90, 120, 0.5f, 32, pillBg);
            C2D_DrawCircleSolid(90, 120, 0.5f, 24, ToC2D(bg0, 240));
            char pctStr[16];
            std::snprintf(pctStr, sizeof(pctStr), "%u%%", static_cast<unsigned>(st.installProgress.percent));
            DrawTextC2D(buf, font, 90, 110, 0.54f, ToC2D(txt), C2D_AlignCenter, pctStr);
            DrawTextC2DFit(buf, font, 140, 72, 212.0f, 0.45f, ToC2D(accInk), C2D_AlignLeft, st.installProgress.statusLine.c_str());
            DrawTextC2DFit(buf, font, 140, 98, 212.0f, 0.50f, ToC2D(txt), C2D_AlignLeft, st.installProgress.title.c_str());
            DrawRoundedRect(140, 136, 204, 12, 6, pillBg);
            float fillW = std::max(12.0f, 204.0f * (static_cast<float>(st.installProgress.percent) / 100.0f));
            DrawRoundedRect(140, 136, fillW, 12, 6, ToC2D(accInk));
        } else if (st.installerTab == InstallerTab::QrUrl && st.qrCameraActive) {
            // Live QR Camera Viewfinder with sampled preview + glowing corner reticle + laser beam
            const float vx = 90.0f, vy = 42.0f, vw = 220.0f, vh = 148.0f;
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
            const float rx = 148.0f, ry = 64.0f, rsz = 104.0f;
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
            DrawTextC2DFit(buf, font, 200, 198, 360.0f, 0.42f, ToC2D(sub), C2D_AlignCenter, "Point outer camera at any .cia QR (B: Stop)");
        } else {
            DrawRoundedRect(34, 52, 332, 138, 16, cardBg);
            DrawRoundedOutline(34, 52, 332, 138, 16, 1.2f, cardBorder);
            const char* modeTitle = (st.installerTab == InstallerTab::SdCia)
                ? "Aura Installer (.cia)"
                : (st.installerTab == InstallerTab::QrUrl ? "Pinned HTTPS QR Installer" : "Aura Lens · Air Sync");
            DrawTextC2DFit(buf, font, 200, 72, 304.0f, 0.56f, ToC2D(txt), C2D_AlignCenter, modeTitle);
            std::string line2;
            if (st.installerTab == InstallerTab::MacPush) {
                if (st.pendingPushConfirm.has_value()) {
                    line2 = "Incoming: " + st.pendingPushConfirm->filename + " (" +
                            AuraController::FormatBytesHuman(st.pendingPushConfirm->payloadSize) + ")";
                } else if (!st.secureKey.empty()) {
                    line2 = st.airMessage.empty() ? "Encrypted · Pair for 15 minutes" : st.airMessage;
                } else {
                    line2 = "Pair with Aura Lens";
                }
            } else if (st.installerTab == InstallerTab::QrUrl && st.pendingQrConfirm.has_value()) {
                line2 = "HTTPS: " + st.pendingQrConfirm->displayHost + " / " + st.pendingQrConfirm->filename;
            } else if (!st.pendingRecoveryTitles.empty()) {
                line2 = "Found " + std::to_string(st.pendingRecoveryTitles.size()) + " interrupted import(s)";
            } else {
                line2 = "Worker-thread CIA installer with battery gate.";
            }
            DrawTextC2DFit(buf, font, 200, 114, 304.0f, 0.44f, ToC2D(sub), C2D_AlignCenter, line2.c_str());
        }
    } else if (st.view == AppView::LibraryManager) {
        DrawRoundedRect(26, 46, 348, 78, 14, cardBg);
        DrawRoundedOutline(26, 46, 348, 78, 14, 1.2f, cardBorder);
        std::string capStr = "Free " + AuraController::FormatBytesHuman(st.storage.freeBytes) +
                             " / " + AuraController::FormatBytesHuman(st.storage.totalBytes);
        DrawTextC2D(buf, font, 40, 56, 0.48f, ToC2D(txt), C2D_AlignLeft, "SD Storage Breakdown");
        DrawTextC2DFit(buf, font, 360, 57, 165.0f, 0.43f, ToC2D(accInk), C2D_AlignRight, capStr.c_str());
        DrawRoundedRect(40, 88, 320, 14, 7, pillBg);
        DrawRoundedRect(40, 88, 134, 14, 7, C2D_Color32(255, 142, 184, 240));
        C2D_DrawRectSolid(176, 88, 0.5f, 54, 14, C2D_Color32(108, 184, 255, 240));
        C2D_DrawRectSolid(232, 88, 0.5f, 24, 14, C2D_Color32(110, 227, 174, 240));

        // 3 quick stat cards
        struct StatCard { const char* label; std::string val; };
        StatCard cards[3] = {
            {"Titles", std::to_string(st.storage.installedCount)},
            {"Tickets", std::to_string(st.storage.ticketCount)},
            {"3DS Data", AuraController::FormatBytesHuman(st.storage.ctr3dsBytes)},
        };
        for (int i = 0; i < 3; ++i) {
            float cx = 26.0f + i * 120.0f;
            DrawRoundedRect(cx, 138, 108, 62, 12, cardBg);
            DrawRoundedOutline(cx, 138, 108, 62, 12, 1.0f, cardBorder);
            DrawTextC2DFit(buf, font, cx + 54, 148, 96.0f, 0.54f, ToC2D(accInk), C2D_AlignCenter, cards[i].val.c_str());
            DrawTextC2D(buf, font, cx + 54, 174, 0.42f, ToC2D(sub), C2D_AlignCenter, cards[i].label);
        }
    } else if (st.view == AppView::ActivityLog) {
        // A profile records cumulative counts, with minutes only where available.
        // Date buckets cannot be reconstructed from these totals.
        const bool available = st.playtimeOverlayLoaded && !st.libraryIsDemo;
        uint64_t launches = 0, minutes = 0;
        size_t activeTitles = 0, timedTitles = 0;
        if (available) {
            for (const auto& game : st.library) {
                launches += game.playCount;
                minutes += game.playMinutes;
                if (game.playCount || game.playMinutes) ++activeTitles;
                if (game.playMinutes) ++timedTitles;
            }
        }
        DrawRoundedRect(24, 40, 352, 110, 14, cardBg);
        DrawRoundedOutline(24, 40, 352, 110, 14, 1.2f, cardBorder);
        const auto heading = controller.ActiveProfile().displayName + " · This library";
        DrawTextC2DFit(buf, font, 200, 49, 318, 0.46f, ToC2D(sub), C2D_AlignCenter, heading.c_str());
        const std::string headline = !available ? "Activity unavailable" :
            !activeTitles ? "No recorded activity" : launches ?
                std::to_string(launches) + (launches == 1 ? " launch" : " launches") : "No recorded launches";
        DrawTextC2DFit(buf, font, 200, 74, 320, 0.76f, ToC2D(accInk), C2D_AlignCenter, headline.c_str());
        const auto caption = !available ? "Check the profile and SD card." :
            !minutes ? "Play time unavailable" : "Only reported play time is included.";
        DrawTextC2DFit(buf, font, 200, 117, 320, 0.43f, ToC2D(sub), C2D_AlignCenter, caption);

        struct SCard { const char* lbl; std::string v; };
        const auto duration = !minutes ? std::string("Unavailable") :
            minutes < 60 ? std::to_string(minutes) + "m" :
            std::to_string(minutes / 60) + "h " + std::to_string(minutes % 60) + "m";
        SCard cards[3] = {
            {"Recorded time", duration},
            {"Active titles", available ? std::to_string(activeTitles) : "—"},
            {"Titles timed", available ? std::to_string(timedTitles) : "—"},
        };
        for (int i = 0; i < 3; ++i) {
            float cx = 24.0f + i * 120.0f;
            DrawRoundedRect(cx, 160, 112, 58, 12, cardBg);
            DrawRoundedOutline(cx, 160, 112, 58, 12, 1.0f, cardBorder);
            DrawTextC2DFit(buf, font, cx + 56, 168, 100.0f, 0.52f, ToC2D(accInk), C2D_AlignCenter, cards[i].v.c_str());
            DrawTextC2D(buf, font, cx + 56, 194, 0.42f, ToC2D(sub), C2D_AlignCenter, cards[i].lbl);
        }
    } else if (st.view == AppView::GameNotes) {
        DrawRoundedRect(32, 42, 336, 164, 16, cardBg);
        DrawRoundedOutline(32, 42, 336, 164, 16, 1.2f, cardBorder);
        // Dot-grid paper preview + strokes scaled cleanly into Top Screen overview
        for (int dy = 56; dy < 194; dy += 14) {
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
        DrawTextC2D(buf, font, 200, 212, 0.44f, ToC2D(sub), C2D_AlignCenter, pgStr);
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
            DrawTextC2DFit(buf, font, 200, 168, 360.0f, 0.56f, ToC2D(txt), C2D_AlignCenter, sel->name.c_str());
            DrawTextC2D(buf, font, 200, 194, 0.46f, ToC2D(accInk), C2D_AlignCenter, "Unwrapped & ready to play!");
        } else {
            float gw = 68.0f * gf.scaleX;
            float gh = 64.0f * gf.scaleY;
            DrawRoundedRect(200.0f - gw * 0.5f + px.heroShiftX, 94.0f - gh * 0.5f + px.heroShiftY, gw, gh, 12, C2D_Color32(255, 224, 240, 255));
            C2D_DrawRectSolid(200.0f - 5.0f + px.heroShiftX, 94.0f - gh * 0.5f + px.heroShiftY, 0.5f, 10, gh, C2D_Color32(255, 111, 168, 255));
            C2D_DrawRectSolid(200.0f - gw * 0.5f + px.heroShiftX, 94.0f - 4.0f + px.heroShiftY, 0.5f, gw, 8, C2D_Color32(255, 111, 168, 255));
            DrawTextC2D(buf, font, 200, 166, 0.56f, ToC2D(txt), C2D_AlignCenter, "A New Gift Awaits!");
            DrawTextC2D(buf, font, 200, 192, 0.44f, ToC2D(sub), C2D_AlignCenter, "Tap below to unwrap with Aura particles");
        }
    } else if (st.view == AppView::SystemSheet) {
        DrawRoundedRect(20, 34, 360, 192, 16, cardBg);
        DrawRoundedOutline(20, 34, 360, 192, 16, 1.2f, cardBorder);
        DrawTextC2D(buf, font, 36, 44, 0.54f, ToC2D(txt), C2D_AlignLeft, aura::Tr(controller.CurrentLocale(), aura::UiStr::System));

        DrawTextC2DFit(buf, font, 364, 46, 184.0f, 0.44f, ToC2D(accInk), C2D_AlignRight,
            "Aura " AURA_RELEASE_VERSION);

        std::string modelLine = std::string("Hardware: ") +
            (st.hw.isNew3ds ? "New 3DS / 2DS XL (804 MHz)" : "Old 3DS / 2DS (268 MHz)") +
            " · LRU " + std::to_string(st.hw.iconCacheBudget);
        DrawTextC2DFit(buf, font, 36, 72, 328.0f, 0.42f, ToC2D(accInk), C2D_AlignLeft, modelLine.c_str());

        std::string pwrLine = "Power: " + std::to_string(st.batteryLevel) + "/4" +
            (st.isCharging ? " (Charging)" : " (Battery)") +
            " · Wi-Fi: " + (st.wifiConnected ? st.localIp : "Offline");
        DrawTextC2DFit(buf, font, 36, 98, 328.0f, 0.42f, ToC2D(sub), C2D_AlignLeft, pwrLine.c_str());

        std::string sdLine = "SD Card: Free " + AuraController::FormatBytesHuman(st.storage.freeBytes) +
            " / " + AuraController::FormatBytesHuman(st.storage.totalBytes) +
            (st.sdClusterSize > 0 ? (" · " + std::to_string(st.sdClusterSize / 1024) + "K") : "");
        DrawTextC2DFit(buf, font, 36, 124, 328.0f, 0.42f, ToC2D(sub), C2D_AlignLeft, sdLine.c_str());

        std::string cfwLine = std::string("CFW: ") +
            (st.hasHbldr ? "Luma3DS hb:ldr Active (.3dsx)" : "APT Chainloader Only");
        DrawTextC2DFit(buf, font, 36, 150, 328.0f, 0.42f, ToC2D(sub), C2D_AlignLeft, cfwLine.c_str());

        std::string titleLine = "Library: " + std::to_string(st.library.size()) +
            " titles · Orphans: " + std::to_string(st.lastOrphanReport.orphanUserTickets);
        DrawTextC2DFit(buf, font, 36, 176, 328.0f, 0.42f, ToC2D(sub), C2D_AlignLeft, titleLine.c_str());

        DrawTextC2DFit(buf, font, 36, 200, 328.0f, 0.40f,
            st.settings.kioskMode ? C2D_Color32(235, 168, 52, 255) : ToC2D(sub), C2D_AlignLeft,
            st.settings.kioskMode
                ? "Guest Lock: ON (unlockable locally)"
                : "Guest Lock: OFF (local toggle)");
    } else if (st.view == AppView::QuarantinePicker) {
        DrawRoundedRect(22, 34, 356, 180, 16, cardBg);
        DrawRoundedOutline(22, 34, 356, 180, 16, 1.5f, C2D_Color32(245, 168, 48, 240));
        DrawTextC2D(buf, font, 200, 44, 0.54f, ToC2D(txt), C2D_AlignCenter, "Quarantined 3DS Save");
        DrawTextC2D(buf, font, 200, 72, 0.42f, C2D_Color32(245, 168, 48, 255), C2D_AlignCenter,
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
            DrawTextC2DFit(buf, font, 200, 102, 324.0f, 0.50f, ToC2D(txt), C2D_AlignCenter, titleName.c_str());
            DrawTextC2DFit(buf, font, 200, 130, 324.0f, 0.42f, ToC2D(sub), C2D_AlignCenter,
                ("ID: " + q.titleIdHex + (q.timestamp.empty() ? "" : (" · " + q.timestamp))).c_str());
        }
        DrawTextC2DFit(buf, font, 200, 160, 324.0f, 0.42f, ToC2D(accInk), C2D_AlignCenter,
            "Pick which profile owns this save");
        DrawTextC2DFit(buf, font, 200, 184, 324.0f, 0.40f, ToC2D(sub), C2D_AlignCenter,
            "Other profiles remain safely isolated.");
    } else if (!sel && (st.view == AppView::HomeGrid || st.view == AppView::BannerList ||
                       st.view == AppView::CoverFlow)) {
        const bool empty = st.library.empty();
        DrawTextC2DFit(buf, font, 200, 90, 352, 0.58f, ToC2D(txt), C2D_AlignCenter,
            st.libraryScanFailed ? "Library scan incomplete" : empty ? "Your library is empty" : "No matching titles");
        DrawTextC2DFit(buf, font, 200, 122, 352, 0.43f, ToC2D(sub), C2D_AlignCenter,
            st.libraryScanFailed ? "Check the SD card and restart Aura." :
            empty ? "Insert a game card or add games with Aura Lens." : "Choose Show all to clear filters, search and shelf.");
    } else if (sel && st.view != AppView::ProfilePicker && st.view != AppView::Memories) {
        // Default Hero Stage: Floating Glass Prism Case + Frosted Widescreen Metadata Card
        float bob = st.settings.reducedMotion ? 0.0f : (std::sin(st.floatTimeSec * 2.2f) * 3.5f);
        DrawGlassPrismCase(*sel, 200.0f + px.heroShiftX, 72.0f + bob + px.heroShiftY, 84.0f, 74.0f, light, st.floatTimeSec, st.tiltX, st.tiltY, true, iconCache, buf, font);

        DrawRoundedRect(20, 144, 360, 80, 14, cardBg);
        DrawRoundedOutline(20, 144, 360, 80, 14, hc ? 1.8f : 1.1f, cardBorder);
        DrawIconTileContent(*sel, 32, 160, 48, iconCache, buf, font, st.floatTimeSec);

        const float titleMaxW = sel->favorite ? 196.0f : 216.0f;
        DrawTextC2DFit(buf, font, 92, 152, titleMaxW, 0.54f, ToC2D(txt), C2D_AlignLeft, sel->name.c_str());
        DrawRoundedRect(322, 152, 46, 20, 10, ToC2D(accInk, 50));
        DrawTextInBox(buf, font, 322, 152, 46, 20, 0.42f, ToC2D(accInk), C2D_AlignCenter, PlatformLabel(sel->platform), 3.0f);

        std::string linePub = sel->publisher + " · " + AuraController::FormatBytesHuman(sel->sizeBytes);
        DrawTextC2DFit(buf, font, 92, 175, 274.0f, 0.42f, ToC2D(sub), C2D_AlignLeft, linePub.c_str());

        char stats[96];
        const std::string activity = st.playtimeOverlayLoaded && !st.libraryIsDemo
            ? std::to_string(sel->playCount) + "× · " + AuraController::FormatPlayHours(sel->playMinutes)
            : "Activity unavailable";
        const std::string slot = sel->platform == PlatformKind::NdsSd
            ? " · " + FormatSaveSlotLabel(sel->saveSlot) : "";
        std::snprintf(stats, sizeof(stats), "%s%s", activity.c_str(), slot.c_str());
        const float statsW = (sel->ribbon != aura::BacklogRibbon::None) ? 182.0f : 276.0f;
        DrawRoundedRect(92, 197, statsW, 20, 10, pillBg);
        DrawTextInBox(buf, font, 92, 197, statsW, 20, 0.40f, ToC2D(sub), C2D_AlignLeft, stats, 8.0f);
        if (sel->favorite) {
            DrawHeartGlyph(310, 162, 5.5f, ToC2D(accInk));
        }
        if (sel->ribbon != aura::BacklogRibbon::None) {
            DrawRoundedRect(280, 197, 88, 20, 10, ToC2D(accInk, 50));
            DrawTextInBox(buf, font, 280, 197, 88, 20, 0.40f, ToC2D(accInk), C2D_AlignCenter, aura::BacklogRibbonLabel(sel->ribbon), 4.0f);
        }
        if (st.settings.kioskMode) {
            DrawRoundedRect(20, 28, 92, 18, 9, C2D_Color32(235, 168, 52, 225));
            DrawTextInBox(buf, font, 20, 28, 92, 18, 0.38f, C2D_Color32(28, 18, 8, 255), C2D_AlignCenter, "GUEST LOCK", 4.0f);
        }
        if (st.activeShelfIndex >= 0 && static_cast<size_t>(st.activeShelfIndex) < st.shelves.size()) {
            const auto& sh = st.shelves[static_cast<size_t>(st.activeShelfIndex)];
            float sx = st.settings.kioskMode ? 118.0f : 20.0f;
            DrawRoundedRect(sx, 28, 146, 18, 9, ToC2D(sh.accent, 70));
            DrawTextInBox(buf, font, sx, 28, 146, 18, 0.38f, ToC2D(accInk), C2D_AlignCenter, ("Shelf: " + sh.name).c_str(), 6.0f);
        }
    } else if (st.view == AppView::Memories) {
        DrawRoundedRect(44, 30, 312, 178, 14, cardBg);
        DrawRoundedOutline(44, 30, 312, 178, 14, 1.2f, cardBorder);
        if (st.memories.empty()) {
            DrawTextC2D(buf, font, 200, 106, 0.48f, ToC2D(sub), C2D_AlignCenter, "No Rosalina screenshots found");
        } else {
            const auto& pair = st.memories[st.memoryIndex % st.memories.size()];
            C2D_Image topImg{};
            if (!st.memoryTopRgb565.empty() && iconCache &&
                iconCache->GetOrUploadRgb565_128(0xAE010000ULL ^ st.memoryIndex, st.memoryTopRgb565.data(), 128, 76, topImg)) {
                C2D_ImageTint tint{};
                C2D_PlainImageTint(&tint, C2D_Color32(255, 255, 255, 255), 0.0f);
                C2D_DrawImageAt(topImg, 52.0f, 38.0f, 0.5f, &tint, 296.0f / 128.0f, 162.0f / 76.0f);
            } else {
                DrawTextC2D(buf, font, 200, 106, 0.46f, ToC2D(sub), C2D_AlignCenter, "Missing *_top.bmp");
            }
            DrawTextC2DFit(buf, font, 200, 212, 340.0f, 0.43f, ToC2D(txt), C2D_AlignCenter,
                ("Memory " + std::to_string(st.memoryIndex + 1) + "/" + std::to_string(st.memories.size()) + " · " + pair.stem).c_str());
        }
    } else if (st.view == AppView::ProfilePicker) {
        DrawRoundedRect(30, 34, 340, 178, 16, cardBg);
        DrawRoundedOutline(30, 34, 340, 178, 16, 1.4f, ToC2D(accInk));
        DrawTextC2D(buf, font, 200, 44, 0.54f, ToC2D(txt), C2D_AlignCenter, "Who's playing?");
        DrawTextC2DFit(buf, font, 200, 70, 316.0f, 0.42f, ToC2D(sub), C2D_AlignCenter,
            "Personal themes, favorites and playtime");

        if (!st.profilesManifest.profiles.empty()) {
            size_t idx = std::min(st.profilePickerCursor, st.profilesManifest.profiles.size() - 1);
            const auto& prof = st.profilesManifest.profiles[idx];
            DrawRadialGlow(86, 136, 34, prof.accentColor, 95);
            if (!DrawProfilePortrait(st.portraits, iconCache, idx, prof, 86, 136, 52)) {
                C2D_DrawCircleSolid(86, 136, 0.5f, 24, ToC2D(prof.accentColor, 255));
                const auto initStr = Initial(prof.displayName, 'P');
                DrawTextC2D(buf, font, 86, 124, 0.62f, ToC2D(aura::ContrastOnAccentFill(prof.accentColor)), C2D_AlignCenter, initStr.c_str());
            }

            std::string roleTag = prof.displayName + (prof.isOwner ? " (Owner)" : " (Player)");
            DrawTextC2DFit(buf, font, 124, 106, 232.0f, 0.50f, ToC2D(txt), C2D_AlignLeft, roleTag.c_str());
            std::string thName = prof.themeId;
            if (auto th = aura::FindCanonicalTheme(prof.themeId)) thName = th->name;
            DrawTextC2DFit(buf, font, 124, 132, 232.0f, 0.42f, ToC2D(sub), C2D_AlignLeft,
                ("Theme: " + thName + " · " + prof.backdropFxId).c_str());
            DrawTextC2DFit(buf, font, 124, 156, 232.0f, 0.40f,
                prof.pinCombo.empty() ? ToC2D(sub) : ToC2D(accInk),
                C2D_AlignLeft,
                prof.pinCombo.empty() ? "Kid-Lock PIN: Off" : "Kid-Lock PIN: Set (local)");
            DrawTextC2DFit(buf, font, 200, 186, 316.0f, 0.39f, ToC2D(sub), C2D_AlignCenter,
                "Kid-Lock PIN (convenience only — clearable locally)");
        }
    }

    // Floating Toast Banner
    if (!st.toastText.empty()) {
        DrawRoundedRect(40, 210, 320, 24, 12, light ? C2D_Color32(255, 250, 254, 245) : C2D_Color32(22, 16, 36, 240));
        DrawRoundedOutline(40, 210, 320, 24, 12, 1.2f, ToC2D(accInk));
        DrawTextInBox(buf, font, 40, 210, 320, 24, 0.44f, ToC2D(txt), C2D_AlignCenter, st.toastText.c_str(), 10.0f);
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
        DrawRoundedRect(8, 4, 80, 22, 11, cardBg);
        DrawRoundedOutline(8, 4, 80, 22, 11, 1.1f, ToC2D(prof.accentColor, 195));
        C2D_DrawCircleSolid(18, 15, 0.5f, 6.0f, ToC2D(prof.accentColor, 255));
        DrawTextInBox(buf, font, 26, 4, 58, 22, 0.42f, ToC2D(txt), C2D_AlignLeft, prof.displayName.c_str(), 2.0f);
    };
    auto drawBottomDock = [&]() {
        const char* cta = !sel ? (st.library.empty() ? "No titles" : "Show all") :
            sel->giftWrapped ? "Unwrap Gift" : aura::Tr(loc, aura::UiStr::Launch);
        DrawRoundedRect(10, 204, 118, 30, 15, st.library.empty() ? pillBg : ToC2D(accInk));
        DrawTextInBox(buf, font, 10, 204, 118, 30, 0.48f, ToC2D(st.library.empty() ? sub : onAcc), C2D_AlignCenter, cta, 8.0f);

        bool hasSearch = !st.searchQuery.empty();
        DrawRoundedRect(134, 204, 54, 30, 15, hasSearch ? ToC2D(accInk, 55) : cardBg);
        DrawRoundedOutline(134, 204, 54, 30, 15, 1.0f, cardBorder);
        DrawTextInBox(buf, font, 134, 204, 54, 30, 0.43f, hasSearch ? ToC2D(accInk) : ToC2D(txt), C2D_AlignCenter, hasSearch ? "Clr" : "Find", 4.0f);

        bool hasShelf = (st.activeShelfIndex >= 0);
        DrawRoundedRect(194, 204, 56, 30, 15, hasShelf ? ToC2D(accInk, 55) : cardBg);
        DrawRoundedOutline(194, 204, 56, 30, 15, 1.0f, cardBorder);
        DrawTextInBox(buf, font, 194, 204, 56, 30, 0.43f, hasShelf ? ToC2D(accInk) : ToC2D(txt), C2D_AlignCenter, "Shelf", 4.0f);

        DrawRoundedRect(256, 204, 54, 30, 15, cardBg);
        DrawRoundedOutline(256, 204, 54, 30, 15, st.settings.highContrast ? 1.8f : 1.0f, cardBorder);
        DrawTextInBox(buf, font, 256, 204, 54, 30, 0.43f, ToC2D(sel ? txt : sub), C2D_AlignCenter, aura::Tr(loc, aura::UiStr::Options), 4.0f);
    };

    if (st.view == AppView::HomeGrid) {
        drawTopLeftAvatarBadge();
        // Spacious cycleable filter pill + CIA | Hub | UI shortcuts
        const char* fLabels[6] = {"Filter: All", "Filter: 3DS", "Filter: DS", "Filter: Fav", "Filter: Play", "Filter: Log"};
        const int fIdx = std::clamp(static_cast<int>(st.filter), 0, 5);
        const bool filtered = (fIdx != 0);
        DrawRoundedRect(92, 4, 88, 22, 11, filtered ? ToC2D(accInk, 56) : pillBg);
        DrawRoundedOutline(92, 4, 88, 22, 11, 1.0f, filtered ? ToC2D(accInk, 210) : cardBorder);
        DrawTextInBox(buf, font, 92, 4, 88, 22, 0.41f, filtered ? ToC2D(accInk) : ToC2D(txt), C2D_AlignCenter, fLabels[fIdx], 5.0f);

        DrawRoundedRect(184, 4, 40, 22, 11, pillBg);
        DrawTextInBox(buf, font, 184, 4, 40, 22, 0.42f, ToC2D(txt), C2D_AlignCenter, "CIA", 3.0f);
        DrawRoundedRect(228, 4, 42, 22, 11, pillBg);
        DrawTextInBox(buf, font, 228, 4, 42, 22, 0.42f, ToC2D(txt), C2D_AlignCenter, "Hub", 3.0f);
        DrawRoundedRect(274, 4, 38, 22, 11, pillBg);
        DrawTextInBox(buf, font, 274, 4, 38, 22, 0.42f, ToC2D(txt), C2D_AlignCenter, "UI", 3.0f);

        // 4x3 borderless icon grid
        float scrollY = st.scroller.Offset();
        for (size_t fi = 0; fi < st.filteredIndices.size(); ++fi) {
            size_t col = fi % LibraryGrid::columns;
            float ix = 22.0f + col * 72.0f;
            float iy = LibraryGrid::TileY(fi, scrollY);
            if (!LibraryGrid::Visible(iy)) continue;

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
                DrawRoundedRect(ix + 1, iy + 1, 24, 13, 5, ribCol);
                const char* tag = (item.ribbon == aura::BacklogRibbon::Completed100)
                    ? "100"
                    : (item.ribbon == aura::BacklogRibbon::Playing ? "PLY"
                       : (item.ribbon == aura::BacklogRibbon::Beaten ? "WIN" : "LOG"));
                DrawTextInBox(buf, font, ix + 1, iy + 1, 24, 13, 0.34f, C2D_Color32(20, 16, 28, 255), C2D_AlignCenter, tag, 1.0f);
            }
        }
        drawBottomDock();
    } else if (st.view == AppView::CoverFlow) {
        drawTopLeftAvatarBadge();
        DrawRoundedRect(96, 4, 216, 22, 11, pillBg);
        DrawRoundedOutline(96, 4, 216, 22, 11, 1.0f, cardBorder);
        DrawTextInBox(buf, font, 96, 4, 216, 22, 0.40f, ToC2D(sub), C2D_AlignCenter, "Layout: CoverFlow · Tap", 6.0f);
        DrawRoundedRect(14, 68, 292, 108, 14, cardBg);
        DrawRoundedOutline(14, 68, 292, 108, 14, 1.0f, cardBorder);
        if (sel) {
            DrawTextC2DFit(buf, font, 160, 82, 268.0f, 0.52f, ToC2D(txt), C2D_AlignCenter, sel->name.c_str());
        }
        DrawRoundedRect(28, 122, 112, 34, 17, pillBg);
        DrawRoundedOutline(28, 122, 112, 34, 17, 1.0f, cardBorder);
        DrawTextInBox(buf, font, 28, 122, 112, 34, 0.46f, ToC2D(txt), C2D_AlignCenter, "< Prev", 6.0f);
        DrawRoundedRect(180, 122, 112, 34, 17, pillBg);
        DrawRoundedOutline(180, 122, 112, 34, 17, 1.0f, cardBorder);
        DrawTextInBox(buf, font, 180, 122, 112, 34, 0.46f, ToC2D(txt), C2D_AlignCenter, "Next >", 6.0f);
        drawBottomDock();
    } else if (st.view == AppView::BannerList) {
        drawTopLeftAvatarBadge();
        DrawRoundedRect(96, 4, 216, 22, 11, pillBg);
        DrawRoundedOutline(96, 4, 216, 22, 11, 1.0f, cardBorder);
        DrawTextInBox(buf, font, 96, 4, 216, 22, 0.40f, ToC2D(sub), C2D_AlignCenter, "Layout: List · Tap/Swipe", 6.0f);
        size_t start = (st.selectedFilteredIdx / 4) * 4;
        for (size_t r = 0; r < 4 && (start + r) < st.filteredIndices.size(); ++r) {
            size_t fi = start + r;
            const auto& item = st.library[st.filteredIndices[fi]];
            bool focused = (fi == st.selectedFilteredIdx);
            float ry = 30.0f + r * 43.0f;
            DrawRoundedRect(12, ry, 296, 40, 11, focused ? ToC2D(accInk, 48) : cardBg);
            if (focused) DrawRoundedOutline(12, ry, 296, 40, 11, 1.5f, ToC2D(accInk));
            DrawIconTileContent(item, 18, ry + 4.0f, 32, iconCache, buf, font, st.floatTimeSec);
            DrawTextC2DFit(buf, font, 58, ry + 3, 200.0f, 0.46f, ToC2D(txt), C2D_AlignLeft, item.name.c_str());
            DrawTextC2DFit(buf, font, 58, ry + 21, 200.0f, 0.40f, ToC2D(sub), C2D_AlignLeft, item.publisher.c_str());
            DrawTextC2D(buf, font, 298, ry + 11, 0.40f, ToC2D(accInk), C2D_AlignRight, PlatformLabel(item.platform));
        }
        drawBottomDock();
    } else if (st.view == AppView::GameDrawer && sel) {
        DrawRoundedRect(14, 6, 292, 228, 14, cardBg);
        DrawRoundedOutline(14, 6, 292, 228, 14, 1.2f, cardBorder);
        DrawTextC2DFit(buf, font, 26, 14, 228.0f, 0.50f, ToC2D(txt), C2D_AlignLeft, sel->name.c_str());
        DrawRoundedRect(262, 12, 34, 22, 11, pillBg);
        DrawTextInBox(buf, font, 262, 12, 34, 22, 0.42f, ToC2D(sub), C2D_AlignCenter, "B", 2.0f);

        const bool hasBadge = HasGameDrawerCtrBadge(st);
        if (hasBadge) {
            if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::Eligible) {
                std::string badge = "Save Owner: " + st.selectedCtrSaveInfo.ownerDisplay;
                DrawRoundedRect(26, 37, 270, 19, 9, ToC2D(accInk, 48));
                DrawRoundedOutline(26, 37, 270, 19, 9, 1.0f, ToC2D(accInk, 190));
                DrawTextInBox(buf, font, 26, 37, 270, 19, 0.39f, ToC2D(accInk), C2D_AlignCenter, badge.c_str(), 8.0f);
            } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::DuplicateUnsupported) {
                DrawRoundedRect(26, 37, 270, 19, 9, pillBg);
                DrawRoundedOutline(26, 37, 270, 19, 9, 1.0f, cardBorder);
                DrawTextInBox(buf, font, 26, 37, 270, 19, 0.39f, ToC2D(sub), C2D_AlignCenter, "3DS Save Swap Unsupported", 8.0f);
            } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::UninitializedSave) {
                DrawRoundedRect(26, 37, 270, 19, 9, pillBg);
                DrawRoundedOutline(26, 37, 270, 19, 9, 1.0f, cardBorder);
                DrawTextInBox(buf, font, 26, 37, 270, 19, 0.39f, ToC2D(sub), C2D_AlignCenter, "Save Uninitialized (Launch Once)", 8.0f);
            } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::AccessOrStorageError) {
                DrawRoundedRect(26, 37, 270, 19, 9, C2D_Color32(215, 72, 96, 55));
                DrawRoundedOutline(26, 37, 270, 19, 9, 1.0f, C2D_Color32(235, 72, 96, 220));
                DrawTextInBox(buf, font, 26, 37, 270, 19, 0.39f, C2D_Color32(255, 130, 145, 255), C2D_AlignCenter, "Save Archive Access Error", 8.0f);
            } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::RecoveryPending) {
                DrawRoundedRect(26, 37, 270, 19, 9, C2D_Color32(245, 168, 48, 55));
                DrawRoundedOutline(26, 37, 270, 19, 9, 1.0f, C2D_Color32(245, 168, 48, 220));
                DrawTextInBox(buf, font, 26, 37, 270, 19, 0.39f, C2D_Color32(245, 188, 88, 255), C2D_AlignCenter, "Save Recovery Pending", 8.0f);
            } else {
                const char* lbl = (sel->platform == PlatformKind::Slot1Cart || sel->mediaType == 2 || sel->mediaType == 0)
                    ? "Cart / Shared Save"
                    : "Shared Save";
                DrawRoundedRect(26, 37, 270, 19, 9, pillBg);
                DrawRoundedOutline(26, 37, 270, 19, 9, 1.0f, cardBorder);
                DrawTextInBox(buf, font, 26, 37, 270, 19, 0.39f, ToC2D(sub), C2D_AlignCenter, lbl, 8.0f);
            }
        }

        if (!st.drawerDetailsOpen) {
            const GameDrawerLayout lay = ComputeGameDrawerLayout(hasBadge);
            DrawRoundedRect(24, lay.launchY, 272, lay.launchH, 12, ToC2D(accInk));
            DrawTextInBox(buf, font, 24, lay.launchY, 272, lay.launchH, 0.46f, ToC2D(onAcc), C2D_AlignCenter, "Launch Title (A)", 8.0f);

            char ribLine[48];
            std::snprintf(ribLine, sizeof(ribLine), "Ribbon: %s (Tap)", aura::BacklogRibbonLabel(sel->ribbon));
            std::string shelfRow = "Shelf: " + controller.SelectedShelfLabel();
            const char* rows[5] = {
                sel->favorite ? "Favorite: Pinned (X)" : "Favorite: Off (X)",
                ribLine,
                shelfRow.c_str(),
                sel->platform == PlatformKind::Slot1Cart ? "Game card (Slot-1)" :
                sel->platform == PlatformKind::NdsSd ? "DS loader: nds-bootstrap" :
                sel->platform == PlatformKind::Homebrew ? "Homebrew (.3dsx)" : "Installed on SD card",
                "(i) Saves, IDs & Uninstall >",
            };

            for (int r = 0; r < 5; ++r) {
                float ry = lay.rowStartY + r * lay.rowStep;
                if (r == 2) {
                    DrawRoundedRect(24, ry, 202, lay.rowH, 10, pillBg);
                    DrawTextInBox(buf, font, 24, ry, 202, lay.rowH, 0.42f, ToC2D(txt), C2D_AlignLeft, rows[r], 10.0f);
                    DrawRoundedRect(232, ry, 64, lay.rowH, 10, ToC2D(accInk, 52));
                    DrawTextInBox(buf, font, 232, ry, 64, lay.rowH, 0.42f, ToC2D(accInk), C2D_AlignCenter, "+New", 4.0f);
                } else if (r == 3 && CanAddMinutes(st, sel)) {
                    DrawRoundedRect(24, ry, 148, lay.rowH, 10, pillBg);
                    DrawTextInBox(buf, font, 24, ry, 148, lay.rowH, 0.39f, ToC2D(txt), C2D_AlignLeft, rows[r], 8.0f);
                    DrawRoundedRect(178, ry, 118, lay.rowH, 10, ToC2D(accInk, 52));
                    DrawTextInBox(buf, font, 178, ry, 118, lay.rowH, 0.39f, ToC2D(accInk), C2D_AlignCenter, "Add time (START)", 4.0f);
                } else {
                    DrawRoundedRect(24, ry, 272, lay.rowH, 10, pillBg);
                    DrawTextInBox(buf, font, 24, ry, 272, lay.rowH, 0.42f, (r == 4 ? ToC2D(accInk) : ToC2D(txt)), C2D_AlignLeft, rows[r], 10.0f);
                }
            }
        } else {
            bool canTransferDsSave = (sel->platform == PlatformKind::NdsSd && st.profilesManifest.profiles.size() >= 2);
            const float detTopY = hasBadge ? 60.0f : 40.0f;
            DrawRoundedRect(24, detTopY, 170, 22, 10, pillBg);
            DrawTextInBox(buf, font, 24, detTopY, 170, 22, 0.41f, ToC2D(accInk), C2D_AlignCenter, "< Back to Options", 6.0f);

            const auto identity = !sel->ndsPath.empty() ? sel->ndsPath :
                !sel->homebrewPath.empty() ? sel->homebrewPath :
                IsDsCartridge(*sel) ? "Slot-1 DS cartridge" : "Title ID: " + aura::FormatTitleIdHex(sel->titleId);
            DrawTextC2DFit(buf, font, 26, detTopY + 26, 268.0f, 0.40f, ToC2D(sub), C2D_AlignLeft, identity.c_str());
            DrawTextC2DFit(buf, font, 26, detTopY + 42, 268.0f, 0.40f, ToC2D(sub), C2D_AlignLeft,
                ("Code: " + sel->productCode + (sel->platform == PlatformKind::NdsSd
                    ? " · " + FormatSaveSlotLabel(sel->saveSlot) : "")).c_str());

            if (canTransferDsSave) {
                DrawTextC2DFit(buf, font, 26, detTopY + 58, 268.0f, 0.40f, ToC2D(sub), C2D_AlignLeft,
                    ("Size: " + AuraController::FormatBytesHuman(sel->sizeBytes)).c_str());

                const float bY = detTopY + 78.0f;
                DrawRoundedRect(24, bY, 130, 24, 10, ToC2D(accInk));
                DrawTextInBox(buf, font, 24, bY, 130, 24, 0.41f, ToC2D(onAcc), C2D_AlignCenter, "Backup Save", 4.0f);
                DrawRoundedRect(162, bY, 134, 24, 10, pillBg);
                DrawTextInBox(buf, font, 162, bY, 134, 24, 0.41f, ToC2D(txt), C2D_AlignCenter, "Restore Save...", 4.0f);

                DrawRoundedRect(24, bY + 28, 130, 24, 10, ToC2D(accInk, 50));
                DrawTextInBox(buf, font, 24, bY + 28, 130, 24, 0.40f, ToC2D(accInk), C2D_AlignCenter, "Copy -> Next", 4.0f);
                DrawRoundedRect(162, bY + 28, 134, 24, 10, pillBg);
                DrawTextInBox(buf, font, 162, bY + 28, 134, 24, 0.40f, ToC2D(txt), C2D_AlignCenter, "Move -> Next", 4.0f);

                u32 delCol = C2D_Color32(215, 72, 96, 225);
                DrawRoundedRect(24, bY + 56, 272, 24, 10, delCol);
                DrawTextInBox(buf, font, 24, bY + 56, 272, 24, 0.42f, C2D_Color32(255, 255, 255, 255), C2D_AlignCenter, "Uninstall Title", 6.0f);
            } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::Eligible) {
                std::string sizeOwner = "Size: " + AuraController::FormatBytesHuman(sel->sizeBytes) +
                    " · Save: " + st.selectedCtrSaveInfo.ownerDisplay;
                DrawTextC2DFit(buf, font, 26, detTopY + 58, 268.0f, 0.40f, ToC2D(accInk), C2D_AlignLeft, sizeOwner.c_str());

                const float bY = detTopY + 78.0f;
                DrawRoundedRect(24, bY, 130, 25, 10, ToC2D(accInk));
                DrawTextInBox(buf, font, 24, bY, 130, 25, 0.42f, ToC2D(onAcc), C2D_AlignCenter, "Backup Save", 4.0f);
                DrawRoundedRect(162, bY, 134, 25, 10, pillBg);
                DrawTextInBox(buf, font, 162, bY, 134, 25, 0.42f, ToC2D(txt), C2D_AlignCenter, "Restore Save...", 4.0f);

                const auto& actProf = controller.ActiveProfile();
                std::string swapLbl = (st.selectedCtrSaveInfo.ownerUid == actProf.uid8)
                    ? ("Swap 3DS Save (" + actProf.displayName + ")")
                    : ("Swap 3DS Save -> " + actProf.displayName);
                DrawRoundedRect(24, bY + 30, 272, 25, 10, ToC2D(accInk, 54));
                DrawRoundedOutline(24, bY + 30, 272, 25, 10, 1.0f, ToC2D(accInk, 210));
                DrawTextInBox(buf, font, 24, bY + 30, 272, 25, 0.42f, ToC2D(accInk), C2D_AlignCenter, swapLbl.c_str(), 6.0f);

                u32 delCol = C2D_Color32(215, 72, 96, 225);
                DrawRoundedRect(24, bY + 60, 272, 25, 10, delCol);
                DrawTextInBox(buf, font, 24, bY + 60, 272, 25, 0.42f, C2D_Color32(255, 255, 255, 255), C2D_AlignCenter, "Uninstall Title", 6.0f);
            } else {
                std::string noteLine = "Size: " + AuraController::FormatBytesHuman(sel->sizeBytes);
                u32 noteCol = ToC2D(sub);
                if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::DuplicateUnsupported) {
                    noteLine = "Swap Unsupported (duplicateData=off)";
                } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::UninitializedSave) {
                    noteLine = "Save uninitialized (launch once first)";
                } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::AccessOrStorageError) {
                    noteLine = "Save archive access error (swap blocked)";
                    noteCol = C2D_Color32(255, 130, 145, 255);
                } else if (st.selectedCtrSaveInfo.status == CtrSaveSwapStatus::RecoveryPending) {
                    noteLine = "Save recovery pending — resolve first";
                    noteCol = C2D_Color32(245, 188, 88, 255);
                }
                DrawTextC2DFit(buf, font, 26, detTopY + 58, 268.0f, 0.40f, noteCol, C2D_AlignLeft, noteLine.c_str());

                const float bY = detTopY + 84.0f;
                DrawRoundedRect(24, bY, 130, 26, 11, ToC2D(accInk));
                DrawTextInBox(buf, font, 24, bY, 130, 26, 0.42f, ToC2D(onAcc), C2D_AlignCenter, "Backup Save", 4.0f);
                DrawRoundedRect(162, bY, 134, 26, 11, pillBg);
                DrawTextInBox(buf, font, 162, bY, 134, 26, 0.42f, ToC2D(txt), C2D_AlignCenter, "Restore Save...", 4.0f);

                u32 delCol = C2D_Color32(215, 72, 96, 225);
                DrawRoundedRect(24, bY + 34, 272, 26, 11, delCol);
                DrawTextInBox(buf, font, 24, bY + 34, 272, 26, 0.43f, C2D_Color32(255, 255, 255, 255), C2D_AlignCenter, "Uninstall Title", 6.0f);
            }
        }
    } else if (st.view == AppView::AuraInstaller) {
        const char* tabs[3] = {"SD .cia", "QR & URL", "Air Sync"};
        for (int i = 0; i < 3; ++i) {
            bool on = static_cast<int>(st.installerTab) == i;
            float tx = 10.0f + i * 80.0f;
            DrawRoundedRect(tx, 6, 76, 24, 12, on ? ToC2D(accInk) : pillBg);
            DrawTextInBox(buf, font, tx, 6, 76, 24, 0.42f, on ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, tabs[i], 4.0f);
        }
        DrawRoundedRect(254, 6, 56, 24, 12, pillBg);
        DrawTextInBox(buf, font, 254, 6, 56, 24, 0.42f, ToC2D(txt), C2D_AlignCenter, "Done", 4.0f);

        if (st.installerTab == InstallerTab::SdCia) {
            const bool hasRec = !st.pendingRecoveryTitles.empty();
            if (hasRec) {
                DrawRoundedRect(12, 34, 296, 22, 10, C2D_Color32(245, 168, 48, 220));
                std::string recMsg = "Interrupted import (" + std::to_string(st.pendingRecoveryTitles.size()) + ") — Tap to clear";
                DrawTextInBox(buf, font, 12, 34, 296, 22, 0.40f, C2D_Color32(28, 18, 8, 255), C2D_AlignCenter, recMsg.c_str(), 6.0f);
            }
            const float yStart = hasRec ? 60.0f : 38.0f;
            const float rowStep = hasRec ? 45.0f : 49.0f;
            const float rowH = hasRec ? 41.0f : 45.0f;
            if (st.ciaFiles.empty()) {
                DrawRoundedRect(16, yStart + 6, 288, 140, 12, cardBg);
                DrawTextInBox(buf, font, 16, yStart + 6, 288, 140, 0.46f, ToC2D(sub), C2D_AlignCenter, "No .cia files in sdmc:/cias/", 8.0f);
            } else {
                const size_t totalPages = std::max<size_t>(1, (st.ciaFiles.size() + 2) / 3);
                const size_t page = std::min(st.sdCiaPage, totalPages - 1);
                const size_t startIdx = page * 3;
                for (size_t i = 0; i < 3 && (startIdx + i) < st.ciaFiles.size(); ++i) {
                    const auto& cf = st.ciaFiles[startIdx + i];
                    float ry = yStart + i * rowStep;
                    DrawRoundedRect(12, ry, 296, rowH, 11, cardBg);
                    DrawRoundedOutline(12, ry, 296, rowH, 11, 1.0f, cardBorder);
                    DrawTextC2DFit(buf, font, 22, ry + 4, 154.0f, 0.45f, ToC2D(txt), C2D_AlignLeft, cf.displayName.c_str());
                    DrawTextC2D(buf, font, 22, ry + rowH - 18, 0.39f, ToC2D(sub), C2D_AlignLeft, AuraController::FormatBytesHuman(cf.sizeBytes).c_str());
                    DrawRoundedRect(182, ry + (rowH - 26.0f) * 0.5f, 60, 26, 13, ToC2D(accInk));
                    DrawTextInBox(buf, font, 182, ry + (rowH - 26.0f) * 0.5f, 60, 26, 0.41f, ToC2D(onAcc), C2D_AlignCenter, "Install", 3.0f);
                    DrawRoundedRect(246, ry + (rowH - 26.0f) * 0.5f, 54, 26, 13, pillBg);
                    DrawTextInBox(buf, font, 246, ry + (rowH - 26.0f) * 0.5f, 54, 26, 0.41f, ToC2D(txt), C2D_AlignCenter, "+Del", 3.0f);
                }
                if (totalPages > 1) {
                    DrawRoundedRect(12, 202, 96, 28, 14, pillBg);
                    DrawTextInBox(buf, font, 12, 202, 96, 28, 0.42f, ToC2D(txt), C2D_AlignCenter, "< Prev", 4.0f);
                    char pBuf[24];
                    std::snprintf(pBuf, sizeof(pBuf), "%zu / %zu", page + 1, totalPages);
                    DrawTextInBox(buf, font, 112, 202, 96, 28, 0.42f, ToC2D(sub), C2D_AlignCenter, pBuf, 2.0f);
                    DrawRoundedRect(212, 202, 96, 28, 14, pillBg);
                    DrawTextInBox(buf, font, 212, 202, 96, 28, 0.42f, ToC2D(txt), C2D_AlignCenter, "Next >", 4.0f);
                }
            }
        } else if (st.installerTab == InstallerTab::QrUrl) {
            DrawRoundedRect(14, 44, 292, 150, 14, cardBg);
            DrawRoundedOutline(14, 44, 292, 150, 14, 1.0f, cardBorder);
            DrawTextC2D(buf, font, 160, 62, 0.50f, ToC2D(txt), C2D_AlignCenter, "Pinned HTTPS QR Installer");
            DrawTextC2DFit(buf, font, 160, 94, 264.0f, 0.42f, ToC2D(sub), C2D_AlignCenter,
                st.qrCameraActive ? "Scanning live with outer camera..." : "Requires HTTPS + SHA-256 + RomFS CA");
            DrawRoundedRect(46, 134, 228, 34, 17, ToC2D(accInk));
            DrawTextInBox(buf, font, 46, 134, 228, 34, 0.46f, ToC2D(onAcc), C2D_AlignCenter,
                st.qrCameraActive ? "Stop QR Camera" : "Start QR Camera", 6.0f);
        } else {
            if (!st.secureKey.empty()) {
                DrawRoundedRect(14, 42, 292, 176, 14, cardBg);
                DrawTextC2D(buf, font, 160, 49, 0.48f, ToC2D(txt), C2D_AlignCenter, "Secure Air Sync");
                auto address = st.localIp + ":5002";
                DrawTextC2DFit(buf, font, 160, 72, 270, 0.45f, ToC2D(sub), C2D_AlignCenter, address.c_str());
                DrawTextC2DFit(buf, font, 160, 97, 275, 0.42f, ToC2D(txt), C2D_AlignCenter, st.secureKey.c_str());
                DrawTextC2DFit(buf, font, 160, 122, 275, 0.39f, ToC2D(sub), C2D_AlignCenter, "Enter this private key only in Aura Lens.");
                DrawTextC2DFit(buf, font, 160, 142, 275, 0.39f, ToC2D(sub), C2D_AlignCenter, "Keep open until all transfers finish.");
                DrawRoundedRect(40, 170, 240, 36, 16, pillBg);
                DrawTextInBox(buf,font,40,170,240,36,0.44f,ToC2D(txt),C2D_AlignCenter,"B   Close Secure Air Sync",5.0f);
            } else {
                DrawRoundedRect(14, 42, 292, 176, 14, cardBg);
                DrawTextC2D(buf,font,160,52,0.49f,ToC2D(txt),C2D_AlignCenter,"Secure Air Sync");
                DrawTextC2DFit(buf,font,160,79,274,0.40f,ToC2D(sub),C2D_AlignCenter,"Back up saves. Sync profiles and homebrew.");
                DrawTextC2DFit(buf,font,160,99,274,0.40f,ToC2D(sub),C2D_AlignCenter,"Review incoming games and artwork here.");
                DrawTextC2DFit(buf,font,160,121,274,0.40f,ToC2D(sub),C2D_AlignCenter,"Keep your private key in Aura Lens.");
                DrawRoundedRect(35, 155, 250, 36, 16, ToC2D(accInk));
                DrawTextInBox(buf,font,35,155,250,36,0.46f,ToC2D(onAcc),C2D_AlignCenter,"Open Secure Air Sync",6.0f);
            }
        }
    } else if (st.view == AppView::LibraryManager) {
        const char* tabs[4] = {"Titles", "Saves", "Tickets", "Space"};
        for (int i = 0; i < 4; ++i) {
            bool on = static_cast<int>(st.libraryTab) == i;
            float tx = 8.0f + i * 60.0f;
            DrawRoundedRect(tx, 6, 56, 24, 12, on ? ToC2D(accInk) : pillBg);
            DrawTextInBox(buf, font, tx, 6, 56, 24, 0.40f, on ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, tabs[i], 2.0f);
        }
        DrawRoundedRect(252, 6, 60, 24, 12, st.showTechIds ? ToC2D(accInk, 55) : pillBg);
        DrawTextInBox(buf, font, 252, 6, 60, 24, 0.40f, st.showTechIds ? ToC2D(accInk) : ToC2D(txt), C2D_AlignCenter, "(i) IDs", 2.0f);

        if (st.libraryTab == LibraryTab::Tickets) {
            DrawRoundedRect(12, 38, 296, 158, 12, cardBg);
            DrawRoundedOutline(12, 38, 296, 158, 12, 1.0f, cardBorder);
            DrawTextC2D(buf, font, 24, 52, 0.48f, ToC2D(txt), C2D_AlignLeft, "Read-Only Orphan Ticket Audit");
            std::string l1 = st.lastOrphanReport.amError
                ? st.lastOrphanReport.errorMessage
                : ("Total tickets: " + std::to_string(st.lastOrphanReport.totalTickets) +
                   " · Orphans: " + std::to_string(st.lastOrphanReport.orphanUserTickets));
            DrawTextC2DFit(buf, font, 24, 84, 272.0f, 0.43f, ToC2D(accInk), C2D_AlignLeft, l1.c_str());
            DrawTextC2DFit(buf, font, 24, 114, 272.0f, 0.41f, ToC2D(sub), C2D_AlignLeft, "Safe read-only mode (no tickets deleted)");
        } else {
            const size_t totalPages = std::max<size_t>(1, (st.library.size() + 2) / 3);
            const size_t page = std::min(st.libraryManagerPage, totalPages - 1);
            const size_t startIdx = page * 3;
            for (size_t i = 0; i < 3 && (startIdx + i) < st.library.size(); ++i) {
                const auto& r = st.library[startIdx + i];
                float ry = 36.0f + i * 47.0f;
                DrawRoundedRect(12, ry, 296, 43, 11, cardBg);
                DrawRoundedOutline(12, ry, 296, 43, 11, 1.0f, cardBorder);
                DrawTextC2DFit(buf, font, 22, ry + 4, 224.0f, 0.46f, ToC2D(txt), C2D_AlignLeft, r.name.c_str());
                std::string subL = st.showTechIds
                    ? (aura::FormatTitleIdHex(r.titleId) + " · " + r.productCode)
                    : (std::string(PlatformLabel(r.platform)) + " · " + AuraController::FormatBytesHuman(r.sizeBytes));
                DrawTextC2DFit(buf, font, 22, ry + 23, 224.0f, 0.40f, ToC2D(sub), C2D_AlignLeft, subL.c_str());
                DrawTextC2D(buf, font, 298, ry + 13, 0.42f, ToC2D(accInk), C2D_AlignRight, "Open >");
            }
            if (totalPages > 1) {
                DrawRoundedRect(12, 179, 96, 22, 11, pillBg);
                DrawTextInBox(buf, font, 12, 179, 96, 22, 0.40f, ToC2D(txt), C2D_AlignCenter, "< Prev", 3.0f);
                char pgBuf[24];
                std::snprintf(pgBuf, sizeof(pgBuf), "%zu / %zu", page + 1, totalPages);
                DrawTextInBox(buf, font, 112, 179, 96, 22, 0.40f, ToC2D(sub), C2D_AlignCenter, pgBuf, 2.0f);
                DrawRoundedRect(212, 179, 96, 22, 11, pillBg);
                DrawTextInBox(buf, font, 212, 179, 96, 22, 0.40f, ToC2D(txt), C2D_AlignCenter, "Next >", 3.0f);
            }
        }
        DrawRoundedRect(12, 206, 296, 26, 13, pillBg);
        DrawTextInBox(buf, font, 12, 206, 296, 26, 0.42f, ToC2D(txt), C2D_AlignCenter, "Inspect Orphan Tickets (Read-Only)", 6.0f);
    } else if (st.view == AppView::GiftUnwrap) {
        bool unwrapped = (st.giftSeq.Beat() == aura::GiftBeat::Done);
        DrawRoundedRect(46, 88, 228, 48, 24, ToC2D(accInk));
        DrawTextInBox(buf, font, 46, 88, 228, 48, 0.52f, ToC2D(onAcc), C2D_AlignCenter, unwrapped ? "Wrap Again" : "Tap to Unwrap Gift", 8.0f);
        DrawRoundedRect(76, 194, 168, 30, 15, pillBg);
        DrawTextInBox(buf, font, 76, 194, 168, 30, 0.44f, ToC2D(txt), C2D_AlignCenter, "Return to Home (B)", 6.0f);
    } else if (st.view == AppView::ToolsHub) {
        DrawTextC2D(buf, font, 14, 10, 0.50f, ToC2D(txt), C2D_AlignLeft, "Utilities");
        DrawRoundedRect(110, 6, 72, 24, 12, pillBg);
        DrawTextInBox(buf, font, 110, 6, 72, 24, 0.40f, ToC2D(txt), C2D_AlignCenter, "Memories", 3.0f);
        DrawRoundedRect(186, 6, 66, 24, 12, ToC2D(accInk, 48));
        DrawTextInBox(buf, font, 186, 6, 66, 24, 0.40f, ToC2D(accInk), C2D_AlignCenter, aura::Tr(loc, aura::UiStr::System), 3.0f);
        DrawRoundedRect(256, 6, 54, 24, 12, pillBg);
        DrawTextInBox(buf, font, 256, 6, 54, 24, 0.40f, ToC2D(sub), C2D_AlignCenter, "Close", 3.0f);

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
            DrawRoundedRect(cx - 44.0f, cy - 30.0f, 88.0f, 70.0f, 12.0f, cardBg);
            DrawRoundedOutline(cx - 44.0f, cy - 30.0f, 88.0f, 70.0f, 12.0f, 1.0f, cardBorder);
            C2D_DrawCircleSolid(cx, cy - 6.0f, 0.5f, 16.0f, ToC2D(kTiles[i].col, 64));
            C2D_DrawCircleSolid(cx, cy - 6.0f, 0.5f, 9.5f, ToC2D(kTiles[i].col, 240));
            DrawTextC2DFit(buf, font, cx, cy + 16, 82.0f, 0.43f, ToC2D(txt), C2D_AlignCenter, kTiles[i].title);
        }
    } else if (st.view == AppView::ActivityLog) {
        DrawTextC2D(buf, font, 14, 9, 0.50f, ToC2D(txt), C2D_AlignLeft, "Recorded activity");
        DrawRoundedRect(250, 6, 60, 24, 12, pillBg);
        DrawTextInBox(buf, font, 250, 6, 60, 24, 0.42f, ToC2D(sub), C2D_AlignCenter, "Back", 4.0f);

        auto ranked = controller.GetRankedTitles();
        if (ranked.empty()) {
            const bool available = st.playtimeOverlayLoaded && !st.libraryIsDemo;
            DrawTextC2DFit(buf, font, 160, 102, 280, 0.46f, ToC2D(sub), C2D_AlignCenter,
                available ? "No activity for this profile yet." : "Activity unavailable for this profile.");
        }
        for (size_t r = 0; r < 4 && r < ranked.size(); ++r) {
            const auto& item = st.library[ranked[r]];
            float ry = 36.0f + r * 42.0f;
            DrawRoundedRect(12, ry, 296, 39, 10, cardBg);
            DrawRoundedOutline(12, ry, 296, 39, 10, 1.0f, cardBorder);
            DrawIconTileContent(item, 18, ry + 5.5f, 28, iconCache, buf, font, st.floatTimeSec);
            DrawTextC2DFit(buf, font, 54, ry + 3, 210.0f, 0.45f, ToC2D(txt), C2D_AlignLeft, item.name.c_str());
            DrawTextC2DFit(buf, font, 54, ry + 21, 210.0f, 0.39f, ToC2D(sub), C2D_AlignLeft,
                (AuraController::FormatPlayHours(item.playMinutes) + " · " + std::to_string(item.playCount) +
                 (item.playCount == 1 ? " launch" : " launches")).c_str());
            DrawTextC2D(buf, font, 298, ry + 12, 0.40f, ToC2D(accInk), C2D_AlignRight, ">");
        }
        DrawRoundedRect(12, 206, 296, 26, 13, pillBg);
        DrawTextInBox(buf, font, 12, 206, 296, 26, 0.42f, ToC2D(sub), C2D_AlignCenter, "3DS foreground time + logged minutes", 6.0f);
    } else if (st.view == AppView::GameNotes) {
        for (int p = 0; p < 8; ++p) {
            bool on = (st.activeNotePage == p);
            float px = 6.0f + p * 23.0f;
            DrawRoundedRect(px, 6, 21, 22, 10, on ? ToC2D(accInk) : pillBg);
            char pNum[4];
            std::snprintf(pNum, sizeof(pNum), "%d", p + 1);
            DrawTextInBox(buf, font, px, 6, 21, 22, 0.41f, on ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, pNum, 1.0f);
        }
        DrawRoundedRect(194, 6, 40, 22, 11, pillBg);
        DrawTextInBox(buf, font, 194, 6, 40, 22, 0.40f, ToC2D(txt), C2D_AlignCenter, "Und", 2.0f);
        DrawRoundedRect(238, 6, 36, 22, 11, pillBg);
        DrawTextInBox(buf, font, 238, 6, 36, 22, 0.40f, ToC2D(txt), C2D_AlignCenter, "Clr", 2.0f);
        DrawRoundedRect(278, 6, 34, 22, 11, ToC2D(accInk, 55));
        DrawTextInBox(buf, font, 278, 6, 34, 22, 0.40f, ToC2D(accInk), C2D_AlignCenter, "OK", 2.0f);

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
        for (int c = 0; c < 5; ++c) {
            float sx = 72.0f + c * 44.0f;
            if (st.activePenColor == c) {
                C2D_DrawCircleSolid(sx, 221.0f, 0.5f, 12.0f, ToC2D(accInk));
            }
            C2D_DrawCircleSolid(sx, 221.0f, 0.5f, 9.0f, kPenCols[c]);
        }
    } else if (st.view == AppView::DisplayStudio) {
        DrawRoundedRect(10, 6, 72, 24, 12, st.studioTab == StudioTab::Themes ? ToC2D(accInk) : pillBg);
        DrawTextInBox(buf, font, 10, 6, 72, 24, 0.42f, st.studioTab == StudioTab::Themes ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, "Themes", 3.0f);
        DrawRoundedRect(86, 6, 84, 24, 12, st.studioTab == StudioTab::BackdropFx ? ToC2D(accInk) : pillBg);
        DrawTextInBox(buf, font, 86, 6, 84, 24, 0.42f, st.studioTab == StudioTab::BackdropFx ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, "Backdrop", 3.0f);
        DrawRoundedRect(174, 6, 72, 24, 12, st.studioTab == StudioTab::Motion3D ? ToC2D(accInk) : pillBg);
        DrawTextInBox(buf, font, 174, 6, 72, 24, 0.42f, st.studioTab == StudioTab::Motion3D ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, "3D & UI", 3.0f);
        DrawRoundedRect(250, 6, 60, 24, 12, pillBg);
        DrawTextInBox(buf, font, 250, 6, 60, 24, 0.42f, ToC2D(txt), C2D_AlignCenter, "Done", 3.0f);

        if (st.studioTab == StudioTab::Themes) {
            const auto& themes = aura::CanonicalThemes();
            size_t startIdx = st.studioThemePage * 4;
            for (size_t row = 0; row < 4 && (startIdx + row) < themes.size(); ++row) {
                const auto& th = themes[startIdx + row];
                bool active = (th.id == st.theme.id);
                float ry = 36.0f + row * 41.0f;
                DrawRoundedRect(12, ry, 296, 37, 10, active ? ToC2D(accInk, 48) : cardBg);
                if (active) DrawRoundedOutline(12, ry, 296, 37, 10, 1.5f, ToC2D(accInk));
                DrawRoundedRect(20, ry + 6.5f, 28, 24, 6, ToC2D(th.BackgroundTop(), 255));
                C2D_DrawCircleSolid(38, ry + 18.5f, 0.5f, 5.5f, ToC2D(th.primaryColor, 255));
                DrawTextInBox(buf, font, 54, ry, 248, 37, 0.46f, ToC2D(txt), C2D_AlignLeft, th.name.c_str(), 4.0f);
            }
            DrawRoundedRect(12, 202, 96, 28, 14, pillBg);
            DrawTextInBox(buf, font, 12, 202, 96, 28, 0.42f, ToC2D(txt), C2D_AlignCenter, "< Prev", 4.0f);
            char pInfo[16];
            std::snprintf(pInfo, sizeof(pInfo), "Page %zu/3", st.studioThemePage + 1);
            DrawTextInBox(buf, font, 112, 202, 96, 28, 0.42f, ToC2D(sub), C2D_AlignCenter, pInfo, 2.0f);
            DrawRoundedRect(212, 202, 96, 28, 14, pillBg);
            DrawTextInBox(buf, font, 212, 202, 96, 28, 0.42f, ToC2D(txt), C2D_AlignCenter, "Next >", 4.0f);
        } else if (st.studioTab == StudioTab::BackdropFx) {
            const auto* resolvedFx = controller.ActiveBackdropEffect();
            size_t totalFx = st.backdropEffects.size();
            size_t totalPages = std::max<size_t>(1, (totalFx + 3) / 4);
            size_t startIdx = st.studioFxPage * 4;
            for (size_t row = 0; row < 4 && (startIdx + row) < totalFx; ++row) {
                const auto& fx = st.backdropEffects[startIdx + row];
                bool selected = (fx.spec.id == st.settings.backdropFxId);
                bool activeNow = (resolvedFx && resolvedFx->spec.id == fx.spec.id);
                float ry = 36.0f + row * 41.0f;
                DrawRoundedRect(12, ry, 296, 37, 10, (selected || activeNow) ? ToC2D(accInk, 48) : cardBg);
                if (selected) DrawRoundedOutline(12, ry, 296, 37, 10, 1.5f, ToC2D(accInk));
                C2D_DrawCircleSolid(28, ry + 18.5f, 0.5f, 6.0f, ToC2D(selected ? accInk : st.theme.primaryColor, 225));
                DrawTextC2DFit(buf, font, 42, ry + 3, 256.0f, 0.44f, ToC2D(txt), C2D_AlignLeft, fx.spec.name.c_str());
                std::string meta = std::string(fx.isBuiltIn ? "Built-in" : "SD Drop-in") +
                    " · " + std::to_string(fx.spec.layers.size()) + "L" +
                    (st.settings.reducedMotion && fx.spec.id != "calm" && selected ? " (Paused)" : "");
                DrawTextC2DFit(buf, font, 42, ry + 20, 256.0f, 0.39f, ToC2D(sub), C2D_AlignLeft, meta.c_str());
            }
            DrawRoundedRect(12, 202, 96, 28, 14, pillBg);
            DrawTextInBox(buf, font, 12, 202, 96, 28, 0.42f, ToC2D(txt), C2D_AlignCenter, "< Prev", 4.0f);
            char pInfo[24];
            std::snprintf(pInfo, sizeof(pInfo), "FX %zu/%zu", st.studioFxPage + 1, totalPages);
            DrawTextInBox(buf, font, 112, 202, 96, 28, 0.42f, ToC2D(sub), C2D_AlignCenter, pInfo, 2.0f);
            DrawRoundedRect(212, 202, 96, 28, 14, pillBg);
            DrawTextInBox(buf, font, 212, 202, 96, 28, 0.42f, ToC2D(txt), C2D_AlignCenter, "Next >", 4.0f);
        } else {
            DrawRoundedRect(14, 36, 292, 28, 10, cardBg);
            DrawTextInBox(buf, font, 14, 36, 292, 28, 0.42f, ToC2D(txt), C2D_AlignLeft,
                light ? "Mode: Light (Tap to toggle)" : "Mode: Dark (Tap to toggle)", 10.0f);

            DrawRoundedRect(14, 68, 292, 28, 10, st.settings.autoDayNight ? ToC2D(accInk, 48) : cardBg);
            DrawTextInBox(buf, font, 14, 68, 292, 28, 0.42f, ToC2D(txt), C2D_AlignLeft,
                st.settings.autoDayNight ? "Auto Day/Night (07-19): ON" : "Auto Day/Night (07-19): OFF", 10.0f);

            DrawRoundedRect(14, 100, 142, 28, 10, pillBg);
            DrawTextInBox(buf, font, 14, 100, 142, 28, 0.40f, ToC2D(txt), C2D_AlignCenter, ("Day: " + st.settings.dayThemeId).c_str(), 6.0f);
            DrawRoundedRect(164, 100, 142, 28, 10, pillBg);
            DrawTextInBox(buf, font, 164, 100, 142, 28, 0.40f, ToC2D(txt), C2D_AlignCenter, ("Night: " + st.settings.nightThemeId).c_str(), 6.0f);

            DrawRoundedRect(14, 132, 292, 28, 10, cardBg);
            char dStr[48];
            std::snprintf(dStr, sizeof(dStr), "3D Depth Scale: %u%% (Tap)", static_cast<unsigned>(st.settings.depth3dPercent));
            DrawTextInBox(buf, font, 14, 132, 292, 28, 0.42f, ToC2D(txt), C2D_AlignLeft, dStr, 10.0f);

            DrawRoundedRect(14, 164, 142, 28, 10, st.settings.highContrast ? ToC2D(accInk, 48) : cardBg);
            DrawTextInBox(buf, font, 14, 164, 142, 28, 0.40f, ToC2D(txt), C2D_AlignCenter,
                st.settings.highContrast ? "Contrast: High" : "Contrast: Std", 6.0f);
            DrawRoundedRect(164, 164, 142, 28, 10, st.settings.reducedMotion ? ToC2D(accInk, 48) : cardBg);
            DrawTextInBox(buf, font, 164, 164, 142, 28, 0.40f, ToC2D(txt), C2D_AlignCenter,
                st.settings.reducedMotion ? "Motion: Reduced" : "Motion: Full", 6.0f);

            DrawRoundedRect(14, 196, 142, 28, 10, st.settings.audioMuted ? cardBg : ToC2D(accInk, 48));
            DrawTextInBox(buf, font, 14, 196, 142, 28, 0.40f, ToC2D(txt), C2D_AlignCenter,
                st.settings.audioMuted ? "Audio: Muted" : "Audio: Chimes", 6.0f);
            DrawRoundedRect(164, 196, 142, 28, 10, cardBg);
            DrawTextInBox(buf, font, 164, 196, 142, 28, 0.40f, ToC2D(accInk), C2D_AlignCenter,
                (std::string("Lang: ") + aura::LocaleDisplayName(loc)).c_str(), 6.0f);
        }
    } else if (st.view == AppView::Memories) {
        DrawTextC2D(buf, font, 14, 9, 0.48f, ToC2D(txt), C2D_AlignLeft, "Memories (Rosalina)");
        DrawRoundedRect(250, 6, 60, 24, 12, pillBg);
        DrawTextInBox(buf, font, 250, 6, 60, 24, 0.42f, ToC2D(sub), C2D_AlignCenter, aura::Tr(loc, aura::UiStr::Back), 4.0f);

        DrawRoundedRect(60, 36, 200, 150, 12, cardBg);
        DrawRoundedOutline(60, 36, 200, 150, 12, 1.0f, cardBorder);
        C2D_Image botImg{};
        if (!st.memories.empty() && !st.memoryBotRgb565.empty() && iconCache &&
            iconCache->GetOrUploadRgb565_128(0xAE020000ULL ^ st.memoryIndex, st.memoryBotRgb565.data(), 128, 96, botImg)) {
            C2D_ImageTint tint{};
            C2D_PlainImageTint(&tint, C2D_Color32(255, 255, 255, 255), 0.0f);
            C2D_DrawImageAt(botImg, 66.0f, 42.0f, 0.5f, &tint, 188.0f / 128.0f, 138.0f / 96.0f);
        } else {
            DrawTextInBox(buf, font, 60, 36, 200, 150, 0.44f, ToC2D(sub), C2D_AlignCenter,
                st.memories.empty() ? "No screenshots found" : "Missing *_bot.bmp", 8.0f);
        }
        DrawRoundedRect(14, 196, 90, 30, 15, pillBg);
        DrawTextInBox(buf, font, 14, 196, 90, 30, 0.43f, ToC2D(txt), C2D_AlignCenter, "< Prev", 4.0f);
        DrawRoundedRect(115, 196, 90, 30, 15, pillBg);
        DrawTextInBox(buf, font, 115, 196, 90, 30, 0.43f, ToC2D(txt), C2D_AlignCenter, "Next >", 4.0f);
        DrawRoundedRect(216, 196, 90, 30, 15, ToC2D(accInk));
        DrawTextInBox(buf, font, 216, 196, 90, 30, 0.43f, ToC2D(onAcc), C2D_AlignCenter, "Done", 4.0f);
    } else if (st.view == AppView::SystemSheet) {
        DrawTextC2D(buf, font, 14, 9, 0.50f, ToC2D(txt), C2D_AlignLeft, "System & Diagnostics");
        DrawRoundedRect(250, 6, 60, 24, 12, pillBg);
        DrawTextInBox(buf, font, 250, 6, 60, 24, 0.42f, ToC2D(sub), C2D_AlignCenter, aura::Tr(loc, aura::UiStr::Back), 4.0f);

        DrawRoundedRect(12, 36, 296, 134, 12, cardBg);
        DrawRoundedOutline(12, 36, 296, 134, 12, 1.0f, cardBorder);
        DrawTextC2D(buf, font, 22, 42, 0.42f, ToC2D(accInk), C2D_AlignLeft, "Recent /_aura/logs/aura.log");
        auto logs = AuraLogRecentLines();
        if (logs.empty()) {
            DrawTextC2D(buf, font, 22, 68, 0.41f, ToC2D(sub), C2D_AlignLeft, "No runtime log entries yet.");
        } else {
            size_t start = logs.size() > 4 ? (logs.size() - 4) : 0;
            for (size_t i = start; i < logs.size(); ++i) {
                float ly = 66.0f + static_cast<float>(i - start) * 23.0f;
                DrawTextC2DFit(buf, font, 22, ly, 276.0f, 0.39f, ToC2D(txt), C2D_AlignLeft, logs[i].c_str());
            }
        }
        DrawRoundedRect(12, 178, 108, 26, 13, ToC2D(accInk));
        DrawTextInBox(buf, font, 12, 178, 108, 26, 0.40f, ToC2D(onAcc), C2D_AlignCenter, "Rebuild Index", 4.0f);
        DrawRoundedRect(124, 178, 118, 26, 13, st.settings.kioskMode ? C2D_Color32(235, 168, 52, 225) : pillBg);
        DrawTextInBox(buf, font, 124, 178, 118, 26, 0.40f, st.settings.kioskMode ? C2D_Color32(28, 18, 8, 255) : ToC2D(txt), C2D_AlignCenter,
            st.settings.kioskMode ? "Unlock Guest" : "Guest Lock", 4.0f);
        DrawRoundedRect(246, 178, 62, 26, 13, pillBg);
        DrawTextInBox(buf, font, 246, 178, 62, 26, 0.40f, ToC2D(txt), C2D_AlignCenter, "Update", 4.0f);
        DrawTextC2DFit(buf, font, 160, 212, 296.0f, 0.38f,
            st.settings.kioskMode ? C2D_Color32(235, 168, 52, 255) : ToC2D(sub), C2D_AlignCenter,
            "Guest Lock is convenience-only; unlockable locally");
    } else if (st.view == AppView::ProfilePicker) {
        DrawTextC2D(buf, font, 14, 7, 0.48f, ToC2D(txt), C2D_AlignLeft, "Who's playing?");
        DrawRoundedRect(250, 5, 60, 22, 11, pillBg);
        DrawTextInBox(buf, font, 250, 5, 60, 22, 0.41f, ToC2D(sub), C2D_AlignCenter, aura::Tr(loc, aura::UiStr::Back), 4.0f);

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

            if (!DrawProfilePortrait(st.portraits, iconCache, i, p, px+18, py+18, 26)) {
                C2D_DrawCircleSolid(px + 18, py + 18, 0.5f, 10.5f, ToC2D(p.accentColor, 255));
                const auto initCh = Initial(p.displayName, 'P');
                DrawTextInBox(buf, font, px + 8, py + 8, 20, 20, 0.42f,
                    ToC2D(aura::ContrastOnAccentFill(p.accentColor)), C2D_AlignCenter, initCh.c_str(), 1.0f);
            }

            DrawTextC2DFit(buf, font, px + 34, py + 3, 108.0f, 0.42f, ToC2D(txt), C2D_AlignLeft, p.displayName.c_str());

            std::string meta = p.isOwner ? "Owner" : "Player";
            if (active) meta += " · Active";
            if (!p.pinCombo.empty()) meta += " · PIN";
            DrawTextC2DFit(buf, font, px + 34, py + 20, 108.0f, 0.36f, active ? ToC2D(accInk) : ToC2D(sub), C2D_AlignLeft, meta.c_str());
        }

        DrawTextC2DFit(buf, font, 160, 189, 296.0f, 0.37f, ToC2D(sub), C2D_AlignCenter,
            "Kid-Lock PIN (convenience only — clearable locally)");

        bool canCreate = (profs.size() < 8);
        DrawRoundedRect(10, 204, 122, 28, 14, canCreate ? ToC2D(accInk) : pillBg);
        DrawTextInBox(buf, font, 10, 204, 122, 28, 0.41f, canCreate ? ToC2D(onAcc) : ToC2D(sub), C2D_AlignCenter, "Create Profile", 4.0f);

        bool hasPin = !profs.empty() &&
            !profs[std::min(st.profilePickerCursor, profs.size() - 1)].pinCombo.empty();
        DrawRoundedRect(138, 204, 78, 28, 14, pillBg);
        DrawTextInBox(buf, font, 138, 204, 78, 28, 0.40f, ToC2D(txt), C2D_AlignCenter, hasPin ? "Clear PIN" : "Set PIN", 4.0f);

        DrawRoundedRect(222, 204, 88, 28, 14, st.profilesManifest.showBootPicker ? ToC2D(accInk, 48) : pillBg);
        DrawTextInBox(buf, font, 222, 204, 88, 28, 0.40f,
            st.profilesManifest.showBootPicker ? ToC2D(accInk) : ToC2D(sub),
            C2D_AlignCenter,
            st.profilesManifest.showBootPicker ? "Boot: ON" : "Boot: OFF", 4.0f);

        if (st.pinPromptOpen) {
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 175));
            DrawRoundedRect(20, 24, 280, 190, 14, cardBg);
            DrawRoundedOutline(20, 24, 280, 190, 14, 1.6f, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 32, 0.48f, ToC2D(txt), C2D_AlignCenter,
                st.pinSetupMode ? "Set Kid-Lock PIN" : "Enter Kid-Lock PIN");
            DrawTextC2DFit(buf, font, 160, 56, 260.0f, 0.37f, ToC2D(accInk), C2D_AlignCenter,
                "Convenience PIN — clearable locally");

            for (size_t k = 0; k < 4; ++k) {
                float bx = 84.0f + static_cast<float>(k) * 40.0f;
                bool filled = k < st.pinEntryBuffer.size();
                DrawRoundedRect(bx, 78, 32, 32, 8, filled ? ToC2D(accInk, 60) : pillBg);
                DrawRoundedOutline(bx, 78, 32, 32, 8, 1.2f, filled ? ToC2D(accInk) : cardBorder);
                const char* slotStr = filled ? "*" : "_";
                DrawTextInBox(buf, font, bx, 78, 32, 32, 0.50f, ToC2D(txt), C2D_AlignCenter, slotStr, 2.0f);
            }

            DrawTextC2D(buf, font, 160, 114, 0.39f, ToC2D(sub), C2D_AlignCenter, "Press D-Pad / ABXY (4 buttons)");
            const char* pinKeys[8] = {"U", "D", "L", "R", "A", "B", "X", "Y"};
            for (int k = 0; k < 8; ++k) {
                float kx = 34.0f + static_cast<float>(k) * 32.0f;
                DrawRoundedRect(kx, 134, 28, 28, 8, pillBg);
                DrawTextInBox(buf, font, kx, 134, 28, 28, 0.43f, ToC2D(txt), C2D_AlignCenter, pinKeys[k], 1.0f);
            }

            DrawRoundedRect(38, 172, 112, 28, 12, pillBg);
            DrawTextInBox(buf, font, 38, 172, 112, 28, 0.42f, ToC2D(txt), C2D_AlignCenter, "Clear", 4.0f);
            DrawRoundedRect(170, 172, 112, 28, 12, pillBg);
            DrawTextInBox(buf, font, 170, 172, 112, 28, 0.42f, ToC2D(sub), C2D_AlignCenter, "Cancel", 4.0f);
        }
    } else if (st.view == AppView::QuarantinePicker) {
        DrawTextC2D(buf, font, 14, 7, 0.48f, ToC2D(txt), C2D_AlignLeft, "Assign Save Owner");
        DrawRoundedRect(236, 5, 74, 22, 11, pillBg);
        DrawTextInBox(buf, font, 236, 5, 74, 22, 0.40f, ToC2D(sub), C2D_AlignCenter, "Defer (B)", 3.0f);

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
            const auto initCh = Initial(p.displayName, 'P');
            DrawTextInBox(buf, font, px + 8, py + 8, 20, 20, 0.42f,
                ToC2D(aura::ContrastOnAccentFill(p.accentColor)), C2D_AlignCenter, initCh.c_str(), 1.0f);

            DrawTextC2DFit(buf, font, px + 34, py + 3, 108.0f, 0.42f, ToC2D(txt), C2D_AlignLeft, p.displayName.c_str());
            DrawTextC2DFit(buf, font, px + 34, py + 20, 108.0f, 0.36f,
                selected ? ToC2D(accInk) : ToC2D(sub), C2D_AlignLeft,
                selected ? "Selected" : p.isOwner ? "Owner" : "Player");
        }

        DrawRoundedRect(14, 202, 292, 28, 14, ToC2D(accInk));
        DrawTextInBox(buf, font, 14, 202, 292, 28, 0.42f, ToC2D(onAcc), C2D_AlignCenter, "Assign save to selected player (A)", 6.0f);
    }

    // Modal confirmation overlays (single TopActiveModal priority source of truth, `P3-03`)
    switch (st.TopActiveModal()) {
        case ActiveModalKind::CiaConfirm: {
            const auto& c = *st.pendingCiaConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 185));
            DrawRoundedRect(10, 10, 300, 220, 14, cardBg);
            u32 outlineCol = c.titleIdMismatch ? C2D_Color32(235, 72, 96, 245) : ToC2D(accInk);
            DrawRoundedOutline(10, 10, 300, 220, 14, 1.6f, outlineCol);
            DrawTextC2DFit(buf, font, 160, 18, 276.0f, 0.48f,
                c.titleIdMismatch ? C2D_Color32(255, 120, 140, 255) : ToC2D(txt),
                C2D_AlignCenter,
                c.titleIdMismatch ? "TID Mismatch — Confirm Install" : "Confirm CIA Install");
            DrawTextC2DFit(buf, font, 22, 42, 276.0f, 0.42f, ToC2D(txt), C2D_AlignLeft, c.filename.c_str());
            std::string actualLine = "TID: " + aura::FormatTitleIdHex(c.actualTitleId) +
                " v" + std::to_string(static_cast<unsigned>(c.titleVersion));
            DrawTextC2DFit(buf, font, 22, 60, 276.0f, 0.40f, ToC2D(accInk), C2D_AlignLeft, actualLine.c_str());
            std::string sizeSrc = AuraController::FormatBytesHuman(c.fileSize) + " · " + c.sourceLabel;
            DrawTextC2DFit(buf, font, 22, 78, 276.0f, 0.39f, ToC2D(sub), C2D_AlignLeft, sizeSrc.c_str());

            float nextY = 96.0f;
            if (c.titleIdMismatch) {
                std::string decLine = "Declared: " + aura::FormatTitleIdHex(c.declaredTitleId) + " (DIFFERS!)";
                DrawTextC2DFit(buf, font, 22, nextY, 276.0f, 0.39f, C2D_Color32(255, 130, 145, 255), C2D_AlignLeft, decLine.c_str());
                nextY += 18.0f;
            }
            if (!c.effectiveOrigin.empty()) {
                DrawTextC2DFit(buf, font, 22, nextY, 276.0f, 0.38f, ToC2D(sub), C2D_AlignLeft, ("Origin: " + c.effectiveOrigin).c_str());
                nextY += 18.0f;
            }
            std::string shaLine = c.sha256Hex.size() >= 16
                ? ("SHA256: " + c.sha256Hex.substr(0, 12) + "..." + c.sha256Hex.substr(c.sha256Hex.size() - 8))
                : "SHA256: verified";
            DrawTextC2DFit(buf, font, 22, std::min(nextY, 132.0f), 276.0f, 0.38f, ToC2D(sub), C2D_AlignLeft, shaLine.c_str());

            DrawRoundedRect(22, 152, 276, 24, 10, pillBg);
            DrawTextInBox(buf, font, 22, 152, 276, 24, 0.40f, ToC2D(txt), C2D_AlignCenter,
                c.deleteAfterInstall ? "Delete .cia after install: YES (X)" : "Keep .cia after install: YES (X)", 6.0f);

            DrawRoundedRect(22, 182, 130, 34, 12,
                c.titleIdMismatch ? C2D_Color32(225, 64, 88, 245) : ToC2D(accInk));
            DrawTextInBox(buf, font, 22, 182, 130, 34, 0.44f,
                c.titleIdMismatch ? C2D_Color32(255, 255, 255, 255) : ToC2D(onAcc),
                C2D_AlignCenter, "Install (A)", 4.0f);
            DrawRoundedRect(168, 182, 130, 34, 12, pillBg);
            DrawTextInBox(buf, font, 168, 182, 130, 34, 0.44f, ToC2D(txt), C2D_AlignCenter, "Decline (B)", 4.0f);
            break;
        }
        case ActiveModalKind::RestoreConfirm: {
            const auto& rp = *st.pendingRestoreConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 180));
            DrawRoundedRect(14, 16, 292, 208, 14, cardBg);
            DrawRoundedOutline(14, 16, 292, 208, 14, 1.5f, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 26, 0.49f, ToC2D(txt), C2D_AlignCenter,
                rp.manifestVerified ? "Confirm Save Restore" : "Confirm Unverified Import");
            std::string l1 = rp.titleName + " (" + std::to_string(rp.fileCount) + " file · " +
                AuraController::FormatBytesHuman(rp.totalBytes) + ")";
            DrawTextC2DFit(buf, font, 26, 54, 268.0f, 0.42f, ToC2D(txt), C2D_AlignLeft, l1.c_str());
            std::string srcProf = rp.sourceProfileUid.empty() ? "unknown" : rp.sourceProfileUid;
            std::string l2 = "Profile: " + srcProf + " · Slot: " + FormatSaveSlotLabel(rp.sourceSaveSlot);
            DrawTextC2DFit(buf, font, 26, 78, 268.0f, 0.40f, ToC2D(accInk), C2D_AlignLeft, l2.c_str());
            if (!rp.sourceRomPath.empty()) {
                DrawTextC2DFit(buf, font, 26, 102, 268.0f, 0.39f, ToC2D(sub), C2D_AlignLeft, ("ROM: " + rp.sourceRomPath).c_str());
            } else {
                const size_t slash = rp.sourceDir.find_last_of('/');
                const std::string snapName = (slash == std::string::npos) ? rp.sourceDir : rp.sourceDir.substr(slash + 1);
                DrawTextC2DFit(buf, font, 26, 102, 268.0f, 0.39f, ToC2D(sub), C2D_AlignLeft, ("Snapshot: " + snapName).c_str());
            }
            DrawTextC2DFit(buf, font, 26, 128, 268.0f, 0.40f, ToC2D(sub), C2D_AlignLeft,
                rp.manifestVerified ? "Auto-backups current save first" : "External save (no .meta.json)");
            DrawRoundedRect(26, 174, 126, 34, 12, ToC2D(accInk));
            DrawTextInBox(buf, font, 26, 174, 126, 34, 0.44f, ToC2D(onAcc), C2D_AlignCenter, "Restore (A)", 4.0f);
            DrawRoundedRect(168, 174, 126, 34, 12, pillBg);
            DrawTextInBox(buf, font, 168, 174, 126, 34, 0.44f, ToC2D(txt), C2D_AlignCenter, "Cancel (B)", 4.0f);
            break;
        }
        case ActiveModalKind::UninstallConfirm: {
            const auto& u = *st.pendingUninstallConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 175));
            DrawRoundedRect(18, 30, 284, 188, 14, cardBg);
            DrawRoundedOutline(18, 30, 284, 188, 14, 1.5f, C2D_Color32(235, 64, 88, 245));
            DrawTextC2D(buf, font, 160, 42, 0.50f, C2D_Color32(255, 120, 140, 255), C2D_AlignCenter, "Confirm Uninstall Title");
            DrawTextC2DFit(buf, font, 30, 72, 260.0f, 0.46f, ToC2D(txt), C2D_AlignLeft, u.name.c_str());
            std::string idLine = std::string(PlatformLabel(u.platform)) + " · " +
                (!u.ndsPath.empty() ? u.ndsPath : aura::FormatTitleIdHex(u.titleId));
            DrawTextC2DFit(buf, font, 30, 98, 260.0f, 0.40f, ToC2D(sub), C2D_AlignLeft, idLine.c_str());
            DrawTextC2DFit(buf, font, 30, 126, 260.0f, 0.40f, ToC2D(sub), C2D_AlignLeft, "Removes installed title from system.");
            DrawRoundedRect(32, 174, 122, 32, 12, C2D_Color32(225, 52, 76, 245));
            DrawTextInBox(buf, font, 32, 174, 122, 32, 0.44f, C2D_Color32(255, 255, 255, 255), C2D_AlignCenter, "Uninstall (A)", 4.0f);
            DrawRoundedRect(166, 174, 122, 32, 12, pillBg);
            DrawTextInBox(buf, font, 166, 174, 122, 32, 0.44f, ToC2D(txt), C2D_AlignCenter, "Cancel (B)", 4.0f);
            break;
        }
        case ActiveModalKind::DsChoice: {
            const auto& choice = *st.dsChoice;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 175));
            DrawRoundedRect(12, 12, 296, 216, 14, cardBg);
            DrawTextC2D(buf, font, 160, 23, 0.50f, ToC2D(txt), C2D_AlignCenter, "Where to play?");
            DrawTextC2DFit(buf, font, 24, 50, 272, 0.45f, ToC2D(txt), C2D_AlignLeft, choice.game.name.c_str());
            const auto profile = "Aura · " + controller.ActiveProfile().displayName + " · Console SD · " +
                FormatSaveSlotLabel(choice.game.saveSlot);
            DrawTextC2DFit(buf, font, 24, 74, 272, 0.42f, ToC2D(accInk), C2D_AlignLeft, profile.c_str());
            DrawTextC2DFit(buf, font, 24, 98, 272, 0.41f, ToC2D(sub), C2D_AlignLeft, "Slot-1 starts the inserted DS card.");
            DrawTextC2DFit(buf, font, 24, 116, 272, 0.41f, ToC2D(sub), C2D_AlignLeft, "On a flashcart, choose the player and game");
            DrawTextC2DFit(buf, font, 24, 134, 272, 0.41f, ToC2D(sub), C2D_AlignLeft, "there. Saves stay separate until synced.");
            DrawRoundedRect(24, 158, 132, 32, 12, ToC2D(accInk));
            DrawTextInBox(buf,font,24,158,132,32,0.44f,ToC2D(onAcc),C2D_AlignCenter,choice.preferCard?"Slot-1 (A)":"Aura (A)",4);
            DrawRoundedRect(164, 158, 132, 32, 12, pillBg);
            DrawTextInBox(buf,font,164,158,132,32,0.44f,ToC2D(txt),C2D_AlignCenter,choice.preferCard?"Aura (X)":"Slot-1 (X)",4);
            DrawTextC2D(buf,font,160,197,0.40f,ToC2D(sub),C2D_AlignCenter,"Cancel (B)");
            break;
        }
        case ActiveModalKind::SharedLaunchConsent: {
            const auto& c = *st.pendingSharedLaunchConsent;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 175));
            DrawRoundedRect(16, 24, 288, 196, 14, cardBg);
            DrawRoundedOutline(16, 24, 288, 196, 14, 1.5f, C2D_Color32(245, 168, 48, 240));
            DrawTextC2D(buf, font, 160, 34, 0.50f, C2D_Color32(245, 188, 88, 255), C2D_AlignCenter, "Shared Save Notice");
            DrawTextC2DFit(buf, font, 28, 62, 264.0f, 0.45f, ToC2D(txt), C2D_AlignLeft, c.target.name.c_str());
            std::string ownerLine = "Owner: " + c.ownerDisplay + " · Playing: " + controller.ActiveProfile().displayName;
            DrawTextC2DFit(buf, font, 28, 86, 264.0f, 0.40f, ToC2D(accInk), C2D_AlignLeft, ownerLine.c_str());

            std::string r1 = c.reason;
            std::string r2;
            if (r1.size() > 36) {
                size_t cut = r1.rfind(' ', 36);
                if (cut == std::string::npos || cut < 14) cut = 36;
                r2 = r1.substr(cut);
                while (!r2.empty() && r2.front() == ' ') r2.erase(r2.begin());
                r1.resize(cut);
            }
            DrawTextC2DFit(buf, font, 28, 112, 264.0f, 0.39f, ToC2D(sub), C2D_AlignLeft, r1.c_str());
            if (!r2.empty()) {
                DrawTextC2DFit(buf, font, 28, 132, 264.0f, 0.39f, ToC2D(sub), C2D_AlignLeft, r2.c_str());
            }
            DrawRoundedRect(30, 178, 124, 32, 12, ToC2D(accInk));
            DrawTextInBox(buf, font, 30, 178, 124, 32, 0.44f, ToC2D(onAcc), C2D_AlignCenter, "Launch (A)", 4.0f);
            DrawRoundedRect(166, 178, 124, 32, 12, pillBg);
            DrawTextInBox(buf, font, 166, 178, 124, 32, 0.44f, ToC2D(txt), C2D_AlignCenter, "Cancel (B)", 4.0f);
            break;
        }
        case ActiveModalKind::FreshSaveConfirm: {
            const auto& fc = *st.pendingFreshSaveConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 180));
            DrawRoundedRect(16, 26, 288, 192, 14, cardBg);
            DrawRoundedOutline(16, 26, 288, 192, 14, 1.5f, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 36, 0.50f, ToC2D(txt), C2D_AlignCenter, "Create Fresh Save?");
            DrawTextC2DFit(buf, font, 28, 64, 264.0f, 0.45f, ToC2D(txt), C2D_AlignLeft, fc.target.name.c_str());
            std::string pLine = "Profile: " + fc.profileDisplay;
            DrawTextC2DFit(buf, font, 28, 88, 264.0f, 0.41f, ToC2D(accInk), C2D_AlignLeft, pLine.c_str());
            DrawTextC2DFit(buf, font, 28, 114, 264.0f, 0.39f, ToC2D(sub), C2D_AlignLeft, "No snapshot exists for this profile.");
            DrawTextC2DFit(buf, font, 28, 134, 264.0f, 0.39f, ToC2D(sub), C2D_AlignLeft, "Start fresh save (other saves kept)?");
            DrawRoundedRect(28, 174, 124, 32, 12, ToC2D(accInk));
            DrawTextInBox(buf, font, 28, 174, 124, 32, 0.44f, ToC2D(onAcc), C2D_AlignCenter, "Create (A)", 4.0f);
            DrawRoundedRect(168, 174, 124, 32, 12, pillBg);
            DrawTextInBox(buf, font, 168, 174, 124, 32, 0.44f, ToC2D(txt), C2D_AlignCenter, "Cancel (B)", 4.0f);
            break;
        }
        case ActiveModalKind::ExternalImportConfirm: {
            const auto& ec = *st.pendingExternalImportConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 180));
            DrawRoundedRect(16, 26, 288, 192, 14, cardBg);
            DrawRoundedOutline(16, 26, 288, 192, 14, 1.5f, C2D_Color32(245, 168, 48, 240));
            DrawTextC2D(buf, font, 160, 36, 0.50f, C2D_Color32(245, 188, 88, 255), C2D_AlignCenter, "Unverified External Save");
            DrawTextC2DFit(buf, font, 28, 64, 264.0f, 0.45f, ToC2D(txt), C2D_AlignLeft, ec.target.name.c_str());
            DrawTextC2DFit(buf, font, 28, 90, 264.0f, 0.39f, ToC2D(sub), C2D_AlignLeft, ec.sourceDir.c_str());
            DrawTextC2DFit(buf, font, 28, 116, 264.0f, 0.39f, ToC2D(sub), C2D_AlignLeft, "Missing Aura .meta.json manifest.");
            DrawTextC2DFit(buf, font, 28, 136, 264.0f, 0.39f, ToC2D(sub), C2D_AlignLeft, "Inspect anyway as external import?");
            DrawRoundedRect(28, 174, 124, 32, 12, C2D_Color32(245, 168, 48, 240));
            DrawTextInBox(buf, font, 28, 174, 124, 32, 0.44f, C2D_Color32(24, 18, 10, 255), C2D_AlignCenter, "Import (A)", 4.0f);
            DrawRoundedRect(168, 174, 124, 32, 12, pillBg);
            DrawTextInBox(buf, font, 168, 174, 124, 32, 0.44f, ToC2D(txt), C2D_AlignCenter, "Cancel (B)", 4.0f);
            break;
        }
        case ActiveModalKind::CartSpotlight: {
            const auto& cart = *st.cartSpotlight;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 175));
            DrawRoundedRect(16, 24, 288, 192, 16, cardBg);
            DrawRoundedOutline(16, 24, 288, 192, 16, 1.6f, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 32, 0.46f, ToC2D(accInk), C2D_AlignCenter, "Slot-1 Cartridge Detected");
            DrawTextC2DFit(buf, font, 160, 56, 264.0f, 0.50f, ToC2D(txt), C2D_AlignCenter, cart.name.c_str());
            DrawTextC2DFit(buf, font, 160, 80, 264.0f, 0.40f, ToC2D(sub), C2D_AlignCenter, (cart.publisher + " · " + cart.productCode).c_str());
            DrawRoundedRect(32, 108, 256, 30, 14, ToC2D(accInk));
            DrawTextInBox(buf, font, 32, 108, 256, 30, 0.45f, ToC2D(onAcc), C2D_AlignCenter, "Launch Cartridge (A)", 6.0f);
            DrawRoundedRect(32, 144, 256, 28, 13, pillBg);
            DrawTextInBox(buf, font, 32, 144, 256, 28, 0.42f, ToC2D(txt), C2D_AlignCenter, "Back Up Cart Save (Y)", 6.0f);
            DrawRoundedRect(32, 178, 256, 26, 12, pillBg);
            DrawTextInBox(buf, font, 32, 178, 256, 26, 0.40f, ToC2D(sub), C2D_AlignCenter, "Dismiss (B)", 6.0f);
            break;
        }
        case ActiveModalKind::PushConfirm: {
            const auto& p = *st.pendingPushConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 175));
            DrawRoundedRect(14, 38, 292, 190, 14, cardBg);
            DrawRoundedOutline(14, 38, 292, 190, 14, 1.5f, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 48, 0.49f, ToC2D(txt), C2D_AlignCenter,
                p.kind==PushKind::AuraUpdate ? "Receive an Aura update?" : "Receive this file?");
            DrawTextC2DFit(buf, font, 26, 76, 268.0f, 0.44f, ToC2D(txt), C2D_AlignLeft, p.filename.c_str());
            std::string meta = (p.titleId != 0 ? ("TID " + aura::FormatTitleIdHex(p.titleId) + " · ") : "") +
                               AuraController::FormatBytesHuman(p.payloadSize) +
                               (p.replacesExisting ? " · Replaces live" : "");
            DrawTextC2DFit(buf, font, 26, 100, 268.0f, 0.40f, ToC2D(sub), C2D_AlignLeft, meta.c_str());
            DrawRoundedRect(26, 128, 268, 28, 12, pillBg);
            DrawTextInBox(buf, font, 26, 128, 268, 28, 0.40f, ToC2D(txt), C2D_AlignCenter,
                p.kind==PushKind::AuraUpdate ? "Close Air Sync to review before installing." :
                p.kind != PushKind::Cia ? p.destPath.c_str() : (st.receiverDeleteCiaAfterInstall ? "Delete CIA after install · On" : "Delete CIA after install · Off"), 6.0f);
            DrawRoundedRect(26, 174, 126, 34, 14, ToC2D(accInk));
            DrawTextInBox(buf, font, 26, 174, 126, 34, 0.44f, ToC2D(onAcc), C2D_AlignCenter, "Accept (A)", 4.0f);
            DrawRoundedRect(168, 174, 126, 34, 14, C2D_Color32(205, 68, 92, 220));
            DrawTextInBox(buf, font, 168, 174, 126, 34, 0.44f, C2D_Color32(255, 255, 255, 255), C2D_AlignCenter, "Decline (B)", 4.0f);
            break;
        }
        case ActiveModalKind::QrConfirm: {
            const auto& qr = *st.pendingQrConfirm;
            C2D_DrawRectSolid(0, 0, 0.5f, 320, 240, C2D_Color32(8, 6, 16, 175));
            DrawRoundedRect(14, 38, 292, 186, 14, cardBg);
            DrawRoundedOutline(14, 38, 292, 186, 14, 1.4f, ToC2D(accInk));
            DrawTextC2D(buf, font, 160, 48, 0.49f, ToC2D(txt), C2D_AlignCenter, "Confirm HTTPS Download");
            DrawTextC2DFit(buf, font, 26, 78, 268.0f, 0.42f, ToC2D(sub), C2D_AlignLeft, ("Host: " + qr.displayHost).c_str());
            DrawTextC2DFit(buf, font, 26, 100, 268.0f, 0.42f, ToC2D(sub), C2D_AlignLeft, ("File: " + qr.filename).c_str());
            std::string shaShort = qr.expectedSha256Hex.size() >= 16
                ? ("SHA256: " + qr.expectedSha256Hex.substr(0, 10) + "..." + qr.expectedSha256Hex.substr(qr.expectedSha256Hex.size() - 8))
                : "SHA256: pinned";
            DrawTextC2DFit(buf, font, 26, 122, 268.0f, 0.40f, ToC2D(accInk), C2D_AlignLeft, shaShort.c_str());
            DrawRoundedRect(26, 174, 126, 32, 14, ToC2D(accInk));
            DrawTextInBox(buf, font, 26, 174, 126, 32, 0.44f, ToC2D(onAcc), C2D_AlignCenter, "Confirm (A)", 4.0f);
            DrawRoundedRect(168, 174, 126, 32, 14, pillBg);
            DrawTextInBox(buf, font, 168, 174, 126, 32, 0.44f, ToC2D(txt), C2D_AlignCenter, "Cancel (B)", 4.0f);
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
    if (!C2D_Init(12288)) {
        AuraLog(LogLevel::Error, "Renderer init failed: C2D_Init");
        C3D_Fini();
        return false;
    }
    C2D_Prepare();

    _topLeft = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    _topRight = C2D_CreateScreenTarget(GFX_TOP, GFX_RIGHT);
    _botTarget = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    _textBuf = C2D_TextBufNew(2048);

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

void AuraRenderer::RenderBootSplash(const char* statusLine, const char* notes) {
#ifdef __3DS__
    if (!_topLeft || !_botTarget || !_textBuf) return;
    C2D_TextBuf buf = static_cast<C2D_TextBuf>(_textBuf);
    C2D_Font font = static_cast<C2D_Font>(_sysFont);
    C2D_TextBufClear(buf);
    const char* msg = (statusLine && statusLine[0] != '\0') ? statusLine : "Starting Aura...";

    const u32 bgTop = C2D_Color32(22, 16, 36, 255);
    const u32 bgBot = C2D_Color32(14, 10, 24, 255);
    const u32 txtCol = C2D_Color32(248, 242, 252, 255);
    const u32 subCol = C2D_Color32(204, 190, 224, 255);
    const u32 accCol = C2D_Color32(255, 141, 184, 255);

    auto drawTopSplash = [&]() {
        C2D_DrawRectangle(0, 0, 0.5f, 400, 240, bgTop, bgTop, bgBot, bgBot);
        DrawRadialGlow(200, 96, 86, aura::Rgb8(255, 141, 184), 85, 5);
        DrawRoundedRect(84, 66, 232, 88, 18, C2D_Color32(36, 27, 56, 224));
        DrawRoundedOutline(84, 66, 232, 88, 18, 1.2f, C2D_Color32(255, 141, 184, 110));
        DrawTextC2D(buf, font, 200, 82, 0.74f, txtCol, C2D_AlignCenter, "Aura");
        DrawTextC2DFit(buf, font, 200, 122, 212.0f, 0.44f, accCol, C2D_AlignCenter, msg);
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
    if (notes) {
        DrawTextC2D(buf,font,18,18,0.59f,txtCol,C2D_AlignLeft,"Software update");
        std::string rest=notes;
        for (int i=0;i<5 && !rest.empty();i++) {
            size_t cut=rest.size()>36 ? rest.rfind(' ',36) : rest.size();
            if (!cut || cut==std::string::npos) cut=36;
            DrawTextC2DFit(buf,font,18,54+i*21,284,0.44f,subCol,C2D_AlignLeft,rest.substr(0,cut).c_str());
            rest.erase(0,cut);
            if (!rest.empty() && rest.front()==' ') rest.erase(0,1);
        }
        DrawRoundedRect(12,178,116,43,14,C2D_Color32(52,40,70,255));
        DrawRoundedRect(136,178,172,43,14,accCol);
        DrawTextC2D(buf,font,70,190,0.5f,txtCol,C2D_AlignCenter,"B  Later");
        DrawTextC2D(buf,font,222,190,0.5f,bgBot,C2D_AlignCenter,"A  Review update");
    } else {
    DrawRoundedRect(24, 84, 272, 72, 16, C2D_Color32(36, 27, 56, 215));
    DrawRoundedOutline(24, 84, 272, 72, 16, 1.0f, C2D_Color32(255, 255, 255, 42));
    DrawTextC2D(buf, font, 160, 98, 0.48f, txtCol, C2D_AlignCenter, "Aura");
    DrawTextC2DFit(buf, font, 160, 124, 248.0f, 0.41f, subCol, C2D_AlignCenter, msg);
    }

    C3D_FrameEnd(0);
#else
    (void)statusLine; (void)notes;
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
        case ActiveModalKind::DsChoice:
            if (ty >= 158 && ty <= 190) {
                if (tx >= 24 && tx <= 156) controller.ChooseDsRoute(st.dsChoice->preferCard);
                else if (tx >= 164 && tx <= 296) controller.ChooseDsRoute(!st.dsChoice->preferCard);
            } else if (ty >= 195 && ty <= 226) controller.GoBack();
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
            if (st.pendingPushConfirm->kind == PushKind::Cia && ty >= 122 && ty <= 156 && tx >= 24 && tx <= 296) {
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
        if (tx >= 4 && tx <= 90 && ty <= 30) {
            controller.OpenView(AppView::ProfilePicker);
            return;
        }
        if (ty >= 200 && ty <= 238) {
            if (tx >= 6 && tx <= 131) {
                if (!controller.SelectedTitle() && !st.library.empty()) {
                    controller.State().activeShelfIndex = -1;
                    controller.State().searchQuery.clear();
                    controller.SetFilter(FilterMode::All);
                    return;
                }
                controller.RequestLaunchSelected();
                return;
            }
            if (tx > 131 && tx <= 191) {
                if (!st.searchQuery.empty()) controller.SetSearchQuery("");
                else controller.State().requestSearchKeyboard = true;
                return;
            }
            if (tx > 191 && tx <= 253) {
                controller.CycleActiveShelf();
                return;
            }
            if (tx > 253 && tx <= 316) {
                controller.OpenView(AppView::GameDrawer);
                return;
            }
        }
    }

    if (st.view == AppView::HomeGrid) {
        if (ty <= 30) {
            if (tx > 90 && tx <= 182) { controller.CycleFilter(); return; }
            if (tx > 182 && tx <= 226) { controller.OpenView(AppView::AuraInstaller); return; }
            if (tx > 226 && tx <= 272) { controller.OpenView(AppView::ToolsHub); return; }
            if (tx > 272 && tx <= 318) { controller.OpenView(AppView::DisplayStudio); return; }
        }

        // 4x3 Icon Grid
        if (ty >= 32 && ty <= 199) {
            float scrollY = st.scroller.Offset();
            for (size_t fi = 0; fi < st.filteredIndices.size(); ++fi) {
                size_t col = fi % LibraryGrid::columns;
                float ix = 22.0f + col * 72.0f;
                float iy = LibraryGrid::TileY(fi, scrollY);
                if (!LibraryGrid::Visible(iy)) continue;
                if (tx >= ix - 4.0f && tx <= ix + 52.0f && ty >= iy - 4.0f && ty <= iy + 50.0f) {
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
        if (tx >= 92 && ty <= 30) { controller.CycleMainLayout(); return; }
        if (ty >= 114 && ty <= 164) {
            if (tx >= 20 && tx <= 148) { controller.MoveSelection(-1); return; }
            if (tx >= 172 && tx <= 300) { controller.MoveSelection(1); return; }
        }
    } else if (st.view == AppView::BannerList) {
        if (tx >= 92 && ty <= 30) { controller.CycleMainLayout(); return; }
        size_t start = (st.selectedFilteredIdx / 4) * 4;
        for (size_t r = 0; r < 4 && (start + r) < st.filteredIndices.size(); ++r) {
            float ry = 30.0f + r * 43.0f;
            if (tx >= 8 && tx <= 312 && ty >= ry - 2.0f && ty <= ry + 41.0f) {
                if ((start + r) == st.selectedFilteredIdx) controller.RequestLaunchSelected();
                else controller.SelectFilteredIndex(start + r);
                return;
            }
        }
    } else if (st.view == AppView::GameDrawer) {
        if (tx >= 256 && ty <= 38) { controller.GoBack(); return; }
        const bool hasBadge = HasGameDrawerCtrBadge(st);
        if (!st.drawerDetailsOpen) {
            const GameDrawerLayout lay = ComputeGameDrawerLayout(hasBadge);
            const float halfGap = (lay.rowStep - lay.rowH) * 0.5f;
            if (tx >= 18 && tx <= 302) {
                if (ty >= lay.launchY - 3.0f && ty <= lay.launchY + lay.launchH + halfGap) {
                    controller.RequestLaunchSelected();
                    return;
                }
                for (int r = 0; r < 5; ++r) {
                    float ry = lay.rowStartY + r * lay.rowStep;
                    if (ty >= ry - halfGap && ty <= ry + lay.rowH + halfGap) {
                        switch (r) {
                            case 0: controller.ToggleFavorite(); break;
                            case 1: controller.CycleRibbon(); break;
                            case 2:
                                if (tx >= 228) controller.State().requestNewShelfKeyboard = true;
                                else controller.ToggleSelectedInActiveShelf();
                                break;
                            case 3:
                                if (tx >= 175 && CanAddMinutes(st, controller.SelectedTitle()))
                                    controller.State().requestMinutesKeyboard = true;
                                break;
                            case 4: controller.ToggleDrawerDetails(); break;
                        }
                        return;
                    }
                }
            }
        } else {
            const TitleEntry* sel = controller.SelectedTitle();
            bool canTransferDsSave = (sel && sel->platform == PlatformKind::NdsSd &&
                                      st.profilesManifest.profiles.size() >= 2);
            const float detTopY = hasBadge ? 60.0f : 40.0f;
            if (ty >= detTopY - 4.0f && ty <= detTopY + 26.0f && tx >= 18 && tx <= 210) {
                controller.ToggleDrawerDetails();
                return;
            }
            if (canTransferDsSave) {
                const float bY = detTopY + 78.0f;
                if (ty >= bY - 2.0f && ty <= bY + 26.0f) {
                    if (tx >= 20 && tx <= 156) {
                        controller.State().requestCustomBackupLabel = true;
                        return;
                    }
                    if (tx >= 160 && tx <= 300) {
                        std::string lockReason;
                        if (!controller.CanAccessAdminAction(lockReason)) {
                            controller.ShowToast(lockReason);
                        } else {
                            controller.State().requestPrepareRestore = true;
                        }
                        return;
                    }
                }
                if (ty > bY + 26.0f && ty <= bY + 54.0f) {
                    if (tx >= 20 && tx <= 156) {
                        controller.TransferSelectedDsSaveToNextProfile(false);
                        return;
                    }
                    if (tx >= 160 && tx <= 300) {
                        controller.TransferSelectedDsSaveToNextProfile(true);
                        return;
                    }
                }
                if (ty > bY + 54.0f && ty <= bY + 86.0f && tx >= 20 && tx <= 300) {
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
                const float bY = detTopY + 78.0f;
                if (ty >= bY - 2.0f && ty <= bY + 27.0f) {
                    if (tx >= 20 && tx <= 156) {
                        controller.State().requestCustomBackupLabel = true;
                        return;
                    }
                    if (tx >= 160 && tx <= 300) {
                        std::string lockReason;
                        if (!controller.CanAccessAdminAction(lockReason)) {
                            controller.ShowToast(lockReason);
                        } else {
                            controller.State().requestPrepareRestore = true;
                        }
                        return;
                    }
                }
                if (ty > bY + 27.0f && ty <= bY + 57.0f && tx >= 20 && tx <= 300) {
                    controller.State().requestSwapCtrSave = true;
                    return;
                }
                if (ty > bY + 57.0f && ty <= bY + 90.0f && tx >= 20 && tx <= 300) {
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
                const float bY = detTopY + 84.0f;
                if (ty >= bY - 3.0f && ty <= bY + 30.0f) {
                    if (tx >= 20 && tx <= 156) {
                        controller.State().requestCustomBackupLabel = true;
                        return;
                    }
                    if (tx >= 160 && tx <= 300) {
                        std::string lockReason;
                        if (!controller.CanAccessAdminAction(lockReason)) {
                            controller.ShowToast(lockReason);
                        } else {
                            controller.State().requestPrepareRestore = true;
                        }
                        return;
                    }
                }
                if (ty > bY + 30.0f && ty <= bY + 66.0f && tx >= 20 && tx <= 300) {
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
        if (ty <= 32) {
            if (tx >= 8 && tx <= 88) { controller.State().installerTab = InstallerTab::SdCia; controller.State().requestStopQr = st.qrCameraActive; return; }
            if (tx > 88 && tx <= 170) { controller.State().installerTab = InstallerTab::QrUrl; return; }
            if (tx > 170 && tx <= 252) { controller.State().installerTab = InstallerTab::MacPush; controller.State().requestStopQr = st.qrCameraActive; return; }
            if (tx > 252) { controller.GoBack(); return; }
        }
        if (st.installerTab == InstallerTab::SdCia) {
            const bool hasRec = !st.pendingRecoveryTitles.empty();
            if (hasRec && tx >= 12 && tx < 308 && ty >= 34 && ty < 56) {
                controller.State().requestClearPendingRecovery = true;
                return;
            }
            const size_t totalPages = std::max<size_t>(1, (st.ciaFiles.size() + 2) / 3);
            const size_t page = std::min(st.sdCiaPage, totalPages - 1);
            if (totalPages > 1 && ty >= 200) {
                if (tx <= 114) {
                    controller.State().sdCiaPage = (page + totalPages - 1) % totalPages;
                } else if (tx >= 206) {
                    controller.State().sdCiaPage = (page + 1) % totalPages;
                }
                return;
            }
            const float yStart = hasRec ? 60.0f : 38.0f;
            const float rowStep = hasRec ? 45.0f : 49.0f;
            const size_t startIdx = page * 3;
            for (size_t i = 0; i < 3 && (startIdx + i) < st.ciaFiles.size(); ++i) {
                float ry = yStart + i * rowStep;
                if (ty >= ry - 2.0f && ty <= ry + rowStep - 2.0f && tx >= 10 && tx <= 310) {
                    controller.State().selectedCiaIdx = startIdx + i;
                    controller.RequestInstallSelectedCia(tx >= 244);
                    return;
                }
            }
        } else if (st.installerTab == InstallerTab::QrUrl) {
            if (ty >= 130 && ty <= 172 && tx >= 42 && tx <= 278) {
                if (st.qrCameraActive) controller.State().requestStopQr = true;
                else controller.State().requestStartQr = true;
                return;
            }
        } else {
            if (st.secureKey.empty() && ty >= 152 && ty <= 195 && tx >= 35 && tx <= 285) {
                controller.State().requestSecureAir = true;
                return;
            }
        }
    } else if (st.view == AppView::LibraryManager) {
        if (ty <= 32) {
            if (tx >= 6 && tx <= 66) { controller.State().libraryTab = LibraryTab::Titles; return; }
            if (tx > 66 && tx <= 126) { controller.State().libraryTab = LibraryTab::Saves; return; }
            if (tx > 126 && tx <= 190) { controller.State().libraryTab = LibraryTab::Tickets; controller.State().requestInspectOrphans = true; return; }
            if (tx > 190 && tx <= 250) { controller.State().libraryTab = LibraryTab::Storage; return; }
            if (tx > 250) { controller.State().showTechIds = !st.showTechIds; return; }
        }
        if (ty >= 204) {
            controller.State().libraryTab = LibraryTab::Tickets;
            controller.State().requestInspectOrphans = true;
            return;
        }
        if (st.libraryTab != LibraryTab::Tickets && !st.library.empty()) {
            const size_t totalPages = std::max<size_t>(1, (st.library.size() + 2) / 3);
            const size_t page = std::min(st.libraryManagerPage, totalPages - 1);
            if (totalPages > 1 && ty >= 177 && ty < 204) {
                if (tx <= 114) {
                    controller.State().libraryManagerPage = (page + totalPages - 1) % totalPages;
                } else if (tx >= 206) {
                    controller.State().libraryManagerPage = (page + 1) % totalPages;
                }
                return;
            }
            const size_t startIdx = page * 3;
            for (size_t i = 0; i < 3 && (startIdx + i) < st.library.size(); ++i) {
                float ry = 36.0f + i * 47.0f;
                if (tx >= 10 && tx <= 310 && ty >= ry - 2.0f && ty <= ry + 45.0f) {
                    SelectLibraryTitleForDrawer(controller, startIdx + i);
                    return;
                }
            }
        }
    } else if (st.view == AppView::GiftUnwrap) {
        if (ty >= 84 && ty <= 142 && tx >= 42 && tx <= 278) { controller.TriggerGiftUnwrap(); return; }
        if (ty >= 190) { controller.GoBack(); return; }
    } else if (st.view == AppView::ToolsHub) {
        if (tx >= 108 && tx <= 184 && ty <= 34) { controller.State().requestOpenMemories = true; return; }
        if (tx > 184 && tx <= 254 && ty <= 34) { controller.OpenView(AppView::SystemSheet); return; }
        if (tx > 254 && ty <= 34) { controller.GoBack(); return; }
        for (int i = 0; i < 6; ++i) {
            int col = i % 3;
            int row = i / 3;
            float cx = 62.0f + col * 98.0f;
            float cy = 74.0f + row * 72.0f;
            if (std::fabs(tx - cx) <= 44.0f && std::fabs(ty - cy) <= 35.0f) {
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
        if ((tx >= 244 && ty <= 34) || ty >= 204) { controller.GoBack(); return; }
        auto ranked = controller.GetRankedTitles();
        for (size_t r = 0; r < 4 && r < ranked.size(); ++r) {
            float ry = 36.0f + r * 42.0f;
            if (tx >= 10 && tx <= 310 && ty >= ry - 2.0f && ty <= ry + 40.0f) {
                SelectLibraryTitleForDrawer(controller, ranked[r]);
                return;
            }
        }
    } else if (st.view == AppView::GameNotes) {
        if (ty <= 30) {
            for (int p = 0; p < 8; ++p) {
                float px = 6.0f + p * 23.0f;
                if (tx >= px && tx <= px + 22) { controller.SetNotePage(static_cast<uint8_t>(p)); return; }
            }
            if (tx >= 192 && tx <= 236) { controller.UndoNoteStroke(); return; }
            if (tx > 236 && tx <= 276) { controller.ClearNotePage(); return; }
            if (tx > 276) { controller.SaveNotesToSd(); controller.GoBack(); return; }
        }
        if (ty >= 206) {
            for (int c = 0; c < 5; ++c) {
                float sx = 72.0f + c * 44.0f;
                if (std::fabs(tx - sx) <= 18.0f) { controller.SetPenColor(static_cast<uint8_t>(c)); return; }
            }
        }
    } else if (st.view == AppView::DisplayStudio) {
        if (ty <= 32) {
            if (tx >= 6 && tx <= 84) { controller.State().studioTab = StudioTab::Themes; return; }
            if (tx > 84 && tx <= 172) { controller.State().studioTab = StudioTab::BackdropFx; return; }
            if (tx > 172 && tx <= 248) { controller.State().studioTab = StudioTab::Motion3D; return; }
            if (tx > 248) { controller.GoBack(); return; }
        }
        if (st.studioTab == StudioTab::Themes) {
            if (ty >= 200) {
                if (tx <= 114) controller.StepStudioThemePage(-1);
                else if (tx >= 206) controller.StepStudioThemePage(1);
                return;
            }
            size_t startIdx = st.studioThemePage * 4;
            for (size_t row = 0; row < 4; ++row) {
                float ry = 36.0f + row * 41.0f;
                if (tx >= 10 && tx <= 310 && ty >= ry - 2.0f && ty <= ry + 39.0f) {
                    controller.SelectThemeByIndex(startIdx + row);
                    return;
                }
            }
        } else if (st.studioTab == StudioTab::BackdropFx) {
            if (ty >= 200) {
                if (tx <= 114) controller.StepStudioFxPage(-1);
                else if (tx >= 206) controller.StepStudioFxPage(1);
                return;
            }
            size_t startIdx = st.studioFxPage * 4;
            for (size_t row = 0; row < 4; ++row) {
                float ry = 36.0f + row * 41.0f;
                if (tx >= 10 && tx <= 310 && ty >= ry - 2.0f && ty <= ry + 39.0f) {
                    controller.SelectBackdropEffectByIndex(startIdx + row);
                    return;
                }
            }
        } else if (tx >= 10 && tx <= 310) {
            if (ty >= 34 && ty < 66) { controller.ToggleDarkMode(); return; }
            if (ty >= 66 && ty < 98) { controller.ToggleAutoDayNight(); return; }
            if (ty >= 98 && ty < 130) {
                if (tx < 160) controller.CycleDayTheme();
                else controller.CycleNightTheme();
                return;
            }
            if (ty >= 130 && ty < 162) { controller.StepDepth3D(20); return; }
            if (ty >= 162 && ty < 194) {
                if (tx < 160) controller.ToggleHighContrast();
                else controller.ToggleReducedMotion();
                return;
            }
            if (ty >= 194 && ty <= 228) {
                if (tx < 160) controller.ToggleAudioMute();
                else controller.CycleLocale();
                return;
            }
        }
    } else if (st.view == AppView::Memories) {
        if (tx >= 246 && ty <= 34) { controller.GoBack(); return; }
        if (ty >= 192 && ty <= 230) {
            if (tx >= 12 && tx <= 108) { controller.State().requestStepMemory = -1; return; }
            if (tx >= 112 && tx <= 208) { controller.State().requestStepMemory = 1; return; }
            if (tx >= 212) { controller.GoBack(); return; }
        }
    } else if (st.view == AppView::SystemSheet) {
        if (tx >= 246 && ty <= 34) { controller.GoBack(); return; }
        if (ty >= 174 && ty <= 208) {
            if (tx >= 10 && tx <= 122) { controller.State().requestReloadLibrary = true; return; }
            if (tx > 122 && tx <= 244) { controller.ToggleGuestLock(); return; }
            if (tx > 244) { controller.State().requestSoftwareUpdate=true; return; }
        }
    } else if (st.view == AppView::ProfilePicker) {
        if (st.pinPromptOpen) {
            if (ty >= 130 && ty <= 166) {
                static constexpr char kPinChars[8] = {'U', 'D', 'L', 'R', 'A', 'B', 'X', 'Y'};
                for (int k = 0; k < 8; ++k) {
                    float kx = 34.0f + static_cast<float>(k) * 32.0f;
                    if (tx >= kx - 2.0f && tx <= kx + 30.0f) {
                        controller.PushPinInput(kPinChars[k]);
                        return;
                    }
                }
            }
            if (ty >= 168 && ty <= 204) {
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
        if (tx >= 246 && ty <= 30) { controller.GoBack(); return; }
        const auto& profs = st.profilesManifest.profiles;
        for (size_t i = 0; i < std::min<size_t>(profs.size(), 8); ++i) {
            size_t col = i % 2;
            size_t row = i / 2;
            float px = 10.0f + static_cast<float>(col) * 152.0f;
            float py = 32.0f + static_cast<float>(row) * 40.0f;
            if (tx >= px && tx <= px + 148.0f && ty >= py - 2.0f && ty <= py + 38.0f) {
                controller.State().profilePickerCursor = i;
                controller.BeginSwitchOrPinPrompt(profs[i].uid8);
                return;
            }
        }
        if (ty >= 200 && ty <= 236) {
            if (tx >= 10 && tx <= 134) {
                if (profs.size() < 8) controller.State().requestCreateProfileKeyboard = true;
                return;
            }
            if (tx > 134 && tx <= 218 && !profs.empty()) {
                size_t idx = std::min(st.profilePickerCursor, profs.size() - 1);
                if (!profs[idx].pinCombo.empty()) {
                    controller.ClearProfilePin(profs[idx].uid8);
                } else {
                    controller.BeginSetPinPrompt(profs[idx].uid8);
                }
                return;
            }
            if (tx > 218 && tx <= 312) {
                controller.State().profilesManifest.showBootPicker = !st.profilesManifest.showBootPicker;
                controller.State().requestSaveProfiles = true;
                controller.ShowToast(controller.State().profilesManifest.showBootPicker
                    ? "Boot Profile Picker: ON"
                    : "Boot Profile Picker: OFF");
                return;
            }
        }
    } else if (st.view == AppView::QuarantinePicker) {
        if (tx >= 232 && ty <= 30) {
            controller.GoBack();
            return;
        }
        const auto& profs = st.profilesManifest.profiles;
        for (size_t i = 0; i < std::min<size_t>(profs.size(), 8); ++i) {
            size_t col = i % 2;
            size_t row = i / 2;
            float px = 10.0f + static_cast<float>(col) * 152.0f;
            float py = 32.0f + static_cast<float>(row) * 40.0f;
            if (tx >= px && tx < px + 148.0f && ty >= py && ty < py + 36.0f) {
                // Selecting a recipient is a preview. Only the Assign button or A commits.
                controller.State().quarantineProfileCursor = i;
                return;
            }
        }
        if (tx >= 14 && tx < 306 && ty >= 202 && ty < 230 && !profs.empty()) {
            size_t idx = std::min(st.quarantineProfileCursor, profs.size() - 1);
            controller.State().resolveQuarantineUid = profs[idx].uid8;
            controller.State().requestResolveQuarantine = true;
            return;
        }
    }
}

}  // namespace aura3ds
