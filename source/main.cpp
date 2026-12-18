#include "aura3ds/update.hpp"
#include "aura3ds/audio_engine.hpp"
#include "aura/aura_atomic_fs.h"
#include "aura/nds_bootstrap_tx.hpp"
#include "aura3ds/cia_installer.hpp"
#include "aura3ds/launcher.hpp"
#include "version.hpp"
#include "aura3ds/logger.hpp"
#include "aura3ds/memories.hpp"
#include "aura3ds/net_receiver.hpp"
#include "aura3ds/secure_air.hpp"
#include "aura3ds/profile_store.hpp"
#include "aura3ds/play_duration.hpp"
#include "aura3ds/qr_scanner.hpp"
#include "aura3ds/renderer.hpp"
#include "aura3ds/save_manager.hpp"
#include "aura3ds/save_profile_swap.hpp"
#include "aura3ds/state.hpp"
#include "aura3ds/swkbd_helper.hpp"
#include "aura3ds/title_scanner.hpp"

#include <3ds.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <limits>
#include <malloc.h>
#include <memory>

#ifdef __3DS__
extern "C" {
u32 __stacksize__ = 0x40000;  // Match aura.rsf 256 KiB stack for .3dsx HBL builds.
}
#endif

namespace {

constexpr u32 kSocAlign = 0x1000;
constexpr const char* kLibraryIndexPath = "sdmc:/_aura/library_index.bin";

void RefreshHardwareTelemetry1Hz(aura3ds::AuraAppState& st, bool ptmuOk, bool acOk) {
    if (ptmuOk) {
        u8 bat = 5;
        if (R_SUCCEEDED(PTMU_GetBatteryLevel(&bat))) {
            st.batteryLevel = static_cast<uint8_t>((bat >= 4) ? 4 : bat);
        }

        u8 chg = 0;
        if (R_SUCCEEDED(PTMU_GetBatteryChargeState(&chg))) {
            st.isCharging = (chg != 0);
        }
    }

    if (acOk) {
        u32 wifi = 0;
        if (R_SUCCEEDED(ACU_GetWifiStatus(&wifi))) {
            st.wifiConnected = (wifi != 0);
        }
    }

    time_t now = std::time(nullptr);
    struct tm* tmNow = std::localtime(&now);
    if (tmNow) {
        st.clockHour = tmNow->tm_hour;
        st.clockMin = tmNow->tm_min;
    }

    FS_ArchiveResource sdRes{};
    if (R_SUCCEEDED(FSUSER_GetArchiveResource(&sdRes, SYSTEM_MEDIATYPE_SD))) {
        st.sdClusterSize = sdRes.clusterSize;
        st.storage.totalBytes = static_cast<uint64_t>(sdRes.clusterSize) * static_cast<uint64_t>(sdRes.totalClusters);
        st.storage.freeBytes = static_cast<uint64_t>(sdRes.clusterSize) * static_cast<uint64_t>(sdRes.freeClusters);
    }
}

void LoadActiveMemoryPair(aura3ds::AuraAppState& st) {
    st.memoryTopRgb565.clear();
    st.memoryBotRgb565.clear();
    if (st.memories.empty()) return;
    if (st.memoryIndex >= st.memories.size()) st.memoryIndex = 0;
    const auto& pair = st.memories[st.memoryIndex];
    if (!pair.topPath.empty()) {
        aura3ds::DecodeBmp24ToRgb565(pair.topPath, 128, 76, st.memoryTopRgb565);
    }
    if (!pair.botPath.empty()) {
        aura3ds::DecodeBmp24ToRgb565(pair.botPath, 128, 96, st.memoryBotRgb565);
    }
}

void ApplyActiveProfileTitleState(aura3ds::AuraController& controller) {
    controller.State().backlogOverlayLoaded =
        aura3ds::LoadBacklogRibbons(controller.State().library);
    const auto& activeProf = controller.ActiveProfile();
    controller.State().favoritesOverlayLoaded =
        aura3ds::LoadProfileFavorites("sdmc:", activeProf.uid8, activeProf.isOwner, controller.State().library);
    controller.State().playtimeOverlayLoaded =
        aura3ds::LoadProfilePlaytime("sdmc:", activeProf.uid8, controller.State().library);
    controller.RebuildFilter();
}

void ReloadLibraryAndIndex(aura3ds::AuraController& controller) {
    const size_t assetBudget = controller.State().hw.maxInlineAssetBytes;
    auto scan = aura3ds::ScanInstalledTitlesChecked(assetBudget);
    if (!scan.ok) {
        controller.State().libraryScanFailed = true;
        aura3ds::AuraLog(
            aura3ds::LogLevel::Warn,
            scan.error.empty() ? "Library scan failed; preserving cached library" : scan.error);
        controller.SetCiaFiles(aura3ds::ScanCiaFolder());
        return;
    }
    controller.State().libraryScanFailed = false;
    controller.State().libraryIsDemo = false;
    aura3ds::SaveLibraryIndex(kLibraryIndexPath, aura3ds::ComputeQuickLibrarySignature(), scan.titles, assetBudget);
    controller.SetLibrary(std::move(scan.titles));
    controller.State().storage = scan.storage;
    ApplyActiveProfileTitleState(controller);
    controller.SetCiaFiles(aura3ds::ScanCiaFolder());
}

}  // namespace

