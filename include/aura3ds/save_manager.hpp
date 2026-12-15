#pragma once

#include "aura/save_swap_engine.hpp"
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
    uint64_t targetTitleId = 0;
    uint8_t targetMediaType = 0;
    PlatformKind targetPlatform = PlatformKind::Ctr3ds;
    std::string targetNdsPath;
    uint8_t targetSaveSlot = 0;
    std::string targetProfileUid;
    bool targetProfileIsOwner = true;
    std::string sourceProfileUid;
    std::string sourceRomPath;
    uint8_t sourceSaveSlot = 0;
    bool manifestVerified = false;
    bool allowExternalImport = false;
    bool requiresExternalImportOptIn = false;
    std::string expectedSha256;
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

/// @brief Formats partitioned DS backup directory (`<sdRoot>/_aura/saves/<uid8>/<CODE4>_<fnv32>/slot<N>`).
std::string BuildDsBackupBaseDir(
    const std::string& sdRoot,
    const TitleEntry& entry,
    const std::string& activeUid);

/// @brief Lists snapshot subdirectories under rootDir and counts files & total bytes.
std::vector<SaveBackupEntry> ListSaveBackupsForDir(const std::string& rootDir, bool isExtData);

/// @brief Builds a dry-run RestorePreview from a snapshot directory before touching live saves.
RestorePreview BuildRestorePreviewFromDir(
    const std::string& titleName,
    const std::string& snapshotDir,
    bool isExtData);

/// @brief Builds an immutable-target RestorePreview with mandatory manifest & provenance verification (or explicit opt-in external import).
RestorePreview BuildRestorePreviewFromDir(
    const TitleEntry& entry,
    const std::string& snapshotDir,
    bool isExtData,
    const std::string& activeUid = "owner001",
    bool activeIsOwner = true,
    bool allowExternalImport = false,
    uint64_t maxSaveTreeBytes = 16ULL * 1024ULL * 1024ULL);

/// @brief Clean-room Save backup matching Checkpoint folder layout (or partitioned DS .sav copy with manifest).
bool BackupTitleSaveAndExtData(
    const TitleEntry& entry,
    const std::string& slotLabel,
    std::string& outSavedDir,
    std::string& outError,
    const std::string& activeUid = "owner001",
    bool activeIsOwner = true,
    const std::string& sdRoot = "sdmc:");

/// @brief Prepares a RestorePreview for the latest available save backup of entry.
RestorePreview PrepareLatestRestorePreview(
    const TitleEntry& entry,
    const std::string& activeUid = "owner001",
    bool activeIsOwner = true,
    const std::string& sdRoot = "sdmc:",
    bool allowExternalImport = false,
    uint64_t maxSaveTreeBytes = 16ULL * 1024ULL * 1024ULL);

/// @brief Checks whether a persisted 3DS manual restore journal exists on SD.
bool HasPending3dsRestoreJournal(const std::string& sdRoot);

/// @brief Recovers or rolls back an interrupted manual 3DS restore transaction on boot or preflight (`P0-06`).
aura::RecoverOutcome RecoverInterrupted3dsRestore(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    std::string& outNote);

/// @brief Host-testable Danger-Zone restore using an injected ISaveSwapHost & explicit SD root.
bool RestoreTitleSaveWithSafetyBackupHost(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    const TitleEntry& entry,
    const RestorePreview& preview,
    const std::string& safetySnapshotDir,
    std::string& outSafetyDir,
    std::string& outError,
    uint64_t maxSaveTreeBytes = 16ULL * 1024ULL * 1024ULL);

/// @brief Danger-Zone restore: ALWAYS creates an automatic pre-restore safety backup before writing.
bool RestoreTitleSaveWithSafetyBackup(
    const TitleEntry& entry,
    const RestorePreview& preview,
    std::string& outSafetyDir,
    std::string& outError,
    uint64_t maxSaveTreeBytes = 16ULL * 1024ULL * 1024ULL);

}  // namespace aura3ds
