#include "aura3ds/ds_launch.hpp"
#include "aura3ds/title_scanner.hpp"
#include "aura3ds/launcher.hpp"
#include "aura/aura_atomic_fs.h"
#include "aura/aura_launch_state.h"
#include "aura/aura_resolve_save.h"
#include "aura/save_swap_engine.hpp"
#include "aura3ds/logger.hpp"
#include "aura3ds/profile_store.hpp"
#include "aura3ds/save_profile_swap.hpp"
#include "aura3ds/state.hpp"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <sys/stat.h>
#include <vector>

#ifdef __3DS__
#include <3ds.h>
#endif

namespace aura3ds {
namespace {

#ifdef __3DS__
bool gHasArmedApt = false;
bool gChainloadToSelf = false;
u64 gArmedTitleId = 0;
u8 gArmedMediaType = 0;
bool gArmedCtrSession = false;

bool HbldrSetTargetAndArgv(Handle hbldrHandle, const std::string& fullSdmcPath) {
    u32* cmdbuf = getThreadCommandBuffer();
    cmdbuf[0] = IPC_MakeHeader(2, 0, 2);  // HBLDR_SetTarget
    // SetTarget opens ARCHIVE_SDMC directly. argv[0] keeps its device prefix.
    std::string target = fullSdmcPath.starts_with("sdmc:/") ? fullSdmcPath.substr(5) : fullSdmcPath;
    cmdbuf[1] = IPC_Desc_StaticBuffer(target.size() + 1, 0);
    cmdbuf[2] = reinterpret_cast<u32>(target.c_str());
    Result rc = svcSendSyncRequest(hbldrHandle);
    if (R_FAILED(rc) || R_FAILED(static_cast<Result>(cmdbuf[1]))) {
        return false;
    }

    // Luma3DS Rosalina HBLDR_SetArgv expects u32 argc followed by null-terminated argv strings.
    std::vector<u8> argvBuf(sizeof(u32) + fullSdmcPath.size() + 1, 0);
    const u32 argc = 1;
    std::memcpy(argvBuf.data(), &argc, sizeof(argc));
    std::memcpy(argvBuf.data() + sizeof(u32), fullSdmcPath.data(), fullSdmcPath.size());

    cmdbuf[0] = IPC_MakeHeader(3, 0, 2);  // HBLDR_SetArgv
    cmdbuf[1] = IPC_Desc_StaticBuffer(argvBuf.size(), 1);
    cmdbuf[2] = reinterpret_cast<u32>(argvBuf.data());
    rc = svcSendSyncRequest(hbldrHandle);
    return R_SUCCEEDED(rc) && R_SUCCEEDED(static_cast<Result>(cmdbuf[1]));
}
#endif

}  // namespace

bool DetectLumaHbldr() {
#ifdef __3DS__
    // hb:ldr is a Rosalina named kernel port, not a srv: registered service.
    Handle h = 0;
    if (R_SUCCEEDED(svcConnectToPort(&h, "hb:ldr"))) {
        svcCloseHandle(h);
        return true;
    }
#endif
    return false;
}

bool PrepareLaunchTitle(const TitleEntry& entry, const aura::UserProfile& activeProfile, std::string& outError) {
#ifdef __3DS__
    gHasArmedApt = false;
    gChainloadToSelf = false;
    gArmedTitleId = 0;
    gArmedMediaType = 0;
    gArmedCtrSession = false;

    if (entry.platform == PlatformKind::Homebrew && !entry.homebrewPath.empty()) {
        Handle hbldr = 0;
        if (R_FAILED(svcConnectToPort(&hbldr, "hb:ldr"))) {
            aura::ClearAuraCtrLaunchSession("sdmc:");
            AuraLog(LogLevel::Warn, "hb:ldr unavailable for " + entry.homebrewPath);
            outError = "Luma3DS hb:ldr unavailable — run from Homebrew Launcher";
            return false;
        }
        std::string fullPath = (entry.homebrewPath.rfind("sdmc:", 0) == 0)
            ? entry.homebrewPath
            : ("sdmc:" + entry.homebrewPath);
        bool setOk = HbldrSetTargetAndArgv(hbldr, fullPath);
        svcCloseHandle(hbldr);
        if (!setOk) {
            aura::ClearAuraCtrLaunchSession("sdmc:");
            AuraLog(LogLevel::Error, "hb:ldr SetTarget failed for " + fullPath);
            outError = "Failed configuring Luma hb:ldr target";
            return false;
        }

        if (envIsHomebrew()) {
            gHasArmedApt = true;
            gChainloadToSelf = true;
            gArmedTitleId = 0;
            gArmedMediaType = 0;
        } else {
            // Standard HBL loader CIA Title ID on Luma3DS systems.
            static constexpr uint64_t kHblLoaderTid = 0x000400000D921E00ULL;
            gHasArmedApt = true;
            gChainloadToSelf = false;
            gArmedTitleId = kHblLoaderTid;
            gArmedMediaType = MEDIATYPE_SD;
        }
        AuraLog(LogLevel::Info, "Armed hb:ldr launch: " + fullPath);
        return true;
    }

    if (entry.platform == PlatformKind::Slot1Cart) {
        AuraLog(LogLevel::Info, "DS1.slot_selected");
        TitleEntry live;
        if (!TryScanInsertedCart(live) || live.productCode != entry.productCode ||
            live.titleId != entry.titleId) {
            AuraLog(LogLevel::Warn, "DS1.slot_changed");
            outError = "DS card changed · select the inserted card again";
            return false;
        }
    }
    if (entry.platform == PlatformKind::NdsSd) {
        aura::ClearAuraCtrLaunchSession("sdmc:");
        AuraLog(LogLevel::Info, "DS1.sd_selected");
        u64 bridge = kDsBridgeId;
        AM_TitleInfo installed{};
        if (R_FAILED(AM_GetTitleInfo(MEDIATYPE_NAND, 1, &bridge, &installed)) ||
            installed.titleID != bridge) {
            AuraLog(LogLevel::Warn, "DS1.bridge_missing");
            outError = "Install Aura DS Bridge · Lens > Software > DS games";
            return false;
        }
        for (auto path : {"sdmc:/_nds/nds-bootstrap-release.nds", "sdmc:/_aura/ds/ROMList.h"}) {
            if (!aura_fs_file_exists(path)) {
                AuraLog(LogLevel::Warn, "DS1.runtime_missing");
                outError = "Set up DS games in Aura Lens > Software";
                return false;
            }
        }
        if (!CheckDsGame("sdmc:", entry, outError)) {
            AuraLog(LogLevel::Warn, "DS1.rom_invalid");
            return false;
        }
        if (aura_fs_probe_file("sdmc:/_aura/backups/nds-bootstrap.tx.json") != AURA_PROBE_ABSENT ||
            aura_fs_probe_file("sdmc:/_aura/backups/nds-bootstrap.ini.bak") != AURA_PROBE_ABSENT) {
            AuraLog(LogLevel::Warn, "DS1.recovery_blocked");
            outError = "Check the previous DS settings backup first";
            return false;
        }
        EnsureDirRecursive("sdmc:/_aura/saves");
        EnsureDirRecursive("sdmc:/_aura/state");
        if (!activeProfile.isOwner) {
            EnsureDirRecursive(JoinProfileSdPath("sdmc:", aura::ProfilePaths::NdsSavesDir(activeProfile.uid8)));
        }

        char resolvedSav[AURA_MAX_SAVE_PATH]{};
        if (!aura_resolve_ds_slot_save_path(
                activeProfile.isOwner,
                activeProfile.uid8.c_str(),
                entry.productCode.c_str(),
                entry.ndsPath.c_str(),
                entry.saveSlot,
                resolvedSav,
                sizeof(resolvedSav))) {
            AuraLog(LogLevel::Warn, "DS1.path_invalid");
            outError = "DS save path exceeds 255 characters or invalid ROM path";
            return false;
        }

        if (!activeProfile.isOwner) {
            const std::string effectiveFull = JoinProfileSdPath("sdmc:", resolvedSav);
            const AuraProbeStatus effProbe = aura_fs_probe_file(effectiveFull.c_str());
            if (effProbe == AURA_PROBE_ERROR) {
                AuraLog(LogLevel::Warn, "DS1.save_probe_failed");
                outError = "Failed probing DS profile save path";
                return false;
            }
            const AuraSaveBindResult preBind =
                aura_check_or_bind_ds_save_rom(effectiveFull.c_str(), entry.ndsPath.c_str(), false);
            if (preBind == AURA_BIND_COLLISION) {
                AuraLog(LogLevel::Warn, "DS1.save_collision");
                outError = "DS save path collision with another ROM — launch blocked";
                return false;
            }
            if (preBind == AURA_BIND_ERROR) {
                AuraLog(LogLevel::Warn, "DS1.binding_failed");
                outError = "Failed checking DS save ROM binding";
                return false;
            }

            if (effProbe == AURA_PROBE_ABSENT && entry.saveSlot == 0) {
                char candidates[4][AURA_MAX_SAVE_PATH]{};
                size_t candCount = 0;
                if (aura_enumerate_legacy_crc8_saves(
                        activeProfile.uid8.c_str(),
                        entry.productCode.c_str(),
                        entry.ndsPath.c_str(),
                        candidates,
                        4,
                        &candCount)) {
                    std::vector<std::string> foundLegacy;
                    for (size_t ci = 0; ci < candCount; ++ci) {
                        const std::string legacyFull = JoinProfileSdPath("sdmc:", candidates[ci]);
                        const AuraProbeStatus p = aura_fs_probe_file(legacyFull.c_str());
                        if (p == AURA_PROBE_ERROR) {
                            AuraLog(LogLevel::Warn, "DS1.legacy_probe_failed");
                            outError = "Failed probing legacy CRC-8 DS save";
                            return false;
                        }
                        if (p == AURA_PROBE_REGULAR) {
                            foundLegacy.push_back(legacyFull);
                        }
                    }
                    if (foundLegacy.size() > 1) {
                        AuraLog(LogLevel::Warn, "DS1.legacy_conflict");
                        outError = "Conflicting legacy CRC-8 DS saves found — resolve manually";
                        return false;
                    }
                    if (foundLegacy.size() == 1) {
                        if (!aura_atomic_copy_file(foundLegacy[0].c_str(), effectiveFull.c_str())) {
                            AuraLog(LogLevel::Warn, "DS1.migration_failed");
                            outError = "Failed migrating legacy CRC-8 DS .sav";
                            return false;
                        }
                        AuraLog(LogLevel::Info, "Migrated legacy DS .sav -> " + effectiveFull);
                    }
                }
            }

            const AuraSaveBindResult bindRes =
                aura_check_or_bind_ds_save_rom(effectiveFull.c_str(), entry.ndsPath.c_str(), true);
            if (bindRes == AURA_BIND_COLLISION) {
                AuraLog(LogLevel::Warn, "DS1.save_collision");
                outError = "DS save path collision with another ROM — launch blocked";
                return false;
            }
            if (bindRes == AURA_BIND_ERROR) {
                AuraLog(LogLevel::Warn, "DS1.binding_failed");
                outError = "Failed binding DS save ROM metadata";
                return false;
            }
        }

        // Never clobber global /_nds/nds-bootstrap.ini; atomically stage Aura's isolated ini using the single resolved path.
        std::string ini = AuraController::BuildNdsBootstrapIniWithSavePath(
            entry, entry.lumaPatchOrWide, resolvedSav);
        if (ini.empty() || ini.find("SAV_PATH =") == std::string::npos) {
            AuraLog(LogLevel::Warn, "DS1.ini_failed");
            outError = "Generated nds-bootstrap.ini invalid or missing SAV_PATH";
            return false;
        }
        if (!PrepareDsSave("sdmc:", entry, activeProfile.isOwner, resolvedSav, outError)) {
            AuraLog(LogLevel::Warn, "DS1.save_blocked");
            return false;
        }

        AuraLaunchState launchState{};
        aura_sanitize_uid8(activeProfile.uid8.c_str(), launchState.uid8);
        aura_launch_copy_clean_str(launchState.romPath, sizeof(launchState.romPath), entry.ndsPath.c_str());
        aura_launch_copy_clean_str(launchState.gameCode, sizeof(launchState.gameCode), entry.productCode.c_str());
        aura_launch_copy_clean_str(launchState.savePath, sizeof(launchState.savePath), resolvedSav);
        aura_launch_copy_clean_str(launchState.loaderId, sizeof(launchState.loaderId), "nds-bootstrap");
        const uint64_t nowSec = static_cast<uint64_t>(std::time(nullptr));
        launchState.launchedAtUtc = nowSec;
        const uint32_t romFnv = aura_fnv32_path(entry.ndsPath.c_str());
        char sidBuf[24]{};
        std::snprintf(
            sidBuf, sizeof(sidBuf), "a_%08x_%08llx",
            static_cast<unsigned>(romFnv),
            static_cast<unsigned long long>(nowSec & 0xFFFFFFFFULL));
        aura_launch_copy_clean_str(launchState.sessionId, sizeof(launchState.sessionId), sidBuf);
        launchState.valid = true;
        // A request is usable only with the matching, recent launch record.
        // The atomic pending write is followed by the session commit, never
        // the reverse. libctru's deferred aptSetChainloader returns void.
        const char* pending = "sdmc:/_aura/ds/pending.ini";
        ini += ";AURA_SESSION=" + std::string(launchState.sessionId) + "\n";
        if (!aura_atomic_write_bytes(pending, ini.data(), ini.size())) {
            AuraLog(LogLevel::Warn, "DS1.request_failed");
            outError = "Failed to prepare DS launch";
            return false;
        }
        if (!aura_save_launch_state_atomic("sdmc:/_aura/state/launch.json", &launchState)) {
            std::remove(pending);
            AuraLog(LogLevel::Warn, "DS1.state_failed");
            outError = "Failed persisting /_aura/state/launch.json";
            return false;
        }
        AuraLog(LogLevel::Info, "DS1.bridge_armed");
        gArmedTitleId = bridge;
        gArmedMediaType = MEDIATYPE_NAND;
        gHasArmedApt = true;
        outError.clear();
        return true;
    }

    if (entry.titleId == 0) {
        aura::ClearAuraCtrLaunchSession("sdmc:");
        outError = "Demo entry only — install a 3DS title or .cia to launch";
        return false;
    }

    if ((entry.platform == PlatformKind::Ctr3ds || entry.platform == PlatformKind::VirtualConsole) &&
        entry.mediaType == MEDIATYPE_SD) {
        Ctr3dsSaveSwapHost host;
        bool dup = false;
        std::string probeErr;
        if (host.CheckTitleEligibleAndDuplicateData(entry.titleId, entry.mediaType, dup, probeErr) && dup) {
            std::vector<aura::SaveFileEntry> liveFiles;
            if (!host.ExportLiveSaveFiles(entry.titleId, entry.mediaType, liveFiles, probeErr)) {
                aura::ClearAuraCtrLaunchSession("sdmc:");
                outError = probeErr.empty() ? "Failed exporting live save before arming launch" : probeErr;
                return false;
            }
            const std::string liveSha = aura::ComputeSaveFingerprint(liveFiles);
            std::vector<aura::ActiveSaveOwnerRecord> owners;
            std::string ownerErr;
            uint32_t digestVer = 2;
            if (!aura::LoadActiveSaveOwnersStrict(aura::ActiveSaveOwnersFile("sdmc:"), owners, ownerErr, &digestVer)) {
                aura::ClearAuraCtrLaunchSession("sdmc:");
                outError = ownerErr.empty() ? "active_save_owner.json unreadable — launch blocked" : ownerErr;
                return false;
            }
            const std::string tidHex = aura::FormatTitleId16Hex(entry.titleId);
            for (const auto& rec : owners) {
                if (rec.titleIdHex == tidHex && rec.sha256Hex != liveSha) {
                    bool hasEmptyDir = false;
                    for (const auto& lf : liveFiles) {
                        if (lf.isDir) { hasEmptyDir = true; break; }
                    }
                    if (!(digestVer == 1 && !hasEmptyDir &&
                          aura::ComputeLegacyUntaggedFingerprint(liveFiles) == rec.sha256Hex)) {
                        const std::string qDir =
                            std::string("sdmc:") + aura::ProfilePaths::QuarantineDir() + "/" +
                            tidHex + "_" + MakeSwapTimestamp();
                        const bool copied = aura::AtomicQuarantineSaveTree(qDir, liveFiles);
                        aura::ClearAuraCtrLaunchSession("sdmc:");
                        outError = copied
                            ? "Live save modified outside Aura — quarantined before launch"
                            : "Save changed. Could not back it up. Check SD space before retrying.";
                        return false;
                    }
                }
            }

            const uint64_t launchedAtUtc = static_cast<uint64_t>(std::time(nullptr));
            if (!aura::RecordAuraCtrLaunchSession(
                    "sdmc:", entry.titleId, activeProfile.uid8, liveSha, launchedAtUtc, false)) {
                aura::ClearAuraCtrLaunchSession("sdmc:");
                outError = "Failed recording Aura CTR launch session";
                return false;
            }
            gArmedCtrSession = true;
        } else {
            aura::ClearAuraCtrLaunchSession("sdmc:");
        }
    } else {
        aura::ClearAuraCtrLaunchSession("sdmc:");
    }

    gHasArmedApt = true;
    gArmedTitleId = entry.titleId;
    gArmedMediaType = entry.mediaType;
    AuraLog(LogLevel::Info, "Armed APT chainload: " + entry.name);
    return true;
#else
    (void)entry;
    (void)activeProfile;
    outError = "Launch requires 3DS hardware";
    return false;
#endif
}

bool ExecuteArmedLaunch() {
#ifdef __3DS__
    if (!gHasArmedApt) return false;
    if (gArmedCtrSession && gArmedMediaType == MEDIATYPE_SD && gArmedTitleId != 0) {
        if (!aura::ArmAuraCtrLaunchSession("sdmc:", gArmedTitleId)) {
            aura::ClearAuraCtrLaunchSession("sdmc:");
            gHasArmedApt = false;
            gArmedCtrSession = false;
            gArmedTitleId = 0;
            gArmedMediaType = 0;
            return false;
        }
    }
    if (gChainloadToSelf) {
        aptSetChainloaderToSelf();
    } else {
        aptSetChainloader(gArmedTitleId, gArmedMediaType);
    }
    gHasArmedApt = false;
    gChainloadToSelf = false;
    gArmedCtrSession = false;
    return true;
#else
    return false;
#endif
}

}  // namespace aura3ds
