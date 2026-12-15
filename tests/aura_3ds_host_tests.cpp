#include "aura3ds/push_protocol.hpp"
#include "aura3ds/qr_scanner.hpp"
#include "aura3ds/state.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int gPassed = 0;
int gFailed = 0;

void Check(bool cond, const char* expr, const char* testName, int line) {
    if (!cond) {
        std::fprintf(stderr, "[FAIL] %s (line %d): %s\n", testName, line, expr);
        ++gFailed;
    }
}

#define CHECK(expr) Check((expr), #expr, __func__, __LINE__)

void TestOver300TitlesBypassAndFilters() {
    using namespace aura3ds;
    AuraController ctrl;
    std::vector<TitleEntry> bigLib;
    for (int i = 0; i < 350; ++i) {
        TitleEntry t;
        t.titleId = 0x0004000000100000ULL + static_cast<uint64_t>(i);
        t.name = "Title #" + std::to_string(i);
        t.platform = (i % 5 == 0) ? PlatformKind::NdsSd : PlatformKind::Ctr3ds;
        t.favorite = (i % 10 == 0);
        bigLib.push_back(std::move(t));
    }
    ctrl.SetLibrary(std::move(bigLib));
    CHECK(ctrl.State().library.size() == 350);
    CHECK(ctrl.State().filteredIndices.size() == 350);
    CHECK(ctrl.State().storage.installedCount == 350);

    ctrl.SetFilter(FilterMode::OnlyDs);
    CHECK(ctrl.State().filteredIndices.size() == 70);

    ctrl.SetFilter(FilterMode::Favorites);
    CHECK(ctrl.State().filteredIndices.size() == 35);

    ctrl.SetFilter(FilterMode::All);
    CHECK(ctrl.State().filteredIndices.size() == 350);
    ++gPassed;
}

void TestLayoutsDrawerTogglesAndNdsBootstrap() {
    using namespace aura3ds;
    AuraController ctrl;
    ctrl.InitDefaultDemoLibrary();
    CHECK(ctrl.State().view == AppView::HomeGrid);

    ctrl.CycleMainLayout();
    CHECK(ctrl.State().view == AppView::CoverFlow);
    ctrl.CycleMainLayout();
    CHECK(ctrl.State().view == AppView::BannerList);
    ctrl.CycleMainLayout();
    CHECK(ctrl.State().view == AppView::HomeGrid);

    // Select an NDS title and test Slot + Widescreen INI generation.
    ctrl.SetFilter(FilterMode::OnlyDs);
    const TitleEntry* ds = ctrl.SelectedTitle();
    CHECK(ds != nullptr);
    CHECK(ds->platform == PlatformKind::NdsSd);

    ctrl.OpenView(AppView::GameDrawer);
    CHECK(ctrl.State().view == AppView::GameDrawer);
    uint8_t nextSlot = ctrl.CycleSaveSlot();
    CHECK(nextSlot == 2);
    bool wide = ctrl.TogglePatchOrWide();
    std::string ini = AuraController::BuildNdsBootstrapIni(*ctrl.SelectedTitle(), wide);
    CHECK(ini.find("NDS_PATH = ") != std::string::npos);
    CHECK(ini.find("SAVE_PATH = /_aura/saves/") != std::string::npos);
    CHECK(ini.find(".slot2.sav") != std::string::npos);

    ctrl.ToggleDrawerDetails();
    CHECK(ctrl.State().drawerDetailsOpen);
    ctrl.GoBack();
    CHECK(!ctrl.State().drawerDetailsOpen);
    ctrl.GoBack();
    CHECK(ctrl.State().view == AppView::HomeGrid);
    ++gPassed;
}

