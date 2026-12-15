#include "aura3ds/cia_installer.hpp"
#include "aura3ds/launcher.hpp"
#include "aura3ds/net_receiver.hpp"
#include "aura3ds/qr_scanner.hpp"
#include "aura3ds/renderer.hpp"
#include "aura3ds/state.hpp"
#include "aura3ds/title_scanner.hpp"

#include <3ds.h>
#include <algorithm>
#include <cmath>
#include <ctime>
#include <malloc.h>

namespace {

constexpr u32 kSocAlign = 0x1000;
constexpr u32 kSocSize = 0x100000;

void RefreshHardwareTelemetry(aura3ds::AuraAppState& st) {
    st.slider3d = osGet3DSliderState();

    u8 bat = 5;
    if (R_SUCCEEDED(PTMU_GetBatteryLevel(&bat))) {
        st.batteryLevel = static_cast<uint8_t>((bat >= 4) ? 4 : bat);
    }

    u32 wifi = 0;
    if (R_SUCCEEDED(ACU_GetWifiStatus(&wifi))) {
        st.wifiConnected = (wifi != 0);
    }

    time_t now = std::time(nullptr);
    struct tm* tmNow = std::localtime(&now);
    if (tmNow) {
        st.clockHour = tmNow->tm_hour;
        st.clockMin = tmNow->tm_min;
    }
}

}  // namespace

