#include "aura3ds/cia_installer.hpp"
#include "aura3ds/logger.hpp"
#include "aura3ds/profile_store.hpp"
#include "aura3ds/push_protocol.hpp"
#include "aura/aura_atomic_fs.h"
#include "aura/metadata.hpp"
#include "aura/profiles.hpp"

#include <algorithm>
#include <cstdio>
#include <limits>
#include <sys/stat.h>
#include <vector>

#ifdef __3DS__
#include <3ds.h>
#endif

namespace aura3ds {
namespace {

bool ParseStrictHex16(std::string_view s, uint64_t& outTid) {
    if (s.size() != 16) return false;
    uint64_t tid = 0;
    for (char c : s) {
        tid <<= 4;
        if (c >= '0' && c <= '9') tid |= static_cast<uint64_t>(c - '0');
        else if (c >= 'A' && c <= 'F') tid |= static_cast<uint64_t>(c - 'A' + 10);
        else if (c >= 'a' && c <= 'f') tid |= static_cast<uint64_t>(c - 'a' + 10);
        else return false;
    }
    if (tid == 0) return false;
    outTid = tid;
    return true;
}

class WorkerLockGuard {
public:
#ifdef __3DS__
    explicit WorkerLockGuard(LightLock& lock) : _lock(lock) { LightLock_Lock(&_lock); }
    ~WorkerLockGuard() { LightLock_Unlock(&_lock); }
#else
    explicit WorkerLockGuard(std::mutex& lock) : _lock(lock) { _lock.lock(); }
    ~WorkerLockGuard() { _lock.unlock(); }
#endif
    WorkerLockGuard(const WorkerLockGuard&) = delete;
    WorkerLockGuard& operator=(const WorkerLockGuard&) = delete;

private:
#ifdef __3DS__
    LightLock& _lock;
#else
    std::mutex& _lock;
#endif
};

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

bool CheckInstallPreflight(
    bool batteryQueryOk,
    uint8_t batteryLevel,
    bool chargeQueryOk,
    bool isCharging,
    bool freeSpaceQueryOk,
    uint64_t freeBytes,
    uint64_t ciaSizeBytes,
    std::string& outReason) {

    if (!batteryQueryOk) {
        outReason = "Battery telemetry unavailable — refusing install";
        return false;
    }
    if (!chargeQueryOk) {
        outReason = "Charger telemetry unavailable — refusing install";
        return false;
    }
    if (!CheckInstallPowerGate(batteryLevel, isCharging, outReason)) {
        return false;
    }
    if (ciaSizeBytes == 0) {
        outReason = "Invalid .cia file size (0 bytes)";
        return false;
    }
    if (!freeSpaceQueryOk) {
        outReason = "SD free space telemetry unavailable — refusing install";
        return false;
    }
    static constexpr uint64_t kHeadroom = 32ULL * 1024ULL * 1024ULL;
    if (ciaSizeBytes > std::numeric_limits<uint64_t>::max() - kHeadroom ||
        freeBytes < ciaSizeBytes + kHeadroom) {
        outReason = "Insufficient SD space (need CIA size + 32 MiB)";
        return false;
    }
    outReason.clear();
    return true;
}

void FilterOwnedPendingTitles(
    const std::vector<uint64_t>& amPending,
    const std::vector<uint64_t>& ownedIds,
    std::vector<uint64_t>& outOwned,
    std::vector<uint64_t>& outForeign) {

    outOwned.clear();
    outForeign.clear();
    for (uint64_t tid : amPending) {
        if (tid == 0) continue;
        bool isOwned = std::find(ownedIds.begin(), ownedIds.end(), tid) != ownedIds.end();
        if (isOwned) {
            if (std::find(outOwned.begin(), outOwned.end(), tid) == outOwned.end()) {
                outOwned.push_back(tid);
            }
        } else {
            if (std::find(outForeign.begin(), outForeign.end(), tid) == outForeign.end()) {
                outForeign.push_back(tid);
            }
        }
    }
}

bool LoadOwnedPendingInstallIds(std::vector<uint64_t>& outIds, const std::string& txPath) {
    outIds.clear();
    if (txPath.empty()) return false;

    const AuraAtomicRecoverStatus rec =
        aura_recover_atomic_file_validated(txPath.c_str(), aura_validate_json_object_file, nullptr);
    if (rec == AURA_RECOVER_BLOCKED_CORRUPT) {
        return false;
    }
    if (!aura_fs_file_exists(txPath.c_str())) {
        return true;
    }

    FILE* f = std::fopen(txPath.c_str(), "rb");
    if (!f) return false;
    std::string raw;
    char buf[1024];
    while (size_t n = std::fread(buf, 1, sizeof(buf), f)) {
        if (raw.size() + n > 64u * 1024u) {
            std::fclose(f);
            return false;
        }
        raw.append(buf, n);
    }
    std::fclose(f);

    size_t pos = aura::detail::SkipWs(raw, 0);
    if (pos >= raw.size() || raw[pos] != '{') return false;
    ++pos;
    bool sawClose = false;
    bool sawArray = false;
    while (pos < raw.size()) {
        pos = aura::detail::SkipWs(raw, pos);
        if (pos >= raw.size()) return false;
        if (raw[pos] == '}') { ++pos; sawClose = true; break; }
        if (raw[pos] == ',') { ++pos; continue; }
        const size_t beforePos = pos;
        std::string key;
        if (!aura::detail::ParseJsonString(raw, pos, key)) return false;
        pos = aura::detail::SkipWs(raw, pos);
        if (pos >= raw.size() || raw[pos] != ':') return false;
        ++pos;
        pos = aura::detail::SkipWs(raw, pos);

        if (key == "ownedPendingTitleIds") {
            if (pos >= raw.size() || raw[pos] != '[') return false;
            sawArray = true;
            ++pos;
            bool arrClose = false;
            while (pos < raw.size()) {
                pos = aura::detail::SkipWs(raw, pos);
                if (pos >= raw.size()) return false;
                if (raw[pos] == ']') { ++pos; arrClose = true; break; }
                if (raw[pos] == ',') { ++pos; continue; }
                std::string hexStr;
                if (!aura::detail::ParseJsonString(raw, pos, hexStr)) return false;
                uint64_t tid = 0;
                if (ParseStrictHex16(hexStr, tid) &&
                    std::find(outIds.begin(), outIds.end(), tid) == outIds.end()) {
                    outIds.push_back(tid);
                }
            }
            if (!arrClose) return false;
        } else {
            if (!aura::detail::SkipJsonValue(raw, pos)) return false;
        }
        if (pos <= beforePos) return false;
    }
    if (!sawClose || !sawArray) {
        outIds.clear();
        return false;
    }
    pos = aura::detail::SkipWs(raw, pos);
    if (pos != raw.size()) {
        outIds.clear();
        return false;
    }
    return true;
}

bool SaveOwnedPendingInstallIds(const std::vector<uint64_t>& ids, const std::string& txPath) {
    if (txPath.empty()) return false;
    size_t slash = txPath.find_last_of('/');
    if (slash != std::string::npos) {
        EnsureDirRecursive(txPath.substr(0, slash));
    }

    std::vector<uint64_t> unique;
    unique.reserve(ids.size());
    for (uint64_t tid : ids) {
        if (tid != 0 && std::find(unique.begin(), unique.end(), tid) == unique.end()) {
            unique.push_back(tid);
        }
    }

    std::string json = "{\n  \"schemaVersion\": 1,\n  \"ownedPendingTitleIds\": [";
    for (size_t i = 0; i < unique.size(); ++i) {
        if (i != 0) json += ", ";
        json += "\"" + aura::FormatTitleIdHex(unique[i]) + "\"";
    }
    json += "]\n}\n";
    return aura_atomic_write_bytes(txPath.c_str(), json.data(), json.size());
}

bool RecordOwnedPendingInstallId(uint64_t titleId, const std::string& txPath) {
    if (titleId == 0) return false;
    std::vector<uint64_t> ids;
    if (!LoadOwnedPendingInstallIds(ids, txPath)) {
        ids.clear();
    }
    if (std::find(ids.begin(), ids.end(), titleId) == ids.end()) {
        ids.push_back(titleId);
    }
    return SaveOwnedPendingInstallIds(ids, txPath);
}

bool RemoveOwnedPendingInstallId(uint64_t titleId, const std::string& txPath) {
    if (titleId == 0) return false;
    std::vector<uint64_t> ids;
    if (!LoadOwnedPendingInstallIds(ids, txPath)) {
        return false;
    }
    ids.erase(std::remove(ids.begin(), ids.end(), titleId), ids.end());
    return SaveOwnedPendingInstallIds(ids, txPath);
}

bool InstallCiaFile(const std::string& path, bool deleteAfter, const InstallProgressCallback& cb, std::string& outError) {
#ifdef __3DS__
    struct stat st{};
    if (stat(path.c_str(), &st) != 0 || S_ISDIR(st.st_mode) || st.st_size <= 0) {
        outError = "Could not open .cia file";
        return false;
    }
    uint64_t totalSize = static_cast<uint64_t>(st.st_size);

    CiaMetadata meta{};
    if (!InspectCiaFileMetadata(path, meta, outError)) {
        if (outError.empty()) outError = "Invalid or corrupt .cia metadata";
        return false;
    }

    u8 bat = 0;
    u8 chg = 0;
    const bool batOk = R_SUCCEEDED(PTMU_GetBatteryLevel(&bat));
    const bool chgOk = R_SUCCEEDED(PTMU_GetBatteryChargeState(&chg));
    FS_ArchiveResource sdRes{};
    const bool spaceOk = R_SUCCEEDED(FSUSER_GetArchiveResource(&sdRes, SYSTEM_MEDIATYPE_SD));
    const uint64_t freeBytes = spaceOk
        ? (static_cast<uint64_t>(sdRes.clusterSize) * static_cast<uint64_t>(sdRes.freeClusters))
        : 0ULL;

    if (!CheckInstallPreflight(batOk, bat, chgOk, chg != 0, spaceOk, freeBytes, totalSize, outError)) {
        return false;
    }

    FILE* src = std::fopen(path.c_str(), "rb");
    if (!src) {
        outError = "Failed opening .cia";
        return false;
    }

    if (!RecordOwnedPendingInstallId(meta.titleId)) {
        std::fclose(src);
        outError = "Failed persisting CIA install tx ownership";
        return false;
    }

    SleepLockGuard sleepLock;

    Handle ciaHandle = 0;
    Result rc = AM_StartCiaInstall(MEDIATYPE_SD, &ciaHandle);
    if (R_FAILED(rc)) {
        std::fclose(src);
        RemoveOwnedPendingInstallId(meta.titleId);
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
            RemoveOwnedPendingInstallId(meta.titleId);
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
        RemoveOwnedPendingInstallId(meta.titleId);
        outError = "Truncated .cia read during install";
        return false;
    }

    rc = FSFILE_Flush(ciaHandle);
    if (R_FAILED(rc)) {
        AM_CancelCIAInstall(ciaHandle);
        RemoveOwnedPendingInstallId(meta.titleId);
        outError = "FSFILE_Flush failed during .cia install";
        return false;
    }

    rc = AM_FinishCiaInstall(ciaHandle);
    if (R_FAILED(rc)) {
        AM_CancelCIAInstall(ciaHandle);
        RemoveOwnedPendingInstallId(meta.titleId);
        outError = "AM_FinishCiaInstall failed";
        return false;
    }

    RemoveOwnedPendingInstallId(meta.titleId);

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

std::vector<uint64_t> CheckPendingCiaRecovery(const std::string& txPath) {
    std::vector<uint64_t> ownedPending;
#ifdef __3DS__
    u32 count = 0;
    if (R_FAILED(AM_GetNumPendingTitles(&count, MEDIATYPE_SD)) || count == 0) {
        return ownedPending;
    }
    std::vector<uint64_t> amPending(count);
    u32 outNum = 0;
    if (R_FAILED(AM_GetPendingTitleList(&outNum, amPending.data(), count, MEDIATYPE_SD))) {
        return ownedPending;
    }
    amPending.resize(outNum);

    std::vector<uint64_t> ownedIds;
    if (!LoadOwnedPendingInstallIds(ownedIds, txPath)) {
        AuraLog(LogLevel::Warn, "cia_install_tx.json unreadable — ignoring AM pending titles safely");
        return ownedPending;
    }

    std::vector<uint64_t> foreign;
    FilterOwnedPendingTitles(amPending, ownedIds, ownedPending, foreign);
    if (!foreign.empty()) {
        AuraLog(
            LogLevel::Info,
            "Ignored " + std::to_string(foreign.size()) + " foreign pending CIA title(s) not owned by Aura");
    }
#else
    (void)txPath;
#endif
    return ownedPending;
}

bool ClearPendingCiaTitle(uint64_t titleId, std::string& outError, const std::string& txPath) {
    std::vector<uint64_t> ownedIds;
    if (!LoadOwnedPendingInstallIds(ownedIds, txPath) ||
        std::find(ownedIds.begin(), ownedIds.end(), titleId) == ownedIds.end()) {
        outError = "Refusing to delete foreign pending CIA title (not owned by Aura)";
        return false;
    }
#ifdef __3DS__
    Result rc = AM_DeletePendingTitle(MEDIATYPE_SD, titleId);
    if (R_FAILED(rc) && R_SUMMARY(rc) != RS_NOTFOUND) {
        outError = "AM_DeletePendingTitle failed";
        return false;
    }
    RemoveOwnedPendingInstallId(titleId, txPath);
    return true;
#else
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
            WorkerLockGuard guard(self->_lock);
            self->_progress = p;
        },
        err);

