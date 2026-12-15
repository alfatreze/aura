#include "aura3ds/cia_installer.hpp"
#include "aura/metadata.hpp"

#include <algorithm>
#include <cstdio>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#ifdef __3DS__
#include <3ds.h>
#endif

namespace aura3ds {
namespace {

#ifdef __3DS__
struct SleepLockGuard {
    SleepLockGuard() { aptSetSleepAllowed(false); }
    ~SleepLockGuard() { aptSetSleepAllowed(true); }
    SleepLockGuard(const SleepLockGuard&) = delete;
    SleepLockGuard& operator=(const SleepLockGuard&) = delete;
};

bool QueryTitleListForMedia(FS_MediaType media, std::vector<u64>& outIds) {
    outIds.clear();
    u32 count = 0;
    if (R_FAILED(AM_GetTitleCount(media, &count))) return false;
    if (count == 0) return true;
    outIds.resize(count);
    u32 read = 0;
    if (R_FAILED(AM_GetTitleList(&read, media, count, outIds.data()))) {
        outIds.clear();
        return false;
    }
    outIds.resize(read);
    return true;
}
#endif

}  // namespace

OrphanTicketReport ComputeOrphanTickets(
    const std::vector<uint64_t>& tickets,
    const std::vector<uint64_t>& sdTitles,
    bool sdQueryOk,
    const std::vector<uint64_t>& nandTitles,
    bool nandQueryOk) {

    OrphanTicketReport report;
    report.totalTickets = static_cast<uint32_t>(tickets.size());
    if (!sdQueryOk || !nandQueryOk) {
        report.amError = true;
        report.errorMessage = "AM title enumeration failed; skipping orphan ticket report";
        return report;
    }

    for (uint64_t tid : tickets) {
        uint32_t hi = static_cast<uint32_t>(tid >> 32);
        if (hi != 0x00040000u) continue;
        bool onSd = std::find(sdTitles.begin(), sdTitles.end(), tid) != sdTitles.end();
        bool onNand = std::find(nandTitles.begin(), nandTitles.end(), tid) != nandTitles.end();
        if (!onSd && !onNand) {
            report.orphanTitleIds.push_back(tid);
        }
    }
    report.orphanUserTickets = static_cast<uint32_t>(report.orphanTitleIds.size());
    return report;
}

bool CheckInstallPowerGate(uint8_t batteryLevel, bool isCharging, std::string& outReason) {
    if (!isCharging && batteryLevel <= 1) {
        outReason = "Low battery — plug in charger before installing";
        return false;
    }
    outReason.clear();
    return true;
}

bool InstallCiaFile(const std::string& path, bool deleteAfter, const InstallProgressCallback& cb, std::string& outError) {
#ifdef __3DS__
    u8 bat = 4;
    u8 chg = 0;
    PTMU_GetBatteryLevel(&bat);
    PTMU_GetBatteryChargeState(&chg);
    if (!CheckInstallPowerGate(bat, chg != 0, outError)) {
        return false;
    }

    struct stat st{};
    if (stat(path.c_str(), &st) != 0 || st.st_size <= 0) {
        outError = "Could not open .cia file";
        return false;
    }
    uint64_t totalSize = static_cast<uint64_t>(st.st_size);

    FS_ArchiveResource sdRes{};
    if (R_SUCCEEDED(FSUSER_GetArchiveResource(&sdRes, SYSTEM_MEDIATYPE_SD))) {
        uint64_t freeBytes = static_cast<uint64_t>(sdRes.clusterSize) * static_cast<uint64_t>(sdRes.freeClusters);
        static constexpr uint64_t kHeadroom = 32ULL * 1024ULL * 1024ULL;
        if (freeBytes < totalSize + kHeadroom) {
            outError = "Insufficient SD space (need CIA size + 32 MiB)";
            return false;
        }
    }

    FILE* src = std::fopen(path.c_str(), "rb");
    if (!src) {
        outError = "Failed opening .cia";
        return false;
    }

    SleepLockGuard sleepLock;

    Handle ciaHandle = 0;
    Result rc = AM_StartCiaInstall(MEDIATYPE_SD, &ciaHandle);
    if (R_FAILED(rc)) {
        std::fclose(src);
        outError = "AM_StartCiaInstall failed";
        return false;
    }

    std::vector<u8> chunk(128 * 1024);
    uint64_t offset = 0;
    u64 startTick = svcGetSystemTick();

    while (offset < totalSize) {
        size_t n = std::fread(chunk.data(), 1, chunk.size(), src);
        if (n == 0) break;

        u32 written = 0;
        rc = FSFILE_Write(ciaHandle, &written, offset, chunk.data(), static_cast<u32>(n), 0);
        if (R_FAILED(rc) || written != n) {
            AM_CancelCIAInstall(ciaHandle);
            std::fclose(src);
            outError = "FSFILE_Write failed during .cia install";
            return false;
        }
        offset += written;

        if (cb) {
            u64 elapsedTicks = svcGetSystemTick() - startTick;
            double secs = static_cast<double>(elapsedTicks) / SYSCLOCK_ARM11;
            double mbps = (secs > 0.05) ? (static_cast<double>(offset) / (1024.0 * 1024.0) / secs) : 0.0;
            InstallProgress prog;
            prog.active = true;
            prog.percent = static_cast<uint8_t>((offset * 100ULL) / totalSize);
            prog.bytesDone = offset;
            prog.bytesTotal = totalSize;
            prog.speedMBs = mbps;
            prog.title = path;
            prog.statusLine = "Installing .cia on background core...";
            cb(prog);
        }
    }

    std::fclose(src);
    if (offset != totalSize) {
        AM_CancelCIAInstall(ciaHandle);
        outError = "Truncated .cia read during install";
        return false;
    }

    FSFILE_Flush(ciaHandle);
    rc = AM_FinishCiaInstall(ciaHandle);
    if (R_FAILED(rc)) {
        AM_CancelCIAInstall(ciaHandle);
        outError = "AM_FinishCiaInstall failed";
        return false;
    }

    if (deleteAfter) {
        std::remove(path.c_str());
    }

    if (cb) {
        InstallProgress done;
        done.done = true;
        done.percent = 100;
        done.bytesDone = totalSize;
        done.bytesTotal = totalSize;
        done.title = path;
        done.statusLine = "Installed as Gift!";
        cb(done);
    }
    return true;
#else
    (void)path; (void)deleteAfter; (void)cb;
    outError = "CIA installation requires 3DS AM service";
    return false;
#endif
}

bool DeleteUserTitle(uint64_t titleId, uint8_t mediaType, std::string& outError) {
#ifdef __3DS__
    Result rc = AM_DeleteUserTitle(static_cast<FS_MediaType>(mediaType), titleId);
    if (R_FAILED(rc)) {
        outError = "AM_DeleteUserTitle failed";
        return false;
    }
    return true;
#else
    (void)titleId; (void)mediaType;
    outError = "DeleteUserTitle requires 3DS AM service";
    return false;
#endif
}

OrphanTicketReport InspectOrphanTickets() {
#ifdef __3DS__
    u32 ticketCount = 0;
    if (R_FAILED(AM_GetTicketCount(&ticketCount))) {
        OrphanTicketReport r;
        r.amError = true;
        r.errorMessage = "AM_GetTicketCount failed";
        return r;
    }
    if (ticketCount == 0) return OrphanTicketReport{};

    std::vector<u64> tickets(ticketCount);
    u32 tRead = 0;
    if (R_FAILED(AM_GetTicketList(&tRead, ticketCount, 0, tickets.data()))) {
        OrphanTicketReport r;
        r.amError = true;
        r.errorMessage = "AM_GetTicketList failed";
        return r;
    }
    tickets.resize(tRead);

    std::vector<u64> sdTitles, nandTitles;
    bool sdOk = QueryTitleListForMedia(MEDIATYPE_SD, sdTitles);
    bool nandOk = QueryTitleListForMedia(MEDIATYPE_NAND, nandTitles);
    return ComputeOrphanTickets(tickets, sdTitles, sdOk, nandTitles, nandOk);
#else
    return OrphanTicketReport{};
#endif
}

std::vector<uint64_t> CheckPendingCiaRecovery() {
    std::vector<uint64_t> pending;
#ifdef __3DS__
    u32 count = 0;
    if (R_FAILED(AM_GetNumPendingTitles(&count, MEDIATYPE_SD)) || count == 0) {
        return pending;
    }
    pending.resize(count);
    u32 outNum = 0;
    if (R_FAILED(AM_GetPendingTitleList(&outNum, pending.data(), count, MEDIATYPE_SD))) {
        pending.clear();
        return pending;
    }
    pending.resize(outNum);
#endif
    return pending;
}

bool ClearPendingCiaTitle(uint64_t titleId, std::string& outError) {
#ifdef __3DS__
    Result rc = AM_DeletePendingTitle(MEDIATYPE_SD, titleId);
    if (R_FAILED(rc)) {
        outError = "AM_DeletePendingTitle failed";
        return false;
    }
    return true;
#else
    (void)titleId;
    outError = "ClearPendingCiaTitle requires 3DS AM service";
    return false;
#endif
}

bool WriteSaveMarkerNote(const TitleEntry& entry, std::string& outPath) {
#ifdef __3DS__
    mkdir("sdmc:/_aura", 0777);
    mkdir("sdmc:/_aura/saves", 0777);
#endif
    std::string dest = "sdmc:/_aura/saves/" + aura::FormatTitleIdHex(entry.titleId) + ".note.txt";
    std::string part = dest + ".part";
    FILE* f = std::fopen(part.c_str(), "wb");
    if (!f) return false;
    std::fprintf(
        f,
        "name=%s\nslot=%u\ntitleId=%s\nnote=Save note only; full Checkpoint-compatible Save + ExtData backup ships in v0.3\n",
        entry.name.c_str(),
        static_cast<unsigned>(entry.saveSlot),
        aura::FormatTitleIdHex(entry.titleId).c_str());
    std::fclose(f);
    std::remove(dest.c_str());
    if (std::rename(part.c_str(), dest.c_str()) != 0) {
        std::remove(part.c_str());
        return false;
    }
    outPath = dest;
    return true;
}

CiaInstallWorker::CiaInstallWorker() {
#ifdef __3DS__
    LightLock_Init(&_lock);
#endif
}

CiaInstallWorker::~CiaInstallWorker() {
    JoinAndCleanup();
}

#ifdef __3DS__
void CiaInstallWorker::WorkerMain(void* arg) {
    auto* self = static_cast<CiaInstallWorker*>(arg);
    std::string err;
    bool ok = InstallCiaFile(
        self->_path,
        self->_deleteAfter,
        [self](const InstallProgress& p) {
            LightLock_Lock(&self->_lock);
            self->_progress = p;
            LightLock_Unlock(&self->_lock);
        },
        err);

    LightLock_Lock(&self->_lock);
    self->_running = false;
    self->_completed = true;
    self->_succeeded = ok;
    self->_errorMsg = err;
    if (!ok) {
        self->_progress.active = false;
        self->_progress.failed = true;
        self->_progress.statusLine = err.empty() ? "Install failed" : err;
    }
    LightLock_Unlock(&self->_lock);
}
#endif

bool CiaInstallWorker::Start(std::string path, bool deleteAfter, bool isNew3ds) {
#ifdef __3DS__
    if (IsRunning()) return false;
    JoinAndCleanup();

    LightLock_Lock(&_lock);
    _path = std::move(path);
    _deleteAfter = deleteAfter;
    _running = true;
    _completed = false;
    _succeeded = false;
    _errorMsg.clear();
    _progress = InstallProgress{};
    _progress.active = true;
    _progress.title = _path;
    _progress.statusLine = "Starting installer worker...";
    LightLock_Unlock(&_lock);

    s32 coreId = isNew3ds ? 2 : 1;
    _thread = threadCreate(&CiaInstallWorker::WorkerMain, this, 32 * 1024, 0x30, coreId, false);
    if (!_thread) {
        LightLock_Lock(&_lock);
        _running = false;
        _completed = true;
        _succeeded = false;
        _errorMsg = "Failed spawning installer thread";
        _progress.active = false;
        _progress.failed = true;
        _progress.statusLine = _errorMsg;
        LightLock_Unlock(&_lock);
        return false;
    }
    return true;
#else
    (void)path; (void)deleteAfter; (void)isNew3ds;
    return false;
#endif
}

bool CiaInstallWorker::IsRunning() {
#ifdef __3DS__
    LightLock_Lock(&_lock);
    bool r = _running;
    LightLock_Unlock(&_lock);
    return r;
#else
    return false;
#endif
}

void CiaInstallWorker::Snapshot(InstallProgress& outProgress) {
#ifdef __3DS__
    LightLock_Lock(&_lock);
    outProgress = _progress;
    LightLock_Unlock(&_lock);
#else
    (void)outProgress;
#endif
}

bool CiaInstallWorker::TakeCompletion(bool& outSucceeded, std::string& outError) {
#ifdef __3DS__
    LightLock_Lock(&_lock);
    if (_running || !_completed) {
        LightLock_Unlock(&_lock);
        return false;
    }
    outSucceeded = _succeeded;
    outError = _errorMsg;
    _completed = false;
    LightLock_Unlock(&_lock);
    JoinAndCleanup();
    return true;
#else
    (void)outSucceeded; (void)outError;
    return false;
#endif
}

void CiaInstallWorker::JoinAndCleanup() {
#ifdef __3DS__
    if (_thread) {
        threadJoin(_thread, U64_MAX);
        threadFree(_thread);
        _thread = nullptr;
    }
#endif
}

}  // namespace aura3ds
