#pragma once

#include "aura/metadata.hpp"
#include "aura/shelves.hpp"
#include "aura3ds/types.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace aura3ds {

/// @brief Pure host-testable sorted FNV-1a library signature across SD title IDs, .nds/.3dsx files (name+size+mtime), and Slot-1 state.
uint32_t ComputeLibrarySignatureFromInputs(
    const std::vector<uint64_t>& sdTitleIds,
    const std::vector<std::string>& ndsDirs,
    const std::vector<std::string>& hbDirs,
    bool slot1Inserted,
    bool slot1IsCtr,
    uint64_t slot1TitleId);

/// @brief Computes a fast boot signature over SD title IDs, .nds/.3dsx metadata, and Slot-1 state.
uint32_t ComputeQuickLibrarySignature();

/// @brief Atomically writes a binary v3 library + SMDH cache (.part -> rename) for fast warm boots.
///        Stores ONLY immutable title metadata (omits per-profile favorite/playtime) and enforces maxInlineAssetBytes.
bool SaveLibraryIndex(
    const std::string& path,
    uint32_t signature,
    const std::vector<TitleEntry>& titles,
    size_t maxInlineAssetBytes = 8u * 1024u * 1024u);

/// @brief Loads cached binary v3 library index when magic, version (3), and signature match cleanly.
bool LoadLibraryIndex(
    const std::string& path,
    uint32_t expectedSignature,
    std::vector<TitleEntry>& outTitles,
    size_t maxInlineAssetBytes = 8u * 1024u * 1024u);

/// @brief Refresh live capacity, free space and ticket count even when the title index is cached.
void RefreshStorageTotals(StorageSummary& outStorage);

struct TitleScanResult {
    std::vector<TitleEntry> titles;
    StorageSummary storage;
    bool ok = true;
    bool amSdOk = true;
    std::string error;
};

/// @brief Scans installed 3DS titles (AM), Game Card slot, SD .nds ROMs, and /3ds/*.3dsx with explicit error tracking (`P2-03`).
TitleScanResult ScanInstalledTitlesChecked(
    size_t maxInlineAssetBytes = 8u * 1024u * 1024u,
    const std::function<void(const char*)>& onProgress = {});

/// @brief Scans installed 3DS titles (AM), Game Card slot, SD .nds ROMs, and /3ds/*.3dsx without applying profile favorites.
std::vector<TitleEntry> ScanInstalledTitles(
    StorageSummary& outStorage,
    size_t maxInlineAssetBytes = 8u * 1024u * 1024u);

/// @brief Scans a directory (default sdmc:/cias) for installable .cia packages.
std::vector<CiaFileEntry> ScanCiaFolder(const std::string& dirPath = "sdmc:/cias");

/// @brief Loads & saves /_aura/settings.json atomically with validated crash recovery.
bool LoadAuraSettings(aura::AuraSettings& outSettings, const char* path = "sdmc:/_aura/settings.json");
bool SaveAuraSettings(const aura::AuraSettings& settings, const char* path = "sdmc:/_aura/settings.json");

/// @brief Loads & saves /_aura/favorites.txt (one hex Title ID or ndsPath per line).
void ApplySavedFavorites(std::vector<TitleEntry>& titles);
void SaveFavorites(const std::vector<TitleEntry>& titles);

/// @brief Probes the currently inserted Slot-1 cartridge (if any) without a full library rescan.
bool LegacyCartIdentity(const uint8_t* header, size_t size, char* out, size_t capacity);
bool TryScanInsertedCart(TitleEntry& outCart);

/// @brief Loads & saves /_aura/backlog.json atomically (.part -> rename) per backlog.schema.json.
bool LoadBacklogRibbons(std::vector<TitleEntry>& titles, const char* path = "sdmc:/_aura/backlog.json");
bool SaveBacklogRibbons(const std::vector<TitleEntry>& titles, const char* path = "sdmc:/_aura/backlog.json");

/// @brief Loads & saves /_aura/shelves.json atomically (.part -> rename) per shelves.schema.json.
bool LoadCustomShelves(std::vector<aura::CustomShelf>& outShelves, const char* path = "sdmc:/_aura/shelves.json");
bool SaveCustomShelves(const std::vector<aura::CustomShelf>& shelves, const char* path = "sdmc:/_aura/shelves.json");

}  // namespace aura3ds
