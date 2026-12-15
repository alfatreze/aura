#pragma once

#include "aura3ds/types.hpp"

#include <cstdint>
#include <functional>
#include <string>

namespace aura3ds {

using InstallProgressCallback = std::function<void(const InstallProgress&)>;

/// @brief Installs a local .cia file to SDMC using 3DS AM services, optionally deleting the source .cia.
bool InstallCiaFile(const std::string& path, bool deleteAfter, const InstallProgressCallback& cb, std::string& outError);

/// @brief Deletes a user-installed title via AM.
bool DeleteUserTitle(uint64_t titleId, uint8_t mediaType, std::string& outError);

/// @brief Removes orphaned tickets whose Title IDs are no longer installed on SD/NAND.
uint32_t CleanUnusedTickets(std::string& outError);

/// @brief Backs up ext/save metadata marker to /_aura/saves/.
bool BackupSaveMetadata(const TitleEntry& entry, std::string& outPath);

}  // namespace aura3ds