int main(int, char**) {
    gfxInitDefault();
    gfxSet3D(true);
    amInit();
    ptmuInit();
    acInit();
    cfguInit();

    u32* socBuffer = static_cast<u32*>(memalign(kSocAlign, kSocSize));
    bool socOk = (socBuffer != nullptr) && R_SUCCEEDED(socInit(socBuffer, kSocSize));

    aura3ds::AuraController controller;
    aura3ds::LoadAuraSettings(controller.State().settings);
    if (auto th = aura::FindCanonicalTheme(controller.State().settings.themeId)) {
        controller.State().theme = *th;
    }
    controller.LoadNotesFromSd();

    aura3ds::StorageSummary scannedStorage;
    auto titles = aura3ds::ScanInstalledTitles(scannedStorage);
    if (titles.empty()) {
        // Fallback showcase library when running in a clean emulator NAND with zero installed titles.
        controller.InitDefaultDemoLibrary();
    } else {
        controller.SetLibrary(std::move(titles));
        controller.State().storage = scannedStorage;
        controller.SetCiaFiles(aura3ds::ScanCiaFolder());
    }

    aura3ds::AuraLensPushServer pushServer;
    if (socOk && pushServer.Start(5000)) {
        controller.State().localIp = pushServer.LocalIpAddress();
    }
    aura3ds::QrCameraScanner qrScanner;

    aura3ds::AuraRenderer renderer;
    if (!renderer.Init()) {
        if (socOk) socExit();
        free(socBuffer);
        cfguExit(); acExit(); ptmuExit(); amExit(); gfxExit();
        return 1;
    }

    bool touching = false;
    bool drawingNoteStroke = false;
    u16 touchStartX = 0, touchStartY = 0, prevTouchY = 0;
    float lastDragVy = 0.0f;
    u64 prevTick = svcGetSystemTick();

    while (aptMainLoop() && !controller.State().shouldExit) {
        u64 nowTick = svcGetSystemTick();
        float dt = static_cast<float>(static_cast<double>(nowTick - prevTick) / SYSCLOCK_ARM11);
        prevTick = nowTick;
        if (dt <= 0.0f || dt > 0.1f) dt = 1.0f / 60.0f;

        hidScanInput();
        u32 kDown = hidKeysDown();
        u32 kHeld = hidKeysHeld();

        circlePosition cpad{};
        hidCircleRead(&cpad);
        controller.State().tiltX = static_cast<float>(cpad.dx) / 156.0f;
        controller.State().tiltY = static_cast<float>(cpad.dy) / 156.0f;

        RefreshHardwareTelemetry(controller.State());

        if (kDown & KEY_START) {
            if (controller.State().view == aura3ds::AppView::DisplayStudio) controller.GoBack();
            else controller.OpenView(aura3ds::AppView::DisplayStudio);
        }
        if (kDown & KEY_SELECT) controller.CycleMainLayout();
        if (kDown & KEY_RIGHT)  controller.MoveSelection(1);
        if (kDown & KEY_LEFT)   controller.MoveSelection(-1);
        if (kDown & KEY_DOWN)   controller.MoveSelection(4);
        if (kDown & KEY_UP)     controller.MoveSelection(-4);
        if (kDown & KEY_X) {
            controller.ToggleFavorite();
            aura3ds::SaveFavorites(controller.State().library);
        }
        if (kDown & KEY_Y) {
            if (controller.State().view == aura3ds::AppView::GameDrawer) controller.GoBack();
            else controller.OpenView(aura3ds::AppView::GameDrawer);
        }
        if (kDown & KEY_L) {
            if (controller.State().view == aura3ds::AppView::GameNotes) {
                controller.SetNotePage((controller.State().activeNotePage + 7) % 8);
            } else if (controller.State().view == aura3ds::AppView::DisplayStudio) {
                controller.StepStudioThemePage(-1);
            } else {
                controller.CycleFilter();
            }
        }
        if (kDown & KEY_R) {
            if (controller.State().view == aura3ds::AppView::GameNotes) {
                controller.SetNotePage((controller.State().activeNotePage + 1) % 8);
            } else if (controller.State().view == aura3ds::AppView::DisplayStudio) {
                controller.StepStudioThemePage(1);
            } else {
                controller.CycleTheme();
            }
        }
        if (kDown & KEY_B) {
            if (controller.State().view == aura3ds::AppView::HomeGrid && (kHeld & KEY_L) && (kHeld & KEY_R)) {
                controller.State().shouldExit = true;
            } else {
                controller.GoBack();
            }
        }
        if (kDown & KEY_A) {
            if (controller.State().view == aura3ds::AppView::GiftUnwrap) {
                controller.TriggerGiftUnwrap();
            } else {
                controller.RequestLaunchSelected();
            }
        }

        // Touch drag / tap / Game Notes stylus drawing handling
        touchPosition touch{};
        if (kHeld & KEY_TOUCH) {
            hidTouchRead(&touch);
            if (!touching) {
                touching = true;
                touchStartX = touch.px;
                touchStartY = touch.py;
                prevTouchY = touch.py;
                lastDragVy = 0.0f;
                if (controller.State().view == aura3ds::AppView::GameNotes &&
                    touch.px >= 10 && touch.px <= 310 && touch.py >= 32 && touch.py <= 204) {
                    drawingNoteStroke = true;
                    controller.BeginNoteStroke(touch.px, touch.py);
                } else {
                    drawingNoteStroke = false;
                    controller.State().scroller.BeginDrag();
                }
            } else if (drawingNoteStroke) {
                int16_t cx = static_cast<int16_t>(std::clamp(static_cast<int>(touch.px), 10, 310));
                int16_t cy = static_cast<int16_t>(std::clamp(static_cast<int>(touch.py), 32, 204));
                controller.AppendNotePoint(cx, cy);
            } else {
                float dy = static_cast<float>(prevTouchY - touch.py);
                if (std::fabs(dy) > 0.5f) {
                    controller.State().scroller.DragDelta(dy);
                    lastDragVy = dy;
                }
                prevTouchY = touch.py;
            }
        } else if (touching) {
            touching = false;
            if (drawingNoteStroke) {
                drawingNoteStroke = false;
                controller.SaveNotesToSd();
            } else {
                int moveDist = std::abs(static_cast<int>(touchStartY) - static_cast<int>(prevTouchY));
                if (moveDist < 8) {
                    controller.State().scroller.EndDrag(0.0f);
                    renderer.HandleBottomTap(controller, touchStartX, touchStartY);
                } else {
                    controller.State().scroller.EndDrag(lastDragVy * 0.9f);
                }
            }
        }

        // QR Camera scanner lifecycle + polling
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
                auto urls = aura3ds::ParseQrInstallUrls(qrRaw);
                if (!urls.empty()) {
                    controller.State().pendingDownloadUrl = urls.front();
                } else {
                    controller.ShowToast("QR has no http(s) URL");
                }
            }
        }

        // Poll wireless framed Aura Push v1 packets from Aura Lens on Mac
        aura3ds::ReceivedPush rxPush;
        if (pushServer.PollIncomingPush(rxPush, controller.State().installProgress)) {
            if (rxPush.kind == aura3ds::PushKind::Cia) {
                controller.State().pendingCiaInstallPath = rxPush.savedPath;
                controller.State().deleteCiaAfterInstall = rxPush.autoInstallDelete;
            } else {
                aura3ds::StorageSummary s2;
                auto rescanned = aura3ds::ScanInstalledTitles(s2);
                if (!rescanned.empty()) {
                    controller.SetLibrary(std::move(rescanned));
                    controller.State().storage = s2;
                }
                controller.ShowToast("Received " + rxPush.filename + " from Aura Lens");
                controller.State().installProgress.active = false;
                controller.State().installProgress.done = true;
            }
        }

        // Remote QR URL download -> local .cia install
        if (!controller.State().pendingDownloadUrl.empty()) {
            std::string url = std::move(controller.State().pendingDownloadUrl);
            controller.State().pendingDownloadUrl.clear();
            std::string err;
            const std::string dlPath = "sdmc:/cias/qr_download.cia";
            bool ok = aura3ds::DownloadUrlToCia(
                url,
                dlPath,
                [&](const aura3ds::InstallProgress& p) {
                    controller.State().installProgress = p;
                    renderer.RenderFrame(controller);
                },
                err);
            if (ok) {
                controller.State().pendingCiaInstallPath = dlPath;
                controller.State().deleteCiaAfterInstall = true;
            } else {
                controller.State().installProgress.failed = true;
                controller.State().installProgress.active = false;
                controller.ShowToast(err.empty() ? "QR download failed" : err);
            }
        }

        // Execute requested .cia installation
        if (!controller.State().pendingCiaInstallPath.empty()) {
            std::string ciaPath = std::move(controller.State().pendingCiaInstallPath);
            controller.State().pendingCiaInstallPath.clear();
            std::string err;
            bool ok = aura3ds::InstallCiaFile(
                ciaPath,
                controller.State().deleteCiaAfterInstall,
                [&](const aura3ds::InstallProgress& p) {
                    controller.State().installProgress = p;
                    renderer.RenderFrame(controller);
                },
                err);
            if (ok) {
                aura3ds::StorageSummary s2;
                auto rescanned = aura3ds::ScanInstalledTitles(s2);
                if (!rescanned.empty()) {
                    controller.SetLibrary(std::move(rescanned));
                    controller.State().storage = s2;
                }
                controller.SetCiaFiles(aura3ds::ScanCiaFolder());
                controller.ShowToast("Installed! Ready to unwrap");
            } else {
                controller.State().installProgress.failed = true;
                controller.State().installProgress.active = false;
                controller.ShowToast(err.empty() ? "Install failed" : err);
            }
        }

        // Library & Drawer actions: Backup Save / Clean Unused Tickets / Uninstall
        if (controller.State().requestBackupSave) {
            controller.State().requestBackupSave = false;
            if (const auto* sel = controller.SelectedTitle()) {
                std::string outPath;
                if (aura3ds::BackupSaveMetadata(*sel, outPath)) {
                    controller.ShowToast("Saved backup metadata");
                } else {
                    controller.ShowToast("Save backup failed");
                }
            }
        }
        if (controller.State().requestCleanTickets) {
            controller.State().requestCleanTickets = false;
            std::string err;
            uint32_t cleaned = aura3ds::CleanUnusedTickets(err);
            aura3ds::StorageSummary s2;
            auto rescanned = aura3ds::ScanInstalledTitles(s2);
            if (!rescanned.empty()) {
                controller.SetLibrary(std::move(rescanned));
                controller.State().storage = s2;
            }
            controller.ShowToast("Cleaned " + std::to_string(cleaned) + " unused tickets");
        }
        if (controller.State().requestUninstallSelected) {
            controller.State().requestUninstallSelected = false;
            if (const auto* sel = controller.SelectedTitle()) {
                std::string err;
                if (aura3ds::DeleteUserTitle(sel->titleId, sel->mediaType, err)) {
                    aura3ds::StorageSummary s2;
                    auto rescanned = aura3ds::ScanInstalledTitles(s2);
                    controller.SetLibrary(std::move(rescanned));
                    controller.State().storage = s2;
                    controller.OpenView(aura3ds::AppView::HomeGrid);
                    controller.ShowToast("Title uninstalled");
                } else {
                    controller.ShowToast(err.empty() ? "Uninstall failed" : err);
                }
            }
        }

        // Launch check
        if (controller.State().pendingLaunch.has_value()) {
            aura3ds::TitleEntry target = *controller.State().pendingLaunch;
            controller.State().pendingLaunch.reset();
            std::string err;
            if (aura3ds::PrepareLaunchTitle(target, err)) {
                controller.State().shouldExit = true;
            } else {
                controller.ShowToast(err.empty() ? "Unable to launch title" : err);
            }
        }

        controller.UpdateFrame(dt);
        renderer.RenderFrame(controller, controller.State().qrCameraActive ? qrScanner.FrameRgb565() : nullptr);
    }

    qrScanner.Stop();
    aura3ds::SaveAuraSettings(controller.State().settings);
    aura3ds::SaveFavorites(controller.State().library);
    controller.SaveNotesToSd();
    pushServer.Stop();
    renderer.Shutdown();

    if (socOk) socExit();
    free(socBuffer);
    cfguExit();
    acExit();
    ptmuExit();
    amExit();
    gfxExit();

    aura3ds::ExecuteArmedLaunch();
    return 0;
}