    WorkerLockGuard guard(self->_lock);
    self->_running = false;
    self->_completions.push_back(CiaInstallCompletion{self->_path, ok, err});
    if (!ok) {
        self->_progress.active = false;
        self->_progress.failed = true;
        self->_progress.statusLine = err.empty() ? "Install failed" : err;
    }
}
#endif

bool CiaInstallWorker::Start(std::string path, bool deleteAfter, bool isNew3ds) {
#ifdef __3DS__
    if (IsRunning()) return false;
    JoinAndCleanup();

    {
        WorkerLockGuard guard(_lock);
        _path = std::move(path);
        _deleteAfter = deleteAfter;
        _running = true;
        _progress = InstallProgress{};
        _progress.active = true;
        _progress.title = _path;
        _progress.statusLine = "Starting installer worker...";
    }

    s32 coreId = isNew3ds ? 2 : 1;
    _thread = threadCreate(&CiaInstallWorker::WorkerMain, this, 32 * 1024, 0x30, coreId, false);
    if (!_thread) {
        WorkerLockGuard guard(_lock);
        _running = false;
        const std::string err = "Failed spawning installer thread";
        _completions.push_back(CiaInstallCompletion{_path, false, err});
        _progress.active = false;
        _progress.failed = true;
        _progress.statusLine = err;
        return false;
    }
    return true;
#else
    (void)path; (void)deleteAfter; (void)isNew3ds;
    return false;
#endif
}

bool CiaInstallWorker::IsRunning() {
    WorkerLockGuard guard(_lock);
    return _running;
}

void CiaInstallWorker::Snapshot(InstallProgress& outProgress) {
    WorkerLockGuard guard(_lock);
    outProgress = _progress;
}

void CiaInstallWorker::PushCompletionForTests(std::string path, bool succeeded, std::string error) {
    WorkerLockGuard guard(_lock);
    _completions.push_back(CiaInstallCompletion{std::move(path), succeeded, std::move(error)});
}

bool CiaInstallWorker::TakeCompletion(CiaInstallCompletion& outCompletion) {
    bool shouldJoin = false;
    {
        WorkerLockGuard guard(_lock);
        if (_completions.empty()) {
            return false;
        }
        outCompletion = std::move(_completions.front());
        _completions.pop_front();
        shouldJoin = !_running;
    }
    if (shouldJoin) {
        JoinAndCleanup();
    }
    return true;
}

bool CiaInstallWorker::TakeCompletion(bool& outSucceeded, std::string& outError) {
    CiaInstallCompletion comp;
    if (!TakeCompletion(comp)) return false;
    outSucceeded = comp.succeeded;
    outError = std::move(comp.error);
    return true;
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
