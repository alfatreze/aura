#include "aura3ds/launcher.hpp"
#include "aura3ds/state.hpp"

#include <cstdio>
#include <sys/stat.h>

#ifdef __3DS__
#include <3ds.h>
#endif

namespace aura3ds {
namespace {

bool gHasArmedApt = false;
u64 gArmedTitleId = 0;
u8 gArmedMediaType = 0;

}  // namespace

bool PrepareLaunchTitle(const TitleEntry& entry, std::string& outError) {
#ifdef __3DS__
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

        outError = "Saved /_aura/nds-bootstrap.ini — Aura TWL Bridge ships v0.2 (Slot-1 boots directly)";
        return false;
    }

    if (entry.titleId == 0) {
        outError = "Demo entry only — install a 3DS title or .cia to launch";
        return false;
    }

    gHasArmedApt = true;
    gArmedTitleId = entry.titleId;
    gArmedMediaType = entry.mediaType;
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