void TestGiftUnwrapThemesAnd3DDepth() {
    using namespace aura3ds;
    AuraController ctrl;
    ctrl.InitDefaultDemoLibrary();

    // Launch a gift-wrapped title redirects into GiftUnwrap automatically.
    size_t giftIdx = 0;
    for (size_t i = 0; i < ctrl.State().filteredIndices.size(); ++i) {
        if (ctrl.State().library[ctrl.State().filteredIndices[i]].giftWrapped) {
            giftIdx = i;
            break;
        }
    }
    ctrl.SelectFilteredIndex(giftIdx);
    bool immediate = ctrl.RequestLaunchSelected();
    CHECK(!immediate);
    CHECK(ctrl.State().view == AppView::GiftUnwrap);
    CHECK(ctrl.State().giftSeq.Beat() == aura::GiftBeat::Charging);

    for (int f = 0; f < 100; ++f) {
        ctrl.UpdateFrame(1.0f / 60.0f);
    }
    CHECK(ctrl.State().giftSeq.Beat() == aura::GiftBeat::Done);

    // Verify all 10 curated themes + light/dark contrast
    for (size_t t = 0; t < aura::CanonicalThemes().size(); ++t) {
        ctrl.SelectThemeByIndex(t);
        double ratio = aura::ContrastRatio(ctrl.EffectiveAccentInk(), ctrl.State().theme.BackgroundBottom());
        CHECK(ratio >= 4.2);
    }

    ctrl.StepDepth3D(-80);
    CHECK(ctrl.State().settings.depth3dPercent == 0);
    ctrl.StepDepth3D(60);
    CHECK(ctrl.State().settings.depth3dPercent == 60);
    ++gPassed;
}

void TestInstallerQueueSelection() {
    using namespace aura3ds;
    AuraController ctrl;
    ctrl.InitDefaultDemoLibrary();
    ctrl.OpenView(AppView::AuraInstaller);
    CHECK(ctrl.State().ciaFiles.size() == 3);

    ctrl.State().selectedCiaIdx = 1;
    ctrl.RequestInstallSelectedCia(true);
    CHECK(ctrl.State().deleteCiaAfterInstall);
    CHECK(ctrl.State().pendingCiaInstallPath == "sdmc:/cias/Kirby_Planet_Robobot.cia");
    ++gPassed;
}

void TestPushProtocolAndQrUrlParsing() {
    using namespace aura3ds;

    // 1. Header encode/decode round-trip + CRC-32 validation
    const char* sample = "AURA_3DS_PAYLOAD";
    uint32_t crc = Crc32Compute(reinterpret_cast<const uint8_t*>(sample), std::strlen(sample));
    PushHeader h{PushKind::Cia, kPushFlagAutoInstallDelete, 9, 1048576ULL, crc};
    uint8_t wire[kPushHeaderSize]{};
    CHECK(EncodePushHeader(h, wire));
    CHECK(wire[0] == 'A' && wire[1] == 'U' && wire[2] == 'R' && wire[3] == 'A');

    PushHeader decoded{};
    CHECK(DecodePushHeader(wire, decoded));
    CHECK(decoded.kind == PushKind::Cia);
    CHECK(decoded.flags == kPushFlagAutoInstallDelete);
    CHECK(decoded.nameLen == 9);
    CHECK(decoded.payloadSize == 1048576ULL);
    CHECK(decoded.crc32 == crc);

    wire[0] = 'X';
    CHECK(!DecodePushHeader(wire, decoded));

    // 2. Sanitize & destination routing
    std::string safe;
    CHECK(SanitizePushFilename("Metroid.cia", safe) && safe == "Metroid.cia");
    CHECK(!SanitizePushFilename("../evil.cia", safe));
    CHECK(!SanitizePushFilename(".hidden", safe));
    CHECK(ResolvePushDestination(PushKind::Cia, "Game.cia") == "sdmc:/cias/Game.cia");
    CHECK(ResolvePushDestination(PushKind::NdsRom, "Chrono.nds") == "sdmc:/roms/nds/Chrono.nds");
    CHECK(ResolvePushDestination(PushKind::ThemeJson, "cyber-berry.json") == "sdmc:/_aura/themes/cyber-berry/theme.json");
    CHECK(ResolvePushDestination(PushKind::CoverBmp, "AENE.bmp") == "sdmc:/_aura/covers/nds/AENE.bmp");

    // 3. QR URL list parsing
    auto urls = ParseQrInstallUrls("https://example.org/app.cia\nnot-a-url\n  http://192.168.1.10/test.cia  \nftp://nope\n");
    CHECK(urls.size() == 2);
    CHECK(urls[0] == "https://example.org/app.cia");
    CHECK(urls[1] == "http://192.168.1.10/test.cia");
    ++gPassed;
}

}  // namespace

int main() {
    TestOver300TitlesBypassAndFilters();
    TestLayoutsDrawerTogglesAndNdsBootstrap();
    TestGiftUnwrapThemesAnd3DDepth();
    TestInstallerQueueSelection();
    TestPushProtocolAndQrUrlParsing();

    std::printf("=== Aura 3DS Host Tests ===\nSummary: %d passed, %d failed\n", gPassed, gFailed);
    return (gFailed == 0) ? 0 : 1;
}
