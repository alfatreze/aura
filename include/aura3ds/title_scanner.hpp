#pragma once

#include "aura/metadata.hpp"
#include "aura3ds/types.hpp"

#include <string>
#include <vector>

namespace aura3ds {

/// @brief Scans installed 3DS titles (AM), Game Card slot, SD .nds ROMs, and /_aura settings.
std::vector<TitleEntry> ScanInstalledTitles(StorageSummary& outStorage);

/// @brief Scans a directory (default sdmc:/cias) for installable .cia packages.
std::vector<CiaFileEntry> ScanCiaFolder(const std::string& dirPath = "sdmc:/cias");

/// @brief Loads & saves /_aura/settings.json cleanly.
void LoadAuraSettings(aura::AuraSettings& outSettings);
void SaveAuraSettings(const aura::AuraSettings& settings);

/// @brief Loads & saves /_aura/favorites.txt (one hex Title ID or ndsPath per line).
void ApplySavedFavorites(std::vector<TitleEntry>& titles);
void SaveFavorites(const std::vector<TitleEntry>& titles);

}  // namespace aura3ds
