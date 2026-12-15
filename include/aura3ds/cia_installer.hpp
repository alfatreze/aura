#pragma once

#include "aura3ds/types.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#ifdef __3DS__
#include <3ds.h>
#endif

namespace aura3ds {

using InstallProgressCallback = std::function<void(const InstallProgress&)>;

struct OrphanTicketReport {
    uint32_t totalTickets = 0;
    uint32_t orphanUserTickets = 0;
    bool amError = false;
    std::string errorMessage;
    std::vector<uint64_t> orphanTitleIds;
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

/// @brief Installs a local .cia file to SDMC using 3DS AM services, with sleep lock, power gate & single flush.
bool InstallCiaFile(const std::string& path, bool deleteAfter, const InstallProgressCallback& cb, std::string& outError);

/// @brief Deletes a user-installed title via AM.
bool DeleteUserTitle(uint64_t titleId, uint8_t mediaType, std::string& outError);

/// @brief Read-only inspection of orphaned user application tickets (no ticket deletion).
OrphanTicketReport InspectOrphanTickets();

/// @brief Queries AM for interrupted/pending CIA imports on SD for crash recovery.
std::vector<uint64_t> CheckPendingCiaRecovery();

/// @brief Deletes an interrupted pending CIA context from AM upon explicit user request.
bool ClearPendingCiaTitle(uint64_t titleId, std::string& outError);

/// @brief Writes an honest Save Note marker file to /_aura/saves/ (full Checkpoint-compatible Save+ExtData ships v0.3).
bool WriteSaveMarkerNote(const TitleEntry& entry, std::string& outPath);

/// @brief Offloads InstallCiaFile onto a dedicated libctru worker thread (Core 2 on N3DS, Core 1 on O3DS).
class CiaInstallWorker {
public:
    CiaInstallWorker();
    ~CiaInstallWorker();

    bool Start(std::string path, bool deleteAfter, bool isNew3ds);
    bool IsRunning();
    void Snapshot(InstallProgress& outProgress);
    bool TakeCompletion(bool& outSucceeded, std::string& outError);
    void JoinAndCleanup();

private:
#ifdef __3DS__
    Thread _thread = nullptr;
    LightLock _lock{};
    std::string _path;
    bool _deleteAfter = false;
    bool _running = false;
    bool _completed = false;
    bool _succeeded = false;
    std::string _errorMsg;
    InstallProgress _progress{};

    static void WorkerMain(void* arg);
#endif
};

}  // namespace aura3ds