int main(int, char**) {
    gfxInitDefault();
    gfxSet3D(true);
    const bool romfsOk = R_SUCCEEDED(romfsInit());
    const bool amOk = R_SUCCEEDED(amInit());
    const bool ptmuOk = R_SUCCEEDED(ptmuInit());
    const bool acOk = R_SUCCEEDED(acInit());
    const bool cfguOk = R_SUCCEEDED(cfguInit());

    bool isNew3ds = false;
    const bool modelKnown = R_SUCCEEDED(APT_CheckNew3DS(&isNew3ds));
    bool irrstOk = false;
    if (isNew3ds) {
        osSetSpeedupEnable(true);
        irrstOk = R_SUCCEEDED(irrstInit());
    } else {
        // Reserve 30% core #1 CPU slice for Old 3DS background worker installs.
        APT_SetAppCpuTimeLimit(30);
    }

    aura3ds::AuraLog(aura3ds::LogLevel::Info, !modelKnown ? "AURA.boot_unknown" : isNew3ds ? "AURA.boot_n3ds" : "AURA.boot_o3ds");
    aura3ds::AuraLog(aura3ds::LogLevel::Info, "AURA.version_" AURA_BUILD_REVISION);
    aura3ds::AuraLog(aura3ds::LogLevel::Info, "AURA.release_" AURA_RELEASE_VERSION);
    const aura3ds::HardwareProfile hw = aura3ds::HardwareProfile::ForHardware(isNew3ds);
    aura3ds::AuraLog(
        aura3ds::LogLevel::Info,
        std::string("Boot: start (") + (!modelKnown ? "unknown model" : isNew3ds ? "N3DS 804MHz" : "O3DS") +
            ", am=" + (amOk ? "1" : "0") +
            ", ptmu=" + (ptmuOk ? "1" : "0") +
            ", ac=" + (acOk ? "1" : "0") +
            ", cfgu=" + (cfguOk ? "1" : "0") +
            ", romfs=" + (romfsOk ? "1" : "0") +
            ", irrst=" + (irrstOk ? "1" : "0") + ")");

    auto rendererPtr = std::make_unique<aura3ds::AuraRenderer>();
    auto& renderer = *rendererPtr;
    if (!renderer.Init()) {
        aura3ds::AuraLog(aura3ds::LogLevel::Error, "Boot: renderer Init failed");
        if (irrstOk) irrstExit();
        if (cfguOk) cfguExit();
        if (acOk) acExit();
        if (ptmuOk) ptmuExit();
        if (amOk) amExit();
        if (romfsOk) romfsExit();
        gfxExit();
        return 1;
    }
    aura3ds::AuraLog(aura3ds::LogLevel::Info, "Boot: renderer ready");
    renderer.RenderBootSplash("Starting Aura...");

    auto controllerPtr = std::make_unique<aura3ds::AuraController>();
    auto& controller = *controllerPtr;
    controller.State().hw = hw;
    controller.State().hasHbldr = aura3ds::DetectLumaHbldr();
    aura3ds::AuraLog(
        aura3ds::LogLevel::Info,
        std::string("Boot: controller ready") + (controller.State().hasHbldr ? " + hb:ldr" : ""));

    renderer.RenderBootSplash("Loading themes & profiles...");
    // [N8] Run validated boot-time recovery before loading settings/shelves/backlog or restoring /_nds/nds-bootstrap.ini.
    auto recoverValidated = [](const char* path, aura_fs_validator_fn validator) {
        const AuraAtomicRecoverStatus st = aura_recover_atomic_file_validated(path, validator, nullptr);
        if (st == AURA_RECOVER_RESTORED_BAK) {
            aura3ds::AuraLog(aura3ds::LogLevel::Warn, std::string("Recovered ") + path + " from validated .bak");
        } else if (st == AURA_RECOVER_PROMOTED_PART) {
            aura3ds::AuraLog(aura3ds::LogLevel::Warn, std::string("Promoted validated .part for ") + path);
        } else if (st == AURA_RECOVER_BLOCKED_CORRUPT) {
            aura3ds::AuraLog(
                aura3ds::LogLevel::Error,
                std::string("Blocked corrupt recovery for ") + path + " (all generations invalid; evidence kept)");
        }
    };
    recoverValidated("sdmc:/_aura/settings.json", aura_validate_json_object_file);
    recoverValidated("sdmc:/_aura/shelves.json", aura_validate_json_object_file);
    recoverValidated("sdmc:/_aura/backlog.json", aura_validate_json_object_file);
    std::remove("sdmc:/_aura/ds/pending.ini");
    const aura::BootstrapRestoreStatus bootstrapTxStatus = aura::RestoreNdsBootstrapIniTx(
        "sdmc:/_nds/nds-bootstrap.ini",
        "sdmc:/_aura/backups/nds-bootstrap.ini.bak",
        "sdmc:/_aura/backups/nds-bootstrap.tx.json");
    if (bootstrapTxStatus == aura::BootstrapRestoreStatus::RestoredOriginal) {
        aura3ds::AuraLog(aura3ds::LogLevel::Info, "Restored /_nds/nds-bootstrap.ini from Aura tx backup");
    } else if (bootstrapTxStatus == aura::BootstrapRestoreStatus::RemovedStagedOriginalAbsent) {
        aura3ds::AuraLog(aura3ds::LogLevel::Info, "Removed temporary /_nds/nds-bootstrap.ini (no original existed)");
    } else if (bootstrapTxStatus == aura::BootstrapRestoreStatus::SkippedExternalModification) {
        aura3ds::AuraLog(aura3ds::LogLevel::Info, "Preserved externally modified /_nds/nds-bootstrap.ini");
    } else if (bootstrapTxStatus == aura::BootstrapRestoreStatus::FailedPreserveEvidence) {
        aura3ds::AuraLog(
            aura3ds::LogLevel::Error,
            "Blocked corrupt nds-bootstrap tx recovery (evidence preserved)");
    } else if (!aura_fs_file_exists("sdmc:/_nds/nds-bootstrap.ini") &&
               aura_fs_file_exists("sdmc:/_aura/backups/nds-bootstrap.ini.bak")) {
        if (aura_atomic_copy_file("sdmc:/_aura/backups/nds-bootstrap.ini.bak", "sdmc:/_nds/nds-bootstrap.ini")) {
            std::remove("sdmc:/_aura/backups/nds-bootstrap.ini.bak");
            aura3ds::AuraLog(aura3ds::LogLevel::Info, "Restored /_nds/nds-bootstrap.ini legacy backup on boot");
        }
    }
    aura3ds::LoadAuraSettings(controller.State().settings);
    controller.SetBackdropEffects(aura3ds::ScanBackdropEffects(
        romfsOk ? "romfs:/effects" : "", "sdmc:/_aura/effects", hw.maxBackdropSpriteBytes));
    if (auto th = aura::FindCanonicalTheme(controller.State().settings.themeId)) {
        controller.State().theme = *th;
    }

    aura::ProfilesManifest bootProfiles;
    const aura::ManifestLoadStatus profilesLoadStatus = aura3ds::LoadProfilesManifest("sdmc:", bootProfiles);
    if (profilesLoadStatus == aura::ManifestLoadStatus::CorruptOrUnsupported) {
        controller.State().profilesManifestCorrupt = true;
        aura3ds::AuraLog(aura3ds::LogLevel::Error, "profiles.json is corrupt or unsupported — preserving file on SD");
    }
    if (profilesLoadStatus != aura::ManifestLoadStatus::Loaded && !bootProfiles.profiles.empty()) {
        bootProfiles.profiles[0].themeId = controller.State().settings.themeId;
        bootProfiles.profiles[0].backdropFxId = controller.State().settings.backdropFxId;
    }
    controller.LoadProfiles(bootProfiles);
    if (profilesLoadStatus == aura::ManifestLoadStatus::Loaded)
        controller.State().portraits.Refresh("sdmc:", controller.State().profilesManifest);

    aura3ds::LoadCustomShelves(controller.State().shelves);
    controller.LoadNotesFromSd();
    RefreshHardwareTelemetry1Hz(controller.State(), ptmuOk, acOk);
    controller.ApplyAutoDayNightForHour(controller.State().clockHour);

    auto audioPtr = std::make_unique<aura3ds::AuraAudioEngine>();
    auto& audio = *audioPtr;
    audio.Init(controller.State().settings.audioMuted, controller.State().settings.bgmEnabled);

    // Fast boot path via binary v3 library + SMDH cache, falling back to full AM scan on signature mismatch.
    renderer.RenderBootSplash("Scanning 3DS & DS library...");
    aura3ds::AuraLog(aura3ds::LogLevel::Info, "Boot: scanning library");
    uint32_t bootSig = aura3ds::ComputeQuickLibrarySignature();
    std::vector<aura3ds::TitleEntry> titles;
    if (!aura3ds::LoadLibraryIndex(kLibraryIndexPath, bootSig, titles, hw.maxInlineAssetBytes) || titles.empty()) {
        auto scan = aura3ds::ScanInstalledTitlesChecked(
            hw.maxInlineAssetBytes,
            [&](const char* msg) { renderer.RenderBootSplash(msg); });
        if (!scan.ok) {
            controller.State().libraryScanFailed = true;
            controller.State().libraryIsDemo = false;
            controller.SetLibrary(std::move(scan.titles));
            controller.State().storage = scan.storage;
            controller.ShowToast("Incomplete library. Check SD and rescan.", 300);
            aura3ds::AuraLog(
                aura3ds::LogLevel::Warn,
                scan.error.empty() ? "Boot title scan failed — preserving partial scan" : scan.error);
        } else {
            controller.State().libraryScanFailed = false;
            controller.State().libraryIsDemo = false;
            aura3ds::SaveLibraryIndex(kLibraryIndexPath, bootSig, scan.titles, hw.maxInlineAssetBytes);
            controller.SetLibrary(std::move(scan.titles));
            controller.State().storage = scan.storage;
            controller.SetCiaFiles(aura3ds::ScanCiaFolder());
        }
    } else {
        aura3ds::StorageSummary summary;
        aura3ds::RefreshStorageTotals(summary);
        summary.installedCount = static_cast<uint32_t>(titles.size());
        for (const auto& t : titles) {
            if (t.platform == aura3ds::PlatformKind::NdsSd) summary.ndsBytes += t.sizeBytes;
            else summary.ctr3dsBytes += t.sizeBytes;
        }
        controller.State().libraryScanFailed = false;
        controller.State().libraryIsDemo = false;
        controller.SetLibrary(std::move(titles));
        controller.State().storage = summary;
        controller.SetCiaFiles(aura3ds::ScanCiaFolder());
    }

    // A card may still be starting up. Retry on the next poll until we read a title.
    const auto& bootLibrary = controller.State().library;
    controller.State().lastCartInserted = std::any_of(bootLibrary.begin(), bootLibrary.end(),
        [](const auto& t) { return t.platform == aura3ds::PlatformKind::Slot1Cart; });

    // Boot-time crash recovery for interrupted 3DS User SaveData swaps & Aura launch session trust.
    renderer.RenderBootSplash("Checking save safety...");
    aura3ds::AuraLog(aura3ds::LogLevel::Info, "Boot: checking save & pending CIA recovery");
    std::string swapRecoverNote;
    if (!aura3ds::RecoverInterrupted3dsSaveSwap("sdmc:", swapRecoverNote)) {
        controller.State().swapRecoveryBlocked = true;
        controller.State().swapRecoveryError = swapRecoverNote.empty()
            ? "3DS save swap recovery blocked — evidence preserved"
            : swapRecoverNote;
        controller.ShowToast(controller.State().swapRecoveryError, 240);
    }
    controller.State().quarantinedSaves = aura3ds::ScanQuarantinedSaves("sdmc:");

    // Boot recovery check for interrupted CIA installations.
    if (amOk) {
        auto recStatus = aura3ds::CheckPendingCiaRecoveryDetailed();
        controller.State().pendingRecoveryTitles = std::move(recStatus.ownedPendingTitles);
        controller.State().pendingRecoveryError = recStatus.ok ? "" : recStatus.error;
        if (!recStatus.ok) {
            controller.ShowToast(recStatus.error.empty() ? "CIA recovery check failed" : recStatus.error, 200);
        } else if (!controller.State().pendingRecoveryTitles.empty()) {
            controller.ShowToast("Interrupted CIA import detected (open Installer to clear)", 180);
        }
    }

    // Apply backlog ribbons + per-profile favorites & playtime, then auto-open ProfilePicker only when 2+ profiles exist.
    {
        ApplyActiveProfileTitleState(controller);
        controller.ApplyBootProfilePolicy();
    }
    if (!controller.State().quarantinedSaves.empty()) {
        controller.State().quarantineProfileCursor = 0;
        controller.OpenView(aura3ds::AppView::QuarantinePicker);
        controller.ShowToast("Quarantined 3DS save found — choose owner", 180);
    } else if (controller.State().profilesManifestCorrupt && !controller.State().swapRecoveryBlocked) {
        controller.ShowToast("profiles.json corrupt — using Owner safely (file kept)", 220);
    } else if (!controller.State().swapRecoveryBlocked &&
               !swapRecoverNote.empty() &&
               controller.State().pendingRecoveryTitles.empty()) {
        controller.ShowToast(swapRecoverNote, 160);
    }

    auto qrScannerPtr = std::make_unique<aura3ds::QrCameraScanner>();
    auto& qrScanner = *qrScannerPtr;
    auto installWorkerPtr = std::make_unique<aura3ds::CiaInstallWorker>();
    auto& installWorker = *installWorkerPtr;

    u32* socBuffer = nullptr;
    bool socOk = false;
    auto ensureSocInit = [&]() -> bool {
        if (socOk) return true;
        const u32 socSize = isNew3ds ? 0x100000u : 0x80000u;
        if (!socBuffer) {
            socBuffer = static_cast<u32*>(memalign(kSocAlign, socSize));
        }
        if (!socBuffer) {
            aura3ds::AuraLog(aura3ds::LogLevel::Error, "Lazy socInit failed: out of memory");
            return false;
        }
        if (R_FAILED(socInit(socBuffer, socSize))) {
            aura3ds::AuraLog(aura3ds::LogLevel::Error, "Lazy socInit failed");
            free(socBuffer);
            socBuffer = nullptr;
            return false;
        }
        socOk = true;
        aura3ds::AuraLog(aura3ds::LogLevel::Info, "Lazy socInit succeeded");
        return true;
    };

    aura3ds::AuraLog(
        aura3ds::LogLevel::Info,
        "Boot: ready (" + std::to_string(controller.State().library.size()) + " titles)");

    uint64_t activityTitle = 0;
    bool touching = false;
    bool drawingNoteStroke = false;
    bool touchWasGridScroll = false;
    bool hasValidTouch = false;
    u16 touchStartX = 0, touchStartY = 0, prevTouchY = 0;
    u16 lastValidTouchX = 0, lastValidTouchY = 0;
    int maxTouchDragDist = 0;
    float lastDragVy = 0.0f;
    float telemetryAccumSec = 0.0f;
    u64 prevTick = svcGetSystemTick();

    aura3ds::SecureAir link;
    // Publish a receipt only from the actual HOME Menu title after reaching its library.
    using namespace aura3ds::update;
    bool reviewOnBoot=false;
    if (amOk && runningNative() && !controller.State().libraryIsDemo && !controller.State().libraryScanFailed) {
        reportBoot(AURA_TITLE_BUILD);
        // Only discard the one-shot wireless inbox once this version has booted.
        Package sent;
        if (inspect(sources[1],sent) && sent.build<=AURA_TITLE_BUILD) std::remove(sources[1]);
        reviewOnBoot=true;
    }
    unsigned shownTicket = 0;
    aptHookCookie linkHook{};
    aptHook(&linkHook, [](APT_HookType event, void* ctx) {
        if (event == APTHOOK_ONSUSPEND || event == APTHOOK_ONSLEEP || event == APTHOOK_ONEXIT)
            static_cast<aura3ds::SecureAir*>(ctx)->Interrupt();
    }, &link);
    auto closeLink = [&]() {
        auto& st = controller.State();
        link.Stop();
        if (st.secureKey.empty()) return;
        std::fill(st.secureKey.begin(), st.secureKey.end(), 0);
        st.secureKey.clear();
        st.airMessage.clear();
        st.pendingPushConfirm.reset();
        st.requestApprovePush = st.requestDeclinePush = false;
        shownTicket = 0;
        if (link.inbox.updateReady) {
            st.reviewAirUpdate=true;
            link.inbox.updateReady=false;
        }
        if (link.inbox.reloadLibrary) st.requestReloadLibrary = true;
        if (link.inbox.reloadEffects) st.requestReloadEffects = true;
        link.inbox.reloadLibrary = link.inbox.reloadEffects = false;
        // Never let a cached pre-sync manifest overwrite the received version.
        aura::ProfilesManifest refreshed;
        if (aura3ds::LoadProfilesManifest("sdmc:", refreshed) == aura::ManifestLoadStatus::Loaded) {
            controller.LoadProfiles(refreshed);
            st.portraits.Refresh("sdmc:", st.profilesManifest);
        } else {
            st.portraits.Clear();
            st.profilesManifestCorrupt = true;
            controller.ShowToast("Profile recovery required. Changes blocked.",180);
        }
    };
    while (aptMainLoop() && !controller.State().shouldExit) {
        u64 nowTick = svcGetSystemTick();
        float dt = static_cast<float>(static_cast<double>(nowTick - prevTick) / SYSCLOCK_ARM11);
        prevTick = nowTick;
        if (dt <= 0.0f || dt > 0.1f) dt = 1.0f / 60.0f;

        hidScanInput();
        u32 kDown = hidKeysDown();
        u32 kHeld = hidKeysHeld();

        auto& linkState = controller.State();
        // Let the player finish unlocking and dismiss foreground prompts before reviewing an inbox.
        const bool canReviewOnBoot = reviewOnBoot && !linkState.HasBlockingModal() &&
            linkState.view != aura3ds::AppView::ProfilePicker && linkState.view != aura3ds::AppView::QuarantinePicker;
        if (canReviewOnBoot || linkState.requestSoftwareUpdate || linkState.reviewAirUpdate) {
            const bool manual=linkState.requestSoftwareUpdate, air=linkState.reviewAirUpdate;
            reviewOnBoot=linkState.requestSoftwareUpdate=linkState.reviewAirUpdate=false;
            std::string issue;
            Package p;
            bool invalid=false;
            if (!amOk || !runningNative()) {
                issue="Open Aura from the HOME Menu to update.";
            } else if (linkState.settings.kioskMode || !linkState.secureKey.empty() ||
                linkState.HasBlockingModal() || linkState.profilesManifestCorrupt ||
                linkState.libraryIsDemo || linkState.libraryScanFailed || linkState.swapRecoveryBlocked ||
                !linkState.quarantinedSaves.empty() || !linkState.pendingRecoveryTitles.empty() ||
                !linkState.pendingRecoveryError.empty() || !link.inbox.installers.empty() ||
                installWorker.IsRunning() || linkState.pendingApprovedCiaInstall ||
                !linkState.pendingCiaInstallPath.empty()) {
                issue="Unlock Aura and finish pending operations first.";
            } else {
                if (!newest(AURA_TITLE_BUILD,p,invalid) && manual) {
                    renderer.RenderBootSplash("Checking DEV release... B to cancel");
                    if (!ensureSocInit()) issue="Wi-Fi is unavailable.";
                    else if (!download(issue)) {
                        if (issue.empty()) issue="Download failed. Try Lens.";
                    } else if (!newest(AURA_TITLE_BUILD,p,invalid) && !invalid) {
                        issue="Update unavailable. Check your SD card.";
                    }
                }
                if (p.build) {
                    const std::string change=std::string(AURA_RELEASE_VERSION)+" -> "+p.version;
                    bool review=false;
                    while (aptMainLoop()) {
                        renderer.RenderBootSplash(change.c_str(),p.notes.c_str());
                        hidScanInput();
                        const auto down=hidKeysDown();
                        if (down & KEY_B) break;
                        if (down & KEY_A) { review=true; break; }
                        if (down & KEY_TOUCH) {
                            touchPosition pos{}; hidTouchRead(&pos);
                            if (pos.py>=178 && pos.py<=221 && pos.px>=12 && pos.px<=308) {
                                review=pos.px>=136;
                                break;
                            }
                        }
                    }
                    if (review) {
                        renderer.RenderBootSplash("Preparing installer...");
                        if (prepareHandoff(p,issue)) break;
                    }
                    touching=false;
                } else if (invalid && issue.empty()) issue="Update files damaged. Copy again with Lens.";
            }
            if (!issue.empty() && (manual || air || invalid || p.build)) controller.ShowToast(issue,210);
            continue;
        }
        if (linkState.requestSecureAir) {
            linkState.requestSecureAir = false;
            if (linkState.view != aura3ds::AppView::AuraInstaller ||
                linkState.installerTab != aura3ds::InstallerTab::MacPush ||
                linkState.HasBlockingModal() || !link.inbox.installers.empty() ||
                linkState.profilesManifestCorrupt || linkState.swapRecoveryBlocked ||
                linkState.libraryScanFailed || linkState.libraryIsDemo || installWorker.IsRunning() ||
                !linkState.pendingRecoveryTitles.empty()) {
                controller.ShowToast("Resolve pending operations before syncing",160);
            } else if (!modelKnown || !ensureSocInit() ||
                !aura3ds::SaveProfilesManifest("sdmc:",linkState.profilesManifest) ||
                (linkState.playtimeOverlayLoaded &&
                 !aura3ds::SaveProfilePlaytime("sdmc:",controller.ActiveProfile().uid8,linkState.library)) ||
                !link.Start(isNew3ds,linkState.localIp,linkState.secureKey)) {
                controller.ShowToast("Could not start Secure Air Sync",160);
            }
        }
        // While paired, no other menu operation may alter profiles or launch a game.
        if (!linkState.secureKey.empty()) {
            unsigned ticket = 0;
            {
                std::lock_guard<aura3ds::AirInbox> guard(link.inbox);
                linkState.pendingPushConfirm = link.inbox.pending;
                if (linkState.pendingPushConfirm) ticket = link.inbox.ticket;
                linkState.airMessage = link.inbox.message;
            }
            touchPosition tap{};
            if (kDown & KEY_TOUCH) hidTouchRead(&tap);
            bool close = link.Expired();
            if (linkState.pendingPushConfirm) {
                // A key press before the first rendered frame cannot approve a file.
                if (shownTicket == ticket && !close) {
                    if (kDown & KEY_TOUCH) renderer.HandleBottomTap(controller, tap.px, tap.py);
                    const bool decline = (kDown & KEY_B) || linkState.requestDeclinePush;
                    if (decline || (kDown & KEY_A) || linkState.requestApprovePush) {
                        link.inbox.Decide(ticket, !decline, linkState.receiverDeleteCiaAfterInstall);
                        linkState.requestApprovePush = linkState.requestDeclinePush = false;
                    }
                }
            } else if (shownTicket == 0) {
                close = close || (kDown & KEY_B) ||
                    ((kDown & KEY_TOUCH) && tap.py >= 169 && tap.py <= 210 && tap.px >= 38 && tap.px <= 282);
            }
            shownTicket = ticket;
            if (close) closeLink();
            renderer.RenderFrame(controller);
            continue;
        }

        circlePosition cpad{};
        hidCircleRead(&cpad);
        float tx = static_cast<float>(cpad.dx) / 156.0f;
        float ty = static_cast<float>(cpad.dy) / 156.0f;
        if (isNew3ds) {
            if (irrstOk) {
                irrstScanInput();
                circlePosition cstick{};
                irrstCstickRead(&cstick);
                tx = std::clamp(tx + static_cast<float>(cstick.dx) / 180.0f, -1.0f, 1.0f);
                ty = std::clamp(ty + static_cast<float>(cstick.dy) / 180.0f, -1.0f, 1.0f);
            }
            if (controller.State().view != aura3ds::AppView::QuarantinePicker &&
                controller.State().view != aura3ds::AppView::ProfilePicker &&
                !controller.State().HasBlockingModal()) {
                if (kDown & KEY_ZL) controller.CycleFilter();
                if (kDown & KEY_ZR) controller.CycleMainLayout();
            }
        }
        controller.State().tiltX = tx;
        controller.State().tiltY = ty;
        controller.State().slider3d = osGet3DSliderState();

        telemetryAccumSec += dt;
        if (telemetryAccumSec >= 1.0f) {
            telemetryAccumSec = 0.0f;
            RefreshHardwareTelemetry1Hz(controller.State(), ptmuOk, acOk);
            controller.ApplyAutoDayNightForHour(controller.State().clockHour);

            bool nowCart = false;
            if (R_SUCCEEDED(FSUSER_CardSlotIsInserted(&nowCart)) &&
                nowCart != controller.State().lastCartInserted) {
                aura3ds::TitleEntry cartEntry;
                bool okCart = nowCart && aura3ds::TryScanInsertedCart(cartEntry);
                controller.OnCartSlotTransition(
                    controller.State().lastCartInserted,
                    nowCart,
                    okCart ? &cartEntry : nullptr);
                if (nowCart && okCart) audio.PlayGiftChime();
            }
        }

        if (controller.State().view == aura3ds::AppView::QuarantinePicker) {
            const size_t profCount = controller.State().profilesManifest.profiles.size();
            if (profCount > 0) {
                if (kDown & (KEY_RIGHT | KEY_DOWN)) {
                    controller.State().quarantineProfileCursor = (controller.State().quarantineProfileCursor + 1) % profCount;
                    audio.PlayFocusTick();
                }
                if (kDown & (KEY_LEFT | KEY_UP)) {
                    controller.State().quarantineProfileCursor = (controller.State().quarantineProfileCursor + profCount - 1) % profCount;
                    audio.PlayFocusTick();
                }
                if (kDown & KEY_A) {
                    size_t idx = std::min(controller.State().quarantineProfileCursor, profCount - 1);
                    controller.State().resolveQuarantineUid = controller.State().profilesManifest.profiles[idx].uid8;
                    controller.State().requestResolveQuarantine = true;
                    audio.PlayFocusTick();
                }
            }
            if (kDown & KEY_B) {
                controller.GoBack();
            }
        } else if (controller.State().view == aura3ds::AppView::ProfilePicker) {
            if (controller.State().pinPromptOpen) {
                if (kDown & KEY_UP)    { controller.PushPinInput('U'); audio.PlayFocusTick(); }
                if (kDown & KEY_DOWN)  { controller.PushPinInput('D'); audio.PlayFocusTick(); }
                if (kDown & KEY_LEFT)  { controller.PushPinInput('L'); audio.PlayFocusTick(); }
                if (kDown & KEY_RIGHT) { controller.PushPinInput('R'); audio.PlayFocusTick(); }
                if (kDown & KEY_A)     { controller.PushPinInput('A'); audio.PlayFocusTick(); }
                if (kDown & KEY_B)     { controller.PushPinInput('B'); audio.PlayFocusTick(); }
                if (kDown & KEY_X)     { controller.PushPinInput('X'); audio.PlayFocusTick(); }
                if (kDown & KEY_Y)     { controller.PushPinInput('Y'); audio.PlayFocusTick(); }
                if ((kDown & KEY_L) && !controller.State().pinEntryBuffer.empty()) {
                    controller.State().pinEntryBuffer.pop_back();
                    audio.PlayFocusTick();
                }
                if (kDown & (KEY_SELECT | KEY_START)) {
                    controller.CancelPinPrompt();
                }
            } else {
                const size_t profCount = controller.State().profilesManifest.profiles.size();
                if (profCount > 0) {
                    if (kDown & (KEY_RIGHT | KEY_DOWN)) {
                        controller.State().profilePickerCursor = (controller.State().profilePickerCursor + 1) % profCount;
                        audio.PlayFocusTick();
                    }
                    if (kDown & (KEY_LEFT | KEY_UP)) {
                        controller.State().profilePickerCursor = (controller.State().profilePickerCursor + profCount - 1) % profCount;
                        audio.PlayFocusTick();
                    }
                    if (kDown & KEY_A) {
                        size_t idx = std::min(controller.State().profilePickerCursor, profCount - 1);
                        controller.BeginSwitchOrPinPrompt(controller.State().profilesManifest.profiles[idx].uid8);
                        audio.PlayFocusTick();
                    }
                }
                if (kDown & KEY_X) {
                    controller.State().requestCreateProfileKeyboard = true;
                }
                if (kDown & KEY_Y) {
                    controller.State().profilesManifest.showBootPicker = !controller.State().profilesManifest.showBootPicker;
                    controller.State().requestSaveProfiles = true;
                    controller.ShowToast(controller.State().profilesManifest.showBootPicker
                        ? "Boot Profile Picker: ON"
                        : "Boot Profile Picker: OFF");
                }
                if (kDown & KEY_B) {
                    controller.GoBack();
                }
            }
        } else if (controller.State().HasBlockingModal()) {
            // Topmost active modal swallows background directional/filter/theme/view keys (`P3-03`).
            auto& st = controller.State();
            switch (st.TopActiveModal()) {
                case aura3ds::ActiveModalKind::CiaConfirm:
                    if (kDown & KEY_A) {
                        st.requestApproveCiaInstall = true;
                        audio.PlayFocusTick();
                    } else if (kDown & KEY_B) {
                        st.requestDeclineCiaInstall = true;
                    } else if (kDown & KEY_X) {
                        if (st.pendingCiaConfirm.has_value()) {
                            st.pendingCiaConfirm->deleteAfterInstall = !st.pendingCiaConfirm->deleteAfterInstall;
                            audio.PlayFocusTick();
                        }
                    }
                    break;
                case aura3ds::ActiveModalKind::RestoreConfirm:
                    if (kDown & KEY_A) {
                        st.requestConfirmRestore = true;
                        audio.PlayFocusTick();
                    } else if (kDown & KEY_B) {
                        st.pendingRestoreConfirm.reset();
                        controller.ShowToast("Restore cancelled");
                    }
                    break;
                case aura3ds::ActiveModalKind::UninstallConfirm:
                    if (kDown & KEY_A) {
                        st.requestUninstallSelected = true;
                        audio.PlayFocusTick();
                    } else if (kDown & KEY_B) {
                        st.pendingUninstallConfirm.reset();
                        controller.ShowToast("Uninstall cancelled");
                    }
                    break;
                case aura3ds::ActiveModalKind::DsChoice:
                    if (kDown & KEY_B) controller.GoBack();
                    else if (kDown & (KEY_A | KEY_X))
                        controller.ChooseDsRoute((kDown & KEY_A) ? st.dsChoice->preferCard : !st.dsChoice->preferCard);
                    break;
                case aura3ds::ActiveModalKind::SharedLaunchConsent:
                    if (kDown & KEY_A) {
                        st.sharedLaunchConsented = true;
                        st.pendingLaunch = st.pendingSharedLaunchConsent->target;
                        st.pendingSharedLaunchConsent.reset();
                        audio.PlayFocusTick();
                    } else if (kDown & KEY_B) {
                        st.pendingSharedLaunchConsent.reset();
                        st.sharedLaunchConsented = false;
                        controller.ShowToast("Launch cancelled");
                    }
                    break;
                case aura3ds::ActiveModalKind::FreshSaveConfirm:
                    if (kDown & KEY_A) {
                        auto fc = *st.pendingFreshSaveConfirm;
                        st.pendingFreshSaveConfirm.reset();
                        st.freshSaveConsented = true;
                        if (fc.isDrawerSwap) {
                            st.requestSwapCtrSave = true;
                        } else {
                            st.pendingLaunch = fc.target;
                        }
                        audio.PlayFocusTick();
                    } else if (kDown & KEY_B) {
                        st.pendingFreshSaveConfirm.reset();
                        st.freshSaveConsented = false;
                        controller.ShowToast("Fresh save creation cancelled");
                    }
                    break;
                case aura3ds::ActiveModalKind::ExternalImportConfirm:
                    if (kDown & KEY_A) {
                        auto ec = *st.pendingExternalImportConfirm;
                        st.pendingExternalImportConfirm.reset();
                        if (!st.profilesManifestCorrupt) {
                            const auto& actProf = controller.ActiveProfile();
                            auto prev = aura3ds::PrepareLatestRestorePreview(
                                ec.target,
                                actProf.uid8,
                                actProf.isOwner,
                                "sdmc:",
                                true,
                                hw.maxSaveTreeBytes);
                            if (prev.valid) {
                                st.pendingRestoreConfirm = std::move(prev);
                            } else {
                                controller.ShowToast(prev.error.empty() ? "External import preview failed" : prev.error);
                            }
                        }
                        audio.PlayFocusTick();
                    } else if (kDown & KEY_B) {
                        st.pendingExternalImportConfirm.reset();
                        controller.ShowToast("External save import cancelled");
                    }
                    break;
                case aura3ds::ActiveModalKind::CartSpotlight:
                    if (kDown & KEY_A) {
                        st.sharedLaunchConsented = false;
                        st.pendingLaunch = *st.cartSpotlight;
                        st.cartSpotlight.reset();
                        audio.PlayFocusTick();
                    } else if (kDown & KEY_B) {
                        st.cartSpotlight.reset();
                    } else if (kDown & KEY_Y) {
                        controller.SetFilter(aura3ds::FilterMode::All);
                        controller.SetSearchQuery("");
                        for (size_t fi = 0; fi < st.filteredIndices.size(); ++fi) {
                            if (st.library[st.filteredIndices[fi]].platform == aura3ds::PlatformKind::Slot1Cart) {
                                controller.SelectFilteredIndex(fi);
                                break;
                            }
                        }
                        st.customBackupLabel = "cart1";
                        st.requestCustomBackupLabel = true;
                        st.cartSpotlight.reset();
                    }
                    break;
                case aura3ds::ActiveModalKind::PushConfirm:
                    if (kDown & KEY_A) {
                        st.requestApprovePush = true;
                    } else if (kDown & KEY_B) {
                        st.requestDeclinePush = true;
                    }
                    break;
                case aura3ds::ActiveModalKind::QrConfirm:
                    if (kDown & KEY_A) {
                        st.approvedQrDownload = st.pendingQrConfirm;
                        st.pendingQrConfirm.reset();
                    } else if (kDown & KEY_B) {
                        st.pendingQrConfirm.reset();
                        controller.ShowToast("QR download cancelled");
                    }
                    break;
                case aura3ds::ActiveModalKind::None:
                    break;
            }
        } else {
            // Resolve one action against the view visible when these keys went down.
            // In particular, A + B must never dismiss a tool and launch the game behind it.
            using aura3ds::AppView;
            const AppView view = controller.State().view;
            const bool browsing = view == AppView::HomeGrid || view == AppView::BannerList || view == AppView::CoverFlow;
            const bool game = browsing || view == AppView::GameDrawer;
            const bool shoulders = (kHeld & KEY_L) && (kHeld & KEY_R);
            if (kDown & KEY_B) {
                if (view == AppView::HomeGrid && shoulders) controller.State().shouldExit = true;
                else controller.GoBack();
            } else if (kDown & KEY_SELECT) {
                if (shoulders) controller.ToggleGuestLock();
                else if (browsing) controller.CycleMainLayout();
            } else if (kDown & KEY_START) {
                if (view == AppView::GameDrawer) controller.State().requestMinutesKeyboard = true;
                else if (view == AppView::DisplayStudio) controller.GoBack();
                else if (browsing) controller.OpenView(AppView::DisplayStudio);
            } else if (kDown & KEY_A) {
                if (view == AppView::GiftUnwrap) {
                    controller.TriggerGiftUnwrap();
                    audio.PlayGiftChime();
                } else if (game) {
                    controller.RequestLaunchSelected();
                }
            } else if (game && (kDown & KEY_X)) {
                if (controller.State().profilesManifestCorrupt || controller.State().libraryIsDemo ||
                    controller.State().libraryScanFailed || !controller.State().favoritesOverlayLoaded) {
                    controller.ShowToast("Favorites locked while manifest/library is unsafe");
                } else {
                    controller.ToggleFavorite();
                    audio.PlayFocusTick();
                }
            } else if (game && (kDown & KEY_Y)) {
                if (view == AppView::GameDrawer) controller.GoBack();
                else controller.OpenView(AppView::GameDrawer);
                audio.PlayDrawerWhoosh();
            } else if (!shoulders && (kDown & (KEY_L | KEY_R))) {
                const bool left = kDown & KEY_L;
                if (view == AppView::GameNotes) {
                    controller.SetNotePage((controller.State().activeNotePage + (left ? 7 : 1)) % 8);
                } else if (view == AppView::DisplayStudio) {
                    controller.StepStudioThemePage(left ? -1 : 1);
                } else if (browsing) {
                    if (left) controller.CycleFilter();
                    else controller.CycleTheme();
                }
            } else if (game && (kDown & (KEY_RIGHT | KEY_LEFT | KEY_DOWN | KEY_UP))) {
                const int step = view == AppView::HomeGrid ? aura3ds::LibraryGrid::columns : 1;
                controller.MoveSelection((kDown & KEY_RIGHT) ? 1 : (kDown & KEY_LEFT) ? -1 :
                                         (kDown & KEY_DOWN) ? step : -step);
                audio.PlayFocusTick();
            }
        }

        // Touch drag / tap / Game Notes stylus drawing handling
        touchPosition touch{};
        if (kHeld & KEY_TOUCH) {
            hidTouchRead(&touch);
            const bool sampleValid = (touch.px > 0 || touch.py > 0) && touch.px <= 320 && touch.py <= 240;
            if (!touching) {
                touching = true;
                touchStartX = touch.px;
                touchStartY = touch.py;
                prevTouchY = touch.py;
                lastValidTouchX = touch.px;
                lastValidTouchY = touch.py;
                hasValidTouch = sampleValid;
                maxTouchDragDist = 0;
                lastDragVy = 0.0f;

                const auto& stTouch = controller.State();
                const bool inNotesCanvas = (!stTouch.HasBlockingModal() && !stTouch.pinPromptOpen &&
                                            stTouch.view == aura3ds::AppView::GameNotes &&
                                            touch.px >= 10 && touch.px <= 310 && touch.py >= 32 && touch.py <= 204);
                touchWasGridScroll = (!stTouch.HasBlockingModal() && !stTouch.pinPromptOpen &&
                                      stTouch.view == aura3ds::AppView::HomeGrid);
                if (inNotesCanvas) {
                    drawingNoteStroke = true;
                    controller.BeginNoteStroke(touch.px, touch.py);
                } else {
                    drawingNoteStroke = false;
                    if (touchWasGridScroll) {
                        controller.State().scroller.BeginDrag();
                    }
                }
            } else if (drawingNoteStroke) {
                if (sampleValid) {
                    int16_t cx = static_cast<int16_t>(std::clamp(static_cast<int>(touch.px), 10, 310));
                    int16_t cy = static_cast<int16_t>(std::clamp(static_cast<int>(touch.py), 32, 204));
                    controller.AppendNotePoint(cx, cy);
                }
            } else if (sampleValid) {
                lastValidTouchX = touch.px;
                lastValidTouchY = touch.py;
                hasValidTouch = true;
                int dist = std::abs(static_cast<int>(touch.px) - static_cast<int>(touchStartX)) +
                           std::abs(static_cast<int>(touch.py) - static_cast<int>(touchStartY));
                if (dist > maxTouchDragDist) maxTouchDragDist = dist;

                if (touchWasGridScroll) {
                    float dy = static_cast<float>(prevTouchY - touch.py);
                    if (std::fabs(dy) > 0.5f) {
                        controller.State().scroller.DragDelta(dy);
                        lastDragVy = dy;
                    }
                }
                prevTouchY = touch.py;
            }
        } else if (touching) {
            touching = false;
            if (drawingNoteStroke) {
                drawingNoteStroke = false;
                controller.SaveNotesToSd();
            } else if (hasValidTouch) {
                const auto& stRelease = controller.State();
                const u16 tapX = lastValidTouchX;
                const u16 tapY = lastValidTouchY;
                if (touchWasGridScroll) {
                    if (maxTouchDragDist <= 16) {
                        controller.State().scroller.EndDrag(0.0f);
                        renderer.HandleBottomTap(controller, tapX, tapY);
                        audio.PlayFocusTick();
                    } else {
                        controller.State().scroller.EndDrag(lastDragVy * 0.9f);
                    }
                } else if (!stRelease.HasBlockingModal() && !stRelease.pinPromptOpen &&
                           stRelease.view == aura3ds::AppView::CoverFlow) {
                    int dx = static_cast<int>(tapX) - static_cast<int>(touchStartX);
                    int dy = static_cast<int>(tapY) - static_cast<int>(touchStartY);
                    if (std::abs(dx) >= 28 && std::abs(dx) * 10 > std::abs(dy) * 14) {
                        controller.MoveSelection(dx < 0 ? 1 : -1);
                        audio.PlayFocusTick();
                    } else {
                        renderer.HandleBottomTap(controller, tapX, tapY);
                        audio.PlayFocusTick();
                    }
                } else if (!stRelease.HasBlockingModal() && !stRelease.pinPromptOpen &&
                           stRelease.view == aura3ds::AppView::BannerList) {
                    int dx = static_cast<int>(tapX) - static_cast<int>(touchStartX);
                    int dy = static_cast<int>(tapY) - static_cast<int>(touchStartY);
                    if (std::abs(dy) >= 32 && std::abs(dy) * 10 > std::abs(dx) * 14) {
                        controller.MoveSelection(dy < 0 ? 4 : -4);
                        audio.PlayFocusTick();
                    } else {
                        renderer.HandleBottomTap(controller, tapX, tapY);
                        audio.PlayFocusTick();
                    }
                } else {
                    // Menu lists, drawers, modals, and tool sheets never scroll vertically —
                    // never discard a stylus/finger tap due to resistive micro-drift.
                    renderer.HandleBottomTap(controller, tapX, tapY);
                    audio.PlayFocusTick();
                }
            } else if (touchWasGridScroll) {
                controller.State().scroller.EndDrag(0.0f);
            }
            touchWasGridScroll = false;
            hasValidTouch = false;
        }

        // QR Camera scanner lifecycle + polling (never auto-downloads without confirmation sheet)
        if (controller.State().requestStartQr) {
            controller.State().requestStartQr = false;
            if (qrScanner.Start()) {
                controller.State().qrCameraActive = true;
                controller.ShowToast("QR camera ready");
            } else {
                controller.ShowToast("Camera init failed");
            }
        }
        if (controller.State().requestStopQr) {
            controller.State().requestStopQr = false;
            qrScanner.Stop();
            controller.State().qrCameraActive = false;
        }
        if (controller.State().qrCameraActive) {
            std::string qrRaw;
            if (qrScanner.PollFrame(qrRaw)) {
                qrScanner.Stop();
                controller.State().qrCameraActive = false;
                aura3ds::QrInstallRequest qrReq;
                std::string rejectReason;
                if (aura3ds::ParseQrInstallRequest(qrRaw, qrReq, rejectReason)) {
                    controller.State().pendingQrConfirm = qrReq;
                } else {
                    controller.ShowToast(rejectReason.empty() ? "Blocked QR payload" : rejectReason);
                }
            } else if (!qrScanner.IsActive()) {
                controller.State().qrCameraActive = false;
                controller.ShowToast("QR camera stopped");
            }
        }

        // Queue only verified SD packages. The existing installer reviews each
        // title after Air Sync closes. A transfer receipt never grants install.
        if (!link.inbox.installers.empty() && !installWorker.IsRunning() &&
            !linkState.HasBlockingModal() && !linkState.pendingApprovedCiaInstall &&
            linkState.pendingCiaInstallPath.empty()) {
            auto next = std::move(link.inbox.installers.front());
            link.inbox.installers.pop_front();
            std::string error;
            if (!controller.StageReceivedCiaForConfirmation(next.file.savedPath,
                    next.file.filename, "Air Sync", "", next.file.titleId, next.file.sha256Hex,
                    next.erase, error)) {
                controller.ShowToast(error.empty() ? "Check the CIA on your SD." : error, 180);
            }
        }

        // Confirmed HTTPS + SHA-256 QR download -> separate CIA confirmation before install
        if (controller.State().approvedQrDownload.has_value()) {
            aura3ds::QrInstallRequest req = *controller.State().approvedQrDownload;
            controller.State().approvedQrDownload.reset();
            if (!ensureSocInit()) {
                controller.State().installProgress.failed = true;
                controller.State().installProgress.active = false;
                controller.ShowToast("Network socket unavailable");
            } else {
            std::string err;
            std::string effectiveOrigin;
            const std::string dlPath = "sdmc:/cias/" + req.filename;
            auto cancelDownload = [&]() -> bool {
                hidScanInput();
                return ((hidKeysDown() | hidKeysHeld()) & KEY_B) != 0;
            };
            bool ok = aura3ds::DownloadUrlToCia(
                req,
                dlPath,
                [&](const aura3ds::InstallProgress& p) {
                    controller.State().installProgress = p;
                    renderer.RenderFrame(controller);
                },
                err,
                &effectiveOrigin,
                cancelDownload);
            if (ok && !effectiveOrigin.empty()) {
                controller.State().installProgress.active = false;
                controller.State().installProgress.done = true;
                const bool redirectedCrossOrigin =
                    (!req.origin.empty() && effectiveOrigin != req.origin);
                std::string srcLabel = redirectedCrossOrigin ? "QR Redirect" : "QR HTTPS";
                std::string stageErr;
                if (!controller.StageReceivedCiaForConfirmation(
                        dlPath,
                        req.filename,
                        srcLabel,
                        effectiveOrigin,
                        0,
                        req.expectedSha256Hex,
                        true,
                        stageErr)) {
                    aura3ds::AuraLog(
                        aura3ds::LogLevel::Error,
                        "Rejected downloaded QR CIA (" + req.filename + "): " + stageErr);
                }
            } else {
                controller.State().installProgress.failed = true;
                controller.State().installProgress.active = false;
                controller.ShowToast(ok ? "Missing effective HTTPS origin" : (err.empty() ? "QR download failed" : err));
            }
            }
        }

        if (controller.State().requestApproveCiaInstall) {
            controller.ApprovePendingCiaInstall();
        } else if (controller.State().requestDeclineCiaInstall) {
            controller.DeclinePendingCiaInstall();
        }

        // Start non-blocking background worker thread for explicitly confirmed & SHA-256 pinned .cia installs
        if (controller.State().pendingApprovedCiaInstall.has_value() && !installWorker.IsRunning()) {
            aura3ds::ApprovedCiaInstall approved = std::move(*controller.State().pendingApprovedCiaInstall);
            controller.State().pendingApprovedCiaInstall.reset();
            controller.State().pendingCiaInstallPath.clear();
            if (!installWorker.Start(std::move(approved), isNew3ds)) {
                controller.ShowToast("Failed starting install worker");
            }
        } else if (!controller.State().pendingCiaInstallPath.empty() &&
                   !controller.State().pendingCiaConfirm.has_value() &&
                   !installWorker.IsRunning()) {
            std::string ciaPath = std::move(controller.State().pendingCiaInstallPath);
            controller.State().pendingCiaInstallPath.clear();
            if (controller.State().libraryIsDemo || controller.State().libraryScanFailed) {
                controller.ShowToast("Rescan the library before installing.");
            } else {
                std::array<uint8_t, 32> ciaDigest{};
                uint64_t ciaBytes = 0;
                if (!aura3ds::ComputeFileSha256(ciaPath, ciaDigest, ciaBytes) || ciaBytes == 0) {
                    controller.ShowToast("Failed reading/hashing .cia file");
                } else {
                    size_t slash = ciaPath.find_last_of('/');
                    std::string fname = (slash == std::string::npos) ? ciaPath : ciaPath.substr(slash + 1);
                    std::string stageErr;
                    if (!controller.StageReceivedCiaForConfirmation(
                            ciaPath,
                            fname,
                            "SD Card",
                            "",
                            0,
                            aura3ds::Sha256ToHex(ciaDigest),
                            controller.State().deleteCiaAfterInstall,
                            stageErr)) {
                        controller.ShowToast(stageErr.empty() ? "Invalid .cia file" : stageErr);
                    }
                }
            }
        }
        if (installWorker.IsRunning()) {
            installWorker.Snapshot(controller.State().installProgress);
        }
        aura3ds::CiaInstallCompletion comp;
        while (installWorker.TakeCompletion(comp)) {
            installWorker.Snapshot(controller.State().installProgress);
            if (comp.succeeded) {
                ReloadLibraryAndIndex(controller);
                aura3ds::AuraLog(aura3ds::LogLevel::Info, "CIA worker completed install: " + comp.path);
                controller.ShowToast("Installed! Ready to unwrap");
            } else {
                controller.State().installProgress.failed = true;
                controller.State().installProgress.active = false;
                aura3ds::AuraLog(aura3ds::LogLevel::Error, "CIA worker failed (" + comp.path + "): " + comp.error);
                controller.ShowToast(comp.error.empty() ? "Install failed" : comp.error);
            }
        }

        // Manual library cache rebuild (System Sheet)
        if (controller.State().requestReloadLibrary) {
            controller.State().requestReloadLibrary = false;
            ReloadLibraryAndIndex(controller);
            renderer.InvalidateCoverMisses();
            aura3ds::AuraLog(aura3ds::LogLevel::Info, "Rebuilt binary library_index.bin");
            controller.ShowToast("Rebuilt library cache (" + std::to_string(controller.State().library.size()) + " titles)");
        }
        if (controller.State().requestReloadEffects) {
            controller.State().requestReloadEffects = false;
            controller.SetBackdropEffects(aura3ds::ScanBackdropEffects(
                "romfs:/effects", "sdmc:/_aura/effects", hw.maxBackdropSpriteBytes));
            aura3ds::AuraLog(aura3ds::LogLevel::Info, "Reloaded backdrop effects catalog");
        }

        // Crash-recovery pending title clear (user tap)
        if (controller.State().requestClearPendingRecovery) {
            controller.State().requestClearPendingRecovery = false;
            if (installWorker.IsRunning()) {
                controller.ShowToast("Wait for active CIA install to finish");
            } else {
                std::string firstErr;
                for (uint64_t ptid : controller.State().pendingRecoveryTitles) {
                    std::string err;
                    if (!aura3ds::ClearPendingCiaTitle(ptid, err) && firstErr.empty()) {
                        firstErr = err.empty() ? "Failed clearing pending title" : err;
                    }
                }
                auto recStatus = aura3ds::CheckPendingCiaRecoveryDetailed();
                controller.State().pendingRecoveryTitles = std::move(recStatus.ownedPendingTitles);
                controller.State().pendingRecoveryError = recStatus.ok
                    ? firstErr
                    : recStatus.error;
                if (!controller.State().pendingRecoveryError.empty()) {
                    controller.ShowToast(controller.State().pendingRecoveryError, 200);
                } else {
                    controller.ShowToast(
                        controller.State().pendingRecoveryTitles.empty()
                            ? "Cleared interrupted CIA imports"
                            : "Some pending imports remain");
                }
            }
        }

        // Profile picker, native 3DS Software Keyboard (swkbd), Audio Mute, & Rosalina Memories requests
        if (controller.State().requestOpenProfilePicker) {
            controller.State().requestOpenProfilePicker = false;
            controller.OpenView(aura3ds::AppView::ProfilePicker);
        }
        if (controller.State().requestCreateProfileKeyboard) {
            controller.State().requestCreateProfileKeyboard = false;
            std::string profName;
            if (aura3ds::PromptNativeKeyboard("New profile name", "", 20, profName) && !profName.empty()) {
                uint8_t avId = static_cast<uint8_t>(controller.State().profilesManifest.profiles.size() % 12);
                controller.CreateProfile(profName, avId, "");
            }
        }
        if (controller.State().requestSaveProfiles) {
            controller.State().requestSaveProfiles = false;
            if (controller.State().profilesManifestCorrupt) {
                controller.ShowToast("profiles.json corrupt — refusing to overwrite");
            } else if (!aura3ds::SaveProfilesManifest("sdmc:", controller.State().profilesManifest)) {
                controller.ShowToast("Profile changes not saved. Check SD card.", 240);
            }
        }
        if (controller.State().requestMuteToggle) {
            controller.State().requestMuteToggle = false;
            audio.SetMuted(controller.State().settings.audioMuted);
        }
        if (controller.State().requestSearchKeyboard) {
            controller.State().requestSearchKeyboard = false;
            std::string q;
            if (aura3ds::PromptNativeKeyboard("Search titles, publisher, or code", controller.State().searchQuery.c_str(), 40, q)) {
                controller.SetSearchQuery(q);
            }
        }
        if (controller.State().requestMinutesKeyboard) {
            controller.State().requestMinutesKeyboard = false;
            if (controller.State().view == aura3ds::AppView::GameDrawer && !controller.State().HasBlockingModal()) {
                auto* game = controller.SelectedTitleMutable();
                const auto& st = controller.State();
                if (!game || !game->playCount || st.libraryIsDemo || st.libraryScanFailed ||
                    st.profilesManifestCorrupt || !st.playtimeOverlayLoaded) {
                    controller.ShowToast("No recorded launch for this player");
                } else {
                    std::string input;
                    std::string hint = "Add missing minutes (1-1440). Current: " + std::to_string(game->playMinutes);
                    if (aura3ds::PromptNativeKeyboard(hint.c_str(), "", 4, input)) {
                        uint32_t extra = 0;
                        for (char c : input) {
                            if (c < '0' || c > '9') { extra = 0; break; }
                            extra = extra * 10 + c - '0';
                        }
                        if (!extra || extra > aura3ds::duration::maxMinutes) controller.ShowToast("Enter 1 to 1440 minutes");
                        else if (aura3ds::AddMissingMinutes("sdmc:", controller.ActiveProfile().uid8, *game, extra))
                            controller.ShowToast("Added " + std::to_string(extra) + " min to this player");
                        else controller.ShowToast("Could not save time. Reload activity.");
                    }
                }
            }
        }
        if (controller.State().requestNewShelfKeyboard) {
            controller.State().requestNewShelfKeyboard = false;
            std::string shelfName;
            if (aura3ds::PromptNativeKeyboard("New shelf name (e.g. Cozy, Zelda)", "", 28, shelfName) && !shelfName.empty()) {
                controller.CreateShelf(shelfName);
                aura3ds::SaveCustomShelves(controller.State().shelves);
            }
        }
        if (controller.State().requestCustomBackupLabel) {
            controller.State().requestCustomBackupLabel = false;
            std::string initLbl = controller.State().customBackupLabel;
            if (initLbl.empty()) {
                if (const auto* sel = controller.SelectedTitle()) {
                    initLbl = "slot" + std::to_string(sel->saveSlot);
                } else {
                    initLbl = "slot1";
                }
            }
            std::string chosen;
            if (aura3ds::PromptNativeKeyboard("Save backup label", initLbl.c_str(), 28, chosen)) {
                controller.State().customBackupLabel = chosen;
                controller.State().requestBackupSave = true;
            }
        }
        if (controller.State().requestOpenMemories) {
            controller.State().requestOpenMemories = false;
            controller.State().memories = aura3ds::ScanRosalinaScreenshots();
            controller.State().memoryIndex = 0;
            LoadActiveMemoryPair(controller.State());
            controller.OpenView(aura3ds::AppView::Memories);
        }
        if (controller.State().requestStepMemory != 0) {
            int delta = controller.State().requestStepMemory;
            controller.State().requestStepMemory = 0;
            if (!controller.State().memories.empty()) {
                size_t n = controller.State().memories.size();
                controller.State().memoryIndex = (controller.State().memoryIndex + n + static_cast<size_t>(delta > 0 ? 1 : (n - 1))) % n;
                LoadActiveMemoryPair(controller.State());
            }
        }
        if (controller.State().view != aura3ds::AppView::Memories &&
            (!controller.State().memoryTopRgb565.empty() || !controller.State().memoryBotRgb565.empty())) {
            controller.State().memoryTopRgb565.clear();
            controller.State().memoryTopRgb565.shrink_to_fit();
            controller.State().memoryBotRgb565.clear();
            controller.State().memoryBotRgb565.shrink_to_fit();
        }

        // Library & Drawer actions: Save Backup/Restore, 3DS Save Profile Swap, Quarantine Resolution, Orphan Audit, Uninstall
        if (controller.State().view == aura3ds::AppView::GameDrawer &&
            controller.State().requestRefreshCtrSaveInfo) {
            controller.State().requestRefreshCtrSaveInfo = false;
            if (const auto* sel = controller.SelectedTitle()) {
                controller.State().selectedCtrSaveInfo = aura3ds::QuerySelectedCtrSaveInfo(
                    "sdmc:", *sel, controller.State().profilesManifest);
            } else {
                controller.State().selectedCtrSaveInfo = aura3ds::SelectedCtrSaveInfo{};
            }
        }
        if (controller.State().requestSwapCtrSave) {
            controller.State().requestSwapCtrSave = false;
            const bool allowFresh = controller.State().freshSaveConsented;
            controller.State().freshSaveConsented = false;
            if (controller.State().profilesManifestCorrupt) {
                controller.ShowToast("profiles.json corrupt — save swap locked");
            } else if (const auto* sel = controller.SelectedTitle()) {
                bool recoveryStillBlocked = false;
                if (controller.State().swapRecoveryBlocked) {
                    std::string retryNote;
                    if (!aura3ds::RecoverInterrupted3dsSaveSwap("sdmc:", retryNote)) {
                        controller.State().swapRecoveryBlocked = true;
                        controller.State().swapRecoveryError = retryNote.empty()
                            ? "3DS save swap recovery blocked — evidence preserved"
                            : retryNote;
                        controller.State().quarantinedSaves = aura3ds::ScanQuarantinedSaves("sdmc:");
                        controller.ShowToast(controller.State().swapRecoveryError, 240);
                        recoveryStillBlocked = true;
                    } else {
                        controller.State().swapRecoveryBlocked = false;
                        controller.State().swapRecoveryError.clear();
                    }
                }
                if (!recoveryStillBlocked) {
                    auto info = aura3ds::QuerySelectedCtrSaveInfo("sdmc:", *sel, controller.State().profilesManifest);
                    controller.State().selectedCtrSaveInfo = info;
                    if (info.status == aura3ds::CtrSaveSwapStatus::CartOrSharedSave) {
                        controller.ShowToast("Cart / Shared Save — 3DS swap not supported");
                    } else if (info.status == aura3ds::CtrSaveSwapStatus::UninitializedSave) {
                        controller.ShowToast("Save not initialized — launch title once first");
                    } else if (info.status == aura3ds::CtrSaveSwapStatus::AccessOrStorageError) {
                        controller.ShowToast("Save archive access error — swap blocked");
                    } else if (info.status == aura3ds::CtrSaveSwapStatus::RecoveryPending) {
                        controller.ShowToast("Save recovery pending — resolve before swapping");
                    } else if (info.status != aura3ds::CtrSaveSwapStatus::Eligible) {
                        controller.ShowToast("3DS Swap Unsupported for this title");
                    } else if (info.ownerUid == controller.ActiveProfile().uid8) {
                        controller.ShowToast("Save already belongs to " + controller.ActiveProfile().displayName);
                    } else {
                        auto res = aura3ds::SwapTitleSaveProfileOn3ds(
                            "sdmc:",
                            sel->titleId,
                            sel->mediaType,
                            info.ownerUid,
                            controller.ActiveProfile().uid8,
                            "",
                            hw.maxSaveTreeBytes,
                            allowFresh);
                        if (res.outcome == aura::SwapOutcome::Swapped) {
                            audio.PlayGiftChime();
                            controller.State().requestRefreshCtrSaveInfo = true;
                            controller.ShowToast("Switched 3DS save -> " + controller.ActiveProfile().displayName);
                        } else if (res.outcome == aura::SwapOutcome::FreshSaveNeedsConfirmation) {
                            controller.State().pendingFreshSaveConfirm = aura3ds::PendingFreshSaveConfirm{
                                *sel,
                                controller.ActiveProfile().displayName,
                                true};
                        } else if (res.outcome == aura::SwapOutcome::QuarantinedNeedsOwnerChoice) {
                            controller.State().quarantinedSaves = aura3ds::ScanQuarantinedSaves("sdmc:");
                            controller.State().quarantineProfileCursor = 0;
                            controller.OpenView(aura3ds::AppView::QuarantinePicker);
                            controller.ShowToast("Save modified outside Aura — choose owner");
                        } else if (res.outcome == aura::SwapOutcome::BlockedByRecovery) {
                            controller.State().swapRecoveryBlocked = true;
                            controller.State().swapRecoveryError = res.error.empty()
                                ? "3DS save swap recovery blocked — evidence preserved"
                                : res.error;
                            controller.State().quarantinedSaves = aura3ds::ScanQuarantinedSaves("sdmc:");
                            controller.ShowToast(controller.State().swapRecoveryError, 240);
                        } else {
                            controller.State().requestRefreshCtrSaveInfo = true;
                            controller.ShowToast(res.error.empty() ? "3DS save swap failed" : res.error);
                        }
                    }
                }
            }
        }
        if (controller.State().requestResolveQuarantine) {
            controller.State().requestResolveQuarantine = false;
            if (controller.State().profilesManifestCorrupt) {
                controller.ShowToast("profiles.json corrupt — quarantine resolve locked");
            } else if (!controller.State().quarantinedSaves.empty()) {
                const auto q = controller.State().quarantinedSaves.front();
                std::string uid = controller.State().resolveQuarantineUid.empty()
                    ? controller.ActiveProfile().uid8
                    : controller.State().resolveQuarantineUid;
                controller.State().resolveQuarantineUid.clear();
                std::string qErr;
                if (aura3ds::ResolveQuarantinedSaveOn3ds("sdmc:", q.quarantineDir, q.titleId, uid, qErr)) {
                    audio.PlayGiftChime();
                    const auto* prof = controller.FindProfile(uid);
                    controller.State().quarantinedSaves = aura3ds::ScanQuarantinedSaves("sdmc:");
                    controller.State().requestRefreshCtrSaveInfo = true;
                    controller.ShowToast(std::string("Assigned quarantined save -> ") + (prof ? prof->displayName : uid));
                    if (controller.State().quarantinedSaves.empty()) {
                        std::string retryNote;
                        if (aura3ds::RecoverInterrupted3dsSaveSwap("sdmc:", retryNote)) {
                            controller.State().swapRecoveryBlocked = false;
                            controller.State().swapRecoveryError.clear();
                        } else {
                            controller.State().swapRecoveryBlocked = true;
                            controller.State().swapRecoveryError = retryNote.empty()
                                ? "3DS save swap recovery blocked — evidence preserved"
                                : retryNote;
                            controller.State().quarantinedSaves = aura3ds::ScanQuarantinedSaves("sdmc:");
                        }
                        if (controller.State().quarantinedSaves.empty() &&
                            controller.State().view == aura3ds::AppView::QuarantinePicker) {
                            controller.GoBack();
                        }
                    }
                } else {
                    controller.ShowToast(qErr.empty() ? "Failed assigning quarantine" : qErr);
                }
            }
        }
        if (controller.State().requestBackupSave) {
            controller.State().requestBackupSave = false;
            if (controller.State().profilesManifestCorrupt) {
                controller.ShowToast("profiles.json corrupt — save backup locked");
            } else if (const auto* sel = controller.SelectedTitle()) {
                std::string savedDir, err;
                std::string slotLabel = !controller.State().customBackupLabel.empty()
                    ? controller.State().customBackupLabel
                    : ("slot" + std::to_string(sel->saveSlot));
                controller.State().customBackupLabel.clear();
                const auto& actProf = controller.ActiveProfile();
                if (aura3ds::BackupTitleSaveAndExtData(*sel, slotLabel, savedDir, err, actProf.uid8, actProf.isOwner)) {
                    audio.PlayGiftChime();
                    controller.ShowToast("Save backed up!");
                } else {
                    controller.ShowToast(err.empty() ? "Save backup failed" : err);
                }
            }
        }
        if (controller.State().requestPrepareRestore) {
            controller.State().requestPrepareRestore = false;
            if (controller.State().profilesManifestCorrupt) {
                controller.ShowToast("profiles.json corrupt — save restore locked");
            } else if (const auto* sel = controller.SelectedTitle()) {
                const auto& actProf = controller.ActiveProfile();
                auto prev = aura3ds::PrepareLatestRestorePreview(
                    *sel,
                    actProf.uid8,
                    actProf.isOwner,
                    "sdmc:",
                    false,
                    hw.maxSaveTreeBytes);
                if (prev.valid) {
                    controller.State().pendingRestoreConfirm = std::move(prev);
                } else if (prev.requiresExternalImportOptIn) {
                    controller.State().pendingExternalImportConfirm =
                        aura3ds::PendingExternalImportConfirm{*sel, prev.sourceDir};
                } else {
                    controller.ShowToast(prev.error.empty() ? "No backup found" : prev.error);
                }
            }
        }
        if (controller.State().requestConfirmRestore) {
            controller.State().requestConfirmRestore = false;
            if (controller.State().profilesManifestCorrupt) {
                controller.State().pendingRestoreConfirm.reset();
                controller.ShowToast("profiles.json corrupt — save restore locked");
            } else if (controller.State().pendingRestoreConfirm.has_value()) {
                aura3ds::RestorePreview prev = *controller.State().pendingRestoreConfirm;
                controller.State().pendingRestoreConfirm.reset();
                const aura3ds::TitleEntry* targetEntry = nullptr;
                for (const auto& t : controller.State().library) {
                    if (t.titleId == prev.targetTitleId &&
                        t.mediaType == prev.targetMediaType &&
                        t.platform == prev.targetPlatform &&
                        t.ndsPath == prev.targetNdsPath) {
                        targetEntry = &t;
                        break;
                    }
                }
                if (!targetEntry) {
                    controller.ShowToast("Restore aborted: target title missing from library");
                } else if (controller.State().swapRecoveryBlocked) {
                    std::string retryNote;
                    if (!aura3ds::RecoverInterrupted3dsSaveSwap("sdmc:", retryNote)) {
                        controller.State().swapRecoveryError = retryNote.empty()
                            ? "3DS save recovery blocked — resolve before restoring"
                            : retryNote;
                        controller.ShowToast(controller.State().swapRecoveryError, 240);
                    } else {
                        controller.State().swapRecoveryBlocked = false;
                        controller.State().swapRecoveryError.clear();
                    }
                }
                if (targetEntry && !controller.State().swapRecoveryBlocked) {
                    if (!controller.State().quarantinedSaves.empty()) {
                        controller.ShowToast("Resolve quarantined saves before restoring");
                    } else {
                        std::string safetyDir, err;
                        if (aura3ds::RestoreTitleSaveWithSafetyBackup(*targetEntry, prev, safetyDir, err, hw.maxSaveTreeBytes)) {
                            controller.State().requestRefreshCtrSaveInfo = true;
                            if (targetEntry->platform == aura3ds::PlatformKind::NdsSd && safetyDir.empty()) {
                                controller.ShowToast("Restored! (No prior save existed)");
                            } else {
                                controller.ShowToast("Restored! Safety backup saved");
                            }
                        } else {
                            controller.ShowToast(err.empty() ? "Restore failed" : err);
                        }
                    }
                }
            }
        }
        if (controller.State().requestInspectOrphans) {
            controller.State().requestInspectOrphans = false;
            controller.State().lastOrphanReport = aura3ds::InspectOrphanTickets();
            const auto& rpt = controller.State().lastOrphanReport;
            if (rpt.amError) {
                controller.ShowToast("AM unavailable for orphan audit");
            } else {
                controller.ShowToast(
                    "Tickets: " + std::to_string(rpt.totalTickets) +
                    " · Orphans: " + std::to_string(rpt.orphanUserTickets));
            }
        }
        if (controller.State().requestUninstallSelected) {
            controller.State().requestUninstallSelected = false;
            if (controller.State().pendingUninstallConfirm.has_value()) {
                const auto target = *controller.State().pendingUninstallConfirm;
                controller.State().pendingUninstallConfirm.reset();
                const aura3ds::TitleEntry* liveMatch = nullptr;
                for (const auto& t : controller.State().library) {
                    if (t.titleId == target.titleId &&
                        t.mediaType == target.mediaType &&
                        t.platform == target.platform &&
                        t.ndsPath == target.ndsPath) {
                        liveMatch = &t;
                        break;
                    }
                }
                if (!liveMatch) {
                    controller.ShowToast("Uninstall aborted: target title missing from library");
                } else {
                    std::string err;
                    if (aura3ds::DeleteUserTitle(liveMatch->titleId, liveMatch->mediaType, err)) {
                        ReloadLibraryAndIndex(controller);
                        controller.OpenView(aura3ds::AppView::HomeGrid);
                        controller.ShowToast("Title uninstalled");
                    } else {
                        controller.ShowToast(err.empty() ? "Uninstall failed" : err);
                    }
                }
            }
        }

        // Launch check (only outside active worker CIA install, and gated on healthy profile manifest)
        if (controller.State().pendingLaunch.has_value()) {
            const bool sharedConsented = controller.State().sharedLaunchConsented;
            controller.State().sharedLaunchConsented = false;
            const bool freshConsented = controller.State().freshSaveConsented;
            controller.State().freshSaveConsented = false;
            if (controller.State().libraryScanFailed || controller.State().libraryIsDemo) {
                controller.State().pendingLaunch.reset();
                controller.ShowToast("Check SD and rescan before launching.");
            } else if (controller.State().profilesManifestCorrupt) {
                controller.State().pendingLaunch.reset();
                controller.ShowToast("profiles.json corrupt — launch locked");
            } else if (installWorker.IsRunning()) {
                controller.State().pendingLaunch.reset();
                controller.ShowToast("Wait for background CIA install to finish");
            } else {
                aura3ds::TitleEntry target = *controller.State().pendingLaunch;
                controller.State().pendingLaunch.reset();
                const bool isCtrSdTitle =
                    (target.platform == aura3ds::PlatformKind::Ctr3ds ||
                     target.platform == aura3ds::PlatformKind::VirtualConsole) &&
                    target.mediaType == 1 && target.titleId != 0;
                bool blockedLaunchByRecovery = false;
                if (isCtrSdTitle && controller.State().swapRecoveryBlocked) {
                    std::string retryNote;
                    if (!aura3ds::RecoverInterrupted3dsSaveSwap("sdmc:", retryNote)) {
                        controller.State().swapRecoveryBlocked = true;
                        controller.State().swapRecoveryError = retryNote.empty()
                            ? "3DS save swap recovery blocked — evidence preserved"
                            : retryNote;
                        controller.ShowToast(controller.State().swapRecoveryError, 240);
                        blockedLaunchByRecovery = true;
                    } else {
                        controller.State().swapRecoveryBlocked = false;
                        controller.State().swapRecoveryError.clear();
                    }
                }
                if (!blockedLaunchByRecovery) {
                    aura::SwapResult swapRes;
                    bool blockedByQuarantine = false;
                    bool needsSharedConsent = false;
                    bool needsFreshConsent = false;
                    std::string sharedOwnerDisplay;
                    std::string sharedReason;
                    std::string swapErr;
                    if (!aura3ds::PrepareCtr3dsSaveBeforeLaunch(
                            "sdmc:",
                            target,
                            controller.State().profilesManifest,
                            sharedConsented,
                            freshConsented,
                            swapRes,
                            blockedByQuarantine,
                            needsSharedConsent,
                            needsFreshConsent,
                            sharedOwnerDisplay,
                            sharedReason,
                            swapErr,
                            hw.maxSaveTreeBytes)) {
                        if (needsSharedConsent) {
                            controller.State().pendingSharedLaunchConsent =
                                aura3ds::PendingSharedLaunchConsent{target, sharedOwnerDisplay, sharedReason};
                        } else if (needsFreshConsent) {
                            controller.State().pendingFreshSaveConfirm =
                                aura3ds::PendingFreshSaveConfirm{target, controller.ActiveProfile().displayName, false};
                        } else {
                            if (swapRes.outcome == aura::SwapOutcome::BlockedByRecovery) {
                                controller.State().swapRecoveryBlocked = true;
                                controller.State().swapRecoveryError = swapErr.empty()
                                    ? "3DS save swap recovery blocked — evidence preserved"
                                    : swapErr;
                            }
                            if (blockedByQuarantine) {
                                controller.State().quarantinedSaves = aura3ds::ScanQuarantinedSaves("sdmc:");
                                controller.State().quarantineProfileCursor = 0;
                                controller.OpenView(aura3ds::AppView::QuarantinePicker);
                                controller.ShowToast("Quarantined save — choose owner before launch");
                            } else {
                                controller.ShowToast(swapErr.empty() ? "3DS save swap failed" : swapErr);
                            }
                        }
                    } else {
                        if (isCtrSdTitle) {
                            controller.State().swapRecoveryBlocked = false;
                            controller.State().swapRecoveryError.clear();
                        }
                        std::string err;
                        if (aura3ds::PrepareLaunchTitle(target, controller.ActiveProfile(), err)) {
                            controller.RecordPreparedLaunch(target);
                            if (isCtrSdTitle) activityTitle = target.titleId;
                            controller.State().shouldExit = true;
                        } else {
                            aura::ClearAuraCtrLaunchSession("sdmc:");
                            controller.ShowToast(err.empty() ? "Unable to launch title" : err);
                        }
                    }
                }
            }
        }

        controller.UpdateFrame(dt);
        renderer.RenderFrame(controller, controller.State().qrCameraActive ? qrScanner.FrameRgb565() : nullptr);
    }

    aptUnhook(&linkHook);
    closeLink();
    installWorker.JoinAndCleanup();
    qrScanner.Stop();
    aura3ds::SaveAuraSettings(controller.State().settings);
    const bool allowProfileWrites =
        !controller.State().profilesManifestCorrupt &&
        !controller.State().libraryIsDemo &&
        !controller.State().libraryScanFailed;
    if (!controller.State().profilesManifestCorrupt) {
        aura3ds::SaveProfilesManifest("sdmc:", controller.State().profilesManifest);
    }
    if (allowProfileWrites && controller.State().favoritesOverlayLoaded) {
        aura3ds::SaveProfileFavorites(
            "sdmc:",
            controller.ActiveProfile().uid8,
            controller.ActiveProfile().isOwner,
            controller.State().library);
    }
    if (allowProfileWrites && controller.State().playtimeOverlayLoaded) {
        const auto& uid = controller.ActiveProfile().uid8;
        if (aura3ds::SaveProfilePlaytime("sdmc:", uid, controller.State().library) && activityTitle) {
            for (const auto& game : controller.State().library) {
                if (game.titleId == activityTitle && game.mediaType == 1) {
                    aura3ds::duration::arm("sdmc:", uid, game);
                    break;
                }
            }
        }
    }
    if (allowProfileWrites && controller.State().backlogOverlayLoaded) {
        aura3ds::SaveBacklogRibbons(controller.State().library);
    }
    aura3ds::SaveCustomShelves(controller.State().shelves);
    controller.SaveNotesToSd();
    audio.Shutdown();
    renderer.Shutdown();

    if (socOk) socExit();
    free(socBuffer);
    if (irrstOk) irrstExit();
    if (cfguOk) cfguExit();
    if (acOk) acExit();
    if (ptmuOk) ptmuExit();
    if (amOk) amExit();
    if (romfsOk) romfsExit();
    gfxExit();

    aura3ds::ExecuteArmedLaunch();
    return 0;
}
