// Runs under the Homebrew Launcher with the native Aura process closed.
#include "aura3ds/update.hpp"
#include "aura3ds/cia_installer.hpp"
#include "aura3ds/title_scanner.hpp"
#include <3ds.h>
#include <cstdio>

extern "C" { u32 __stacksize__ = 0x40000; }
using namespace aura3ds;
namespace {
bool confirm() {
    hidScanInput();
    while (aptMainLoop()) {
        gspWaitForVBlank();
        hidScanInput();
        const auto keys=hidKeysDown();
        if (keys & KEY_B) return false;
        if (keys & KEY_A) return true;
    }
    return false;
}
bool apply(std::string& error) {
    uint16_t current=0;
    u64 host=0;
    aura::AuraSettings settings{};
    if (!envIsHomebrew() || R_FAILED(APT_GetProgramID(&host)) || host==update::title ||
        !update::installed(current) || !LoadAuraSettings(settings) || settings.kioskMode) {
        error="Open the installed Aura and unlock Guest Lock before updating.";
        return false;
    }
    update::Package p;
    bool invalid=false;
    if (!update::newest(current,p,invalid)) {
        error="No signed upgrade found. Copy again with Lens.";
        return false;
    }
    printf("Checking Aura %s...\n",p.version.c_str());
    if (!update::extract(p,update::installer)) {
        std::remove(update::installer);
        error="Package invalid or SD full. Copy again with Lens.";
        return false;
    }
    auto recovery=CheckPendingCiaRecoveryDetailed();
    if (!recovery.ok || !recovery.ownedPendingTitles.empty()) {
        error="Review pending installations in Aura first.";
        return false;
    }
    printf("\n  Build %u -> %u\n\n%s\n\nKeep the console powered on.\n\n[A] Update and restart    [B] Later\n", current,p.build,p.notes.c_str());
    if (!confirm()) {
        std::remove(update::installer);
        return true;
    }
    uint16_t actual=0;
    if (!update::installed(actual) || actual!=current || !update::record("installing",current,p.build)) {
        error="Card or installation changed. Try again.";
        return false;
    }
    const ApprovedCiaInstall approved{update::installer,p.digest,update::title,p.build,p.size,false};
    const bool ok=InstallCiaFile(approved,[](const InstallProgress& progress) {
        printf("\rUpdating Aura  %u%%   ",unsigned(progress.percent));
    },error);
    if (!ok || !update::installed(actual) || actual!=p.build) {
        update::record("recovery",current,p.build);
        if (error.empty()) error="Could not confirm the new version.";
        return false;
    }
    update::record("restart",current,p.build);
    std::remove(update::installer);
    return true;
}
}
int main() {
    gfxInitDefault();
    consoleInit(GFX_TOP,nullptr);
    printf("\n  AURA  /  SOFTWARE UPDATE\n\n");
    bool am=R_SUCCEEDED(amInit()), power=R_SUCCEEDED(ptmuInit());
    std::string error="System services unavailable.";
    if (am && power && apply(error)) {
        aptSetChainloader(update::title,MEDIATYPE_SD);
    } else {
        printf("\n%s\n\nOpen Aura again or reinstall the verified\nAura.cia using FBI. Keep your SD files.\n\n[B] Close\n",error.c_str());
        confirm();
    }
    if (power) ptmuExit();
    if (am) amExit();
    gfxExit();
    return 0;
}
