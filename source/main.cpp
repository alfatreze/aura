#include "aura3ds/cia_installer.hpp"
#include "aura3ds/launcher.hpp"
#include "aura3ds/net_receiver.hpp"
#include "aura3ds/renderer.hpp"
#include "aura3ds/state.hpp"
#include "aura3ds/title_scanner.hpp"

#include <3ds.h>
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

    aura3ds::AuraRenderer renderer;
    if (!renderer.Init()) {
        if (socOk) socExit();
        free(socBuffer);
        cfguExit(); acExit(); ptmuExit(); amExit(); gfxExit();
        return 1;
    }

    bool touching = false;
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
        if (kDown & KEY_L) controller.CycleFilter();
        if (kDown & KEY_R) controller.CycleTheme();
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

        // Touch drag / tap handling
        touchPosition touch{};
        if (kHeld & KEY_TOUCH) {
            hidTouchRead(&touch);
            if (!touching) {
                touching = true;
                touchStartX = touch.px;
                touchStartY = touch.py;
                prevTouchY = touch.py;
                lastDragVy = 0.0f;
                controller.State().scroller.BeginDrag();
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
            int moveDist = std::abs(static_cast<int>(touchStartY) - static_cast<int>(prevTouchY));
            if (moveDist < 8) {
                controller.State().scroller.EndDrag(0.0f);
                renderer.HandleBottomTap(controller, touchStartX, touchStartY);
            } else {
                controller.State().scroller.EndDrag(lastDragVy * 0.9f);
            }
        }

        // Poll wireless .cia push from Aura Lens on Mac
        std::string incomingCia;
        if (pushServer.PollIncomingCia(incomingCia, controller.State().installProgress)) {
            controller.State().pendingCiaInstallPath = incomingCia;
            controller.State().deleteCiaAfterInstall = true;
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
        renderer.RenderFrame(controller);
    }

    aura3ds::SaveAuraSettings(controller.State().settings);
    aura3ds::SaveFavorites(controller.State().library);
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
