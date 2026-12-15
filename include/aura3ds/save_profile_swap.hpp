#pragma once

#include "aura/profiles.hpp"
#include "aura/save_swap_engine.hpp"
#include "aura3ds/types.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace aura3ds {

struct QuarantinedSaveEntry {
    std::string quarantineDir;
    std::string titleIdHex;
    uint64_t titleId = 0;
    std::string timestamp;
};

enum class CtrSaveSwapStatus : uint8_t {
    NotApplicable = 0,
    Eligible,
    CartOrSharedSave,
    UninitializedSave,
    DuplicateUnsupported,
    AccessOrStorageError,
    RecoveryPending,
};

enum class CtrArchiveProbeResult : uint8_t {
    Eligible = 0,
    IneligibleTitle,
    UninitializedSave,
    DuplicateUnsupported,
    AccessOrStorageError,
};

struct SelectedCtrSaveInfo {
    uint64_t titleId = 0;
    uint8_t mediaType = 1;
    CtrSaveSwapStatus status = CtrSaveSwapStatus::NotApplicable;
    std::string ownerUid;
    std::string ownerDisplay;
};

#ifdef __3DS__
/// @brief 3DS hardware implementation of ISaveSwapHost operating on ARCHIVE_USER_SAVEDATA (SD digital titles only).
class Ctr3dsSaveSwapHost final : public aura::ISaveSwapHost {
public:
    explicit Ctr3dsSaveSwapHost(uint64_t maxSaveTreeBytes = 16ULL * 1024ULL * 1024ULL)
        : _maxSaveTreeBytes(maxSaveTreeBytes) {}
    void SetMaxSaveTreeBytes(uint64_t maxBytes) { _maxSaveTreeBytes = maxBytes; }

    CtrArchiveProbeResult ProbeTitleEligibility(
        uint64_t titleId, uint8_t mediaType, bool& outDuplicateData, std::string& outError);
    bool CheckTitleEligibleAndDuplicateData(
        uint64_t titleId, uint8_t mediaType, bool& outDuplicateData, std::string& outError) override;
    bool ExportLiveSaveFiles(
        uint64_t titleId, uint8_t mediaType, std::vector<aura::SaveFileEntry>& outFiles, std::string& outError) override;
    bool WriteAndCommitLiveSaveFiles(
        uint64_t titleId, uint8_t mediaType, const std::vector<aura::SaveFileEntry>& files, std::string& outError) override;
    bool DeleteSdSecureValue(uint64_t titleId, std::string& outError) override;

private:
    uint64_t _maxSaveTreeBytes = 16ULL * 1024ULL * 1024ULL;
};
#endif

/// @brief Formats the current local RTC timestamp for quarantine folders (YYYYMMDD_HHMMSS).
std::string MakeSwapTimestamp();

/// @brief Looks up the tracked active save owner record for a 3DS Title ID, if any (strict read).
std::optional<aura::ActiveSaveOwnerRecord> LookupActive3dsSaveOwner(
    const std::string& sdRoot,
    uint64_t titleId);

/// @brief Boot-time crash recovery + Aura-launch session trust handoff.
bool RecoverInterrupted3dsSaveSwap(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    std::string& outNote);

/// @brief Executes the 6-step crash-safe 3DS User SaveData profile swap.
aura::SwapResult SwapTitleSaveProfileOn3ds(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    uint64_t titleId,
    uint8_t mediaType,
    const std::string& fromUid,
    const std::string& toUid,
    const std::string& timestamp = "20261215_000000",
    uint64_t maxSaveTreeBytes = 8ULL * 1024ULL * 1024ULL,
    bool allowCreateFreshEmpty = false);

/// @brief Scans /_aura/profiles/.quarantine for HOME-Menu-modified saves awaiting owner assignment.
std::vector<QuarantinedSaveEntry> ScanQuarantinedSaves(const std::string& sdRoot);

/// @brief Explicitly assigns a quarantined save folder to the chosen profile with optional live host verification.
bool ResolveQuarantinedSaveOn3ds(
    const std::string& sdRoot,
    aura::ISaveSwapHost* hostOrNull,
    const std::string& quarantineDir,
    uint64_t titleId,
    const std::string& assignedUid,
    std::string& outError);

