#include "aura3ds/cia_installer.hpp"
#include "aura3ds/logger.hpp"
#include "aura3ds/update.hpp"
#include "aura3ds/profile_store.hpp"
#include "aura3ds/push_protocol.hpp"
#include "aura/aura_atomic_fs.h"
#include "aura/metadata.hpp"
#include "aura/profiles.hpp"

#include <algorithm>
#include <cctype>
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

bool ParseHexArrayField(const std::string& raw, size_t& pos, std::vector<uint64_t>& outIds) {
    outIds.clear();
    if (pos >= raw.size() || raw[pos] != '[') return false;
    ++pos;
    bool arrClose = false;
    while (pos < raw.size()) {
        pos = aura::detail::SkipWs(raw, pos);
        if (pos >= raw.size()) return false;
        if (raw[pos] == ']') {
            ++pos;
            arrClose = true;
            break;
        }
        if (!outIds.empty()) {
            if (raw[pos] != ',') return false;
            pos = aura::detail::SkipWs(raw, pos + 1);
        }
        std::string hexStr;
        if (!aura::detail::ParseJsonString(raw, pos, hexStr)) return false;
        uint64_t tid = 0;
        if (!ParseStrictHex16(hexStr, tid)) {
            return false;
        }
        if (std::find(outIds.begin(), outIds.end(), tid) == outIds.end()) {
            outIds.push_back(tid);
        }
    }
    return arrClose;
}

bool ParseUintField(const std::string& raw, size_t& pos, uint64_t& outVal) {
    if (pos >= raw.size() || !std::isdigit(static_cast<unsigned char>(raw[pos]))) {
        return false;
    }
    uint64_t v = 0;
    while (pos < raw.size() && std::isdigit(static_cast<unsigned char>(raw[pos]))) {
        uint64_t digit = static_cast<uint64_t>(raw[pos] - '0');
        if (v > (std::numeric_limits<uint64_t>::max() - digit) / 10ULL) return false;
        v = v * 10ULL + digit;
        ++pos;
    }
    outVal = v;
    return true;
}

bool IsValidTxPhase(std::string_view phase) {
    return phase == "IDLE" || phase == "STARTING" || phase == "WRITING" ||
           phase == "FINISHING" || phase == "CANCEL_PENDING";
}

void AppendUniqueTitleId(std::vector<uint64_t>& vec, uint64_t titleId) {
    if (titleId != 0 && std::find(vec.begin(), vec.end(), titleId) == vec.end()) {
        vec.push_back(titleId);
    }
}

