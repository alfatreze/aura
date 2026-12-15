#pragma once

#include "aura3ds/types.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace aura3ds {

struct SaveBackupEntry {
    std::string snapshotName;
    std::string fullPath;
    bool isExtData = false;
    uint32_t fileCount = 0;
    uint64_t totalBytes = 0;
};

struct RestorePreview {
    bool valid = false;
    std::string titleName;
    std::string sourceDir;
    bool isExtData = false;
    uint32_t fileCount = 0;
    uint64_t totalBytes = 0;
    std::string autoSafetyBackupLabel = "pre_restore_auto";
    std::string error;
};

/// @brief Clean-room sanitization for Checkpoint-compatible title folder names.
std::string SanitizeCheckpointFolderName(std::string_view title);

/// @brief Formats Checkpoint-compatible save/extdata snapshot folder path (zero GPL code).
std::string BuildCheckpointSaveDir(
    uint64_t titleId,
    std::string_view titleName,
    bool isExtData,
    std::string_view snapshotName);

/// @brief Lists snapshot subdirectories under rootDir and counts files & total bytes.
std::vector<SaveBackupEntry> ListSaveBackupsForDir(const std::string& rootDir, bool isExtData);

/// @brief Builds a dry-run RestorePreview from a snapshot directory before touching live saves.
RestorePreview BuildRestorePreviewFromDir(
    const std::string& titleName,
    const std::string& snapshotDir,
    bool isExtData);

/// @brief Clean-room Save + ExtData backup matching Checkpoint folder layout (or DS .sav copy).
bool BackupTitleSaveAndExtData(
    const TitleEntry& entry,
    const std::string& slotLabel,
    std::string& outSavedDir,
    std::string& outError);

/// @brief Prepares a RestorePreview for the latest available save backup of entry.
RestorePreview PrepareLatestRestorePreview(const TitleEntry& entry);

/// @brief Danger-Zone restore: ALWAYS creates an automatic pre-restore safety backup before writing.
bool RestoreTitleSaveWithSafetyBackup(
    const TitleEntry& entry,
    const RestorePreview& preview,
    std::string& outSafetyDir,
    std::string& outError);

}  // namespace aura3ds
