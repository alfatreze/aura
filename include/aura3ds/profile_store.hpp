#pragma once

#include "aura/profiles.hpp"
#include "aura3ds/types.hpp"

#include <string>
#include <vector>

namespace aura3ds {

/// @brief Joins an SD root (e.g. "sdmc:" or "/tmp/sd") with an aura-relative path ("/_aura/...").
std::string JoinProfileSdPath(const std::string& sdRoot, const std::string& relPath);

/// @brief Recursively creates directories for a full path (supports "sdmc:/..." and "/...").
void EnsureDirRecursive(const std::string& dirPath);

/// @brief Loads /_aura/profiles/profiles.json with validated crash recovery; distinguishes Missing vs CorruptOrUnsupported.
aura::ManifestLoadStatus LoadProfilesManifest(const std::string& sdRoot, aura::ProfilesManifest& outManifest);

/// @brief Atomically saves /_aura/profiles/profiles.json and ensures per-profile directories exist.
bool SaveProfilesManifest(const std::string& sdRoot, const aura::ProfilesManifest& manifest);

/// @brief Loads per-profile favorites (/_aura/p/<uid8>/favorites.json), falling back to /_aura/favorites.txt for Owner.
bool LoadProfileFavorites(
    const std::string& sdRoot,
    const std::string& uid8,
    bool isOwner,
    std::vector<TitleEntry>& titles);

/// @brief Atomically saves per-profile favorites (and /_aura/favorites.txt when isOwner).
bool SaveProfileFavorites(
    const std::string& sdRoot,
    const std::string& uid8,
    bool isOwner,
    const std::vector<TitleEntry>& titles);

/// @brief Loads per-profile playtime counters from /_aura/p/<uid8>/playtime.json.
bool LoadProfilePlaytime(
    const std::string& sdRoot,
    const std::string& uid8,
    std::vector<TitleEntry>& titles);

/// @brief Atomically saves per-profile playtime counters to /_aura/p/<uid8>/playtime.json.
bool SaveProfilePlaytime(
    const std::string& sdRoot,
    const std::string& uid8,
    const std::vector<TitleEntry>& titles);

bool AddMissingMinutes(const std::string& root, const std::string& uid, TitleEntry& title, uint32_t minutes);

}  // namespace aura3ds
