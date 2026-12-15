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
        mkdir("sdmc:/_nds", 0777);
        mkdir("sdmc:/_aura", 0777);
        mkdir("sdmc:/_aura/saves", 0777);

        std::string ini = AuraController::BuildNdsBootstrapIni(entry, entry.lumaPatchOrWide);
        FILE* f = std::fopen("sdmc:/_nds/nds-bootstrap.ini", "wb");
        if (!f) {
            outError = "Could not write /_nds/nds-bootstrap.ini";
            return false;
        }
        std::fwrite(ini.data(), 1, ini.size(), f);
        std::fclose(f);

        // Chainload TWiLight / nds-bootstrap forwarder if installed on SD/NAND.
        static constexpr uint64_t kTwilightTwlTid = 0x0004800554574C44ULL;
        u32 infoCheck = 0;
        if (R_SUCCEEDED(AM_GetTitleCount(MEDIATYPE_SD, &infoCheck))) {
            AM_TitleInfo ti{};
            if (R_SUCCEEDED(AM_GetTitleInfo(MEDIATYPE_SD, 1, const_cast<u64*>(&kTwilightTwlTid), &ti))) {
                gHasArmedApt = true;
                gArmedTitleId = kTwilightTwlTid;
                gArmedMediaType = MEDIATYPE_SD;
                return true;
            }
        }
        outError = "Wrote nds-bootstrap.ini! Install TWiLight/nds-bootstrap forwarder for 1-tap DS boot.";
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