bool LoadCiaInstallTxLedgerInternal(
    CiaInstallTxLedger& outLedger,
    bool& outExisted,
    const std::string& txPath) {

    outLedger = CiaInstallTxLedger{};
    outExisted = false;
    if (txPath.empty()) return false;

    const AuraAtomicRecoverStatus rec =
        aura_recover_atomic_file_validated(txPath.c_str(), aura_validate_json_object_file, nullptr);
    if (rec == AURA_RECOVER_BLOCKED_CORRUPT) {
        return false;
    }
    if (!aura_fs_file_exists(txPath.c_str())) {
        return true;
    }
    outExisted = true;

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
    if (std::ferror(f)) {
        std::fclose(f);
        return false;
    }
    std::fclose(f);

    size_t pos = aura::detail::SkipWs(raw, 0);
    if (pos >= raw.size() || raw[pos] != '{') return false;
    ++pos;
    bool sawClose = false;
    bool sawOwned = false, sawVersion = false, sawPhase = false;
    bool sawActive = false, sawForeign = false, first = true;
    while (pos < raw.size()) {
        pos = aura::detail::SkipWs(raw, pos);
        if (pos >= raw.size()) return false;
        if (raw[pos] == '}') { ++pos; sawClose = true; break; }
        if (!first) {
            if (raw[pos] != ',') return false;
            pos = aura::detail::SkipWs(raw, pos + 1);
        }
        first = false;
        const size_t beforePos = pos;
        std::string key;
        if (!aura::detail::ParseJsonString(raw, pos, key)) return false;
        pos = aura::detail::SkipWs(raw, pos);
        if (pos >= raw.size() || raw[pos] != ':') return false;
        ++pos;
        pos = aura::detail::SkipWs(raw, pos);

        if (key == "schemaVersion") {
            if (sawVersion) return false;
            sawVersion = true;
            uint64_t ver = 0;
            if (!ParseUintField(raw, pos, ver) || (ver != 1 && ver != 2)) return false;
            outLedger.schemaVersion = static_cast<uint32_t>(ver);
        } else if (key == "phase") {
            if (sawPhase) return false;
            sawPhase = true;
            std::string ph;
            if (!aura::detail::ParseJsonString(raw, pos, ph) || !IsValidTxPhase(ph)) return false;
            outLedger.phase = std::move(ph);
        } else if (key == "activeTitleId") {
            if (sawActive) return false;
            sawActive = true;
            std::string hexStr;
            if (!aura::detail::ParseJsonString(raw, pos, hexStr)) return false;
            if (hexStr.empty() || hexStr == "0000000000000000") {
                outLedger.activeTitleId = 0;
            } else {
                uint64_t tid = 0;
                if (!ParseStrictHex16(hexStr, tid)) return false;
                outLedger.activeTitleId = tid;
            }
        } else if (key == "ownedPendingTitleIds") {
            if (sawOwned) return false;
            if (!ParseHexArrayField(raw, pos, outLedger.ownedPendingTitleIds)) return false;
            sawOwned = true;
        } else if (key == "preExistingPendingTitleIds") {
            if (sawForeign) return false;
            sawForeign = true;
            if (!ParseHexArrayField(raw, pos, outLedger.preExistingPendingTitleIds)) return false;
        } else {
            if (!aura::detail::SkipJsonValue(raw, pos)) return false;
        }
        if (pos <= beforePos) return false;
    }
    // Legacy ledgers contained only the ownership list. A damaged v2 file
    // must not silently lose its list of exclusions or its transaction state.
    const bool legacy = !sawVersion || outLedger.schemaVersion == 1;
    if (!sawClose || !sawOwned || (!legacy && !(sawPhase && sawActive && sawForeign)) ||
        (!sawVersion && (sawPhase || sawActive || sawForeign))) {
        outLedger = CiaInstallTxLedger{};
        return false;
    }
    pos = aura::detail::SkipWs(raw, pos);
    if (pos != raw.size()) {
        outLedger = CiaInstallTxLedger{};
        return false;
    }
    if (!IsValidTxPhase(outLedger.phase)) {
        outLedger.phase = "IDLE";
    }
    return true;
}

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

bool LoadCiaInstallTxLedger(CiaInstallTxLedger& outLedger, const std::string& txPath) {
    bool existed = false;
    return LoadCiaInstallTxLedgerInternal(outLedger, existed, txPath);
}

bool SaveCiaInstallTxLedger(const CiaInstallTxLedger& ledger, const std::string& txPath) {
    if (txPath.empty()) return false;
    size_t slash = txPath.find_last_of('/');
    if (slash != std::string::npos) {
        EnsureDirRecursive(txPath.substr(0, slash));
    }

    auto formatTidArray = [](const std::vector<uint64_t>& ids) {
        std::vector<uint64_t> unique;
        unique.reserve(ids.size());
        for (uint64_t tid : ids) {
            AppendUniqueTitleId(unique, tid);
        }
        std::string s = "[";
        for (size_t i = 0; i < unique.size(); ++i) {
            if (i != 0) s += ", ";
            s += "\"" + aura::FormatTitleIdHex(unique[i]) + "\"";
        }
        s += "]";
        return s;
    };

    const std::string phase = IsValidTxPhase(ledger.phase) ? ledger.phase : "IDLE";
    const std::string activeHex = ledger.activeTitleId != 0
        ? aura::FormatTitleIdHex(ledger.activeTitleId)
        : std::string("0000000000000000");

    std::string json = "{\n";
    json += "  \"schemaVersion\": 2,\n";
    json += "  \"phase\": \"" + phase + "\",\n";
    json += "  \"activeTitleId\": \"" + activeHex + "\",\n";
    json += "  \"ownedPendingTitleIds\": " + formatTidArray(ledger.ownedPendingTitleIds) + ",\n";
    json += "  \"preExistingPendingTitleIds\": " + formatTidArray(ledger.preExistingPendingTitleIds) + "\n";
    json += "}\n";
    return aura_atomic_write_bytes(txPath.c_str(), json.data(), json.size());
}

