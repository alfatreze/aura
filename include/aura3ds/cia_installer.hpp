#pragma once

#include "aura3ds/types.hpp"

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <vector>

#ifdef __3DS__
#include <3ds.h>
#else
#include <mutex>
#endif

namespace aura3ds {

using InstallProgressCallback = std::function<void(const InstallProgress&)>;

inline constexpr const char* kCiaInstallTxPath = "sdmc:/_aura/state/cia_install_tx.json";

struct OrphanTicketReport {
    uint32_t totalTickets = 0;
    uint32_t orphanUserTickets = 0;
    bool amError = false;
    std::string errorMessage;
    std::vector<uint64_t> orphanTitleIds;
};

struct CiaInstallCompletion {
    std::string path;
    bool succeeded = false;
    std::string error;
};

struct ApprovedCiaInstall {
    std::string path;
    std::string expectedSha256Hex;
    uint64_t expectedTitleId = 0;
    uint16_t expectedTitleVersion = 0;
    uint64_t expectedFileSize = 0;
    bool deleteAfterInstall = false;
};

struct CiaInstallTxLedger {
    uint32_t schemaVersion = 2;
    std::string phase = "IDLE";  // "IDLE" | "STARTING" | "WRITING" | "FINISHING" | "CANCEL_PENDING"
    uint64_t activeTitleId = 0;
    std::vector<uint64_t> ownedPendingTitleIds;
    std::vector<uint64_t> preExistingPendingTitleIds;
};

struct PendingCiaRecoveryStatus {
    bool ok = true;
    std::vector<uint64_t> ownedPendingTitles;
    std::string error;
};

/// @brief Pure host-testable read-only classifier: NEVER reports orphans when AM queries fail.
OrphanTicketReport ComputeOrphanTickets(
    const std::vector<uint64_t>& tickets,
    const std::vector<uint64_t>& sdTitles,
    bool sdQueryOk,
    const std::vector<uint64_t>& nandTitles,
    bool nandQueryOk);

/// @brief Pure host-testable battery/charger preflight gate before starting an AM CIA install.
bool CheckInstallPowerGate(uint8_t batteryLevel, bool isCharging, std::string& outReason);

/// @brief Pure host-testable fail-closed preflight gate checking telemetry validity, battery, and free space.
bool CheckInstallPreflight(
    bool batteryQueryOk,
    uint8_t batteryLevel,
    bool chargeQueryOk,
    bool isCharging,
    bool freeSpaceQueryOk,
    uint64_t freeBytes,
    uint64_t ciaSizeBytes,
    std::string& outReason);

/// @brief Splits AM pending title IDs into Aura-owned vs foreign (never touches foreign titles).
void FilterOwnedPendingTitles(
    const std::vector<uint64_t>& amPending,
    const std::vector<uint64_t>& ownedIds,
    std::vector<uint64_t>& outOwned,
    std::vector<uint64_t>& outForeign);

bool LoadCiaInstallTxLedger(
    CiaInstallTxLedger& outLedger,
    const std::string& txPath = kCiaInstallTxPath);
bool SaveCiaInstallTxLedger(
    const CiaInstallTxLedger& ledger,
    const std::string& txPath = kCiaInstallTxPath);
bool BeginCiaInstallTransaction(
    uint64_t titleId,
    const std::vector<uint64_t>& amPendingBeforeStart,
    const std::string& txPath = kCiaInstallTxPath);
bool UpdateCiaInstallTxPhase(
    const std::string& phase,
    uint64_t activeTitleId,
    const std::string& txPath = kCiaInstallTxPath);
bool FinishOrCancelCiaInstallTransaction(
    uint64_t titleId,
    bool amCancelledCleanly,
    const std::string& txPath = kCiaInstallTxPath);

bool LoadOwnedPendingInstallIds(
    std::vector<uint64_t>& outIds,
    const std::string& txPath = kCiaInstallTxPath);
bool SaveOwnedPendingInstallIds(
    const std::vector<uint64_t>& ids,
    const std::string& txPath = kCiaInstallTxPath);
bool RecordOwnedPendingInstallId(
    uint64_t titleId,
    const std::string& txPath = kCiaInstallTxPath);
bool RemoveOwnedPendingInstallId(
    uint64_t titleId,
    const std::string& txPath = kCiaInstallTxPath);

/// @brief Installs an approved .cia file to SDMC using 3DS AM services, requiring immutable expected metadata + SHA-256 (`P1-11`, `P2-07`).
bool InstallCiaFile(
    const ApprovedCiaInstall& approved,
    const InstallProgressCallback& cb,
    std::string& outError);

/// @brief Rejects empty SHA-256; retained only to fail closed if called without approved SHA-256 (`P1-11`).
bool InstallCiaFile(const std::string& path, bool deleteAfter, const InstallProgressCallback& cb, std::string& outError);

/// @brief Deletes a user-installed title via AM.
bool DeleteUserTitle(uint64_t titleId, uint8_t mediaType, std::string& outError);

/// @brief Read-only inspection of orphaned user application tickets (no ticket deletion).
OrphanTicketReport InspectOrphanTickets();

/// @brief Queries AM for interrupted/pending CIA imports on SD owned by Aura with explicit query/ledger status (`P2-07`).
PendingCiaRecoveryStatus CheckPendingCiaRecoveryDetailed(const std::string& txPath = kCiaInstallTxPath);

/// @brief Queries AM for interrupted/pending CIA imports on SD owned by Aura (filtered against cia_install_tx.json).
std::vector<uint64_t> CheckPendingCiaRecovery(const std::string& txPath = kCiaInstallTxPath);

/// @brief Deletes an Aura-owned interrupted pending CIA context from AM upon explicit user request.
bool ClearPendingCiaTitle(
    uint64_t titleId,
    std::string& outError,
    const std::string& txPath = kCiaInstallTxPath);

/// @brief Writes an honest Save Note marker file to /_aura/saves/ (full Checkpoint-compatible Save+ExtData ships v0.3).
bool WriteSaveMarkerNote(const TitleEntry& entry, std::string& outPath);

/// @brief Offloads InstallCiaFile onto a dedicated libctru worker thread (Core 2 on N3DS, Core 1 on O3DS).
class CiaInstallWorker {
public:
    CiaInstallWorker();
    ~CiaInstallWorker();

    bool Start(ApprovedCiaInstall approved, bool isNew3ds);
    bool Start(std::string path, bool deleteAfter, bool isNew3ds);
    bool IsRunning();
    void Snapshot(InstallProgress& outProgress);
    bool TakeCompletion(CiaInstallCompletion& outCompletion);
    bool TakeCompletion(bool& outSucceeded, std::string& outError);
    void PushCompletionForTests(std::string path, bool succeeded, std::string error);
    void JoinAndCleanup();

private:
    std::deque<CiaInstallCompletion> _completions;
    ApprovedCiaInstall _approved{};
    bool _running = false;
    InstallProgress _progress{};
#ifdef __3DS__
    Thread _thread = nullptr;
    LightLock _lock{};

    static void WorkerMain(void* arg);
#else
    std::mutex _lock;
#endif
};

}  // namespace aura3ds
