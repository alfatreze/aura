#include "aura3ds/launcher.hpp"
#include "aura3ds/logger.hpp"
#include "aura3ds/state.hpp"

#include <cstdio>
#include <cstring>
#include <sys/stat.h>

#ifdef __3DS__
#include <3ds.h>
#endif

namespace aura3ds {
namespace {

bool gHasArmedApt = false;
u64 gArmedTitleId = 0;
u8 gArmedMediaType = 0;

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

bool PrepareLaunchTitle(const TitleEntry& entry, std::string& outError) {
#ifdef __3DS__
    if (entry.platform == PlatformKind::Homebrew && !entry.homebrewPath.empty()) {
        Handle hbldr = 0;
        if (R_FAILED(srvGetServiceHandle(&hbldr, "hb:ldr"))) {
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
        mkdir("sdmc:/_aura", 0777);
        mkdir("sdmc:/_aura/saves", 0777);

        // Never clobber global /_nds/nds-bootstrap.ini; stage Aura's own isolated profile.
        std::string ini = AuraController::BuildNdsBootstrapIni(entry, entry.lumaPatchOrWide);
        const char* partPath = "sdmc:/_aura/nds-bootstrap.ini.part";
        const char* destPath = "sdmc:/_aura/nds-bootstrap.ini";
        FILE* f = std::fopen(partPath, "wb");
        if (!f) {
            outError = "Could not write /_aura/nds-bootstrap.ini";
            return false;
        }
        size_t wrote = std::fwrite(ini.data(), 1, ini.size(), f);
        std::fclose(f);
        if (wrote != ini.size()) {
            std::remove(partPath);
            outError = "Failed writing /_aura/nds-bootstrap.ini";
            return false;
        }
        std::remove(destPath);
        if (std::rename(partPath, destPath) != 0) {
            std::remove(partPath);
            outError = "Failed committing /_aura/nds-bootstrap.ini";
            return false;
        }

        AuraLog(LogLevel::Info, "Staged /_aura/nds-bootstrap.ini for " + entry.ndsPath);
        outError = "Saved /_aura/nds-bootstrap.ini — run AURA_TWL_BRIDGE.nds or Aura Lite";
        return false;
    }

    if (entry.titleId == 0) {
        outError = "Demo entry only — install a 3DS title or .cia to launch";
        return false;
    }

    gHasArmedApt = true;
    gArmedTitleId = entry.titleId;
    gArmedMediaType = entry.mediaType;
    AuraLog(LogLevel::Info, "Armed APT chainload: " + entry.name);
    return true;
#else
    (void)entry;
    outError = "Launch requires 3DS hardware";
    return false;
#endif
}

bool ExecuteArmedLaunch() {
#ifdef __3DS__
    if (!gHasArmedApt) return false;
    aptSetChainloader(gArmedTitleId, gArmedMediaType);
    gHasArmedApt = false;
    return true;
#else
    return false;
#endif
}

}  // namespace aura3ds