bool BeginCiaInstallTransaction(
    uint64_t titleId,
    const std::vector<uint64_t>& amPendingBeforeStart,
    const std::string& txPath) {

    // A previous install may belong to another application. Never resume or
    // adopt it, even if a stale ledger still lists this title as ours.
    if (!titleId || std::find(amPendingBeforeStart.begin(), amPendingBeforeStart.end(), titleId)
            != amPendingBeforeStart.end()) return false;
    CiaInstallTxLedger previous{};
    bool existed = false;
    if (!LoadCiaInstallTxLedgerInternal(previous, existed, txPath)) return false;

    CiaInstallTxLedger ledger{};
    ledger.phase = "STARTING";
    ledger.activeTitleId = titleId;
    // Reconcile against this AM snapshot. Expired ownership and exclusions
    // must not carry over to a future install of the same title.
    const auto& owned = previous.ownedPendingTitleIds;
    const auto& foreign = previous.preExistingPendingTitleIds;
    for (uint64_t tid : amPendingBeforeStart) {
        const bool ours = std::find(owned.begin(), owned.end(), tid) != owned.end() &&
            std::find(foreign.begin(), foreign.end(), tid) == foreign.end();
        AppendUniqueTitleId(ours ? ledger.ownedPendingTitleIds : ledger.preExistingPendingTitleIds, tid);
    }
    AppendUniqueTitleId(ledger.ownedPendingTitleIds, titleId);
    return SaveCiaInstallTxLedger(ledger, txPath);
}

bool UpdateCiaInstallTxPhase(
    const std::string& phase,
    uint64_t activeTitleId,
    const std::string& txPath) {

    if (!IsValidTxPhase(phase)) return false;
    CiaInstallTxLedger ledger{};
    bool existed = false;
    if (!LoadCiaInstallTxLedgerInternal(ledger, existed, txPath) || !existed ||
        ledger.activeTitleId != activeTitleId ||
        std::find(ledger.ownedPendingTitleIds.begin(), ledger.ownedPendingTitleIds.end(), activeTitleId)
            == ledger.ownedPendingTitleIds.end()) return false;
    ledger.schemaVersion = 2;
    ledger.phase = phase;
    ledger.activeTitleId = activeTitleId;
    return SaveCiaInstallTxLedger(ledger, txPath);
}

bool FinishOrCancelCiaInstallTransaction(
    uint64_t titleId,
    bool amCancelledCleanly,
    const std::string& txPath) {

    CiaInstallTxLedger ledger{};
    bool existed = false;
    if (!LoadCiaInstallTxLedgerInternal(ledger, existed, txPath)) {
        return false;
    }
    ledger.schemaVersion = 2;
    if (amCancelledCleanly) {
        if (titleId != 0) {
            ledger.ownedPendingTitleIds.erase(
                std::remove(ledger.ownedPendingTitleIds.begin(), ledger.ownedPendingTitleIds.end(), titleId),
                ledger.ownedPendingTitleIds.end());
        }
        ledger.phase = "IDLE";
        ledger.activeTitleId = 0;
    } else {
        if (titleId != 0 &&
            std::find(ledger.preExistingPendingTitleIds.begin(),
                      ledger.preExistingPendingTitleIds.end(),
                      titleId) == ledger.preExistingPendingTitleIds.end()) {
            AppendUniqueTitleId(ledger.ownedPendingTitleIds, titleId);
        }
        ledger.phase = "CANCEL_PENDING";
        ledger.activeTitleId = titleId;
    }
    return SaveCiaInstallTxLedger(ledger, txPath);
}

bool LoadOwnedPendingInstallIds(std::vector<uint64_t>& outIds, const std::string& txPath) {
    outIds.clear();
    CiaInstallTxLedger ledger{};
    if (!LoadCiaInstallTxLedger(ledger, txPath)) {
        return false;
    }
    outIds = std::move(ledger.ownedPendingTitleIds);
    return true;
}

bool SaveOwnedPendingInstallIds(const std::vector<uint64_t>& ids, const std::string& txPath) {
    CiaInstallTxLedger ledger{};
    bool existed = false;
    if (!LoadCiaInstallTxLedgerInternal(ledger, existed, txPath)) {
        if (existed || aura_fs_file_exists(txPath.c_str())) {
            return false;
        }
        ledger = CiaInstallTxLedger{};
    }
    ledger.schemaVersion = 2;
    ledger.ownedPendingTitleIds.clear();
    for (uint64_t tid : ids) {
        AppendUniqueTitleId(ledger.ownedPendingTitleIds, tid);
    }
    return SaveCiaInstallTxLedger(ledger, txPath);
}

