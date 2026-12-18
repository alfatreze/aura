#pragma once

#include "aura/color.hpp"
#include "aura/metadata.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace aura3ds {

enum class PlatformKind : uint8_t {
    Ctr3ds = 0,
    NdsSd = 1,
    VirtualConsole = 2,
    Slot1Cart = 3,
    Homebrew = 4,
};

inline const char* PlatformLabel(PlatformKind kind) {
    switch (kind) {
        case PlatformKind::Ctr3ds:         return "3DS";
        case PlatformKind::NdsSd:          return "DS";
        case PlatformKind::VirtualConsole: return "VC";
        case PlatformKind::Slot1Cart:      return "CART";
        case PlatformKind::Homebrew:       return "3DSX";
        default:                           return "APP";
    }
}

struct TitleEntry {
    uint64_t titleId = 0;
    uint8_t mediaType = 1;  // 0=NAND, 1=SD, 2=GAME_CARD
    std::string name;
    std::string publisher;
    std::string ndsPath;
    std::string productCode;
    PlatformKind platform = PlatformKind::Ctr3ds;
    uint64_t sizeBytes = 0;
    uint32_t playCount = 0;
    uint32_t playMinutes = 0;
    uint8_t saveSlot = 0;
    bool favorite = false;
    bool lumaPatchOrWide = false;
    bool giftWrapped = false;
    aura::Rgb8 coverAccent{255, 141, 184};
    std::vector<uint8_t> smdhIcon48;
    std::string homebrewPath;
    std::vector<uint8_t> ndsBannerRaw;
    aura::BacklogRibbon ribbon = aura::BacklogRibbon::None;
};

// DS cartridges share a TWL jump target. Their header, not that ID, identifies a game.
inline bool IsDsCartridge(const TitleEntry& t) {
    return t.platform == PlatformKind::Slot1Cart &&
           (t.productCode.starts_with("NTR-SLOT1-") || !t.ndsPath.empty() ||
            t.titleId == 0x0004800000000000ULL);
}

inline std::string TitlePersistenceKey(const TitleEntry& t) {
    if (t.platform == PlatformKind::Slot1Cart && t.productCode.starts_with("NTR-SLOT1-")) return t.productCode;
    if (!t.homebrewPath.empty()) return t.homebrewPath;
    return !t.ndsPath.empty() ? t.ndsPath : aura::FormatTitleIdHex(t.titleId);
}

// File-backed apps have no title ID. Keep their texture keys separate from CTR IDs and covers.
inline uint64_t TitleTextureKey(const TitleEntry& t) {
    if (t.titleId && !IsDsCartridge(t)) return t.titleId;
    const auto& src = !t.homebrewPath.empty() ? t.homebrewPath :
                      !t.ndsPath.empty() ? t.ndsPath :
                      IsDsCartridge(t) ? t.productCode : t.name;
    uint64_t h = 14695981039346656037ULL;
    for (char c : src) h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ULL;
    return (h & 0x1FFFFFFFFFFFFFFFULL) | (1ULL << 61);
}

struct CiaFileEntry {
    std::string path;
    std::string filename;
    std::string displayName;
    uint64_t sizeBytes = 0;
};

/// @brief Dynamic performance/memory profile scaled at runtime via APT_CheckNew3DS().
struct HardwareProfile {
    bool isNew3ds = false;
    size_t iconCacheBudget = 40;
    uint8_t maxPetals = 3;
    uint8_t glowRings = 3;
    uint32_t socRecvBufBytes = 128 * 1024;
    size_t maxInlineAssetBytes = 8u * 1024u * 1024u;
    size_t maxBackdropSpriteBytes = 256u * 1024u;
    uint64_t maxSaveTreeBytes = 8ULL * 1024ULL * 1024ULL;

    static constexpr HardwareProfile ForHardware(bool isNew3dsModel) {
        HardwareProfile p;
        p.isNew3ds = isNew3dsModel;
        p.iconCacheBudget = isNew3dsModel ? 128 : 40;
        p.maxPetals = isNew3dsModel ? 8 : 3;
        p.glowRings = isNew3dsModel ? 5 : 3;
        p.socRecvBufBytes = isNew3dsModel ? (256 * 1024) : (128 * 1024);
        p.maxInlineAssetBytes = isNew3dsModel ? (24u * 1024u * 1024u) : (8u * 1024u * 1024u);
        p.maxBackdropSpriteBytes = isNew3dsModel ? (1024u * 1024u) : (256u * 1024u);
        p.maxSaveTreeBytes = isNew3dsModel ? (16ULL * 1024ULL * 1024ULL) : (8ULL * 1024ULL * 1024ULL);
        return p;
    }
};

enum class AppView : uint8_t {
    HomeGrid = 0,
    CoverFlow,
    BannerList,
    GameDrawer,
    AuraInstaller,
    LibraryManager,
    GiftUnwrap,
    ToolsHub,
    DisplayStudio,
    ActivityLog,
    GameNotes,
    SystemSheet,
    Memories,
    ProfilePicker,
    QuarantinePicker,
};

struct NoteStroke {
    uint8_t colorIdx = 0;
    std::vector<std::pair<int16_t, int16_t>> pts;
};

enum class FilterMode : uint8_t {
    All = 0,
    Only3ds,
    OnlyDs,
    Favorites,
    Playing,
    Backlog,
};

enum class InstallerTab : uint8_t {
    SdCia = 0,
    QrUrl,
    MacPush,
};

enum class LibraryTab : uint8_t {
    Titles = 0,
    Saves,
    Tickets,
    Storage,
};

enum class StudioTab : uint8_t {
    Themes = 0,
    BackdropFx,
    Motion3D,
};

struct InstallProgress {
    bool active = false;
    bool done = false;
    bool failed = false;
    uint8_t percent = 0;
    uint64_t bytesDone = 0;
    uint64_t bytesTotal = 0;
    double speedMBs = 0.0;
    std::string title;
    std::string statusLine;
};

struct StorageSummary {
    uint64_t totalBytes = 0;
    uint64_t freeBytes = 0;
    uint64_t ctr3dsBytes = 0;
    uint64_t ndsBytes = 0;
    uint64_t savesBytes = 0;
    uint32_t installedCount = 0;
    uint32_t ticketCount = 0;
};

}  // namespace aura3ds