/// @brief Explicitly assigns a quarantined save folder to the chosen profile without silent overwrite.
bool ResolveQuarantinedSaveOn3ds(
    const std::string& sdRoot,
    const std::string& quarantineDir,
    uint64_t titleId,
    const std::string& assignedUid,
    std::string& outError);

/// @brief Queries UI-cached 3DS save swap eligibility & active owner badge for the selected title.
SelectedCtrSaveInfo QuerySelectedCtrSaveInfo(
    const std::string& sdRoot,
    aura::ISaveSwapHost* host,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest);

/// @brief Pre-flight check, shared-save consent gating, fresh-save opt-in & automatic save swap right before launching a title.
bool PrepareCtr3dsSaveBeforeLaunch(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest,
    const std::string& timestamp,
    bool sharedLaunchConsented,
    bool allowCreateFreshEmpty,
    aura::SwapResult& outSwapResult,
    bool& outBlockedByQuarantine,
    bool& outNeedsSharedConsent,
    bool& outNeedsFreshSaveConsent,
    std::string& outSharedOwnerDisplay,
    std::string& outSharedReason,
    std::string& outError,
    uint64_t maxSaveTreeBytes = 8ULL * 1024ULL * 1024ULL);

/// @brief Backwards-compatible pre-flight wrapper (allowCreateFreshEmpty=false).
bool PrepareCtr3dsSaveBeforeLaunch(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest,
    const std::string& timestamp,
    bool sharedLaunchConsented,
    aura::SwapResult& outSwapResult,
    bool& outBlockedByQuarantine,
    bool& outNeedsSharedConsent,
    std::string& outSharedOwnerDisplay,
    std::string& outSharedReason,
    std::string& outError,
    uint64_t maxSaveTreeBytes = 8ULL * 1024ULL * 1024ULL);

/// @brief Backwards-compatible pre-flight wrapper (sharedLaunchConsented=false, allowCreateFreshEmpty=false).
bool PrepareCtr3dsSaveBeforeLaunch(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest,
    const std::string& timestamp,
    aura::SwapResult& outSwapResult,
    bool& outBlockedByQuarantine,
    std::string& outError);

#ifdef __3DS__
bool RecoverInterrupted3dsSaveSwap(const std::string& sdRoot, std::string& outNote);

aura::SwapResult SwapTitleSaveProfileOn3ds(
    const std::string& sdRoot,
    uint64_t titleId,
    uint8_t mediaType,
    const std::string& fromUid,
    const std::string& toUid,
    const std::string& timestamp = "",
    uint64_t maxSaveTreeBytes = 8ULL * 1024ULL * 1024ULL,
    bool allowCreateFreshEmpty = false);

SelectedCtrSaveInfo QuerySelectedCtrSaveInfo(
    const std::string& sdRoot,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest);

bool PrepareCtr3dsSaveBeforeLaunch(
    const std::string& sdRoot,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest,
    bool sharedLaunchConsented,
    bool allowCreateFreshEmpty,
    aura::SwapResult& outSwapResult,
    bool& outBlockedByQuarantine,
    bool& outNeedsSharedConsent,
    bool& outNeedsFreshSaveConsent,
    std::string& outSharedOwnerDisplay,
    std::string& outSharedReason,
    std::string& outError,
    uint64_t maxSaveTreeBytes = 8ULL * 1024ULL * 1024ULL);

bool PrepareCtr3dsSaveBeforeLaunch(
    const std::string& sdRoot,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest,
    bool sharedLaunchConsented,
    aura::SwapResult& outSwapResult,
    bool& outBlockedByQuarantine,
    bool& outNeedsSharedConsent,
    std::string& outSharedOwnerDisplay,
    std::string& outSharedReason,
    std::string& outError,
    uint64_t maxSaveTreeBytes = 8ULL * 1024ULL * 1024ULL);

bool PrepareCtr3dsSaveBeforeLaunch(
    const std::string& sdRoot,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest,
    aura::SwapResult& outSwapResult,
    bool& outBlockedByQuarantine,
    std::string& outError);
#endif

}  // namespace aura3ds