bool RecordOwnedPendingInstallId(uint64_t titleId, const std::string& txPath) {
    if (titleId == 0) return false;
    CiaInstallTxLedger ledger{};
    bool existed = false;
    if (!LoadCiaInstallTxLedgerInternal(ledger, existed, txPath)) {
        return false;  // Fail closed on unreadable/corrupt ledger.
    }
    ledger.schemaVersion = 2;
    AppendUniqueTitleId(ledger.ownedPendingTitleIds, titleId);
    return SaveCiaInstallTxLedger(ledger, txPath);
}

bool RemoveOwnedPendingInstallId(uint64_t titleId, const std::string& txPath) {
    if (titleId == 0) return false;
    CiaInstallTxLedger ledger{};
    if (!LoadCiaInstallTxLedger(ledger, txPath)) {
        return false;
    }
    ledger.ownedPendingTitleIds.erase(
        std::remove(ledger.ownedPendingTitleIds.begin(), ledger.ownedPendingTitleIds.end(), titleId),
        ledger.ownedPendingTitleIds.end());
    if (ledger.activeTitleId == titleId) {
        ledger.activeTitleId = 0;
        ledger.phase = "IDLE";
    }
    return SaveCiaInstallTxLedger(ledger, txPath);
}

bool InstallCiaFile(
    const ApprovedCiaInstall& approved,
    const InstallProgressCallback& cb,
    std::string& outError) {

    std::array<uint8_t, 32> expectedDigest{};
    if (approved.path.empty() || !ParseHexSha256(approved.expectedSha256Hex, expectedDigest)) {
        outError = "Missing or invalid approved CIA SHA-256 digest";
        return false;
    }

#ifdef __3DS__
    struct stat st{};
    if (stat(approved.path.c_str(), &st) != 0 || S_ISDIR(st.st_mode) || st.st_size <= 0) {
        outError = "Could not open .cia file";
        return false;
    }
    uint64_t totalSize = static_cast<uint64_t>(st.st_size);
    if (approved.expectedFileSize != 0 && totalSize != approved.expectedFileSize) {
        outError = "CIA file size changed after confirmation (refusing install)";
        return false;
    }

    CiaMetadata meta{};
    if (!InspectCiaFileMetadata(approved.path, meta, outError)) {
        if (outError.empty()) outError = "Invalid or corrupt .cia metadata";
        return false;
    }
    if (meta.titleId != approved.expectedTitleId || meta.titleVersion != approved.expectedTitleVersion ||
        totalSize != approved.expectedFileSize) {
        outError = "CIA details changed after confirmation. Review again.";
        return false;
    }
    const auto category = meta.titleId >> 32;
    if ((category != 0x00040000 && category != 0x0004000E && category != 0x0004008C) ||
        !static_cast<uint32_t>(meta.titleId)) {
        outError = "Only 3DS apps, game updates and DLC can install to SD.";
        return false;
    }
    u64 running = 0;
    if (R_FAILED(APT_GetProgramID(&running)) || !running || running == meta.titleId) {
        outError = "Cannot safely replace the running app.";
        return false;
    }
    uint16_t current = 0;
    if (meta.titleId == update::title) {
        // A confirmed path alone is not proof of an authorized Aura upgrade.
        // Match a signed header and recheck the streamed bytes before commit.
        bool authorized = false;
        if (envIsHomebrew() && approved.path == update::installer &&
            update::installed(current) && current < meta.titleVersion) {
            for (const char* path : update::sources) {
                update::Package p;
                if (update::inspect(path,p) && p.build == meta.titleVersion &&
                    p.size == totalSize && p.digest == approved.expectedSha256Hex) {
                    authorized = true;
                    break;
                }
            }
        }
        if (!authorized) {
            outError = "Use Software update for Aura, or install with FBI.";
            return false;
        }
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

    std::vector<uint64_t> amPendingBeforeStart;
    u32 pendCount = 0;
    Result pendRc = AM_GetNumPendingTitles(&pendCount, MEDIATYPE_SD);
    if (R_FAILED(pendRc)) {
        outError = "AM_GetNumPendingTitles failed before install";
        return false;
    }
    if (pendCount > 0) {
        amPendingBeforeStart.resize(pendCount);
        u32 outPend = 0;
        if (R_FAILED(AM_GetPendingTitleList(&outPend, amPendingBeforeStart.data(), pendCount, MEDIATYPE_SD))) {
            outError = "AM_GetPendingTitleList failed before install";
            return false;
        }
        amPendingBeforeStart.resize(outPend);
    }

    if (std::find(amPendingBeforeStart.begin(), amPendingBeforeStart.end(), meta.titleId)
            != amPendingBeforeStart.end()) {
        outError = "Another install of this title is pending. Resolve it first.";
        return false;
    }

    FILE* src = std::fopen(approved.path.c_str(), "rb");
    if (!src) {
        outError = "Failed opening .cia";
        return false;
    }

    if (!BeginCiaInstallTransaction(meta.titleId, amPendingBeforeStart)) {
        std::fclose(src);
        outError = "Failed persisting CIA install tx ownership";
        return false;
    }

    SleepLockGuard sleepLock;

    if (meta.titleId == update::title && !update::record("installing",current,meta.titleVersion)) {
        std::fclose(src);
        FinishOrCancelCiaInstallTransaction(meta.titleId, true);
        outError = "Cannot save update status. Check the SD card.";
        return false;
    }
    Handle ciaHandle = 0;
    Result rc = AM_StartCiaInstall(MEDIATYPE_SD, &ciaHandle);
    if (R_FAILED(rc)) {
        std::fclose(src);
        FinishOrCancelCiaInstallTransaction(meta.titleId, true);
        if (meta.titleId == update::title) update::record("running",current,current);
        outError = "AM_StartCiaInstall failed";
        return false;
    }

    auto persistPhase = [&](const char* phase) {
        if (UpdateCiaInstallTxPhase(phase, meta.titleId)) return true;
        const Result cancelRc = AM_CancelCIAInstall(ciaHandle);
        FinishOrCancelCiaInstallTransaction(meta.titleId, R_SUCCEEDED(cancelRc));
        outError = R_FAILED(cancelRc)
            ? "Install status lost. Review pending installations."
            : "Cannot save install status. Check the SD card.";
        return false;
    };
    if (!persistPhase("WRITING")) {
        std::fclose(src);
        return false;
    }

    std::vector<u8> chunk(128 * 1024);
    uint64_t offset = 0;
    u64 startTick = svcGetSystemTick();
    Sha256 hasher;
    bool readError = false;

    while (offset < totalSize) {
        const size_t wanted = std::min<uint64_t>(chunk.size(), totalSize - offset);
        size_t n = std::fread(chunk.data(), 1, wanted, src);
        if (n == 0) {
            if (std::ferror(src)) readError = true;
            break;
        }
        hasher.Update(chunk.data(), n);

        u32 written = 0;
        rc = FSFILE_Write(ciaHandle, &written, offset, chunk.data(), static_cast<u32>(n), 0);
        if (R_FAILED(rc) || written != n) {
            Result cancelRc = AM_CancelCIAInstall(ciaHandle);
            FinishOrCancelCiaInstallTransaction(meta.titleId, R_SUCCEEDED(cancelRc));
            std::fclose(src);
            outError = R_FAILED(cancelRc)
                ? "FSFILE_Write failed and AM_CancelCIAInstall failed (pending cleanup may be needed)"
                : "FSFILE_Write failed during .cia install";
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
            prog.title = approved.path;
            prog.statusLine = "Installing .cia on background core...";
            cb(prog);
        }
    }

    if (std::fgetc(src) != EOF || std::ferror(src)) readError = true;
    std::fclose(src);
    if (readError || offset != totalSize) {
        Result cancelRc = AM_CancelCIAInstall(ciaHandle);
        FinishOrCancelCiaInstallTransaction(meta.titleId, R_SUCCEEDED(cancelRc));
        outError = R_FAILED(cancelRc)
            ? "Unexpected .cia length or read error and AM_CancelCIAInstall failed"
            : "Unexpected .cia length or read error during install";
        return false;
    }

    const std::array<uint8_t, 32> actualDigest = hasher.Final();
    if (!ConstantTimeEquals(actualDigest.data(), expectedDigest.data(), 32)) {
        Result cancelRc = AM_CancelCIAInstall(ciaHandle);
        FinishOrCancelCiaInstallTransaction(meta.titleId, R_SUCCEEDED(cancelRc));
        outError = R_FAILED(cancelRc)
            ? "CIA SHA-256 mismatch during install and AM_CancelCIAInstall failed"
            : "CIA SHA-256 mismatch during install (aborted safely; file preserved)";
        return false;
    }

    if (!persistPhase("FINISHING")) return false;

    rc = FSFILE_Flush(ciaHandle);
    if (R_FAILED(rc)) {
        Result cancelRc = AM_CancelCIAInstall(ciaHandle);
        FinishOrCancelCiaInstallTransaction(meta.titleId, R_SUCCEEDED(cancelRc));
        outError = R_FAILED(cancelRc)
            ? "FSFILE_Flush failed and AM_CancelCIAInstall failed"
            : "FSFILE_Flush failed during .cia install";
        return false;
    }

    rc = AM_FinishCiaInstall(ciaHandle);
    if (R_FAILED(rc)) {
        Result cancelRc = AM_CancelCIAInstall(ciaHandle);
        FinishOrCancelCiaInstallTransaction(meta.titleId, R_SUCCEEDED(cancelRc));
        outError = R_FAILED(cancelRc)
            ? "AM_FinishCiaInstall failed and AM_CancelCIAInstall failed"
            : "AM_FinishCiaInstall failed";
        return false;
    }

    FinishOrCancelCiaInstallTransaction(meta.titleId, true);

    if (approved.deleteAfterInstall) {
        std::remove(approved.path.c_str());
    }

    if (cb) {
        InstallProgress done;
        done.done = true;
        done.percent = 100;
        done.bytesDone = totalSize;
        done.bytesTotal = totalSize;
        done.title = approved.path;
        done.statusLine = "Installed as Gift!";
        cb(done);
    }
    return true;
#else
    (void)cb;
    outError = "CIA installation requires 3DS AM service";
    return false;
#endif
}

bool InstallCiaFile(const std::string& path, bool deleteAfter, const InstallProgressCallback& cb, std::string& outError) {
    (void)path;
    (void)deleteAfter;
    (void)cb;
    outError = "Refusing unverified CIA install without approved SHA-256";
    return false;
}

bool DeleteUserTitle(uint64_t titleId, uint8_t mediaType, std::string& outError) {
#ifdef __3DS__
    u64 running = 0;
    if (mediaType != MEDIATYPE_SD || titleId >> 32 != 0x00040000 ||
        titleId == update::title || R_FAILED(APT_GetProgramID(&running)) || !running || running == titleId) {
        outError = "Only inactive user apps on SD can be removed here.";
        return false;
    }
    Result rc = AM_DeleteUserTitle(MEDIATYPE_SD, titleId);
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

PendingCiaRecoveryStatus CheckPendingCiaRecoveryDetailed(const std::string& txPath) {
    PendingCiaRecoveryStatus status;
    CiaInstallTxLedger ledger{};
    if (!LoadCiaInstallTxLedger(ledger, txPath)) {
        status.ok = false;
        status.error = "CIA install transaction ledger unreadable";
        AuraLog(LogLevel::Warn, status.error);
        return status;
    }
#ifdef __3DS__
    u32 count = 0;
    if (R_FAILED(AM_GetNumPendingTitles(&count, MEDIATYPE_SD))) {
        status.ok = false;
        status.error = "AM_GetNumPendingTitles failed during recovery scan";
        AuraLog(LogLevel::Warn, status.error);
        return status;
    }
    if (count == 0) {
        return status;
    }
    std::vector<uint64_t> amPending(count);
    u32 outNum = 0;
    if (R_FAILED(AM_GetPendingTitleList(&outNum, amPending.data(), count, MEDIATYPE_SD))) {
        status.ok = false;
        status.error = "AM_GetPendingTitleList failed during recovery scan";
        AuraLog(LogLevel::Warn, status.error);
        return status;
    }
    amPending.resize(outNum);

    std::vector<uint64_t> ownedExcludingPreExisting;
    for (uint64_t tid : ledger.ownedPendingTitleIds) {
        if (std::find(ledger.preExistingPendingTitleIds.begin(),
                      ledger.preExistingPendingTitleIds.end(),
                      tid) == ledger.preExistingPendingTitleIds.end()) {
            ownedExcludingPreExisting.push_back(tid);
        }
    }

    std::vector<uint64_t> foreign;
    FilterOwnedPendingTitles(amPending, ownedExcludingPreExisting, status.ownedPendingTitles, foreign);
    if (!foreign.empty()) {
        AuraLog(
            LogLevel::Info,
            "Ignored " + std::to_string(foreign.size()) + " foreign pending CIA title(s) not owned by Aura");
    }
#else
    (void)ledger;
#endif
    return status;
}

std::vector<uint64_t> CheckPendingCiaRecovery(const std::string& txPath) {
    return CheckPendingCiaRecoveryDetailed(txPath).ownedPendingTitles;
}

bool ClearPendingCiaTitle(uint64_t titleId, std::string& outError, const std::string& txPath) {
    CiaInstallTxLedger ledger{};
    if (!LoadCiaInstallTxLedger(ledger, txPath)) {
        outError = "CIA install transaction ledger unreadable";
        return false;
    }
    const bool isOwned =
        std::find(ledger.ownedPendingTitleIds.begin(), ledger.ownedPendingTitleIds.end(), titleId) !=
            ledger.ownedPendingTitleIds.end() &&
        std::find(ledger.preExistingPendingTitleIds.begin(), ledger.preExistingPendingTitleIds.end(), titleId) ==
            ledger.preExistingPendingTitleIds.end();
    if (!isOwned) {
        outError = "Refusing to delete foreign pending CIA title (not owned by Aura)";
        return false;
    }
#ifdef __3DS__
    Result rc = AM_DeletePendingTitle(MEDIATYPE_SD, titleId);
    if (R_FAILED(rc) && R_SUMMARY(rc) != RS_NOTFOUND) {
        outError = "AM_DeletePendingTitle failed";
        return false;
    }
    if (!FinishOrCancelCiaInstallTransaction(titleId, true, txPath)) {
        outError = "Deleted pending title but failed updating tx ledger";
        return false;
    }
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
    ApprovedCiaInstall job;
    {
        WorkerLockGuard guard(self->_lock);
        job = self->_approved;
    }
    bool ok = InstallCiaFile(
        job,
        [self, path = job.path](const InstallProgress& p) {
            WorkerLockGuard guard(self->_lock);
            self->_progress = p;
            if (self->_progress.title.empty()) self->_progress.title = path;
        },
        err);

    WorkerLockGuard guard(self->_lock);
    self->_running = false;
    self->_completions.push_back(CiaInstallCompletion{job.path, ok, err});
    if (!ok) {
        self->_progress.active = false;
        self->_progress.failed = true;
        self->_progress.statusLine = err.empty() ? "Install failed" : err;
    }
}
#endif

bool CiaInstallWorker::Start(ApprovedCiaInstall approved, bool isNew3ds) {
#ifdef __3DS__
    if (IsRunning()) return false;
    JoinAndCleanup();

    {
        WorkerLockGuard guard(_lock);
        _approved = std::move(approved);
        _running = true;
        _progress = InstallProgress{};
        _progress.active = true;
        _progress.title = _approved.path;
        _progress.statusLine = "Starting installer worker...";
    }

    s32 coreId = isNew3ds ? 2 : 1;
    _thread = threadCreate(&CiaInstallWorker::WorkerMain, this, 32 * 1024, 0x30, coreId, false);
    if (!_thread) {
        WorkerLockGuard guard(_lock);
        _running = false;
        const std::string err = "Failed spawning installer thread";
        _completions.push_back(CiaInstallCompletion{_approved.path, false, err});
        _progress.active = false;
        _progress.failed = true;
        _progress.statusLine = err;
        return false;
    }
    return true;
#else
    (void)approved;
    (void)isNew3ds;
    return false;
#endif
}

bool CiaInstallWorker::Start(std::string path, bool deleteAfter, bool isNew3ds) {
    ApprovedCiaInstall unverified;
    unverified.path = std::move(path);
    unverified.deleteAfterInstall = deleteAfter;
    return Start(std::move(unverified), isNew3ds);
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
