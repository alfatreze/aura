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

#ifdef __3DS__
#include <3ds.h>
#endif

namespace aura3ds {
namespace {

bool gHasArmedApt = false;
u64 gArmedTitleId = 0;
u8 gArmedMediaType = 0;
bool gArmedCtrSession = false;

#ifdef __3DS__
bool HbldrSetTargetAndArgv(Handle hbldrHandle, const std::string& fullSdmcPath) {
    u32* cmdbuf = getThreadCommandBuffer();
    cmdbuf[0] = IPC_MakeHeader(2, 0, 2);  // HBLDR_SetTarget
    cmdbuf[1] = IPC_Desc_StaticBuffer(fullSdmcPath.size() + 1, 0);
    cmdbuf[2] = reinterpret_cast<u32>(fullSdmcPath.c_str());
    Result rc = svcSendSyncRequest(hbldrHandle);
    if (R_FAILED(rc) || R_FAILED(static_cast<Result>(cmdbuf[1]))) {
        return false;
    }

    cmdbuf[0] = IPC_MakeHeader(3, 0, 2);  // HBLDR_SetArgv
    cmdbuf[1] = IPC_Desc_StaticBuffer(fullSdmcPath.size() + 1, 1);
    cmdbuf[2] = reinterpret_cast<u32>(fullSdmcPath.c_str());
    rc = svcSendSyncRequest(hbldrHandle);
    return R_SUCCEEDED(rc) && R_SUCCEEDED(static_cast<Result>(cmdbuf[1]));
}
#endif

}  // namespace

bool DetectLumaHbldr() {
#ifdef __3DS__
    Handle h = 0;
    if (R_SUCCEEDED(srvGetServiceHandle(&h, "hb:ldr"))) {
        svcCloseHandle(h);
        return true;
    }
#endif
    return false;
}

bool PrepareLaunchTitle(const TitleEntry& entry, const aura::UserProfile& activeProfile, std::string& outError) {
#ifdef __3DS__
    gHasArmedApt = false;
    gArmedTitleId = 0;
    gArmedMediaType = 0;
    gArmedCtrSession = false;

    if (entry.platform == PlatformKind::Homebrew && !entry.homebrewPath.empty()) {
        Handle hbldr = 0;
        if (R_FAILED(srvGetServiceHandle(&hbldr, "hb:ldr"))) {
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

        // Standard HBL loader CIA Title ID on Luma3DS systems.
        static constexpr uint64_t kHblLoaderTid = 0x000400000D921E00ULL;
        gHasArmedApt = true;
        gArmedTitleId = kHblLoaderTid;
        gArmedMediaType = MEDIATYPE_SD;
        AuraLog(LogLevel::Info, "Armed hb:ldr launch: " + fullPath);
        return true;
    }

    if (entry.platform == PlatformKind::NdsSd) {
        aura::ClearAuraCtrLaunchSession("sdmc:");
        EnsureDirRecursive("sdmc:/_aura/saves");
        EnsureDirRecursive("sdmc:/_aura/state");
        if (!activeProfile.isOwner) {
            EnsureDirRecursive(JoinProfileSdPath("sdmc:", aura::ProfilePaths::NdsSavesDir(activeProfile.uid8)));
        }

        char resolvedSav[256]{};
        if (!aura_resolve_effective_ds_sav_path(
                activeProfile.isOwner,
                activeProfile.uid8.c_str(),
                entry.productCode.c_str(),
                entry.ndsPath.c_str(),
                resolvedSav,
                sizeof(resolvedSav))) {
            outError = "Failed resolving DS save path";
            return false;
        }

        if (!activeProfile.isOwner) {
            const std::string effectiveFull = JoinProfileSdPath("sdmc:", resolvedSav);
            if (!aura_fs_file_exists(effectiveFull.c_str())) {
                char legacySav[256]{};
                if (aura_resolve_legacy_crc8_save(
                        activeProfile.uid8.c_str(),
                        entry.productCode.c_str(),
                        entry.ndsPath.c_str(),
                        legacySav,
                        sizeof(legacySav))) {
                    const std::string legacyFull = JoinProfileSdPath("sdmc:", legacySav);
                    if (aura_fs_file_exists(legacyFull.c_str())) {
                        if (!aura_atomic_copy_file(legacyFull.c_str(), effectiveFull.c_str())) {
                            outError = "Failed migrating legacy CRC-8 DS .sav";
                            return false;
                        }
                        AuraLog(LogLevel::Info, "Migrated legacy DS .sav -> " + effectiveFull);
                    }
                }
            }
        }

        // Never clobber global /_nds/nds-bootstrap.ini; atomically stage Aura's isolated ini.
        std::string ini = AuraController::BuildNdsBootstrapIni(
            entry, entry.lumaPatchOrWide, activeProfile.isOwner, activeProfile.uid8);
        if (ini.find("SAV_PATH =") == std::string::npos) {
            outError = "Generated nds-bootstrap.ini missing SAV_PATH";
            return false;
        }
        const char* destPath = "sdmc:/_aura/nds-bootstrap.ini";
        if (!aura_atomic_write_bytes(destPath, ini.data(), ini.size())) {
            outError = "Failed atomically writing /_aura/nds-bootstrap.ini";
            return false;
        }

        AuraLaunchState launchState{};
        aura_sanitize_uid8(activeProfile.uid8.c_str(), launchState.uid8);
        aura_launch_copy_clean_str(launchState.romPath, sizeof(launchState.romPath), entry.ndsPath.c_str());
        aura_launch_copy_clean_str(launchState.gameCode, sizeof(launchState.gameCode), entry.productCode.c_str());
        aura_launch_copy_clean_str(launchState.savePath, sizeof(launchState.savePath), resolvedSav);
        aura_launch_copy_clean_str(launchState.loaderId, sizeof(launchState.loaderId), "nds-bootstrap");
        launchState.launchedAtUtc = static_cast<uint64_t>(std::time(nullptr));
        launchState.valid = true;
        if (!aura_save_launch_state_atomic("sdmc:/_aura/state/launch.json", &launchState)) {
            AuraLog(LogLevel::Warn, "Failed writing /_aura/state/launch.json");
        }

        AuraLog(LogLevel::Info, "Staged /_aura/nds-bootstrap.ini for " + entry.ndsPath + " (" + activeProfile.uid8 + ")");
        outError = "Saved /_aura/nds-bootstrap.ini — run AURA_TWL_BRIDGE.nds or Aura Lite";
        return false;
    }

    if (entry.titleId == 0) {
        aura::ClearAuraCtrLaunchSession("sdmc:");
        outError = "Demo entry only — install a 3DS title or .cia to launch";
        return false;
    }

    if ((entry.platform == PlatformKind::Ctr3ds || entry.platform == PlatformKind::VirtualConsole) &&
        entry.mediaType == MEDIATYPE_SD) {
        std::string prevSha;
        if (auto rec = LookupActive3dsSaveOwner("sdmc:", entry.titleId)) {
            prevSha = rec->sha256Hex;
        }
        const uint64_t launchedAtUtc = static_cast<uint64_t>(std::time(nullptr));
        if (!aura::RecordAuraCtrLaunchSession(
                "sdmc:", entry.titleId, activeProfile.uid8, prevSha, launchedAtUtc, false)) {
            AuraLog(LogLevel::Warn, "Failed recording Aura CTR launch session");
        } else {
            gArmedCtrSession = true;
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
        aura::ArmAuraCtrLaunchSession("sdmc:", gArmedTitleId);
    }
    aptSetChainloader(gArmedTitleId, gArmedMediaType);
    gHasArmedApt = false;
    gArmedCtrSession = false;
    return true;
#else
    return false;
#endif
}

}  // namespace aura3ds
