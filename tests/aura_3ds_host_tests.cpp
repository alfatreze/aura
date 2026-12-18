#include "aura3ds/bridge_runtime.hpp"
#include "aura3ds/archive_names.hpp"
#include "../ds-probe/source/probe.hpp"
#include "aura3ds/ds_launch.hpp"
#include <filesystem>
#include "aura/aura_atomic_fs.h"
#include "aura/aura_launch_state.h"
#include "aura/aura_resolve_save.h"
#include "aura/nds_bootstrap_tx.hpp"
#include "aura/pico_loader_header.h"
#include "aura/profile_state_format.hpp"
#include "aura/profiles.hpp"
#include "aura3ds/audio_engine.hpp"
#include "aura3ds/backdrop_fx_loader.hpp"
#include "aura3ds/cia_installer.hpp"
#include "aura3ds/icon_cache.hpp"
#include "aura3ds/icon_cache.hpp"
#include "aura3ds/logger.hpp"
#include "aura3ds/memories.hpp"
#include "aura3ds/net_receiver.hpp"
#include "aura3ds/profile_store.hpp"
#include "aura3ds/play_duration.hpp"
#include "aura3ds/push_protocol.hpp"
#include "aura3ds/qr_scanner.hpp"
#include "aura3ds/renderer.hpp"
#include "aura3ds/save_manager.hpp"
#include "aura3ds/save_profile_swap.hpp"
#include "aura3ds/state.hpp"
#include "aura3ds/title_scanner.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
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
    CHECK(nextSlot == 1);
    const bool wide = ctrl.SelectedTitle()->lumaPatchOrWide;
    std::string ini = AuraController::BuildNdsBootstrapIni(*ctrl.SelectedTitle(), wide);
    CHECK(ini.find("NDS_PATH = sd:") != std::string::npos);
    CHECK(ini.find("SAV_PATH = sd:") != std::string::npos);
    CHECK(ini.find("SAVE_PATH") == std::string::npos);
    // Legacy indexes can still have this bit set. Neither state should request unsupported patches.
    CHECK(ini.find("WIDESCREEN") == std::string::npos);
    CHECK(ini == AuraController::BuildNdsBootstrapIni(*ctrl.SelectedTitle(), !wide));
    CHECK(ini.find("BOOST_CPU = -1") != std::string::npos);
    CHECK(ini.find("BOOST_VRAM = 0") != std::string::npos);
    CHECK(ini.find(".sav1") != std::string::npos);

    std::string iniP2 = AuraController::BuildNdsBootstrapIni(*ctrl.SelectedTitle(), false, false, "alice002");
    CHECK(iniP2.find("SAV_PATH = sd:/_aura/p/alice002/nds/") != std::string::npos);
    CHECK(iniP2.find(".sav1") != std::string::npos);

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

void TestPushV2SecurityAndFuzzing() {
    using namespace aura3ds;

    // 1. Known FIPS 180-4 SHA-256("abc") test vector & constant-time compare
    auto abcHash = Sha256Compute("abc", 3);
    CHECK(Sha256ToHex(abcHash) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(ConstantTimeEquals(abcHash.data(), abcHash.data(), 32));
    auto flipped = abcHash;
    flipped[31] ^= 1u;
    CHECK(!ConstantTimeEquals(abcHash.data(), flipped.data(), 32));

    // 2. Push v2 header encode / decode / HMAC verification + v1 & >4 GiB rejection
    const std::string fname = "Metroid.cia";
    const std::string code = "482910";
    PushV2Header h{};
    h.kind = PushKind::Cia;
    h.nameLen = static_cast<uint16_t>(fname.size());
    h.payloadSize = kPushMaxPayloadBytes;  // exact 4 GiB - 1 allowed
    h.titleId = 0x00040000001BFB00ULL;
    h.nonce = {1, 2, 3, 4, 5, 6, 7, 8};
    h.payloadSha256 = abcHash;

    uint8_t wire[kPushV2HeaderSize]{};
    CHECK(EncodePushV2Header(h, fname, code, wire));
    CHECK(wire[0] == 'A' && wire[1] == 'U' && wire[2] == 'R' && wire[3] == 'A');
    CHECK(wire[4] == kPushProtocolVersion);

    PushV2Header decoded{};
    CHECK(DecodePushV2Header(wire, decoded));
    CHECK(decoded.titleId == 0x00040000001BFB00ULL);
    CHECK(decoded.payloadSize == kPushMaxPayloadBytes);
    CHECK(VerifyPushV2Hmac(wire, fname, code));
    CHECK(!VerifyPushV2Hmac(wire, fname, "000000"));       // wrong pairing code
    CHECK(!VerifyPushV2Hmac(wire, "Other.cia", code));    // swapped filename

    // Retire Push v1 explicitly
    wire[4] = 1;
    CHECK(!DecodePushV2Header(wire, decoded));
    wire[4] = 2;
    wire[70] ^= 0x80u;  // tamper HMAC byte
    CHECK(!VerifyPushV2Hmac(wire, fname, code));

    // Zero or 4 GiB payload rejected
    h.payloadSize = 0;
    CHECK(!EncodePushV2Header(h, fname, code, wire));
    h.payloadSize = kPushMaxPayloadBytes + 1ULL;
    CHECK(!EncodePushV2Header(h, fname, code, wire));

    // 3. Discovery formatting does not contain pairing code
    std::string reply = FormatDiscoveryReply("192.168.1.42", 5000, "New 3DS");
    CHECK(reply == "AURA2|192.168.1.42|5000|New 3DS");
    CHECK(reply.find(code) == std::string::npos);

    // 4. Adversarial filenames & .part non-overwrite contract
    std::string safe;
    CHECK(SanitizePushFilename("Metroid.cia", safe) && safe == "Metroid.cia");
    CHECK(!SanitizePushFilename("../evil.cia", safe));
    CHECK(!SanitizePushFilename("..\\evil.cia", safe));
    CHECK(!SanitizePushFilename(".hidden", safe));
    CHECK(!SanitizePushFilename("CON.cia", safe));
    CHECK(!SanitizePushFilename("lpt3.nds", safe));
    CHECK(!SanitizePushFilename("trailing.", safe));
    CHECK(!SanitizePushFilename("trailing ", safe));
    CHECK(!SanitizePushFilename(std::string(129, 'A'), safe));
    CHECK(ResolvePushDestination(PushKind::Cia, "Game.cia") == "sdmc:/cias/Game.cia");
    CHECK(ResolvePushDestination(PushKind::NdsRom, "Chrono.nds") == "sdmc:/roms/nds/Chrono.nds");
    CHECK(ResolvePushDestination(PushKind::ThemeJson, "cyber-berry.json") == "sdmc:/_aura/themes/cyber-berry/theme.json");
    CHECK(ResolvePushDestination(PushKind::CoverBmp, "AENE.bmp") == "sdmc:/_aura/covers/nds/AENE.bmp");

    std::string partPath = "/tmp/aura_test_part_" + std::to_string(static_cast<unsigned>(getpid())) + ".part";
    std::string destPath = "/tmp/aura_test_dest_" + std::to_string(static_cast<unsigned>(getpid())) + ".cia";
    std::remove(partPath.c_str());
    std::remove(destPath.c_str());
    FILE* f1 = std::fopen(destPath.c_str(), "wb");
    if (f1) { std::fwrite("EXIST", 1, 5, f1); std::fclose(f1); }
    FILE* f2 = std::fopen(partPath.c_str(), "wb");
    if (f2) { std::fwrite("NEW", 1, 3, f2); std::fclose(f2); }
    std::string commitErr;
    CHECK(!SafeCommitPartFile(partPath, destPath, commitErr));  // MUST refuse overwrite!
    std::remove(partPath.c_str());
    std::remove(destPath.c_str());

    // 5. Deterministic 256-case header & filename fuzzer (zero crashes, no malformed accepts)
    uint32_t rng = 0x13572468u;
    auto nextU32 = [&]() -> uint32_t {
        rng = rng * 1664525u + 1013904223u;
        return rng;
    };
    for (int i = 0; i < 256; ++i) {
        uint8_t fuzzHdr[kPushV2HeaderSize]{};
        for (size_t j = 0; j < kPushV2HeaderSize; ++j) fuzzHdr[j] = static_cast<uint8_t>(nextU32() & 0xFFu);
        if ((i % 4) == 0) {
            fuzzHdr[0] = 'A'; fuzzHdr[1] = 'U'; fuzzHdr[2] = 'R'; fuzzHdr[3] = 'A';
            fuzzHdr[4] = static_cast<uint8_t>(i % 5);
        }
        PushV2Header dummy{};
        if (DecodePushV2Header(fuzzHdr, dummy)) {
            CHECK(dummy.version == kPushProtocolVersion);
            CHECK(dummy.nameLen >= 1 && dummy.nameLen <= 128);
            CHECK(dummy.payloadSize >= 1 && dummy.payloadSize <= kPushMaxPayloadBytes);
        }

        std::string fuzzName(static_cast<size_t>((nextU32() % 140) + 1), 'x');
        for (size_t k = 0; k < fuzzName.size(); ++k) fuzzName[k] = static_cast<char>(nextU32() & 0xFFu);
        std::string outFuzz;
        if (SanitizePushFilename(fuzzName, outFuzz)) {
            CHECK(!outFuzz.empty() && outFuzz.size() <= 128);
            CHECK(outFuzz.find("..") == std::string::npos);
            CHECK(outFuzz.front() != '.');
        }
    }
    ++gPassed;
}

void TestQrPinningHardening() {
    using namespace aura3ds;
    const std::string hash = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    QrInstallRequest req{};
    std::string reason;

    // 1. Insecure HTTP and unpinned HTTPS must be blocked cleanly
    CHECK(!ParseQrInstallRequest("http://example.org/app.cia#sha256=" + hash, req, reason));
    CHECK(!ParseQrInstallRequest("https://example.org/app.cia", req, reason));
    CHECK(!ParseQrInstallRequest("https://example.org/app.cia#sha256=tooshort", req, reason));
    CHECK(!ParseQrInstallRequest("ftp://example.org/app.cia#sha256=" + hash, req, reason));

    // 2. Fragment pin strips fragment before curl
    CHECK(ParseQrInstallRequest("https://cdn.example.org/releases/Aura.cia#sha256=" + hash, req, reason));
    CHECK(req.url == "https://cdn.example.org/releases/Aura.cia");
    CHECK(req.expectedSha256Hex == hash);
    CHECK(req.displayHost == "cdn.example.org");
    CHECK(req.filename == "Aura.cia");

    // 3. Query / multiline / JSON forms supported
    CHECK(ParseQrInstallRequest("https://cdn.example.org/test.cia\nsha256:" + hash, req, reason));
    CHECK(ParseQrInstallRequest("{\"url\":\"https://cdn.example.org/a.cia\",\"sha256\":\"" + hash + "\"}", req, reason));
    ++gPassed;
}

void TestAmErrorPathsAndPowerGate() {
    using namespace aura3ds;
    const uint64_t tidGameA = 0x0004000000086300ULL;
    const uint64_t tidGameB = 0x0004000000030800ULL;
    const uint64_t tidUpdate = 0x0004000E00030800ULL; // Update ticket must not be flagged
    std::vector<uint64_t> tickets = {tidGameA, tidGameB, tidUpdate};
    std::vector<uint64_t> sd = {tidGameA};
    std::vector<uint64_t> nand = {};

    // Normal report: tidGameB absent from SD+NAND => 1 orphan; AM unchanged (read-only)
    auto okRep = ComputeOrphanTickets(tickets, sd, true, nand, true);
    CHECK(!okRep.amError);
    CHECK(okRep.totalTickets == 3);
    CHECK(okRep.orphanUserTickets == 1);
    CHECK(okRep.orphanTitleIds.size() == 1 && okRep.orphanTitleIds[0] == tidGameB);

    // Exact regression test for the old CleanUnusedTickets AM failure bug:
    // If AM SD or NAND query fails, MUST report amError=true and ZERO orphans!
    auto sdFail = ComputeOrphanTickets(tickets, {}, false, nand, true);
    CHECK(sdFail.amError);
    CHECK(sdFail.orphanUserTickets == 0);
    CHECK(sdFail.orphanTitleIds.empty());

    auto nandFail = ComputeOrphanTickets(tickets, sd, true, {}, false);
    CHECK(nandFail.amError);
    CHECK(nandFail.orphanUserTickets == 0);

    // Battery / charger preflight gate
    std::string why;
    CHECK(!CheckInstallPowerGate(0, false, why));
    CHECK(!CheckInstallPowerGate(1, false, why));
    CHECK(CheckInstallPowerGate(1, true, why));   // charging overrides low bar
    CHECK(CheckInstallPowerGate(2, false, why));
    ++gPassed;
}

void TestHardwareScalingAndBinaryIndex() {
    using namespace aura3ds;
    auto oldHw = HardwareProfile::ForHardware(false);
    auto newHw = HardwareProfile::ForHardware(true);
    CHECK(!oldHw.isNew3ds && oldHw.iconCacheBudget == 40 && oldHw.maxPetals < newHw.maxPetals);
    CHECK(newHw.isNew3ds && newHw.iconCacheBudget == 128 && newHw.socRecvBufBytes > oldHw.socRecvBufBytes);

    AuraController ctrl;
    ctrl.InitDefaultDemoLibrary();
    ctrl.State().library[0].smdhIcon48.assign(48 * 48 * 2, 0x17);
    ctrl.State().library[0].homebrewPath = "/3ds/Checkpoint/Checkpoint.3dsx";
    ctrl.State().library[4].ndsBannerRaw.assign(0x240, 0x22);

    std::string idxPath = "/tmp/aura_test_idx_" + std::to_string(static_cast<unsigned>(getpid())) + ".bin";
    std::remove(idxPath.c_str());
    CHECK(SaveLibraryIndex(idxPath, 0xCAFEBABEu, ctrl.State().library));

    std::vector<TitleEntry> loaded;
    CHECK(!LoadLibraryIndex(idxPath, 0xDEADBEEFu, loaded));  // signature mismatch must reject
    CHECK(LoadLibraryIndex(idxPath, 0xCAFEBABEu, loaded));
    CHECK(loaded.size() == ctrl.State().library.size());
    CHECK(loaded[0].name == ctrl.State().library[0].name);
    CHECK(loaded[0].smdhIcon48.size() == 48 * 48 * 2);
    CHECK(loaded[0].homebrewPath == "/3ds/Checkpoint/Checkpoint.3dsx");
    CHECK(loaded[4].ndsBannerRaw.size() == 0x240);
    std::remove(idxPath.c_str());

    // Accessibility + localization toggles & rotating file logger
    CHECK(ctrl.CurrentLocale() == aura::Locale::En);
    ctrl.CycleLocale();
    CHECK(ctrl.CurrentLocale() == aura::Locale::Es);
    ctrl.ToggleHighContrast();
    ctrl.ToggleReducedMotion();
    CHECK(ctrl.State().settings.highContrast && ctrl.State().settings.reducedMotion);

    std::string logPath = "/tmp/aura_test_log_" + std::to_string(static_cast<unsigned>(getpid())) + ".log";
    std::remove(logPath.c_str());
    AuraLogSetPathForTests(logPath);
    AuraLog(LogLevel::Info, "Boot check");
    AuraLog(LogLevel::Warn, "Orphan audit complete");
    auto lines = AuraLogRecentLines();
    CHECK(lines.size() == 2 && lines[0].find("Boot check") != std::string::npos);
    std::remove(logPath.c_str());
    ++gPassed;
}

void TestSmdhColorNotesActivityAndThemePagination() {
    using namespace aura3ds;
    // 1. Dominant RGB565 SMDH accent extraction (skips dark background, keeps vibrant cyan/magenta)
    std::vector<uint16_t> smdhPixels(48 * 48, 0x0841); // nearly black background
    // Bright teal-cyan RGB565: R=2 (0x0800), G=58 (0x0740), B=29 (0x001D) => 0x175D
    for (int i = 0; i < 600; ++i) {
        smdhPixels[i] = 0x175D;
    }
    aura::Rgb8 accent = ExtractDominantAccentFromRgb565(smdhPixels.data(), smdhPixels.size());
    CHECK(accent.g > 200 && accent.b > 200 && accent.r < 64);

    // 2. Display Studio 10-theme pagination (4 per page across 10 canonical themes -> 3 pages: 0, 1, 2)
    AuraController ctrl;
    ctrl.InitDefaultDemoLibrary();
    CHECK(ctrl.State().studioThemePage == 0);
    ctrl.StepStudioThemePage(1);
    CHECK(ctrl.State().studioThemePage == 1);
    ctrl.StepStudioThemePage(1);
    CHECK(ctrl.State().studioThemePage == 2);
    ctrl.StepStudioThemePage(1); // wraps cleanly back to 0
    CHECK(ctrl.State().studioThemePage == 0);
    ctrl.StepStudioThemePage(-1); // wraps cleanly to last page 2
    CHECK(ctrl.State().studioThemePage == 2);

    // 3. Activity Log ranking sorts highest playMinutes first
    auto ranked = ctrl.GetRankedTitles();
    CHECK(!ranked.empty());
    for (size_t i = 1; i < ranked.size(); ++i) {
        CHECK(ctrl.State().library[ranked[i - 1]].playMinutes >= ctrl.State().library[ranked[i]].playMinutes);
    }

    // 4. Dot-Grid Game Notes stroke capture, undo, page switch, clear
    ctrl.SetNotePage(2);
    ctrl.SetPenColor(3);
    ctrl.BeginNoteStroke(40, 80);
    ctrl.AppendNotePoint(60, 95);
    ctrl.AppendNotePoint(110, 120);
    CHECK(ctrl.State().notePages[2].size() == 1);
    CHECK(ctrl.State().notePages[2][0].pts.size() == 3);
    CHECK(ctrl.State().notePages[2][0].colorIdx == 3);
    ctrl.BeginNoteStroke(140, 130);
    ctrl.AppendNotePoint(170, 150);
    CHECK(ctrl.State().notePages[2].size() == 2);
    ctrl.UndoNoteStroke();
    CHECK(ctrl.State().notePages[2].size() == 1);
    ctrl.ClearNotePage();
    CHECK(ctrl.State().notePages[2].empty());
    ++gPassed;
}

void TestV03NonceGuardRibbonsGuestLockAndSaves() {
    using namespace aura3ds;

    // 1. PushNonceGuard blocks immediate replays & wraps cleanly at 32 entries
    PushNonceGuard guard;
    std::array<uint8_t, 8> n0{1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(guard.CheckAndRecord(n0));
    CHECK(!guard.CheckAndRecord(n0));
    for (uint8_t i = 1; i <= 32; ++i) {
        std::array<uint8_t, 8> ni{i, 9, 8, 7, 6, 5, 4, 3};
        CHECK(guard.CheckAndRecord(ni));
    }
    guard.Reset();
    CHECK(guard.CheckAndRecord(n0));

    // 2. Verify golden Push v2 vector from aura-core/schemas/golden/push_v2_golden.json
    std::ifstream gfs("../aura-core/schemas/golden/push_v2_golden.json");
    CHECK(gfs.good());
    std::ostringstream gbuf;
    gbuf << gfs.rdbuf();
    std::string gjson = gbuf.str();
    CHECK(gjson.find("DemoGame.cia") != std::string::npos);

    PushV2Header golden{};
    golden.version = 2;
    golden.kind = PushKind::Cia;
    golden.nameLen = 12;
    golden.payloadSize = 1048576ULL;
    golden.titleId = 0x000400000A0A0000ULL;
    golden.nonce = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
    std::array<uint8_t, 32> sha{};
    CHECK(ParseHexSha256("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", sha));
    golden.payloadSha256 = sha;

    uint8_t rawHdr[kPushV2HeaderSize]{};
    CHECK(EncodePushV2Header(golden, "DemoGame.cia", "482910", rawHdr));
    std::array<uint8_t, 32> mac{};
    std::memcpy(mac.data(), rawHdr + 64, 32);
    CHECK(gjson.find(Sha256ToHex(mac)) != std::string::npos);

    // 3. Backlog Ribbons + filters + crash-safe JSON persistence
    AuraController ctrl;
    ctrl.InitDefaultDemoLibrary();
    ctrl.SetFilter(FilterMode::Playing);
    CHECK(!ctrl.State().filteredIndices.empty());
    for (size_t idx : ctrl.State().filteredIndices) {
        CHECK(ctrl.State().library[idx].ribbon == aura::BacklogRibbon::Playing);
    }
    ctrl.SetFilter(FilterMode::Backlog);
    CHECK(!ctrl.State().filteredIndices.empty());
    ctrl.SetFilter(FilterMode::All);

    auto prevRib = ctrl.SelectedTitle()->ribbon;
    auto nextRib = ctrl.CycleRibbon();
    CHECK(nextRib == aura::NextBacklogRibbon(prevRib));

    std::string blogPath = "/tmp/aura_test_backlog_" + std::to_string(static_cast<unsigned>(getpid())) + ".json";
    std::remove(blogPath.c_str());
    CHECK(SaveBacklogRibbons(ctrl.State().library, blogPath.c_str()));

    std::vector<TitleEntry> fresh = ctrl.State().library;
    for (auto& t : fresh) t.ribbon = aura::BacklogRibbon::None;
    CHECK(LoadBacklogRibbons(fresh, blogPath.c_str()));
    CHECK(fresh[0].ribbon == ctrl.State().library[0].ribbon);
    std::remove(blogPath.c_str());

    // 4. Unified Guest Mode blocks Installer / Studio / admin actions while allowing Home browsing
    CHECK(!ctrl.State().settings.kioskMode);
    ctrl.ToggleGuestLock();
    CHECK(ctrl.State().settings.kioskMode);
    ctrl.OpenView(AppView::AuraInstaller);
    CHECK(ctrl.State().view != AppView::AuraInstaller);
    ctrl.OpenView(AppView::DisplayStudio);
    CHECK(ctrl.State().view != AppView::DisplayStudio);
    std::string lockReason;
    CHECK(!ctrl.CanAccessAdminAction(lockReason) && !lockReason.empty());
    ctrl.ToggleGuestLock();
    CHECK(ctrl.CanAccessAdminAction(lockReason));

    // 5. Clean-room Checkpoint-compatible Save pathing & Restore Preview
    CHECK(SanitizeCheckpointFolderName("Zelda: A Link/Between*Worlds?") == "Zelda  A Link Between Worlds");
    CHECK(BuildCheckpointSaveDir(0x00040000000EC300ULL, "A Link Between Worlds", false, "slot1") ==
          "sdmc:/3ds/Checkpoint/saves/0x000EC300 A Link Between Worlds/slot1");
    CHECK(BuildCheckpointSaveDir(0x00040000000EC300ULL, "A Link Between Worlds", true, "slot1") ==
          "sdmc:/3ds/Checkpoint/extdata/0x000EC300 A Link Between Worlds/slot1");

    std::string saveRoot = "/tmp/aura_test_save_" + std::to_string(static_cast<unsigned>(getpid()));
    std::string snapDir = saveRoot + "/20261215_slot1";
    mkdir(saveRoot.c_str(), 0777);
    mkdir(snapDir.c_str(), 0777);
    FILE* sf = std::fopen((snapDir + "/main.sav").c_str(), "wb");
    if (sf) { std::fwrite("SAVEDATA", 1, 8, sf); std::fclose(sf); }
    auto backups = ListSaveBackupsForDir(saveRoot, false);
    CHECK(backups.size() == 1 && backups[0].fileCount == 1 && backups[0].totalBytes == 8);
    auto preview = BuildRestorePreviewFromDir("Test Game", snapDir, false);
    CHECK(preview.valid && preview.fileCount == 1 && preview.totalBytes == 8);
    std::remove((snapDir + "/main.sav").c_str());
    rmdir(snapDir.c_str());
    rmdir(saveRoot.c_str());
    ++gPassed;
}

void TestLargeGridAndEmptyResults() {
    using namespace aura3ds;
    AuraController ctrl;
    AuraRenderer renderer;
    std::vector<TitleEntry> titles(351);
    for (size_t i = 0; i < titles.size(); ++i) titles[i].titleId = i + 1;
    ctrl.SetLibrary(std::move(titles));
    ctrl.MoveSelection(-1);
    CHECK(ctrl.State().selectedFilteredIdx == 350);
    CHECK(LibraryGrid::TileY(350, ctrl.State().scroller.Offset()) == 148.0f);
    renderer.HandleBottomTap(ctrl, 40, 167);
    CHECK(ctrl.State().selectedFilteredIdx == 348);
    ctrl.SetFilter(FilterMode::Favorites);
    CHECK(!ctrl.SelectedTitle() && ctrl.State().scroller.Offset() == 0.0f);
    renderer.HandleBottomTap(ctrl, 282, 218);
    CHECK(ctrl.State().view == AppView::HomeGrid);
    ctrl.SetSearchQuery("missing");
    renderer.HandleBottomTap(ctrl, 58, 218);
    CHECK(ctrl.SelectedTitle() && ctrl.State().searchQuery.empty() && ctrl.State().filter == FilterMode::All);
    ctrl.ToggleFavorite();
    ctrl.SetFilter(FilterMode::Favorites);
    ctrl.OpenView(AppView::GameDrawer);
    ctrl.ToggleFavorite();
    CHECK(ctrl.State().view == AppView::HomeGrid && !ctrl.SelectedTitle());
    ++gPassed;
}

void TestTitleIdentityAndCartridgePersistence() {
    using namespace aura3ds;
    AuraController ctrl;
    TitleEntry a;
    a.platform = PlatformKind::Homebrew;
    a.name = "Tool";
    a.homebrewPath = "/3ds/Tool/Tool.3dsx";
    TitleEntry b = a;
    b.homebrewPath = "/3ds/Tool [beta]/Tool.3dsx";
    CHECK(TitleTextureKey(a) != TitleTextureKey(b));
    ctrl.SetLibrary({a, b});
    ctrl.SelectFilteredIndex(1);
    ctrl.SetFilter(FilterMode::Only3ds);
    CHECK(ctrl.SelectedTitle() && ctrl.SelectedTitle()->homebrewPath == b.homebrewPath);
    ctrl.SetLibrary({a, b});
    CHECK(ctrl.SelectedTitle() && ctrl.SelectedTitle()->homebrewPath == b.homebrewPath);
    ctrl.CreateShelf("My \"tools\"", true);
    CHECK(ctrl.State().filteredIndices.size() == 1);
    CHECK(ctrl.SelectedTitle() && ctrl.SelectedTitle()->homebrewPath == b.homebrewPath);
    ctrl.CycleActiveShelf();

    char tmp[] = "/tmp/aura_cart_XXXXXX";
    const auto temp = mkdtemp(tmp);
    CHECK(temp != nullptr);
    if (!temp) return;
    const std::string root(temp);
    ctrl.State().profileSdRoot = root;
    const auto shPath = root + "/shelves.json";
    CHECK(SaveCustomShelves(ctrl.State().shelves, shPath.c_str()));
    std::vector<aura::CustomShelf> shelves;
    CHECK(LoadCustomShelves(shelves, shPath.c_str()));
    CHECK(shelves.size() == 1 && shelves[0].name == "My \"tools\"" &&
          shelves[0].itemKeys == std::vector<std::string>{b.homebrewPath});

    TitleEntry cart;
    cart.platform = PlatformKind::Slot1Cart;
    cart.mediaType = 2;
    cart.titleId = 0x000400000011C500ULL;
    cart.productCode = "CTR-P-ECRE";
    ctrl.OnCartSlotTransition(false, true, nullptr);
    CHECK(!ctrl.State().lastCartInserted);
    ctrl.OnCartSlotTransition(false, true, &cart);
    CHECK(ctrl.State().filteredIndices.size() == 3 && ctrl.State().storage.installedCount == 3);
    CHECK(ctrl.SelectedTitle() && ctrl.SelectedTitle()->homebrewPath == b.homebrewPath);
    ctrl.SetFilter(FilterMode::OnlyDs);
    CHECK(ctrl.State().filteredIndices.empty());
    ctrl.SetFilter(FilterMode::All);
    ctrl.SelectFilteredIndex(2);
    ctrl.OnCartSlotTransition(true, false, nullptr);
    CHECK(ctrl.SelectedTitle() && ctrl.SelectedTitle()->homebrewPath == b.homebrewPath);
    CHECK(ctrl.State().storage.installedCount == 2);

    cart.titleId = 0x0004800000000000ULL;
    cart.productCode = "NTR-SLOT1-45435245-1234";
    ctrl.SetFilter(FilterMode::OnlyDs);
    ctrl.OnCartSlotTransition(false, true, &cart);
    CHECK(ctrl.State().filteredIndices.size() == 1 && ctrl.SelectedTitle());
    CHECK(ctrl.ToggleFavorite());
    CHECK(ctrl.CycleRibbon() == aura::BacklogRibbon::Playing);
    ctrl.RecordPreparedLaunch(cart);
    CHECK(SaveProfilePlaytime(root, ctrl.ActiveProfile().uid8, ctrl.State().library));
    ctrl.OnCartSlotTransition(true, false, nullptr);
    const auto ribbons = root + "/_aura/backlog.json";
    CHECK(SaveBacklogRibbons(ctrl.State().library, ribbons.c_str()));
    TitleEntry different = cart;
    different.productCode = "NTR-SLOT1-45435245-5678";
    ctrl.OnCartSlotTransition(false, true, &different);
    CHECK(ctrl.SelectedTitle() && !ctrl.SelectedTitle()->favorite && !ctrl.SelectedTitle()->playCount &&
          ctrl.SelectedTitle()->ribbon == aura::BacklogRibbon::None);
    ctrl.OnCartSlotTransition(true, false, nullptr);
    ctrl.OnCartSlotTransition(false, true, &cart);
    CHECK(ctrl.SelectedTitle() && ctrl.SelectedTitle()->favorite && ctrl.SelectedTitle()->playCount == 1 &&
          ctrl.SelectedTitle()->ribbon == aura::BacklogRibbon::Playing);
    std::ofstream(ribbons) << R"({"version":2,"entries":[]})";
    CHECK(!SaveBacklogRibbons(ctrl.State().library, ribbons.c_str()));
    CHECK(ctrl.CycleRibbon() == aura::BacklogRibbon::Playing);
    std::ofstream(shPath) << R"({"version":2,"shelves":[]})";
    CHECK(!SaveCustomShelves({}, shPath.c_str()));
    std::filesystem::remove_all(root);
    ++gPassed;
}

void TestTactileAudioShelvesSpotlightDayNightAndMemories() {
    using namespace aura3ds;

    // 1. Procedural ndsp PCM16 generators produce bounded non-zero waveforms
    auto tick = GenerateFocusTickPcm16();
    auto whoosh = GenerateDrawerWhooshPcm16();
    auto chime = GenerateGiftChimePcm16();
    auto bgm = GenerateAmbientBgmPcm16();
    CHECK(!tick.empty() && !whoosh.empty() && !chime.empty() && !bgm.empty());
    bool nonZero = false;
    for (int16_t s : chime) {
        if (s != 0) nonZero = true;
    }
    CHECK(nonZero);

    // 2. Cart Click-In Spotlight, Search, Custom Shelves & Auto Day/Night
    AuraController ctrl;
    ctrl.InitDefaultDemoLibrary();

    TitleEntry cart;
    cart.titleId = 0x000400000011C500ULL;
    cart.mediaType = 2;
    cart.name = "Pokemon Omega Ruby";
    cart.productCode = "CTR-P-ECRE";
    cart.platform = PlatformKind::Slot1Cart;
    ctrl.OnCartSlotTransition(false, true, &cart);
    CHECK(ctrl.State().cartSpotlight.has_value());
    CHECK(ctrl.State().cartSpotlight->name == "Pokemon Omega Ruby");
    ctrl.State().pendingSharedLaunchConsent = PendingSharedLaunchConsent{cart, "Owner", "Game Card"};
    ctrl.State().pendingLaunch = cart;
    ctrl.OnCartSlotTransition(true, false, nullptr);
    CHECK(!ctrl.State().cartSpotlight.has_value());
    CHECK(!ctrl.State().pendingSharedLaunchConsent && !ctrl.State().pendingLaunch);
    for (const auto& game : ctrl.State().library) CHECK(game.platform != PlatformKind::Slot1Cart);

    // Custom shelves creation + toggling + filtering + crash-safe JSON persistence
    size_t beforeCount = ctrl.State().shelves.size();
    ctrl.SelectFilteredIndex(0);
    ctrl.CreateShelf("Flight Sim", true);
    CHECK(ctrl.State().shelves.size() == beforeCount + 1);
    CHECK(ctrl.State().filteredIndices.size() == 1);
    CHECK(!ctrl.ToggleSelectedInActiveShelf());  // removes it
    CHECK(ctrl.State().filteredIndices.empty());
    ctrl.CycleActiveShelf();                     // wraps back to -1 (All)
    ctrl.SelectFilteredIndex(0);
    ctrl.State().activeShelfIndex = static_cast<int>(ctrl.State().shelves.size() - 1);
    CHECK(ctrl.ToggleSelectedInActiveShelf());   // re-adds cleanly
    ctrl.RebuildFilter();
    CHECK(ctrl.State().filteredIndices.size() == 1);

    std::string shPath = "/tmp/aura_test_shelves_" + std::to_string(static_cast<unsigned>(getpid())) + ".json";
    std::remove(shPath.c_str());
    CHECK(SaveCustomShelves(ctrl.State().shelves, shPath.c_str()));
    std::vector<aura::CustomShelf> loadedShelves;
    CHECK(LoadCustomShelves(loadedShelves, shPath.c_str()));
    CHECK(loadedShelves.size() == ctrl.State().shelves.size());
    CHECK(loadedShelves.back().name == "Flight Sim");
    std::remove(shPath.c_str());

    ctrl.CycleActiveShelf();  // wraps back to -1 (All)
    ctrl.SetSearchQuery("zelda");
    CHECK(ctrl.State().searchQuery == "zelda");
    ctrl.SetSearchQuery("");

    // Auto Day/Night theme resolution
    ctrl.ToggleAutoDayNight();
    CHECK(ctrl.State().settings.autoDayNight);
    ctrl.ApplyAutoDayNightForHour(11);
    CHECK(ctrl.State().theme.id == "sakura-light");
    ctrl.ApplyAutoDayNightForHour(21);
    CHECK(ctrl.State().theme.id == "sakura");
    ctrl.ToggleAudioMute();
    CHECK(ctrl.State().settings.audioMuted);

    // 3. Rosalina Screenshot Gallery pairing & 24-bit BMP -> RGB565 decoding
    std::string memDir = "/tmp/aura_test_mem_" + std::to_string(static_cast<unsigned>(getpid()));
    mkdir(memDir.c_str(), 0777);
    auto writeTinyBmp24 = [](const std::string& p) {
        std::vector<uint8_t> bmp(54 + 4 * 4 * 3, 0);
        bmp[0] = 'B'; bmp[1] = 'M';
        uint32_t fsz = static_cast<uint32_t>(bmp.size());
        bmp[2] = fsz & 0xFF; bmp[3] = (fsz >> 8) & 0xFF;
        bmp[10] = 54;
        bmp[14] = 40;
        bmp[18] = 4; bmp[22] = 4;
        bmp[26] = 1; bmp[28] = 24;
        for (size_t off = 54; off + 2 < bmp.size(); off += 3) {
            bmp[off] = 64; bmp[off + 1] = 128; bmp[off + 2] = 255;
        }
        FILE* fp = std::fopen(p.c_str(), "wb");
        if (fp) { std::fwrite(bmp.data(), 1, bmp.size(), fp); std::fclose(fp); }
    };
    writeTinyBmp24(memDir + "/bot_0001_top.bmp");
    writeTinyBmp24(memDir + "/bot_0001_bot.bmp");
    auto pairs = ScanRosalinaScreenshots(memDir);
    CHECK(pairs.size() == 1 && pairs[0].stem == "bot_0001");
    std::vector<uint16_t> rgb;
    CHECK(DecodeBmp24ToRgb565(pairs[0].topPath, 16, 12, rgb) && rgb.size() == 16 * 12);
    CHECK(rgb[0] != 0);
    std::remove((memDir + "/bot_0001_top.bmp").c_str());
    std::remove((memDir + "/bot_0001_bot.bmp").c_str());
    rmdir(memDir.c_str());
    ++gPassed;
}

void TestBackdropFxLoaderControllerAndPushV2() {
    using namespace aura3ds;

    const std::string pidStr = std::to_string(static_cast<unsigned>(getpid()));
    const std::string sdRoot = "/tmp/aura_test_fx_" + pidStr;
    const std::string customDir = sdRoot + "/neon-petals";
    const std::string overrideDir = sdRoot + "/silk-wave";
    mkdir(sdRoot.c_str(), 0777);
    mkdir(customDir.c_str(), 0777);
    mkdir(overrideDir.c_str(), 0777);

    // 4x4 valid BMP sprite + 128x4 oversized BMP sprite
    auto writeBmp = [](const std::string& p, int w, int h) {
        size_t rowBytes = (static_cast<size_t>(w) * 3u + 3u) & ~3u;
        std::vector<uint8_t> bmp(54 + rowBytes * static_cast<size_t>(h), 0);
        bmp[0] = 'B'; bmp[1] = 'M';
        bmp[10] = 54; bmp[14] = 40;
        bmp[18] = static_cast<uint8_t>(w & 0xFF);
        bmp[19] = static_cast<uint8_t>((w >> 8) & 0xFF);
        bmp[22] = static_cast<uint8_t>(h & 0xFF);
        bmp[26] = 1; bmp[28] = 24;
        if (bmp.size() >= 57) { bmp[54] = 200; bmp[55] = 120; bmp[56] = 255; }
        FILE* fp = std::fopen(p.c_str(), "wb");
        if (fp) { std::fwrite(bmp.data(), 1, bmp.size(), fp); std::fclose(fp); }
    };
    writeBmp(customDir + "/petal.bmp", 4, 4);
    writeBmp(overrideDir + "/huge.bmp", 128, 4);

    auto writeText = [](const std::string& p, const char* s) {
        FILE* fp = std::fopen(p.c_str(), "wb");
        if (fp) { std::fwrite(s, 1, std::strlen(s), fp); std::fclose(fp); }
    };
    writeText((customDir + "/effect.json").c_str(), R"({
      "schemaVersion": 1,
      "id": "neon-petals",
      "name": "Neon Petals",
      "targets": ["n3ds", "o3ds"],
      "dsFallback": "sakura-drift",
      "layers": [
        { "kind": "gradient", "primaryColor": "theme_bg", "secondaryColor": "cover_accent" },
        { "kind": "particles", "shape": "sprite", "sprite": "petal.bmp", "tiers": { "n3ds": { "count": 99 } } }
      ]
    })");
    writeText((overrideDir + "/effect.json").c_str(), R"({
      "schemaVersion": 1,
      "id": "silk-wave",
      "name": "Silk Wave Custom",
      "targets": ["n3ds", "o3ds", "ds"],
      "layers": [
        { "kind": "ribbons", "opacity": 0.06, "crestOpacity": 0.19, "tiers": { "n3ds": { "count": 3, "secondary": 48 } } },
        { "kind": "particles", "shape": "sprite", "sprite": "huge.bmp", "tiers": { "n3ds": { "count": 8 } } }
      ]
    })");

    auto fxList = ScanBackdropEffects("romfs/effects", sdRoot);
    CHECK(fxList.size() == 7);  // 6 built-ins (with silk-wave overridden) + neon-petals drop-in

    const LoadedBackdropEffect* customFx = nullptr;
    const LoadedBackdropEffect* silkOverride = nullptr;
    for (const auto& f : fxList) {
        if (f.spec.id == "neon-petals") customFx = &f;
        if (f.spec.id == "silk-wave") silkOverride = &f;
    }
    CHECK(customFx && !customFx->isBuiltIn && customFx->spriteW == 4 && customFx->spriteH == 4);
    CHECK(customFx->spec.layers[1].n3ds.count <= 48);
    CHECK(silkOverride && silkOverride->spec.name == "Silk Wave Custom" && silkOverride->spriteW == 0);

    // Controller selection, Reduce Motion fallback, & breeze impulse
    AuraController ctrl;
    ctrl.InitDefaultDemoLibrary();
    ctrl.SetBackdropEffects(fxList);
    ctrl.SelectBackdropEffectByIndex(6);
    CHECK(ctrl.ActiveBackdropEffect() && ctrl.ActiveBackdropEffect()->spec.id == "neon-petals");
    ctrl.ToggleReducedMotion();
    CHECK(ctrl.ActiveBackdropEffect() && ctrl.ActiveBackdropEffect()->spec.id == "calm");
    ctrl.ToggleReducedMotion();
    CHECK(ctrl.ActiveBackdropEffect() && ctrl.ActiveBackdropEffect()->spec.id == "neon-petals");

    ctrl.MoveSelection(1);
    CHECK(ctrl.State().switchGustVel < -0.5f);
    ctrl.UpdateFrame(0.5f);
    CHECK(std::fabs(ctrl.State().switchGustVel) < 0.6f);

    // Push v2 effect pack wire header & destination mapping
    PushV2Header h{};
    h.kind = PushKind::EffectJson;
    h.nameLen = 16;
    h.payloadSize = 512;
    uint8_t rawHdr[kPushV2HeaderSize]{};
    CHECK(EncodePushV2Header(h, "neon-petals.json", "123456", rawHdr));
    PushV2Header dec{};
    CHECK(DecodePushV2Header(rawHdr, dec) && dec.kind == PushKind::EffectJson);
    CHECK(VerifyPushV2Hmac(rawHdr, "neon-petals.json", "123456"));
    CHECK(ResolvePushDestination(PushKind::EffectJson, "neon-petals.json") == "sdmc:/_aura/effects/neon-petals/effect.json");
    CHECK(ResolvePushDestination(PushKind::EffectSprite, "neon-petals__petal.png") == "sdmc:/_aura/effects/neon-petals/petal.png");

    std::remove((customDir + "/effect.json").c_str());
    std::remove((customDir + "/petal.bmp").c_str());
    std::remove((overrideDir + "/effect.json").c_str());
    std::remove((overrideDir + "/huge.bmp").c_str());
    rmdir(customDir.c_str());
    rmdir(overrideDir.c_str());
    rmdir(sdRoot.c_str());
    ++gPassed;
}

void TestMultiProfilesPinThemesSaveTransferAndSharedBadge() {
    using namespace aura3ds;

    const std::string pidStr = std::to_string(static_cast<unsigned>(getpid()));
    const std::string sdRoot = "/tmp/aura_test_profiles_" + pidStr;

    // 1. Single profile auto-skips ProfilePicker on boot
    AuraController singleCtrl;
    singleCtrl.InitDefaultDemoLibrary();
    aura::ProfilesManifest missingManifest;
    CHECK(LoadProfilesManifest(sdRoot, missingManifest) == aura::ManifestLoadStatus::Missing);
    CHECK(missingManifest.profiles.size() == 1);
    CHECK(missingManifest.profiles[0].isOwner);
    singleCtrl.LoadProfiles(missingManifest);
    CHECK(!singleCtrl.ApplyBootProfilePolicy());
    CHECK(singleCtrl.State().view == AppView::HomeGrid);

    // 2. Multi-profile opens ProfilePicker, validates Kid-Lock PIN, and switches theme + backdropFxId
    AuraController ctrl;
    ctrl.InitDefaultDemoLibrary();
    ctrl.State().profileSdRoot = sdRoot;
    ctrl.CreateProfile("Alice", 2, "UDLR");
    CHECK(ctrl.State().profilesManifest.profiles.size() == 2);
    aura::UserProfile& p2 = ctrl.State().profilesManifest.profiles[1];
    p2.themeId = "cyber-berry";
    p2.backdropFxId = "silk-wave";
    const std::string p2Uid = p2.uid8;

    CHECK(SaveProfilesManifest(sdRoot, ctrl.State().profilesManifest));
    aura::ProfilesManifest reloaded;
    CHECK(LoadProfilesManifest(sdRoot, reloaded) == aura::ManifestLoadStatus::Loaded);
    CHECK(reloaded.profiles.size() == 2);
    CHECK(reloaded.profiles[1].uid8 == p2Uid);
    CHECK(reloaded.profiles[1].pinCombo == "UDLR");

    ctrl.LoadProfiles(reloaded);
    CHECK(ctrl.ApplyBootProfilePolicy());
    CHECK(ctrl.State().view == AppView::ProfilePicker);

    // VerifyKidLockPin & wrong/right PIN handling
    CHECK(!aura::VerifyKidLockPin(reloaded.profiles[1], "AAAA"));
    CHECK(aura::VerifyKidLockPin(reloaded.profiles[1], "udlr"));
    CHECK(!ctrl.SwitchActiveProfile(p2Uid, "AAAA"));
    CHECK(ctrl.ActiveProfile().uid8 == "owner001");
    CHECK(ctrl.State().theme.id == "sakura");

    // Interactive PIN prompt flow
    CHECK(ctrl.BeginSwitchOrPinPrompt(p2Uid));
    CHECK(ctrl.State().pinPromptOpen);
    // Block only the manifest's staging file, after favorites/playtime can be flushed.
    const auto blockedPart = JoinProfileSdPath(sdRoot, aura::ProfilePaths::ManifestPath()) + ".part";
    CHECK(std::filesystem::create_directory(blockedPart));
    CHECK(!ctrl.PushPinInput('U'));
    CHECK(!ctrl.PushPinInput('D'));
    CHECK(!ctrl.PushPinInput('L'));
    CHECK(!ctrl.PushPinInput('R'));
    CHECK(ctrl.ActiveProfile().uid8 == "owner001" && ctrl.State().theme.id == "sakura");
    CHECK(ctrl.State().pinPromptOpen && ctrl.State().pinEntryBuffer.empty());
    CHECK(ctrl.State().toastText.find("Could not switch") != std::string::npos);
    CHECK(std::filesystem::remove(blockedPart));
    CHECK(!ctrl.PushPinInput('U'));
    CHECK(!ctrl.PushPinInput('D'));
    CHECK(!ctrl.PushPinInput('L'));
    CHECK(ctrl.PushPinInput('R'));
    CHECK(!ctrl.State().pinPromptOpen);
    CHECK(ctrl.ActiveProfile().uid8 == p2Uid);
    CHECK(!ctrl.State().requestSaveProfiles);
    aura::ProfilesManifest afterSwitch;
    CHECK(LoadProfilesManifest(sdRoot, afterSwitch) == aura::ManifestLoadStatus::Loaded);
    CHECK(afterSwitch.activeUid == p2Uid);
    CHECK(ctrl.State().theme.id == "cyber-berry");
    CHECK(ctrl.State().settings.themeId == "cyber-berry");
    CHECK(ctrl.State().settings.backdropFxId == "silk-wave");
    CHECK(ctrl.State().view == AppView::HomeGrid);

    // Per-profile favorites isolation & Owner fallback
    ctrl.SelectFilteredIndex(0);
    ctrl.ToggleFavorite();
    CHECK(SaveProfileFavorites(sdRoot, p2Uid, false, ctrl.State().library));
    CHECK(ctrl.SwitchActiveProfile("owner001"));
    CHECK(ctrl.State().theme.id == "sakura");
    CHECK(ctrl.State().settings.backdropFxId == "prism-rays");

    // Verify Owner favorites fallback from /_aura/favorites.txt when owner favorites.json is absent
    std::string legacyFavPath = JoinProfileSdPath(sdRoot, "/_aura/favorites.txt");
    EnsureDirRecursive(JoinProfileSdPath(sdRoot, "/_aura"));
    std::remove(JoinProfileSdPath(sdRoot, aura::ProfilePaths::FavoritesPath("owner001")).c_str());
    std::string legacyKey = aura::FormatTitleIdHex(ctrl.State().library[2].titleId) + "\n";
    CHECK(aura_atomic_write_bytes(legacyFavPath.c_str(), legacyKey.data(), legacyKey.size()));
    for (auto& t : ctrl.State().library) t.favorite = false;
    CHECK(LoadProfileFavorites(sdRoot, "owner001", true, ctrl.State().library));
    CHECK(!ctrl.State().library[0].favorite && ctrl.State().library[2].favorite);
    std::remove(legacyFavPath.c_str());

    // 3. CopyOrMoveDsSaveBetweenProfiles uses aura_resolve_effective_ds_sav_path without colliding ROM hacks
    TitleEntry dsOrig{};
    dsOrig.platform = PlatformKind::NdsSd;
    dsOrig.name = "Chrono Trigger";
    dsOrig.productCode = "NTR-YQUE";
    dsOrig.ndsPath = "/roms/nds/Chrono Trigger.nds";

    TitleEntry dsHack = dsOrig;
    dsHack.name = "Chrono Trigger MSU1 Hack";
    dsHack.ndsPath = "/roms/nds/Chrono Trigger MSU1.nds";

    char ownerOrigSav[256]{}, p2OrigSav[256]{}, p2HackSav[256]{};
    CHECK(aura_resolve_effective_ds_sav_path(true, "owner001", dsOrig.productCode.c_str(), dsOrig.ndsPath.c_str(), ownerOrigSav, sizeof(ownerOrigSav)));
    CHECK(aura_resolve_effective_ds_sav_path(false, p2Uid.c_str(), dsOrig.productCode.c_str(), dsOrig.ndsPath.c_str(), p2OrigSav, sizeof(p2OrigSav)));
    CHECK(aura_resolve_effective_ds_sav_path(false, p2Uid.c_str(), dsHack.productCode.c_str(), dsHack.ndsPath.c_str(), p2HackSav, sizeof(p2HackSav)));
    CHECK(std::string(p2OrigSav) != std::string(p2HackSav));  // CRC-8 path suffix keeps ROM hacks collision-free!

    std::string ownerFull = JoinProfileSdPath(sdRoot, ownerOrigSav);
    std::string p2OrigFull = JoinProfileSdPath(sdRoot, p2OrigSav);
    std::string p2HackFull = JoinProfileSdPath(sdRoot, p2HackSav);
    EnsureDirRecursive(JoinProfileSdPath(sdRoot, "/roms/nds"));
    EnsureDirRecursive(JoinProfileSdPath(sdRoot, aura::ProfilePaths::NdsSavesDir(p2Uid)));
    CHECK(aura_atomic_write_bytes(ownerFull.c_str(), "ORIGSAV1", 8));
    CHECK(aura_atomic_write_bytes(p2HackFull.c_str(), "HACKSAV2", 8));

    std::string xferErr;
    CHECK(ctrl.CopyOrMoveDsSaveBetweenProfiles(dsOrig, "owner001", p2Uid, false, xferErr));
    CHECK(aura_fs_file_exists(ownerFull.c_str()));
    CHECK(aura_fs_file_exists(p2OrigFull.c_str()));
    CHECK(aura_fs_file_exists(p2HackFull.c_str()));

    // Verify hack save was untouched and orig save was copied accurately
    {
        std::ifstream ifsHack(p2HackFull, std::ios::binary);
        std::string hackBytes((std::istreambuf_iterator<char>(ifsHack)), std::istreambuf_iterator<char>());
        CHECK(hackBytes == "HACKSAV2");
        std::ifstream ifsOrig(p2OrigFull, std::ios::binary);
        std::string origBytes((std::istreambuf_iterator<char>(ifsOrig)), std::istreambuf_iterator<char>());
        CHECK(origBytes == "ORIGSAV1");
    }

    // Move back from p2 -> owner removes p2 .sav and updates owner .sav
    CHECK(ctrl.CopyOrMoveDsSaveBetweenProfiles(dsOrig, p2Uid, "owner001", true, xferErr));
    CHECK(!aura_fs_file_exists(p2OrigFull.c_str()));
    CHECK(aura_fs_file_exists(ownerFull.c_str()));

    // Launch state roundtrip with active uid8
    AuraLaunchState lst{};
    aura_sanitize_uid8(p2Uid.c_str(), lst.uid8);
    aura_launch_copy_clean_str(lst.romPath, sizeof(lst.romPath), dsOrig.ndsPath.c_str());
    aura_launch_copy_clean_str(lst.gameCode, sizeof(lst.gameCode), dsOrig.productCode.c_str());
    aura_launch_copy_clean_str(lst.savePath, sizeof(lst.savePath), p2OrigSav);
    aura_launch_copy_clean_str(lst.loaderId, sizeof(lst.loaderId), "nds-bootstrap");
    lst.launchedAtUtc = 1765800000ULL;
    EnsureDirRecursive(JoinProfileSdPath(sdRoot, "/_aura/state"));
    std::string launchPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::LaunchStatePath());
    CHECK(aura_save_launch_state_atomic(launchPath.c_str(), &lst));
    AuraLaunchState consumed{};
    CHECK(aura_load_and_consume_launch_state(launchPath.c_str(), &consumed));
    CHECK(consumed.valid && std::string(consumed.uid8) == p2Uid);
    CHECK(!aura_fs_file_exists(launchPath.c_str()));

    // 4. IsSharedSaveNoticeRequired / IsSharedSaveTitle flags Homebrew, Cart, and NAND saves
    TitleEntry hbTitle{};
    hbTitle.platform = PlatformKind::Homebrew;
    hbTitle.mediaType = 1;
    CHECK(AuraController::IsSharedSaveTitle(hbTitle));

    TitleEntry cartTitle{};
    cartTitle.platform = PlatformKind::Slot1Cart;
    cartTitle.mediaType = 2;
    CHECK(AuraController::IsSharedSaveTitle(cartTitle));

    TitleEntry nand3ds{};
    nand3ds.platform = PlatformKind::Ctr3ds;
    nand3ds.mediaType = 0;
    CHECK(AuraController::IsSharedSaveTitle(nand3ds));

    TitleEntry sd3ds{};
    sd3ds.platform = PlatformKind::Ctr3ds;
    sd3ds.mediaType = 1;
    CHECK(!AuraController::IsSharedSaveTitle(sd3ds));
    CHECK(!AuraController::IsSharedSaveTitle(dsOrig));

    // Clean up temporary test files
    std::remove(ownerFull.c_str());
    std::remove(p2HackFull.c_str());
    std::remove(JoinProfileSdPath(sdRoot, aura::ProfilePaths::ManifestPath()).c_str());
    std::remove(JoinProfileSdPath(sdRoot, aura::ProfilePaths::FavoritesPath(p2Uid)).c_str());
    std::remove(JoinProfileSdPath(sdRoot, aura::ProfilePaths::FavoritesPath("owner001")).c_str());
    std::remove(JoinProfileSdPath(sdRoot, aura::ProfilePaths::PlaytimePath("owner001")).c_str());
    std::remove(JoinProfileSdPath(sdRoot, aura::ProfilePaths::PlaytimePath(p2Uid)).c_str());
    rmdir(JoinProfileSdPath(sdRoot, aura::ProfilePaths::NdsSavesDir(p2Uid)).c_str());
    rmdir(JoinProfileSdPath(sdRoot, aura::ProfilePaths::NdsSavesDir("owner001")).c_str());
    rmdir(JoinProfileSdPath(sdRoot, aura::ProfilePaths::ProfileDir(p2Uid)).c_str());
    rmdir(JoinProfileSdPath(sdRoot, aura::ProfilePaths::ProfileDir("owner001")).c_str());
    rmdir(JoinProfileSdPath(sdRoot, "/_aura/p").c_str());
    rmdir(JoinProfileSdPath(sdRoot, "/_aura/profiles").c_str());
    rmdir(JoinProfileSdPath(sdRoot, "/_aura/state").c_str());
    rmdir(JoinProfileSdPath(sdRoot, "/_aura").c_str());
    rmdir(JoinProfileSdPath(sdRoot, "/roms/nds").c_str());
    rmdir(JoinProfileSdPath(sdRoot, "/roms").c_str());
    rmdir(sdRoot.c_str());
    ++gPassed;
}

class Mock3dsSaveSwapHost final : public aura::ISaveSwapHost {
public:
    struct TitleArchive {
        bool initialized = true;
        bool duplicateData = true;
        std::vector<aura::SaveFileEntry> files;
    };

    std::vector<std::pair<uint64_t, TitleArchive>> archives;
    int deleteSecureValueCalls = 0;
    int writeAndCommitCalls = 0;
    uint64_t lastDeletedSecureTid = 0;

    TitleArchive* Find(uint64_t tid) {
        for (auto& kv : archives) {
            if (kv.first == tid) return &kv.second;
        }
        return nullptr;
    }

    bool CheckTitleEligibleAndDuplicateData(
        uint64_t titleId, uint8_t mediaType, bool& outDuplicateData, std::string& outError) override {
        outDuplicateData = false;
        if (titleId == 0 || mediaType != 1) {
            outError = "Only SD digital 3DS titles supported";
            return false;
        }
        TitleArchive* a = Find(titleId);
        if (!a || !a->initialized) {
            outError = "Title archive uninitialized";
            return false;
        }
        outDuplicateData = a->duplicateData;
        return true;
    }

    bool ExportLiveSaveFiles(
        uint64_t titleId, uint8_t mediaType, std::vector<aura::SaveFileEntry>& outFiles, std::string& outError) override {
        outFiles.clear();
        if (titleId == 0 || mediaType != 1) {
            outError = "Only SD digital 3DS titles supported";
            return false;
        }
        TitleArchive* a = Find(titleId);
        if (!a || !a->initialized) {
            outError = "Title archive uninitialized";
            return false;
        }
        outFiles = a->files;
        return true;
    }

    bool WriteAndCommitLiveSaveFiles(
        uint64_t titleId, uint8_t mediaType, const std::vector<aura::SaveFileEntry>& files, std::string& outError) override {
        ++writeAndCommitCalls;
        if (titleId == 0 || mediaType != 1) {
            outError = "Only SD digital 3DS titles supported";
            return false;
        }
        TitleArchive* a = Find(titleId);
        if (!a || !a->initialized) {
            outError = "Title archive uninitialized";
            return false;
        }
        a->files = files;
        return true;
    }

    bool DeleteSdSecureValue(uint64_t titleId, std::string& outError) override {
        if (titleId == 0) {
            outError = "Invalid Title ID";
            return false;
        }
        ++deleteSecureValueCalls;
        lastDeletedSecureTid = titleId;
        return true;
    }
};

std::vector<uint8_t> MakeBytes(const char* s) {
    size_t len = std::strlen(s);
    return std::vector<uint8_t>(reinterpret_cast<const uint8_t*>(s), reinterpret_cast<const uint8_t*>(s) + len);
}

void Test3dsSaveProfileSwapAndRecovery() {
    using namespace aura3ds;

    // 1. Verify asymmetric ARCHIVE_EXTDATA backup block is completely removed from save_manager.cpp
    {
        std::ifstream smfs("source/save_manager.cpp");
        CHECK(smfs.good());
        std::ostringstream smbuf;
        smbuf << smfs.rdbuf();
        CHECK(smbuf.str().find("ARCHIVE_EXTDATA") == std::string::npos);
    }

    const std::string pidStr = std::to_string(static_cast<unsigned>(getpid()));
    const std::string sdRoot = "/tmp/aura_test_3ds_swap_" + pidStr;
    aura::swap_detail::RemoveDirRecursive(sdRoot);

    const uint64_t tidEligible = 0x00040000000EC300ULL;
    const uint64_t tidNoDup = 0x000400000018A400ULL;
    const uint64_t tidCart = 0x000400000011C500ULL;

    Mock3dsSaveSwapHost host;
    host.archives.push_back({tidEligible, {true, true, {{"/main.dat", MakeBytes("OWNER_SAVE_V1")}}}});
    host.archives.push_back({tidNoDup, {true, false, {{"/save.bin", MakeBytes("NODUP")}}}});
    host.archives.push_back({tidCart, {true, true, {{"/cart.sav", MakeBytes("CART")}}}});

    aura::ProfilesManifest manifest;
    manifest.profiles.push_back(aura::DefaultOwnerProfile());
    aura::UserProfile alice = aura::DefaultOwnerProfile();
    alice.uid8 = "alice002";
    alice.displayName = "Alice";
    alice.isOwner = false;
    manifest.profiles.push_back(alice);
    manifest.activeUid = "alice002";

    // 2. Eligibility checks: reject cart (mediaType=2) and duplicateData=false
    auto cartSwap = SwapTitleSaveProfileOn3ds(sdRoot, host, tidCart, 2, "owner001", "alice002");
    CHECK(cartSwap.outcome == aura::SwapOutcome::IneligibleTitle);
    auto noDupSwap = SwapTitleSaveProfileOn3ds(sdRoot, host, tidNoDup, 1, "owner001", "alice002");
    CHECK(noDupSwap.outcome == aura::SwapOutcome::DuplicateDataUnsupported);

    TitleEntry cartEntry{};
    cartEntry.titleId = tidCart;
    cartEntry.mediaType = 2;
    cartEntry.platform = PlatformKind::Slot1Cart;
    CHECK(QuerySelectedCtrSaveInfo(sdRoot, &host, cartEntry, manifest).status == CtrSaveSwapStatus::CartOrSharedSave);

    TitleEntry noDupEntry{};
    noDupEntry.titleId = tidNoDup;
    noDupEntry.mediaType = 1;
    noDupEntry.platform = PlatformKind::Ctr3ds;
    CHECK(QuerySelectedCtrSaveInfo(sdRoot, &host, noDupEntry, manifest).status == CtrSaveSwapStatus::DuplicateUnsupported);

    TitleEntry eligibleEntry{};
    eligibleEntry.titleId = tidEligible;
    eligibleEntry.mediaType = 1;
    eligibleEntry.platform = PlatformKind::Ctr3ds;
    auto elInfo = QuerySelectedCtrSaveInfo(sdRoot, &host, eligibleEntry, manifest);
    CHECK(elInfo.status == CtrSaveSwapStatus::Eligible);
    CHECK(elInfo.ownerUid == "owner001");

    // 3. Pre-launch swap for Alice: default refuses silent fresh wipe (`P0-07`), explicit opt-in succeeds
    aura::SwapResult swapRes;
    bool blockedByQuarantine = false;
    bool needsSharedConsent = false;
    bool needsFreshConsent = false;
    std::string sharedOwnerDisplay, sharedReason, err;
    CHECK(!PrepareCtr3dsSaveBeforeLaunch(
        sdRoot, host, eligibleEntry, manifest, "20261215_120000", swapRes, blockedByQuarantine, err));
    CHECK(swapRes.outcome == aura::SwapOutcome::FreshSaveNeedsConfirmation);
    CHECK(PrepareCtr3dsSaveBeforeLaunch(
        sdRoot, host, eligibleEntry, manifest, "20261215_120000",
        false, true, swapRes, blockedByQuarantine, needsSharedConsent, needsFreshConsent,
        sharedOwnerDisplay, sharedReason, err));
    CHECK(!blockedByQuarantine);
    CHECK(!needsFreshConsent);
    CHECK(swapRes.outcome == aura::SwapOutcome::Swapped);
    CHECK(host.deleteSecureValueCalls == 1);
    CHECK(host.lastDeletedSecureTid == tidEligible);
    CHECK(host.Find(tidEligible)->files.empty());  // Alice starts with fresh save slot
    auto ownerRec = LookupActive3dsSaveOwner(sdRoot, tidEligible);
    CHECK(ownerRec.has_value() && ownerRec->ownerUid == "alice002");

    // 4. Aura launch session trust: Alice plays & updates live save, armed session reconciles without quarantine
    CHECK(aura::RecordAuraCtrLaunchSession(sdRoot, tidEligible, "alice002", ownerRec->sha256Hex, 0, false));
    CHECK(aura::ArmAuraCtrLaunchSession(sdRoot, tidEligible));
    host.Find(tidEligible)->files = {{"/main.dat", MakeBytes("ALICE_SAVE_V1")}};
    std::string bootNote;
    CHECK(RecoverInterrupted3dsSaveSwap(sdRoot, host, bootNote));
    CHECK(ScanQuarantinedSaves(sdRoot).empty());
    ownerRec = LookupActive3dsSaveOwner(sdRoot, tidEligible);
    CHECK(ownerRec.has_value() && ownerRec->ownerUid == "alice002");
    CHECK(ownerRec->sha256Hex == aura::ComputeSaveFingerprint(host.Find(tidEligible)->files));

    // 5. HOME Menu external edit -> Quarantine blocks launch -> Quarantine Owner Picker resolves cleanly
    host.Find(tidEligible)->files = {{"/main.dat", MakeBytes("HOME_MENU_EDIT")}};
    manifest.activeUid = "owner001";
    CHECK(!PrepareCtr3dsSaveBeforeLaunch(
        sdRoot, host, eligibleEntry, manifest, "20261215_120500", swapRes, blockedByQuarantine, err));
    CHECK(blockedByQuarantine);
    CHECK(swapRes.outcome == aura::SwapOutcome::QuarantinedNeedsOwnerChoice);
    // Live save must NOT have been overwritten
    CHECK(host.Find(tidEligible)->files.size() == 1);
    CHECK(host.Find(tidEligible)->files[0].data == MakeBytes("HOME_MENU_EDIT"));

    auto qList = ScanQuarantinedSaves(sdRoot);
    CHECK(qList.size() == 1);
    CHECK(qList[0].titleId == tidEligible);
    CHECK(qList[0].titleIdHex == "00040000000EC300");
    CHECK(qList[0].timestamp == "20261215_120500");

    // Assign quarantine to Alice -> moves quarantined save to Alice's profile & clears quarantine
    std::string qErr;
    CHECK(ResolveQuarantinedSaveOn3ds(sdRoot, qList[0].quarantineDir, qList[0].titleId, "alice002", qErr));
    CHECK(ScanQuarantinedSaves(sdRoot).empty());

    // Now Owner launches cleanly: Alice's quarantined/assigned save is archived, Owner's V1 save returns!
    CHECK(PrepareCtr3dsSaveBeforeLaunch(
        sdRoot, host, eligibleEntry, manifest, "20261215_120600", swapRes, blockedByQuarantine, err));
    CHECK(!blockedByQuarantine);
    CHECK(swapRes.outcome == aura::SwapOutcome::Swapped);
    CHECK(host.Find(tidEligible)->files.size() == 1);
    CHECK(host.Find(tidEligible)->files[0].data == MakeBytes("OWNER_SAVE_V1"));
    ownerRec = LookupActive3dsSaveOwner(sdRoot, tidEligible);
    CHECK(ownerRec.has_value() && ownerRec->ownerUid == "owner001");

    // 6. Interrupted swap boot recovery:
    // 6a. Simulated crash at Step 4 (live committed to Alice, before secure value delete & cleanup) -> completes forward
    auto crash4 = aura::Swap3dsSaveProfile(
        sdRoot, host, tidEligible, 1, "owner001", "alice002", "20261215_121000", 4);
    CHECK(crash4.outcome == aura::SwapOutcome::StepFailed);
    int secBefore = host.deleteSecureValueCalls;
    CHECK(RecoverInterrupted3dsSaveSwap(sdRoot, host, bootNote));
    CHECK(host.deleteSecureValueCalls == secBefore + 1);
    ownerRec = LookupActive3dsSaveOwner(sdRoot, tidEligible);
    CHECK(ownerRec.has_value() && ownerRec->ownerUid == "alice002");
    CHECK(host.Find(tidEligible)->files[0].data == MakeBytes("HOME_MENU_EDIT"));

    // 6b. Simulated crash at Step 3 (journal written, before live commit) -> rolls back cleanly to Alice
    auto crash3 = aura::Swap3dsSaveProfile(
        sdRoot, host, tidEligible, 1, "alice002", "owner001", "20261215_121500", 3);
    CHECK(crash3.outcome == aura::SwapOutcome::StepFailed);
    CHECK(RecoverInterrupted3dsSaveSwap(sdRoot, host, bootNote));
    ownerRec = LookupActive3dsSaveOwner(sdRoot, tidEligible);
    CHECK(ownerRec.has_value() && ownerRec->ownerUid == "alice002");
    CHECK(host.Find(tidEligible)->files[0].data == MakeBytes("HOME_MENU_EDIT"));

    aura::swap_detail::RemoveDirRecursive(sdRoot);
    ++gPassed;
}

void TestValidatedAtomicRecoveryAndSaves() {
    using namespace aura3ds;
    const std::string pidStr = std::to_string(static_cast<unsigned>(getpid()));
    const std::string dir = "/tmp/aura_test_p103_" + pidStr;
    aura::swap_detail::RemoveDirRecursive(dir);
    mkdir(dir.c_str(), 0777);

    auto writeRaw = [](const std::string& p, const std::string& bytes) {
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        ofs.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    };
    auto readRaw = [](const std::string& p) -> std::string {
        std::ifstream ifs(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    };

    // 1. SaveAuraSettings / SaveCustomShelves / SaveBacklogRibbons / SaveLibraryIndex produce reopened-verified files cleanly.
    const std::string settingsPath = dir + "/settings.json";
    aura::AuraSettings cfg;
    cfg.themeId = "ocean";
    cfg.depth3dPercent = 75;
    cfg.kioskMode = true;
    cfg.guestPin = "4321";
    cfg.locale = "ja";
    CHECK(SaveAuraSettings(cfg, settingsPath.c_str()));
    cfg.depth3dPercent = 80;
    CHECK(SaveAuraSettings(cfg, settingsPath.c_str()));
    CHECK(aura_validate_json_object_file(settingsPath.c_str(), nullptr));
    CHECK(!aura_fs_file_exists((settingsPath + ".bak").c_str()));
    CHECK(!aura_fs_file_exists((settingsPath + ".part").c_str()));

    AuraController ctrl;
    ctrl.InitDefaultDemoLibrary();
    ctrl.CreateShelf("RPGs", true);
    const std::string shelvesPath = dir + "/shelves.json";
    CHECK(SaveCustomShelves(ctrl.State().shelves, shelvesPath.c_str()));
    ctrl.State().shelves.back().accent = aura::Rgb8(12, 34, 56);
    CHECK(SaveCustomShelves(ctrl.State().shelves, shelvesPath.c_str()));
    CHECK(aura_validate_json_object_file(shelvesPath.c_str(), nullptr));
    CHECK(!aura_fs_file_exists((shelvesPath + ".bak").c_str()));
    CHECK(!aura_fs_file_exists((shelvesPath + ".part").c_str()));

    ctrl.State().library[0].ribbon = aura::BacklogRibbon::Completed100;
    const std::string backlogPath = dir + "/backlog.json";
    CHECK(SaveBacklogRibbons(ctrl.State().library, backlogPath.c_str()));
    ctrl.State().library[0].ribbon = aura::BacklogRibbon::Beaten;
    CHECK(SaveBacklogRibbons(ctrl.State().library, backlogPath.c_str()));
    CHECK(aura_validate_json_object_file(backlogPath.c_str(), nullptr));
    CHECK(!aura_fs_file_exists((backlogPath + ".bak").c_str()));
    CHECK(!aura_fs_file_exists((backlogPath + ".part").c_str()));

    const std::string idxPath = dir + "/library_index.bin";
    CHECK(SaveLibraryIndex(idxPath, 0x12345678u, ctrl.State().library));
    CHECK(SaveLibraryIndex(idxPath, 0x87654321u, ctrl.State().library));
    CHECK(aura_fs_file_exists(idxPath.c_str()));
    CHECK(!aura_fs_file_exists((idxPath + ".bak").c_str()));
    CHECK(!aura_fs_file_exists((idxPath + ".part").c_str()));
    std::vector<TitleEntry> loadedIdx;
    CHECK(LoadLibraryIndex(idxPath, 0x87654321u, loadedIdx));
    CHECK(loadedIdx.size() == ctrl.State().library.size());

    // 2. Truncated settings.json beside valid settings.json.bak recovers to the valid .bak before loading.
    const std::string validSettingsJson = readRaw(settingsPath);
    writeRaw(settingsPath + ".bak", validSettingsJson);
    writeRaw(settingsPath, "{\n  \"themeId\": \"trun");
    CHECK(aura_recover_atomic_file_validated(settingsPath.c_str(), aura_validate_json_object_file, nullptr) ==
          AURA_RECOVER_RESTORED_BAK);
    CHECK(!aura_fs_file_exists((settingsPath + ".bak").c_str()));
    aura::AuraSettings loadedCfg;
    CHECK(LoadAuraSettings(loadedCfg, settingsPath.c_str()));
    CHECK(loadedCfg.themeId == "ocean");
    CHECK(loadedCfg.depth3dPercent == 80);
    CHECK(loadedCfg.kioskMode);
    CHECK(loadedCfg.guestPin == "4321");
    CHECK(loadedCfg.locale == "ja");

    // Also verify LoadAuraSettings/LoadCustomShelves/LoadBacklogRibbons/LoadLibraryIndex recover .bak directly.
    const std::string settings2Path = dir + "/settings_direct.json";
    writeRaw(settings2Path + ".bak", validSettingsJson);
    writeRaw(settings2Path, "");
    aura::AuraSettings loadedCfg2;
    CHECK(LoadAuraSettings(loadedCfg2, settings2Path.c_str()));
    CHECK(loadedCfg2.themeId == "ocean");
    CHECK(loadedCfg2.depth3dPercent == 80);

    writeRaw(shelvesPath + ".bak", readRaw(shelvesPath));
    writeRaw(shelvesPath, "{broken");
    std::vector<aura::CustomShelf> loadedShelves;
    CHECK(LoadCustomShelves(loadedShelves, shelvesPath.c_str()));
    CHECK(!loadedShelves.empty() && loadedShelves.back().name == "RPGs");

    writeRaw(backlogPath + ".bak", readRaw(backlogPath));
    writeRaw(backlogPath, "{\"entries\": [");
    std::vector<TitleEntry> loadedRibbons = ctrl.State().library;
    for (auto& t : loadedRibbons) t.ribbon = aura::BacklogRibbon::None;
    CHECK(LoadBacklogRibbons(loadedRibbons, backlogPath.c_str()));
    CHECK(loadedRibbons[0].ribbon == aura::BacklogRibbon::Beaten);

    writeRaw(idxPath + ".bak", readRaw(idxPath));
    writeRaw(idxPath, "AIDX");
    loadedIdx.clear();
    CHECK(LoadLibraryIndex(idxPath, 0x87654321u, loadedIdx));
    CHECK(loadedIdx.size() == ctrl.State().library.size());

    // 3. All-corrupt generations return AURA_RECOVER_BLOCKED_CORRUPT without deleting evidence.
    const std::string corruptJsonPath = dir + "/all_corrupt.json";
    const std::string cDst = "{truncated";
    const std::string cBak = "not-json-at-all";
    const std::string cPart = "{\"unterminated\": \"abc";
    writeRaw(corruptJsonPath, cDst);
    writeRaw(corruptJsonPath + ".bak", cBak);
    writeRaw(corruptJsonPath + ".part", cPart);
    CHECK(aura_recover_atomic_file_validated(corruptJsonPath.c_str(), aura_validate_json_object_file, nullptr) ==
          AURA_RECOVER_BLOCKED_CORRUPT);
    CHECK(aura_fs_file_exists(corruptJsonPath.c_str()) && readRaw(corruptJsonPath) == cDst);
    CHECK(aura_fs_file_exists((corruptJsonPath + ".bak").c_str()) && readRaw(corruptJsonPath + ".bak") == cBak);
    CHECK(aura_fs_file_exists((corruptJsonPath + ".part").c_str()) && readRaw(corruptJsonPath + ".part") == cPart);

    aura::AuraSettings blockedCfg;
    CHECK(!LoadAuraSettings(blockedCfg, corruptJsonPath.c_str()));
    CHECK(aura_fs_file_exists(corruptJsonPath.c_str()));
    CHECK(aura_fs_file_exists((corruptJsonPath + ".bak").c_str()));
    CHECK(aura_fs_file_exists((corruptJsonPath + ".part").c_str()));

    std::vector<aura::CustomShelf> blockedShelves;
    CHECK(!LoadCustomShelves(blockedShelves, corruptJsonPath.c_str()));
    std::vector<TitleEntry> blockedRibbons = ctrl.State().library;
    CHECK(!LoadBacklogRibbons(blockedRibbons, corruptJsonPath.c_str()));

    const std::string corruptIdxPath = dir + "/all_corrupt_idx.bin";
    const std::string iDst = "BAD!";
    const std::string iBak = "AIDX1234";
    std::string iPart(16, '\0');
    iPart[0] = 'A'; iPart[1] = 'I'; iPart[2] = 'D'; iPart[3] = 'X';
    iPart[4] = 1;  // wrong AIDX version
    writeRaw(corruptIdxPath, iDst);
    writeRaw(corruptIdxPath + ".bak", iBak);
    writeRaw(corruptIdxPath + ".part", iPart);
    CHECK(!LoadLibraryIndex(corruptIdxPath, 0x87654321u, loadedIdx));
    CHECK(aura_fs_file_exists(corruptIdxPath.c_str()) && readRaw(corruptIdxPath) == iDst);
    CHECK(aura_fs_file_exists((corruptIdxPath + ".bak").c_str()) && readRaw(corruptIdxPath + ".bak") == iBak);
    CHECK(aura_fs_file_exists((corruptIdxPath + ".part").c_str()) && readRaw(corruptIdxPath + ".part") == iPart);

    aura::swap_detail::RemoveDirRecursive(dir);
    ++gPassed;
}

void Test3dsSwapWave2RecoveryAndPreLaunchGuards() {
    using namespace aura3ds;

    const std::string pidStr = std::to_string(static_cast<unsigned>(getpid()));
    const std::string sdRoot = "/tmp/aura_test_wave2_swap_" + pidStr;
    aura::swap_detail::RemoveDirRecursive(sdRoot);

    const uint64_t tid = 0x00040000000EC300ULL;
    const std::string tidHex = aura::FormatTitleId16Hex(tid);
    const std::vector<aura::SaveFileEntry> ownerSave{{"/main.dat", MakeBytes("OWNER_A_SAVE")}};
    const std::vector<aura::SaveFileEntry> aliceSave{{"/main.dat", MakeBytes("ALICE_B_SAVE")}};
    const std::vector<aura::SaveFileEntry> bobSave{{"/main.dat", MakeBytes("BOB_C_SAVE")}};
    const std::vector<aura::SaveFileEntry> extCSave{{"/main.dat", MakeBytes("EXTERNAL_THIRD_STATE_C")}};

    const std::string shaA = aura::ComputeSaveFingerprint(ownerSave);
    const std::string shaB = aura::ComputeSaveFingerprint(aliceSave);
    const std::string shaC = aura::ComputeSaveFingerprint(bobSave);

    Mock3dsSaveSwapHost host;
    host.archives.push_back({tid, {true, true, ownerSave}});

    aura::ProfilesManifest manifest;
    manifest.profiles.push_back(aura::DefaultOwnerProfile());
    aura::UserProfile alice = aura::DefaultOwnerProfile();
    alice.uid8 = "alice002";
    alice.displayName = "Alice";
    alice.isOwner = false;
    manifest.profiles.push_back(alice);
    aura::UserProfile bob = aura::DefaultOwnerProfile();
    bob.uid8 = "bob00003";
    bob.displayName = "Bob";
    bob.isOwner = false;
    manifest.profiles.push_back(bob);

    TitleEntry entry{};
    entry.titleId = tid;
    entry.mediaType = 1;
    entry.platform = PlatformKind::Ctr3ds;

    // Seed valid snapshots for A, B, C and set active owner = owner001 with live A.
    std::string seedErr;
    CHECK(aura::WriteSnapshotWithManifestAtomic(
        aura::Profile3dsTitleSaveDir(sdRoot, "owner001", tidHex),
        aura::Profile3dsTitleMetaFile(sdRoot, "owner001", tidHex),
        tidHex, ownerSave, shaA, seedErr));
    CHECK(aura::WriteSnapshotWithManifestAtomic(
        aura::Profile3dsTitleSaveDir(sdRoot, "alice002", tidHex),
        aura::Profile3dsTitleMetaFile(sdRoot, "alice002", tidHex),
        tidHex, aliceSave, shaB, seedErr));
    CHECK(aura::WriteSnapshotWithManifestAtomic(
        aura::Profile3dsTitleSaveDir(sdRoot, "bob00003", tidHex),
        aura::Profile3dsTitleMetaFile(sdRoot, "bob00003", tidHex),
        tidHex, bobSave, shaC, seedErr));
    CHECK(aura::SaveActiveSaveOwners(
        aura::ActiveSaveOwnersFile(sdRoot), {{tidHex, "owner001", shaA}}));

    // P0-01: Corrupt incoming snapshot manifest / unreadable snapshot aborts PrepareCtr3dsSaveBeforeLaunch
    // cleanly with zero archive clears/commits.
    {
        const std::string aliceMeta = aura::Profile3dsTitleMetaFile(sdRoot, "alice002", tidHex);
        const std::string validAliceMeta = aura::swap_detail::ReadTextFile(aliceMeta);
        CHECK(!validAliceMeta.empty());
        CHECK(aura_atomic_write_bytes(aliceMeta.c_str(), "{corrupt_meta", 13));

        manifest.activeUid = "alice002";
        aura::SwapResult swapRes;
        bool blockedByQuarantine = false;
        std::string err;
        const int writeBefore = host.writeAndCommitCalls;
        const int secBefore = host.deleteSecureValueCalls;

        CHECK(!PrepareCtr3dsSaveBeforeLaunch(
            sdRoot, host, entry, manifest, "20261215_130000", swapRes, blockedByQuarantine, err));
        CHECK(!blockedByQuarantine);
        CHECK(swapRes.outcome == aura::SwapOutcome::CorruptIncomingSnapshot);
        CHECK(!err.empty());
        CHECK(host.writeAndCommitCalls == writeBefore);
        CHECK(host.deleteSecureValueCalls == secBefore);
        CHECK(host.Find(tid)->files.size() == 1);
        CHECK(host.Find(tid)->files[0].data == MakeBytes("OWNER_A_SAVE"));
        CHECK(!aura_fs_file_exists(aura::SwapJournalFile(sdRoot).c_str()));

        // Restore valid Alice meta and test orphan .meta.json (unreadable/missing incoming dir).
        CHECK(aura_atomic_write_bytes(aliceMeta.c_str(), validAliceMeta.data(), validAliceMeta.size()));
        const std::string aliceDir = aura::Profile3dsTitleSaveDir(sdRoot, "alice002", tidHex);
        const std::string aliceBackupDir = aliceDir + "_tmp_test";
        CHECK(std::rename(aliceDir.c_str(), aliceBackupDir.c_str()) == 0);

        CHECK(!PrepareCtr3dsSaveBeforeLaunch(
            sdRoot, host, entry, manifest, "20261215_130100", swapRes, blockedByQuarantine, err));
        CHECK(!blockedByQuarantine);
        CHECK(swapRes.outcome == aura::SwapOutcome::CorruptIncomingSnapshot);
        CHECK(host.writeAndCommitCalls == writeBefore);
        CHECK(host.Find(tid)->files[0].data == MakeBytes("OWNER_A_SAVE"));
        CHECK(std::rename(aliceBackupDir.c_str(), aliceDir.c_str()) == 0);
    }

    // P0-02: Interrupted swap with external third state C blocks PrepareCtr3dsSaveBeforeLaunch
    // without overwriting live C or trusting pending launch session.
    {
        auto crash3 = aura::Swap3dsSaveProfile(
            sdRoot, host, tid, 1, "owner001", "alice002", "20261215_131000", 3);
        CHECK(crash3.outcome == aura::SwapOutcome::StepFailed);
        CHECK(aura_fs_file_exists(aura::SwapJournalFile(sdRoot).c_str()));
        CHECK(aura::RecordAuraCtrLaunchSession(sdRoot, tid, "owner001"));

        // External third state C appears in live archive during interrupted swap.
        host.Find(tid)->files = extCSave;

        manifest.activeUid = "alice002";
        aura::SwapResult swapRes;
        bool blockedByQuarantine = false;
        std::string err;
        const int writeBefore = host.writeAndCommitCalls;

        CHECK(!PrepareCtr3dsSaveBeforeLaunch(
            sdRoot, host, entry, manifest, "20261215_131100", swapRes, blockedByQuarantine, err));
        CHECK(swapRes.outcome == aura::SwapOutcome::BlockedByRecovery);
        CHECK(blockedByQuarantine);
        CHECK(!err.empty());
        CHECK(host.writeAndCommitCalls == writeBefore);
        CHECK(host.Find(tid)->files.size() == 1);
        CHECK(host.Find(tid)->files[0].data == MakeBytes("EXTERNAL_THIRD_STATE_C"));
        CHECK(aura_fs_file_exists(aura::SwapJournalFile(sdRoot).c_str()));
        CHECK(aura_fs_file_exists(aura::CtrLaunchSessionFile(sdRoot).c_str()));
        CHECK(!ScanQuarantinedSaves(sdRoot).empty());

        std::string recNote;
        CHECK(!RecoverInterrupted3dsSaveSwap(sdRoot, host, recNote));
        CHECK(!recNote.empty());
        CHECK(aura_fs_file_exists(aura::CtrLaunchSessionFile(sdRoot).c_str()));

        // Clean up P0-02 test artifacts to leave A live & owner001 active for P0-03.
        std::remove(aura::CtrLaunchSessionFile(sdRoot).c_str());
        std::remove(aura::SwapJournalFile(sdRoot).c_str());
        aura::swap_detail::RemoveDirRecursive(sdRoot + aura::ProfilePaths::QuarantineDir());
        aura::swap_detail::RemoveDirRecursive(aura::Profile3dsTitleSaveDir(sdRoot, "owner001", tidHex) + ".bak");
        std::remove((aura::Profile3dsTitleSaveDir(sdRoot, "owner001", tidHex) + ".bak.meta.json").c_str());
        host.Find(tid)->files = ownerSave;
        CHECK(aura::SaveActiveSaveOwners(aura::ActiveSaveOwnersFile(sdRoot), {{tidHex, "owner001", shaA}}));
    }

    // P0-03: Same-process retry immediately after Step 4 commit with stale owner
    // (A selected & third profile selected) preserves A intact.
    {
        // Case 3a: Step 4 committed A -> B, stale owner still says owner001, retry with A ("owner001") selected.
        auto crash4a = aura::Swap3dsSaveProfile(
            sdRoot, host, tid, 1, "owner001", "alice002", "20261215_132000", 4);
        CHECK(crash4a.outcome == aura::SwapOutcome::StepFailed);
        CHECK(host.Find(tid)->files[0].data == MakeBytes("ALICE_B_SAVE"));
        auto staleRec = LookupActive3dsSaveOwner(sdRoot, tid);
        CHECK(staleRec.has_value() && staleRec->ownerUid == "owner001");

        manifest.activeUid = "owner001";
        aura::SwapResult swapRes;
        bool blockedByQuarantine = false;
        std::string err;
        CHECK(PrepareCtr3dsSaveBeforeLaunch(
            sdRoot, host, entry, manifest, "20261215_132100", swapRes, blockedByQuarantine, err));
        CHECK(!blockedByQuarantine);
        CHECK(swapRes.outcome == aura::SwapOutcome::Swapped);
        CHECK(swapRes.outgoingUid == "alice002");
        CHECK(swapRes.incomingUid == "owner001");
        CHECK(host.Find(tid)->files.size() == 1);
        CHECK(host.Find(tid)->files[0].data == MakeBytes("OWNER_A_SAVE"));
        auto postRec = LookupActive3dsSaveOwner(sdRoot, tid);
        CHECK(postRec.has_value() && postRec->ownerUid == "owner001");

        std::vector<aura::SaveFileEntry> aliceSnap;
        std::string snapSha, snapErr;
        CHECK(aura::LoadProfileSnapshotStrict(sdRoot, "alice002", tidHex, aliceSnap, snapSha, snapErr) ==
              aura::ProfileSnapshotState::Valid);
        CHECK(snapSha == shaB);

        // Case 3b: Step 4 committed A -> B, stale owner still says owner001, retry with third profile ("bob00003") selected.
        auto crash4b = aura::Swap3dsSaveProfile(
            sdRoot, host, tid, 1, "owner001", "alice002", "20261215_133000", 4);
        CHECK(crash4b.outcome == aura::SwapOutcome::StepFailed);
        CHECK(host.Find(tid)->files[0].data == MakeBytes("ALICE_B_SAVE"));
        staleRec = LookupActive3dsSaveOwner(sdRoot, tid);
        CHECK(staleRec.has_value() && staleRec->ownerUid == "owner001");

        manifest.activeUid = "bob00003";
        CHECK(PrepareCtr3dsSaveBeforeLaunch(
            sdRoot, host, entry, manifest, "20261215_133100", swapRes, blockedByQuarantine, err));
        CHECK(!blockedByQuarantine);
        CHECK(swapRes.outcome == aura::SwapOutcome::Swapped);
        CHECK(swapRes.outgoingUid == "alice002");
        CHECK(swapRes.incomingUid == "bob00003");
        CHECK(host.Find(tid)->files.size() == 1);
        CHECK(host.Find(tid)->files[0].data == MakeBytes("BOB_C_SAVE"));
        postRec = LookupActive3dsSaveOwner(sdRoot, tid);
        CHECK(postRec.has_value() && postRec->ownerUid == "bob00003");

        // Verify A's snapshot was NOT overwritten by Alice's live save during the retry!
        std::vector<aura::SaveFileEntry> ownerSnap;
        CHECK(aura::LoadProfileSnapshotStrict(sdRoot, "owner001", tidHex, ownerSnap, snapSha, snapErr) ==
              aura::ProfileSnapshotState::Valid);
        CHECK(snapSha == shaA);
        CHECK(aura::LoadProfileSnapshotStrict(sdRoot, "alice002", tidHex, aliceSnap, snapSha, snapErr) ==
              aura::ProfileSnapshotState::Valid);
        CHECK(snapSha == shaB);
    }

    aura::swap_detail::RemoveDirRecursive(sdRoot);
    ++gPassed;
}

void TestWave3SelectionModalsSafeguardsConsentAndManifestGuard() {
    using namespace aura3ds;

    const std::string pidStr = std::to_string(static_cast<unsigned>(getpid()));

    // 1. P0-05 & P1-16 & P3-03: Selection safety, modal blocking & immutable target invalidation
    {
        AuraController ctrl;
        std::vector<TitleEntry> lib20;
        for (int i = 0; i < 20; ++i) {
            TitleEntry t;
            t.titleId = 0x0004000000200000ULL + static_cast<uint64_t>(i);
            t.mediaType = 1;
            t.platform = PlatformKind::Ctr3ds;
            t.name = "Game " + std::to_string(i);
            lib20.push_back(std::move(t));
        }
        ctrl.SetLibrary(lib20);
        ctrl.SelectFilteredIndex(15);
        CHECK(ctrl.SelectedTitle() && ctrl.SelectedTitle()->name == "Game 15");

        // Shrink library sharply; SetLibrary must not read stale filteredIndices out-of-bounds
        std::vector<TitleEntry> lib3(lib20.begin(), lib20.begin() + 3);
        ctrl.SetLibrary(std::move(lib3));
        CHECK(ctrl.SelectedTitle() && ctrl.SelectedTitle()->name == "Game 0");

        // Preserve matching DS ROM by ndsPath when titleId==0 across SetLibrary reorder
        TitleEntry dsA{};
        dsA.titleId = 0;
        dsA.mediaType = 1;
        dsA.platform = PlatformKind::NdsSd;
        dsA.name = "Chrono";
        dsA.ndsPath = "/roms/nds/chrono_a.nds";
        TitleEntry dsB = dsA;
        dsB.ndsPath = "/roms/nds/chrono_b.nds";
        ctrl.SetLibrary({dsA, dsB});
        ctrl.SelectFilteredIndex(1);
        CHECK(ctrl.SelectedTitle() && ctrl.SelectedTitle()->ndsPath == "/roms/nds/chrono_b.nds");
        ctrl.SetLibrary({dsB, dsA});
        CHECK(ctrl.SelectedTitle() && ctrl.SelectedTitle()->ndsPath == "/roms/nds/chrono_b.nds");

        // Bounds checks defend against corrupted filteredIndices directly
        ctrl.State().filteredIndices.push_back(999);
        ctrl.State().selectedFilteredIdx = ctrl.State().filteredIndices.size() - 1;
        CHECK(ctrl.SelectedTitle() == nullptr);
        CHECK(ctrl.SelectedTitleMutable() == nullptr);
        ctrl.SetLibrary({dsA, dsB});

        // HasBlockingModal & invalidation across navigation/filter/search
        CHECK(!ctrl.State().HasBlockingModal());
        AuraAppState::PendingUninstallTarget uTgt;
        uTgt.titleId = 0;
        uTgt.mediaType = 1;
        uTgt.platform = PlatformKind::NdsSd;
        uTgt.name = dsA.name;
        uTgt.ndsPath = dsA.ndsPath;
        ctrl.State().pendingUninstallConfirm = uTgt;
        RestorePreview rp;
        rp.valid = true;
        ctrl.State().pendingRestoreConfirm = rp;
        CHECK(ctrl.State().HasBlockingModal());
        CHECK(!ctrl.RequestLaunchSelected());  // Must refuse launch while blocking modal is active

        ctrl.MoveSelection(1);
        CHECK(!ctrl.State().pendingUninstallConfirm.has_value());
        CHECK(!ctrl.State().pendingRestoreConfirm.has_value());

        ctrl.State().pendingUninstallConfirm = uTgt;
        ctrl.State().pendingRestoreConfirm = rp;
        ctrl.SetFilter(FilterMode::OnlyDs);
        CHECK(!ctrl.State().pendingUninstallConfirm.has_value());
        CHECK(!ctrl.State().pendingRestoreConfirm.has_value());

        ctrl.State().pendingUninstallConfirm = uTgt;
        ctrl.State().pendingRestoreConfirm = rp;
        ctrl.SetSearchQuery("chrono");
        CHECK(!ctrl.State().pendingUninstallConfirm.has_value());
        CHECK(!ctrl.State().pendingRestoreConfirm.has_value());

        ctrl.State().pendingSharedLaunchConsent = PendingSharedLaunchConsent{dsA, "Owner", "Shared"};
        CHECK(ctrl.State().HasBlockingModal());
        ctrl.GoBack();
        CHECK(!ctrl.State().pendingSharedLaunchConsent.has_value());
    }

    // 2. P0-06: ListSaveBackupsForDir filtering, manifest verification & safe restore safeguards
    {
        const std::string sdRoot = "/tmp/aura_test_p006_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(sdRoot);
        aura::swap_detail::EnsureDirTree(sdRoot);

        // Skip *.part, *.bak, *.incoming, and ._* in ListSaveBackupsForDir
        const std::string listRoot = sdRoot + "/backups";
        aura::swap_detail::EnsureDirTree(listRoot + "/20261215_real");
        aura::swap_detail::EnsureDirTree(listRoot + "/20261215_real.part");
        aura::swap_detail::EnsureDirTree(listRoot + "/20261215_real.bak");
        aura::swap_detail::EnsureDirTree(listRoot + "/20261215_real.incoming");
        aura::swap_detail::EnsureDirTree(listRoot + "/._hidden");
        CHECK(aura_atomic_write_bytes((listRoot + "/20261215_real/main.dat").c_str(), "OK", 2));
        CHECK(aura_atomic_write_bytes((listRoot + "/20261215_real.part/main.dat").c_str(), "PART", 4));
        CHECK(aura_atomic_write_bytes((listRoot + "/20261215_real.bak/main.dat").c_str(), "BAK", 3));
        CHECK(aura_atomic_write_bytes((listRoot + "/20261215_real.incoming/main.dat").c_str(), "INC", 3));
        auto listed = ListSaveBackupsForDir(listRoot, false);
        CHECK(listed.size() == 1 && listed[0].snapshotName == "20261215_real");

        const uint64_t tid = 0x00040000000EC300ULL;
        const std::string tidHex = aura::FormatTitleId16Hex(tid);
        TitleEntry ctrEntry{};
        ctrEntry.titleId = tid;
        ctrEntry.mediaType = 1;
        ctrEntry.platform = PlatformKind::Ctr3ds;
        ctrEntry.name = "Zelda ALBW";

        const std::vector<aura::SaveFileEntry> snapFiles{{"/main.dat", MakeBytes("BACKUP_V1")}};
        const std::vector<aura::SaveFileEntry> liveOldFiles{{"/main.dat", MakeBytes("LIVE_BEFORE")}};
        const std::string snapSha = aura::ComputeSaveFingerprint(snapFiles);
        const std::string snapDir = sdRoot + "/snap_good";
        const std::string snapMeta = snapDir + ".meta.json";
        std::string writeErr;
        CHECK(aura::WriteSnapshotWithManifestAtomic(snapDir, snapMeta, tidHex, snapFiles, snapSha, writeErr));

        RestorePreview goodPrev = BuildRestorePreviewFromDir(ctrEntry, snapDir, false, "alice002", false);
        CHECK(goodPrev.valid);
        CHECK(goodPrev.targetTitleId == tid);
        CHECK(goodPrev.targetMediaType == 1);
        CHECK(goodPrev.targetProfileUid == "alice002");
        CHECK(!goodPrev.targetProfileIsOwner);
        CHECK(goodPrev.expectedSha256 == snapSha);

        // Corrupt .meta.json must reject preview
        const std::string savedMeta = aura::swap_detail::ReadTextFile(snapMeta);
        CHECK(aura_atomic_write_bytes(snapMeta.c_str(), "{corrupt", 8));
        RestorePreview badMetaPrev = BuildRestorePreviewFromDir(ctrEntry, snapDir, false, "alice002", false);
        CHECK(!badMetaPrev.valid);
        CHECK(aura_atomic_write_bytes(snapMeta.c_str(), savedMeta.data(), savedMeta.size()));

        // ExtData preview rejected
        RestorePreview extPrev = BuildRestorePreviewFromDir(ctrEntry, snapDir, true, "alice002", false);
        CHECK(!extPrev.valid);

        Mock3dsSaveSwapHost host;
        host.archives.push_back({tid, {true, true, liveOldFiles}});

        std::string safetyOut, rstErr;
        const std::string safetyDir = sdRoot + "/safety_auto";

        // Reject immutable target mismatch
        TitleEntry otherEntry = ctrEntry;
        otherEntry.titleId = 0x0004000000086300ULL;
        CHECK(!RestoreTitleSaveWithSafetyBackupHost(sdRoot, host, otherEntry, goodPrev, safetyDir, safetyOut, rstErr));

        // Reject Slot-1 cart / MEDIATYPE_GAME_CARD
        TitleEntry cartEntry = ctrEntry;
        cartEntry.platform = PlatformKind::Slot1Cart;
        cartEntry.mediaType = 2;
        RestorePreview cartPrev = BuildRestorePreviewFromDir(cartEntry, snapDir, false, "owner001", true);
        CHECK(!RestoreTitleSaveWithSafetyBackupHost(sdRoot, host, cartEntry, cartPrev, safetyDir, safetyOut, rstErr));

        // Reject duplicateData == false
        host.Find(tid)->duplicateData = false;
        CHECK(!RestoreTitleSaveWithSafetyBackupHost(sdRoot, host, ctrEntry, goodPrev, safetyDir, safetyOut, rstErr));
        host.Find(tid)->duplicateData = true;

        // Reject uninitialized save archive
        host.Find(tid)->initialized = false;
        CHECK(!RestoreTitleSaveWithSafetyBackupHost(sdRoot, host, ctrEntry, goodPrev, safetyDir, safetyOut, rstErr));
        host.Find(tid)->initialized = true;

        // Full verified restore: safety backup + single commit + live SHA verify + secure value delete + owner update
        const int secBefore = host.deleteSecureValueCalls;
        CHECK(RestoreTitleSaveWithSafetyBackupHost(sdRoot, host, ctrEntry, goodPrev, safetyDir, safetyOut, rstErr));
        CHECK(safetyOut == safetyDir);
        CHECK(host.Find(tid)->files.size() == 1 && host.Find(tid)->files[0].data == MakeBytes("BACKUP_V1"));
        CHECK(host.deleteSecureValueCalls == secBefore + 1);
        auto ownerRec = LookupActive3dsSaveOwner(sdRoot, tid);
        CHECK(ownerRec.has_value() && ownerRec->ownerUid == "alice002" && ownerRec->sha256Hex == snapSha);
        std::vector<aura::SaveFileEntry> safetyCollected;
        CHECK(aura::CollectSdSaveTree(safetyDir, "", safetyCollected));
        CHECK(aura::ComputeSaveFingerprint(safetyCollected) == aura::ComputeSaveFingerprint(liveOldFiles));

        // NdsSd non-owner restore uses targetProfileUid & targetProfileIsOwner
        TitleEntry dsEntry{};
        dsEntry.platform = PlatformKind::NdsSd;
        dsEntry.mediaType = 1;
        dsEntry.name = "Chrono DS";
        dsEntry.productCode = "NTR-YQUE";
        dsEntry.ndsPath = "/roms/nds/Chrono.nds";
        char ownerSavRel[192]{}, aliceSavRel[192]{};
        CHECK(aura_resolve_effective_ds_sav_path(true, "owner001", "NTR-YQUE", dsEntry.ndsPath.c_str(), ownerSavRel, sizeof(ownerSavRel)));
        CHECK(aura_resolve_effective_ds_sav_path(false, "alice002", "NTR-YQUE", dsEntry.ndsPath.c_str(), aliceSavRel, sizeof(aliceSavRel)));
        const std::string ownerSavPath = JoinProfileSdPath(sdRoot, ownerSavRel);
        const std::string aliceSavPath = JoinProfileSdPath(sdRoot, aliceSavRel);
        aura::swap_detail::EnsureDirTree(ownerSavPath.substr(0, ownerSavPath.find_last_of('/')));
        aura::swap_detail::EnsureDirTree(aliceSavPath.substr(0, aliceSavPath.find_last_of('/')));
        CHECK(aura_atomic_write_bytes(ownerSavPath.c_str(), "OWNER_DS", 8));
        CHECK(aura_atomic_write_bytes(aliceSavPath.c_str(), "ALICE_DS_OLD", 12));

        const std::string dsSnapDir = sdRoot + "/ds_snap";
        aura::swap_detail::EnsureDirTree(dsSnapDir);
        CHECK(aura_atomic_write_bytes((dsSnapDir + "/game.sav").c_str(), "ALICE_DS_NEW", 12));
        RestorePreview dsPrevBlocked = BuildRestorePreviewFromDir(dsEntry, dsSnapDir, false, "alice002", false, false);
        CHECK(!dsPrevBlocked.valid);
        CHECK(dsPrevBlocked.requiresExternalImportOptIn);
        RestorePreview dsPrev = BuildRestorePreviewFromDir(dsEntry, dsSnapDir, false, "alice002", false, true);
        CHECK(dsPrev.valid);
        CHECK(!dsPrev.manifestVerified);
        std::string dsSafetyOut, dsErr;
        CHECK(RestoreTitleSaveWithSafetyBackupHost(sdRoot, host, dsEntry, dsPrev, sdRoot + "/ds_safety", dsSafetyOut, dsErr));
        CHECK(!dsSafetyOut.empty());
        CHECK(aura::swap_detail::ReadTextFile(aliceSavPath) == "ALICE_DS_NEW");
        CHECK(aura::swap_detail::ReadTextFile(ownerSavPath) == "OWNER_DS");

        aura::swap_detail::RemoveDirRecursive(sdRoot);
    }

    // 3. P1-02, P3-02, P1-01: Eligibility separation, informed shared-save consent & launch session arming
    {
        const std::string sdRoot = "/tmp/aura_test_p102_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(sdRoot);

        class DetailedProbeHost final : public aura::ISaveSwapHost {
        public:
            bool returnStorageError = false;
            bool returnUninitialized = false;
            bool duplicateData = true;
            std::vector<aura::SaveFileEntry> files{{"/save.bin", MakeBytes("DATA")}};

            bool CheckTitleEligibleAndDuplicateData(
                uint64_t, uint8_t, bool& outDup, std::string& outErr) override {
                outDup = false;
                if (returnStorageError) {
                    outErr = "Save archive access error (0xC9204400)";
                    return false;
                }
                if (returnUninitialized) {
                    outErr = "Title has no initialized User SaveData archive";
                    return false;
                }
                outDup = duplicateData;
                return true;
            }
            bool ExportLiveSaveFiles(uint64_t, uint8_t, std::vector<aura::SaveFileEntry>& out, std::string&) override {
                out = files;
                return true;
            }
            bool WriteAndCommitLiveSaveFiles(uint64_t, uint8_t, const std::vector<aura::SaveFileEntry>& f, std::string&) override {
                files = f;
                return true;
            }
            bool DeleteSdSecureValue(uint64_t, std::string&) override { return true; }
        } probeHost;

        aura::ProfilesManifest manifest;
        manifest.profiles.push_back(aura::DefaultOwnerProfile());
        aura::UserProfile alice = aura::DefaultOwnerProfile();
        alice.uid8 = "alice002";
        alice.displayName = "Alice";
        alice.isOwner = false;
        manifest.profiles.push_back(alice);
        manifest.activeUid = "alice002";

        TitleEntry sdCtr{};
        sdCtr.titleId = 0x00040000000EC300ULL;
        sdCtr.mediaType = 1;
        sdCtr.platform = PlatformKind::Ctr3ds;
        sdCtr.name = "Test CTR";

        // AccessOrStorageError vs UninitializedSave separation & hard-block
        probeHost.returnStorageError = true;
        CHECK(QuerySelectedCtrSaveInfo(sdRoot, &probeHost, sdCtr, manifest).status == CtrSaveSwapStatus::AccessOrStorageError);
        aura::SwapResult sr;
        bool bq = false, nsc = false;
        std::string ownerDisp, reason, err;
        CHECK(!PrepareCtr3dsSaveBeforeLaunch(sdRoot, probeHost, sdCtr, manifest, "20261215_140000", true, sr, bq, nsc, ownerDisp, reason, err));
        CHECK(!nsc);  // Hard-block even with sharedLaunchConsented=true!
        probeHost.returnStorageError = false;

        // UninitializedSave -> needs consent for non-owner, allowed once consented
        probeHost.returnUninitialized = true;
        CHECK(QuerySelectedCtrSaveInfo(sdRoot, &probeHost, sdCtr, manifest).status == CtrSaveSwapStatus::UninitializedSave);
        CHECK(!PrepareCtr3dsSaveBeforeLaunch(sdRoot, probeHost, sdCtr, manifest, "20261215_140000", false, sr, bq, nsc, ownerDisp, reason, err));
        CHECK(nsc && ownerDisp == "Owner" && !reason.empty());
        CHECK(PrepareCtr3dsSaveBeforeLaunch(sdRoot, probeHost, sdCtr, manifest, "20261215_140000", true, sr, bq, nsc, ownerDisp, reason, err));
        probeHost.returnUninitialized = false;

        // DuplicateUnsupported -> needs consent for non-owner, allowed once consented
        probeHost.duplicateData = false;
        CHECK(QuerySelectedCtrSaveInfo(sdRoot, &probeHost, sdCtr, manifest).status == CtrSaveSwapStatus::DuplicateUnsupported);
        CHECK(!PrepareCtr3dsSaveBeforeLaunch(sdRoot, probeHost, sdCtr, manifest, "20261215_140000", false, sr, bq, nsc, ownerDisp, reason, err));
        CHECK(nsc && ownerDisp == "Owner" && reason.find("duplicateData") != std::string::npos);
        CHECK(PrepareCtr3dsSaveBeforeLaunch(sdRoot, probeHost, sdCtr, manifest, "20261215_140000", true, sr, bq, nsc, ownerDisp, reason, err));
        probeHost.duplicateData = true;

        // Cart / NAND / Homebrew require shared consent for non-owner, allowed when consented or Owner
        TitleEntry cart{};
        cart.titleId = 0x000400000011C500ULL;
        cart.mediaType = 2;
        cart.platform = PlatformKind::Slot1Cart;
        CHECK(!PrepareCtr3dsSaveBeforeLaunch(sdRoot, probeHost, cart, manifest, "20261215_140000", false, sr, bq, nsc, ownerDisp, reason, err));
        CHECK(nsc && ownerDisp == "Owner" && !reason.empty());
        CHECK(PrepareCtr3dsSaveBeforeLaunch(sdRoot, probeHost, cart, manifest, "20261215_140000", true, sr, bq, nsc, ownerDisp, reason, err));
        manifest.activeUid = "owner001";
        CHECK(PrepareCtr3dsSaveBeforeLaunch(sdRoot, probeHost, cart, manifest, "20261215_140000", false, sr, bq, nsc, ownerDisp, reason, err));
        manifest.activeUid = "alice002";

        // P1-01: Unarmed CTR launch session is NOT trusted; armed session with matching previousSha256 IS trusted
        const std::string tidHex = aura::FormatTitleId16Hex(sdCtr.titleId);
        const std::string sha1 = aura::ComputeSaveFingerprint(probeHost.files);
        CHECK(aura::SaveActiveSaveOwners(aura::ActiveSaveOwnersFile(sdRoot), {{tidHex, "alice002", sha1}}));
        CHECK(aura::RecordAuraCtrLaunchSession(sdRoot, sdCtr.titleId, "alice002", sha1, 1765800000ULL, false));
        probeHost.files = {{"/save.bin", MakeBytes("UNARMED_CHANGE")}};
        CHECK(!aura::ConsumeAndTrustPendingCtrLaunchSession(sdRoot, probeHost));
        CHECK(LookupActive3dsSaveOwner(sdRoot, sdCtr.titleId)->sha256Hex == sha1);

        CHECK(aura::RecordAuraCtrLaunchSession(sdRoot, sdCtr.titleId, "alice002", sha1, 1765800000ULL, false));
        CHECK(aura::ArmAuraCtrLaunchSession(sdRoot, sdCtr.titleId));
        probeHost.files = {{"/save.bin", MakeBytes("ARMED_CHANGE")}};
        CHECK(aura::ConsumeAndTrustPendingCtrLaunchSession(sdRoot, probeHost));
        CHECK(LookupActive3dsSaveOwner(sdRoot, sdCtr.titleId)->sha256Hex == aura::ComputeSaveFingerprint(probeHost.files));

        aura::swap_detail::RemoveDirRecursive(sdRoot);
    }

    // 4. P1-09: Corrupt profiles.json manifest returns CorruptOrUnsupported & preserves evidence untouched
    {
        const std::string sdRoot = "/tmp/aura_test_p109_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(sdRoot);
        const std::string mPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::ManifestPath());
        aura::swap_detail::EnsureDirTree(mPath.substr(0, mPath.find_last_of('/')));

        const std::string corruptBytes = "{ \"schemaVersion\": 1, \"profiles\": [ BROKEN ";
        CHECK(aura_atomic_write_bytes(mPath.c_str(), corruptBytes.data(), corruptBytes.size()));

        aura::ProfilesManifest loaded;
        CHECK(LoadProfilesManifest(sdRoot, loaded) == aura::ManifestLoadStatus::CorruptOrUnsupported);
        CHECK(loaded.profiles.size() == 1 && loaded.profiles[0].isOwner);
        CHECK(aura::swap_detail::ReadTextFile(mPath) == corruptBytes);

        // Valid .bak beside truncated primary recovers cleanly as Loaded
        aura::ProfilesManifest validManifest;
        validManifest.profiles.push_back(aura::DefaultOwnerProfile());
        aura::UserProfile bob = aura::DefaultOwnerProfile();
        bob.uid8 = "bob00002";
        bob.displayName = "Bob";
        bob.isOwner = false;
        validManifest.profiles.push_back(bob);
        validManifest.activeUid = "owner001";
        const std::string validJson = aura::SerializeProfilesManifestJson(validManifest);
        {
            std::ofstream ofsBak(mPath + ".bak", std::ios::binary | std::ios::trunc);
            ofsBak.write(validJson.data(), static_cast<std::streamsize>(validJson.size()));
            std::ofstream ofsTrunc(mPath, std::ios::binary | std::ios::trunc);
            ofsTrunc << "{trunc";
        }

        aura::ProfilesManifest recovered;
        CHECK(LoadProfilesManifest(sdRoot, recovered) == aura::ManifestLoadStatus::Loaded);
        CHECK(recovered.profiles.size() == 2 && recovered.profiles[1].uid8 == "bob00002");

        aura::swap_detail::RemoveDirRecursive(sdRoot);
    }

    ++gPassed;
}

void TestWave4SaveIdentityTransferAndBootstrapTx() {
    using namespace aura3ds;
    const std::string pidStr = std::to_string(static_cast<unsigned>(getpid()));

    // 1. P0-10: Canonical DS save identity across NTR-AMCE / AMCE and sdmc:/ / slash variants
    {
        char savA[256]{}, savB[256]{}, savC[256]{}, effA[256]{};
        CHECK(aura_resolve_save(false, "alice002", "NTR-AMCE", "sdmc:/roms/nds/Mario Kart DS.nds", savA, sizeof(savA)));
        CHECK(aura_resolve_save(false, "alice002", "AMCE", "/roms/nds/Mario Kart DS.nds", savB, sizeof(savB)));
        CHECK(aura_resolve_save(false, "alice002", "NTR-AMCE", "sdmc:\\roms\\nds\\Mario Kart DS.nds", savC, sizeof(savC)));
        CHECK(aura_resolve_effective_ds_sav_path(
            false, "alice002", "NTR-AMCE", "sdmc:/roms/nds/Mario Kart DS.nds", effA, sizeof(effA)));

        const std::string expected = "/_aura/p/alice002/nds/AMCE_e96525d0.sav";
        CHECK(std::string(savA) == expected);
        CHECK(std::string(savB) == expected);
        CHECK(std::string(savC) == expected);
        CHECK(std::string(effA) == expected);

        TitleEntry mkds{};
        mkds.platform = PlatformKind::NdsSd;
        mkds.mediaType = 1;
        mkds.name = "Mario Kart DS";
        mkds.productCode = "NTR-AMCE";
        mkds.ndsPath = "sdmc:/roms/nds/Mario Kart DS.nds";
        const std::string ini = AuraController::BuildNdsBootstrapIni(mkds, false, false, "alice002");
        CHECK(ini.find("NDS_PATH = sd:/roms/nds/Mario Kart DS.nds\n") != std::string::npos);
        CHECK(ini.find("SAV_PATH = sd:/_aura/p/alice002/nds/AMCE_e96525d0.sav\n") != std::string::npos);
    }

    // 2. P0-11: TransferSelectedDsSaveToNextProfile archives newer dst to .prev_<time>.sav, verifies dst before move removal,
    //    migrates legacy CRC-8 source saves, and PrepareLatestRestorePreview / BackupTitleSaveAndExtData honor activeUid
    {
        const std::string sdRoot = "/tmp/aura_test_wave4_p011_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(sdRoot);

        AuraController ctrl;
        aura::ProfilesManifest manifest;
        manifest.profiles.push_back(aura::DefaultOwnerProfile());
        aura::UserProfile alice = aura::DefaultOwnerProfile();
        alice.uid8 = "alice002";
        alice.displayName = "Alice";
        alice.isOwner = false;
        manifest.profiles.push_back(alice);
        manifest.activeUid = "owner001";
        ctrl.LoadProfiles(manifest);
        ctrl.State().profileSdRoot = sdRoot;

        TitleEntry mkds{};
        mkds.platform = PlatformKind::NdsSd;
        mkds.mediaType = 1;
        mkds.name = "Mario Kart DS";
        mkds.productCode = "NTR-AMCE";
        mkds.ndsPath = "/roms/nds/Mario Kart DS.nds";
        ctrl.SetLibrary({mkds});

        char ownerRel[256]{}, aliceRel[256]{};
        CHECK(aura_resolve_effective_ds_sav_path(true, "owner001", "NTR-AMCE", mkds.ndsPath.c_str(), ownerRel, sizeof(ownerRel)));
        CHECK(aura_resolve_effective_ds_sav_path(false, "alice002", "NTR-AMCE", mkds.ndsPath.c_str(), aliceRel, sizeof(aliceRel)));
        const std::string ownerFull = JoinProfileSdPath(sdRoot, ownerRel);
        const std::string aliceFull = JoinProfileSdPath(sdRoot, aliceRel);
        auto previousSaves = [&]() {
            std::vector<std::string> backups;
            const auto prefix = std::filesystem::path(aliceFull).stem().string() + ".prev_";
            for (const auto& path : std::filesystem::directory_iterator(std::filesystem::path(aliceFull).parent_path())) {
                if (path.path().filename().string().starts_with(prefix)) {
                    backups.push_back(aura::swap_detail::ReadTextFile(path.path().string()));
                }
            }
            std::sort(backups.begin(), backups.end());
            return backups;
        };

        aura::swap_detail::EnsureDirTree(ownerFull.substr(0, ownerFull.find_last_of('/')));
        aura::swap_detail::EnsureDirTree(aliceFull.substr(0, aliceFull.find_last_of('/')));
        CHECK(aura_atomic_write_bytes(ownerFull.c_str(), "OWNER_V1", 8));
        CHECK(aura_atomic_write_bytes(aliceFull.c_str(), "ALICE_NEWER_SAVE", 16));

        // Copy: archives Alice's existing different .sav to <dst>.prev_<time>.sav before replacing
        CHECK(ctrl.TransferSelectedDsSaveToNextProfile(false));
        CHECK(aura_fs_file_exists(ownerFull.c_str()));
        CHECK(aura::swap_detail::ReadTextFile(ownerFull) == "OWNER_V1");
        CHECK(aura::swap_detail::ReadTextFile(aliceFull) == "OWNER_V1");
        CHECK(previousSaves() == std::vector<std::string>{"ALICE_NEWER_SAVE"});

        // Move: archives Alice's existing .sav to .prev_<time>.sav, verifies destination, and removes source
        CHECK(aura_atomic_write_bytes(ownerFull.c_str(), "OWNER_V2_MOVE", 13));
        CHECK(aura_atomic_write_bytes(aliceFull.c_str(), "ALICE_PRE_MOVE", 14));
        CHECK(ctrl.TransferSelectedDsSaveToNextProfile(true));
        CHECK(!aura_fs_file_exists(ownerFull.c_str()));
        CHECK(aura::swap_detail::ReadTextFile(aliceFull) == "OWNER_V2_MOVE");
        CHECK((previousSaves() == std::vector<std::string>{"ALICE_NEWER_SAVE","ALICE_PRE_MOVE"}));

        // Legacy CRC-8 source migration when canonical FNV-32 source does not exist
        std::remove(aliceFull.c_str());

        char legacyRel[256]{};
        CHECK(aura_resolve_legacy_crc8_save("alice002", "NTR-AMCE", mkds.ndsPath.c_str(), legacyRel, sizeof(legacyRel)));
        const std::string legacyFull = JoinProfileSdPath(sdRoot, legacyRel);
        CHECK(aura_atomic_write_bytes(legacyFull.c_str(), "LEGACY_CRC8_DATA", 16));
        std::string xferErr;
        CHECK(ctrl.CopyOrMoveDsSaveBetweenProfiles(mkds, "alice002", "owner001", true, xferErr));
        CHECK(!aura_fs_file_exists(legacyFull.c_str()));
        CHECK(aura::swap_detail::ReadTextFile(ownerFull) == "LEGACY_CRC8_DATA");

        // PrepareLatestRestorePreview & BackupTitleSaveAndExtData do not hardcode owner001
        RestorePreview nonOwnerPrev = PrepareLatestRestorePreview(mkds, "alice002", false);
        CHECK(nonOwnerPrev.targetProfileUid == "alice002");
        CHECK(!nonOwnerPrev.targetProfileIsOwner);

        std::string savedDir, bakErr;
        TitleEntry ctrCheck{};
        ctrCheck.titleId = 0x00040000000EC300ULL;
        ctrCheck.mediaType = 1;
        ctrCheck.platform = PlatformKind::Ctr3ds;
        CHECK(!BackupTitleSaveAndExtData(ctrCheck, "slot1", savedDir, bakErr, "alice002", false));
        CHECK(bakErr == "Live 3DS Save backup requires 3DS hardware");

        aura::swap_detail::RemoveDirRecursive(sdRoot);
    }

    // 3. P1-04: StageNdsBootstrapIniTx / RestoreNdsBootstrapIniTx preserves external edits and aborts on staging failure
    {
        const std::string sdRoot = "/tmp/aura_test_wave4_p104_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(sdRoot);
        aura::swap_detail::EnsureDirTree(sdRoot + "/_aura/backups");
        aura::swap_detail::EnsureDirTree(sdRoot + "/_nds");

        const std::string pendingIni = sdRoot + "/_aura/nds-bootstrap.ini";
        const std::string globalIni = sdRoot + "/_nds/nds-bootstrap.ini";
        const std::string backupIni = sdRoot + "/_aura/backups/nds-bootstrap.ini.bak";
        const std::string txJson = sdRoot + "/_aura/backups/nds-bootstrap.tx.json";

        // 3a. Staging failure (missing pending ini) aborts cleanly and keeps globalIni untouched
        const std::string origIni = "[NDS-BOOTSTRAP]\nSAV_PATH = sd:/roms/nds/Original.sav\n";
        CHECK(aura_atomic_write_bytes(globalIni.c_str(), origIni.data(), origIni.size()));
        std::string txErr;
        CHECK(!aura::StageNdsBootstrapIniTx(pendingIni, globalIni, backupIni, txJson, "twlbridge", txErr));
        CHECK(!txErr.empty());
        CHECK(aura::swap_detail::ReadTextFile(globalIni) == origIni);
        CHECK(!aura_fs_file_exists(txJson.c_str()));

        // 3b. Successful staging + clean restore
        const std::string stagedIni = "[NDS-BOOTSTRAP]\nSAV_PATH = sd:/_aura/p/alice002/nds/AMCE_e96525d0.sav\n";
        CHECK(aura_atomic_write_bytes(pendingIni.c_str(), stagedIni.data(), stagedIni.size()));
        CHECK(aura::StageNdsBootstrapIniTx(pendingIni, globalIni, backupIni, txJson, "twlbridge", txErr));
        CHECK(!aura_fs_file_exists(pendingIni.c_str()));
        CHECK(aura::swap_detail::ReadTextFile(globalIni) == stagedIni);
        CHECK(aura::swap_detail::ReadTextFile(backupIni) == origIni);
        CHECK(aura_fs_file_exists(txJson.c_str()));

        CHECK(aura::RestoreNdsBootstrapIniTx(globalIni, backupIni, txJson) ==
              aura::BootstrapRestoreStatus::RestoredOriginal);
        CHECK(aura::swap_detail::ReadTextFile(globalIni) == origIni);
        CHECK(!aura_fs_file_exists(backupIni.c_str()));
        CHECK(!aura_fs_file_exists(txJson.c_str()));

        // 3c. External edit (e.g. TWiLight Menu++) after staging is preserved by RestoreNdsBootstrapIniTx
        CHECK(aura_atomic_write_bytes(pendingIni.c_str(), stagedIni.data(), stagedIni.size()));
        CHECK(aura::StageNdsBootstrapIniTx(pendingIni, globalIni, backupIni, txJson, "twlbridge", txErr));
        const std::string userEditIni = "[NDS-BOOTSTRAP]\nSAV_PATH = sd:/roms/nds/UserTwilightEdit.sav\n";
        CHECK(aura_atomic_write_bytes(globalIni.c_str(), userEditIni.data(), userEditIni.size()));
        CHECK(aura::RestoreNdsBootstrapIniTx(globalIni, backupIni, txJson) ==
              aura::BootstrapRestoreStatus::SkippedExternalModification);
        CHECK(aura::swap_detail::ReadTextFile(globalIni) == userEditIni);
        CHECK(!aura_fs_file_exists(backupIni.c_str()));
        CHECK(!aura_fs_file_exists(txJson.c_str()));

        // 3d. Staging when original globalIni was absent cleans up temporary ini on restore
        std::remove(globalIni.c_str());
        CHECK(aura_atomic_write_bytes(pendingIni.c_str(), stagedIni.data(), stagedIni.size()));
        CHECK(aura::StageNdsBootstrapIniTx(pendingIni, globalIni, backupIni, txJson, "twlbridge", txErr));
        CHECK(aura::RestoreNdsBootstrapIniTx(globalIni, backupIni, txJson) ==
              aura::BootstrapRestoreStatus::RemovedStagedOriginalAbsent);
        CHECK(!aura_fs_file_exists(globalIni.c_str()));

        aura::swap_detail::RemoveDirRecursive(sdRoot);
    }

    // 4. P1-05 / P1-06: pload_validate_images validates ARM9/ARM7 bounds & PLE1 before display blanking
    {
        std::vector<uint8_t> arm9(1024, 0);
        arm9[0] = 0xEA;
        std::vector<uint8_t> arm7(2048, 0);
        auto writeLe16 = [](uint8_t* p, uint16_t v) {
            p[0] = static_cast<uint8_t>(v & 0xFFu);
            p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        };
        auto writeLe32 = [](uint8_t* p, uint32_t v) {
            p[0] = static_cast<uint8_t>(v & 0xFFu);
            p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
            p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
            p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
        };
        writeLe32(arm7.data() + 0, PLOAD_ARM7_VRAM_BASE + sizeof(pload_header7_t));
        writeLe16(arm7.data() + 10, 4u);
        writeLe32(arm7.data() + offsetof(pload_header7_t, enhanced), PLOAD_ENHANCED_MAGIC);

        bool hasPle1 = false;
        char err[128]{};
        CHECK(pload_validate_images(arm9.data(), arm9.size(), arm7.data(), arm7.size(), &hasPle1, err, sizeof(err)));
        CHECK(hasPle1);

        // Truncated ARM9 rejected
        CHECK(!pload_validate_images(arm9.data(), 256, arm7.data(), arm7.size(), &hasPle1, err, sizeof(err)));
        // Out-of-bounds entryPoint rejected
        writeLe32(arm7.data() + 0, PLOAD_ARM7_VRAM_BASE + 4096u);
        CHECK(!pload_validate_images(arm9.data(), arm9.size(), arm7.data(), arm7.size(), &hasPle1, err, sizeof(err)));
    }

    ++gPassed;
}

void WriteSyntheticCiaFile(
    const std::string& path,
    uint64_t titleId,
    uint16_t titleVersion,
    uint64_t contentSize,
    bool truncateContent = false) {

    const uint32_t hdrSize = 0x2020u;
    const uint32_t certSize = 0x40u;
    const uint32_t tikSize = 0x40u;
    const uint32_t tmdSize = 0xB34u;
    const uint32_t hdrAligned = 0x2040u;
    const uint32_t certAligned = 0x40u;
    const uint32_t tikAligned = 0x40u;
    const uint32_t tmdAligned = 0xB40u;
    const uint32_t tmdOffset = hdrAligned + certAligned + tikAligned;
    const uint32_t contentOffset = tmdOffset + tmdAligned;
    const size_t actualContent = truncateContent ? static_cast<size_t>(contentSize / 2) : static_cast<size_t>(contentSize);

    std::vector<uint8_t> buf(contentOffset + actualContent, 0);
    auto writeLe32 = [&](size_t off, uint32_t v) {
        buf[off + 0] = static_cast<uint8_t>(v & 0xFFu);
        buf[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        buf[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
        buf[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    };
    auto writeLe64 = [&](size_t off, uint64_t v) {
        for (int i = 0; i < 8; ++i) buf[off + i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
    };
    auto writeBe16 = [&](size_t off, uint16_t v) {
        buf[off + 0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
        buf[off + 1] = static_cast<uint8_t>(v & 0xFFu);
    };
    auto writeBe64 = [&](size_t off, uint64_t v) {
        for (int i = 0; i < 8; ++i) buf[off + i] = static_cast<uint8_t>((v >> ((7 - i) * 8)) & 0xFFu);
    };

    writeLe32(0x00, hdrSize);
    writeLe32(0x08, certSize);
    writeLe32(0x0C, tikSize);
    writeLe32(0x10, tmdSize);
    writeLe64(0x18, contentSize);

    writeBe64(tmdOffset + 0x18C, titleId);
    writeBe16(tmdOffset + 0x1DC, titleVersion);
    writeBe16(tmdOffset + 0x1DE, 1);  // contentCount = 1
    writeBe64(tmdOffset + 0xB0C, contentSize);

    FILE* f = std::fopen(path.c_str(), "wb");
    if (f) {
        std::fwrite(buf.data(), 1, buf.size(), f);
        std::fclose(f);
    }
}

void TestWave5HardeningAndRemediations() {
    using namespace aura3ds;
    const std::string pidStr = std::to_string(static_cast<unsigned>(getpid()));

    // 1. P1-11: Push v2 Authenticated ACK, CIA Metadata Inspection, SafeCommitPartFile,
    //    Session TTL/Auth Lockout/Deadlines, Closed-File Verify & Separate CIA Confirmation
    {
        const std::array<uint8_t, 8> nonce{0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80};
        const auto payloadSha = Sha256Compute("CIA_DATA", 8);
        const std::string code = "739204";
        const std::string ack = FormatAuthenticatedPushAck(nonce, payloadSha, code);
        CHECK(ack.rfind("OK:", 0) == 0 && ack.back() == '\n');
        CHECK(VerifyAuthenticatedPushAck(ack, nonce, payloadSha, code));
        CHECK(!VerifyAuthenticatedPushAck("OK\n", nonce, payloadSha, code));
        CHECK(!VerifyAuthenticatedPushAck(ack, nonce, payloadSha, "000000"));
        auto badSha = payloadSha;
        badSha[0] ^= 1u;
        CHECK(!VerifyAuthenticatedPushAck(ack, nonce, badSha, code));

        const std::string tmpDir = "/tmp/aura_test_p111_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(tmpDir);
        aura::swap_detail::EnsureDirTree(tmpDir);

        // Valid CIA metadata inspection + truncated rejection
        const std::string goodCia = tmpDir + "/Game.cia";
        const std::string truncCia = tmpDir + "/Trunc.cia";
        const uint64_t actualTid = 0x00040000001BFB00ULL;
        const uint64_t wrongDeclaredTid = 0x00040000000EC300ULL;
        WriteSyntheticCiaFile(goodCia, actualTid, 1024, 512, false);
        WriteSyntheticCiaFile(truncCia, actualTid, 1024, 512, true);

        CiaMetadata meta{};
        std::string metaErr;
        CHECK(InspectCiaFileMetadata(goodCia, meta, metaErr));
        CHECK(meta.titleId == actualTid && meta.titleVersion == 1024 && meta.contentSize == 512);
        CHECK(!InspectCiaFileMetadata(truncCia, meta, metaErr));

        // SafeCommitPartFile(allowReplace=true) preserves existing dest on failure
        const std::string liveDest = tmpDir + "/keep.json";
        const std::string missingPart = tmpDir + "/missing.part";
        CHECK(aura_atomic_write_bytes(liveDest.c_str(), "KEEP_OLD", 8));
        std::string commitErr;
        CHECK(!SafeCommitPartFile(missingPart, liveDest, commitErr, true));
        CHECK(aura::swap_detail::ReadTextFile(liveDest) == "KEEP_OLD");

        // AuraLensPushServer TTL, Header Deadline, Payload Stall & 5-attempt Lockout
        AuraLensPushServer srv;
        srv.BeginHostTestSession(code, tmpDir + "/fx", 1000);
        std::string closeReply;
        CHECK(srv.CheckSessionAndDeadlines(300999, &closeReply));
        CHECK(!srv.CheckSessionAndDeadlines(301000, &closeReply));
        CHECK(srv.IsSessionExpired());

        srv.BeginHostTestSession(code, tmpDir + "/fx", 1000);
        srv.RecordClientConnectedForTests(2000, false);
        CHECK(srv.CheckSessionAndDeadlines(17000, &closeReply));
        CHECK(!srv.CheckSessionAndDeadlines(17001, &closeReply));

        srv.BeginHostTestSession(code, tmpDir + "/fx", 1000);
        srv.RecordClientConnectedForTests(2000, true);
        srv.RecordPayloadProgressForTests(5000);
        CHECK(srv.CheckSessionAndDeadlines(35000, &closeReply));
        CHECK(!srv.CheckSessionAndDeadlines(35001, &closeReply));

        // 5-attempt HMAC auth lockout
        srv.BeginHostTestSession(code, tmpDir + "/fx", 1000);
        PushV2Header h{};
        h.kind = PushKind::Cia;
        h.nameLen = 8;
        h.payloadSize = 8;
        h.titleId = actualTid;
        h.nonce = nonce;
        h.payloadSha256 = payloadSha;
        uint8_t badWire[kPushV2HeaderSize]{};
        CHECK(EncodePushV2Header(h, "Game.cia", "000000", badWire));  // wrong pairing code
        std::string errReply;
        for (int attempt = 1; attempt <= 4; ++attempt) {
            CHECK(!srv.ProcessReceivedHeaderAndName(badWire, "Game.cia", 64ULL * 1024 * 1024, errReply));
            CHECK(!srv.IsLockedOut());
            CHECK(srv.AuthFailures() == static_cast<uint32_t>(attempt));
        }
        CHECK(!srv.ProcessReceivedHeaderAndName(badWire, "Game.cia", 64ULL * 1024 * 1024, errReply));
        CHECK(srv.IsLockedOut());
        uint8_t goodWire[kPushV2HeaderSize]{};
        CHECK(EncodePushV2Header(h, "Game.cia", code, goodWire));
        CHECK(!srv.ProcessReceivedHeaderAndName(goodWire, "Game.cia", 64ULL * 1024 * 1024, errReply));

        // Closed-file SHA verification & authenticated ACK
        srv.BeginHostTestSession(code, tmpDir + "/fx", 1000);
        const std::string rxPart = tmpDir + "/rx.cia.part";
        const std::string rxDest = tmpDir + "/rx.cia";
        CHECK(aura_atomic_write_bytes(rxPart.c_str(), "CIA_DATA", 8));
        std::string ackOut, shaOut, finErr;
        CHECK(srv.ProcessReceivedHeaderAndName(goodWire, "Game.cia", 64ULL * 1024 * 1024, errReply));
        CHECK(srv.FinalizeClosedPartPayload(
            rxPart, rxDest, PushKind::Cia, "", nonce, payloadSha, 8, ackOut, shaOut, finErr));
        CHECK(VerifyAuthenticatedPushAck(ackOut, nonce, payloadSha, code));
        CHECK(aura_fs_file_exists(rxDest.c_str()));
        const std::string validShaHex = shaOut;

        // Tampered closed .part file rejected
        const std::string badPart = tmpDir + "/bad.cia.part";
        const std::string badDest = tmpDir + "/bad.cia";
        CHECK(aura_atomic_write_bytes(badPart.c_str(), "TAMPERED", 8));
        CHECK(!srv.FinalizeClosedPartPayload(
            badPart, badDest, PushKind::Cia, "", nonce, payloadSha, 8, ackOut, shaOut, finErr));
        CHECK(!aura_fs_file_exists(badDest.c_str()));

        // Separate receipt from install + TID mismatch detection + Approve/Decline
        AuraController ctrl;
        ctrl.InitDefaultDemoLibrary();
        std::string stageErr;
        CHECK(!ctrl.StageReceivedCiaForConfirmation(
            truncCia, "Trunc.cia", "Push v2", "", actualTid, validShaHex, true, stageErr));
        CHECK(!ctrl.State().pendingCiaConfirm.has_value());
        CHECK(ctrl.State().pendingCiaInstallPath.empty());

        CHECK(ctrl.StageReceivedCiaForConfirmation(
            goodCia, "Game.cia", "Push v2", "", wrongDeclaredTid, validShaHex, true, stageErr));
        CHECK(ctrl.State().pendingCiaConfirm.has_value());
        CHECK(ctrl.State().pendingCiaConfirm->titleIdMismatch);
        CHECK(ctrl.State().pendingCiaConfirm->actualTitleId == actualTid);
        CHECK(ctrl.State().pendingCiaConfirm->titleVersion == 1024);
        CHECK(ctrl.State().pendingCiaInstallPath.empty());  // NEVER auto-queued on receipt!
        CHECK(ctrl.State().HasBlockingModal());
        CHECK(!ctrl.RequestLaunchSelected());

        ctrl.DeclinePendingCiaInstall();
        CHECK(!ctrl.State().pendingCiaConfirm.has_value());
        CHECK(ctrl.State().pendingCiaInstallPath.empty());

        CHECK(ctrl.StageReceivedCiaForConfirmation(
            goodCia, "Game.cia", "QR Redirect", "https://mirror.example.net", actualTid, validShaHex, true, stageErr));
        CHECK(ctrl.State().pendingCiaConfirm.has_value());
        CHECK(!ctrl.State().pendingCiaConfirm->titleIdMismatch);
        CHECK(ctrl.State().pendingCiaConfirm->effectiveOrigin == "https://mirror.example.net");
        CHECK(ctrl.ApprovePendingCiaInstall());
        CHECK(!ctrl.State().pendingCiaConfirm.has_value());
        CHECK(ctrl.State().pendingCiaInstallPath == goodCia);
        CHECK(ctrl.State().deleteCiaAfterInstall);

        aura::swap_detail::RemoveDirRecursive(tmpDir);
    }

    // 2. P1-12: Atomic Staged Effect Bundle Replacement & Loader Recovery
    {
        CHECK(IsValidEffectId("neon-petals"));
        CHECK(IsValidEffectId("fx_01"));
        CHECK(!IsValidEffectId(""));
        CHECK(!IsValidEffectId("Neon"));
        CHECK(!IsValidEffectId("bad__id"));
        CHECK(!IsValidEffectId(".staging"));

        std::string eid, sf;
        CHECK(ParseEffectWireFilename(PushKind::EffectJson, "neon-petals.json", eid, sf) &&
              eid == "neon-petals" && sf == "effect.json");
        CHECK(ParseEffectWireFilename(PushKind::EffectSprite, "neon-petals__petal.png", eid, sf) &&
              eid == "neon-petals" && sf == "petal.png");
        CHECK(!ParseEffectWireFilename(PushKind::EffectJson, "bad__id.json", eid, sf));
        CHECK(!ParseEffectWireFilename(PushKind::EffectSprite, "neon-petals__bad__petal.png", eid, sf));
        CHECK(!ParseEffectWireFilename(PushKind::EffectSprite, "neon-petals__bad.txt", eid, sf));
        CHECK(ResolvePushDestination(PushKind::EffectJson, "bad__id.json").empty());

        const std::string fxRoot = "/tmp/aura_test_p112_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(fxRoot);
        aura::swap_detail::EnsureDirTree(fxRoot + "/neon-petals");
        aura::swap_detail::EnsureDirTree(fxRoot + "/.staging/neon-petals");

        auto writeBmp = [](const std::string& p, int w, int h) {
            size_t rowBytes = (static_cast<size_t>(w) * 3u + 3u) & ~3u;
            std::vector<uint8_t> bmp(54 + rowBytes * static_cast<size_t>(h), 0);
            bmp[0] = 'B'; bmp[1] = 'M';
            bmp[10] = 54; bmp[14] = 40;
            bmp[18] = static_cast<uint8_t>(w & 0xFF);
            bmp[22] = static_cast<uint8_t>(h & 0xFF);
            bmp[26] = 1; bmp[28] = 24;
            aura_atomic_write_bytes(p.c_str(), bmp.data(), bmp.size());
        };
        const std::string liveJson = R"({
          "schemaVersion": 1,
          "id": "neon-petals",
          "name": "Live Petals v1",
          "targets": ["n3ds", "o3ds"],
          "layers": [
            { "kind": "particles", "shape": "sprite", "sprite": "petal.bmp", "tiers": { "n3ds": { "count": 8 } } }
          ]
        })";
        CHECK(aura_atomic_write_bytes((fxRoot + "/neon-petals/effect.json").c_str(), liveJson.data(), liveJson.size()));
        writeBmp(fxRoot + "/neon-petals/petal.bmp", 4, 4);

        // Bad staged JSON must fail and keep Live Petals v1 untouched
        const std::string badJson = "{broken";
        CHECK(aura_atomic_write_bytes((fxRoot + "/.staging/neon-petals/effect.json").c_str(), badJson.data(), badJson.size()));
        std::string bundleErr;
        CHECK(!CommitStagedEffectBundle(fxRoot, "neon-petals", bundleErr));
        CHECK(aura::swap_detail::ReadTextFile(fxRoot + "/neon-petals/effect.json").find("Live Petals v1") != std::string::npos);

        // Staged JSON referencing missing sprite must FAIL (never pull unverified live sprite, `P1-12`)
        const std::string v2Json = R"({
          "schemaVersion": 1,
          "id": "neon-petals",
          "name": "Live Petals v2",
          "targets": ["n3ds", "o3ds"],
          "layers": [
            { "kind": "particles", "shape": "sprite", "sprite": "petal.bmp", "tiers": { "n3ds": { "count": 12 } } }
          ]
        })";
        CHECK(aura_atomic_write_bytes((fxRoot + "/.staging/neon-petals/effect.json").c_str(), v2Json.data(), v2Json.size()));
        CHECK(!CommitStagedEffectBundle(fxRoot, "neon-petals", bundleErr));

        // Complete per-generation staging with verified sprite SHA-256 commits atomically
        const std::string genDir = fxRoot + "/.staging/neon-petals/g1";
        aura::swap_detail::EnsureDirTree(genDir);
        writeBmp(genDir + "/petal.bmp", 4, 4);
        std::array<uint8_t, 32> spDigest{};
        uint64_t spBytes = 0;
        CHECK(ComputeFileSha256(genDir + "/petal.bmp", spDigest, spBytes));
        CHECK(aura_atomic_write_bytes((genDir + "/effect.json").c_str(), v2Json.data(), v2Json.size()));
        CHECK(CommitStagedEffectBundleGen(
            fxRoot,
            "neon-petals",
            genDir,
            {StagedEffectSprite{"petal.bmp", Sha256ToHex(spDigest)}},
            bundleErr));
        CHECK(aura::swap_detail::ReadTextFile(fxRoot + "/neon-petals/effect.json").find("Live Petals v2") != std::string::npos);
        CHECK(!aura::swap_detail::DirExists(fxRoot + "/neon-petals.bak"));

        // .staging and *.bak are skipped, and missing <id> with existing <id>.bak is restored on scan
        aura::swap_detail::EnsureDirTree(fxRoot + "/.staging/ghost");
        CHECK(aura_atomic_write_bytes((fxRoot + "/.staging/ghost/effect.json").c_str(), v2Json.data(), v2Json.size()));
        CHECK(std::rename((fxRoot + "/neon-petals").c_str(), (fxRoot + "/neon-petals.bak").c_str()) == 0);
        auto scannedFx = ScanBackdropEffects("", fxRoot);
        bool foundRestored = false;
        bool foundGhost = false;
        for (const auto& fx : scannedFx) {
            if (fx.spec.id == "neon-petals" && fx.spec.name == "Live Petals v2") foundRestored = true;
            if (fx.spec.id == "ghost") foundGhost = true;
        }
        CHECK(foundRestored);
        CHECK(!foundGhost);
        CHECK(aura::swap_detail::DirExists(fxRoot + "/neon-petals"));
        CHECK(!aura::swap_detail::DirExists(fxRoot + "/neon-petals.bak"));

        aura::swap_detail::RemoveDirRecursive(fxRoot);
    }

    // 3. P1-13: Strict HTTPS URL Parsing
    {
        ParsedHttpsUrl parsed;
        std::string rej;
        CHECK(ParseHttpsUrlStrict("HTTPS://CDN.Example.ORG:8443/dl/App.cia#sha256=abc", parsed, rej));
        CHECK(parsed.host == "cdn.example.org");
        CHECK(parsed.port == 8443);
        CHECK(parsed.origin == "https://cdn.example.org:8443");
        CHECK(parsed.normalizedUrl == "https://cdn.example.org:8443/dl/App.cia");

        CHECK(ParseHttpsUrlStrict("https://[2001:DB8::1]/app.cia", parsed, rej));
        CHECK(parsed.host == "[2001:db8::1]");
        CHECK(parsed.origin == "https://[2001:db8::1]");

        CHECK(!ParseHttpsUrlStrict("http://cdn.example.org/a.cia", parsed, rej));
        CHECK(!ParseHttpsUrlStrict("https://cdn.example.org /a.cia", parsed, rej));
        CHECK(!ParseHttpsUrlStrict("https://cdn.example.org\\a.cia", parsed, rej));
        CHECK(!ParseHttpsUrlStrict("https://trusted.com@evil.com/a.cia", parsed, rej));
        CHECK(!ParseHttpsUrlStrict("https:///a.cia", parsed, rej));
        CHECK(!ParseHttpsUrlStrict("https://cdn.example.org:0/a.cia", parsed, rej));
        CHECK(!ParseHttpsUrlStrict("https://cdn.example.org:65536/a.cia", parsed, rej));
        CHECK(!ParseHttpsUrlStrict("https://cdn.example.org:/a.cia", parsed, rej));
        CHECK(!ParseHttpsUrlStrict("https://[2001:db8::1/a.cia", parsed, rej));
        CHECK(!ParseHttpsUrlStrict("https://cdn.example.org./a.cia", parsed, rej));

        QrInstallRequest badReq;
        badReq.url = "https://good.com@evil.com/a.cia";
        badReq.expectedSha256Hex = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
        std::string dlErr;
        CHECK(!DownloadUrlToCia(badReq, "/tmp/should_not_exist.cia", nullptr, dlErr));
    }

    // 4. P2-04: RAII Camera Cleanup across 120 failure-injection cycles (0 leaked handles)
    {
        struct MockCamCtx {
            int failStep = 0;  // 1=camInit, 2=cfg, 3=frameBuf, 4=quirc, 5=capture, 6=recv, 7=rearm
            int liveInits = 0;
            int liveActivations = 0;
            int liveCaptures = 0;
            int liveEvents = 0;
            int liveQuircs = 0;
            int liveFrameBufs = 0;
            uint32_t nextHandle = 1;
        } camCtx;

        CameraSessionOps ops{};
        ops.camInit = [](void* p) -> bool {
            auto* c = static_cast<MockCamCtx*>(p);
            if (c->failStep == 1) return false;
            ++c->liveInits;
            return true;
        };
        ops.camExit = [](void* p) {
            auto* c = static_cast<MockCamCtx*>(p);
            --c->liveInits;
        };
        ops.configureAndActivate = [](void* p) -> bool {
            auto* c = static_cast<MockCamCtx*>(p);
            if (c->failStep == 2) return false;
            ++c->liveActivations;
            return true;
        };
        ops.deactivate = [](void* p) {
            auto* c = static_cast<MockCamCtx*>(p);
            --c->liveActivations;
        };
        ops.allocFrameBuf = [](void* p, size_t n) -> uint16_t* {
            auto* c = static_cast<MockCamCtx*>(p);
            if (c->failStep == 3) return nullptr;
            ++c->liveFrameBufs;
            return new uint16_t[n]();
        };
        ops.freeFrameBuf = [](void* p, uint16_t* b) {
            auto* c = static_cast<MockCamCtx*>(p);
            --c->liveFrameBufs;
            delete[] b;
        };
        ops.allocQuirc = [](void* p, int, int) -> void* {
            auto* c = static_cast<MockCamCtx*>(p);
            if (c->failStep == 4) return nullptr;
            ++c->liveQuircs;
            return new int(42);
        };
        ops.freeQuirc = [](void* p, void* q) {
            auto* c = static_cast<MockCamCtx*>(p);
            --c->liveQuircs;
            delete static_cast<int*>(q);
        };
        ops.startCapture = [](void* p) -> bool {
            auto* c = static_cast<MockCamCtx*>(p);
            if (c->failStep == 5) return false;
            ++c->liveCaptures;
            return true;
        };
        ops.stopCapture = [](void* p) {
            auto* c = static_cast<MockCamCtx*>(p);
            --c->liveCaptures;
        };
        ops.setReceiving = [](void* p, uint32_t& outEvt, uint16_t*) -> bool {
            auto* c = static_cast<MockCamCtx*>(p);
            if (c->failStep == 6 || c->failStep == 7) return false;
            ++c->liveEvents;
            outEvt = c->nextHandle++;
            return true;
        };
        ops.closeEvent = [](void* p, uint32_t) {
            auto* c = static_cast<MockCamCtx*>(p);
            --c->liveEvents;
        };

        for (int cycle = 0; cycle < 120; ++cycle) {
            CameraSessionState sess;
            camCtx.failStep = cycle % 8;  // 0 = full success, 1..6 = start failures, 7 = rearm fail
            if (camCtx.failStep == 7) {
                camCtx.failStep = 0;
                CHECK(sess.Start(ops, &camCtx, 400, 240));
                ops.closeEvent(&camCtx, sess.recvEvent);
                sess.recvEvent = 0;
                camCtx.failStep = 7;
                CHECK(!sess.RearmReceiving(ops, &camCtx));
                CHECK(!sess.active);
            } else if (camCtx.failStep == 0) {
                CHECK(sess.Start(ops, &camCtx, 400, 240));
                CHECK(sess.active);
                sess.Stop(ops, &camCtx);
            } else {
                CHECK(!sess.Start(ops, &camCtx, 400, 240));
                CHECK(!sess.active);
            }
            CHECK(camCtx.liveInits == 0);
            CHECK(camCtx.liveActivations == 0);
            CHECK(camCtx.liveCaptures == 0);
            CHECK(camCtx.liveEvents == 0);
            CHECK(camCtx.liveQuircs == 0);
            CHECK(camCtx.liveFrameBufs == 0);
        }
    }

    // 5. P2-05: Queued CIA Worker Completions (FIFO across rapid opposite-outcome jobs)
    {
        CiaInstallWorker worker;
        worker.PushCompletionForTests("sdmc:/cias/One.cia", true, "");
        worker.PushCompletionForTests("sdmc:/cias/Two.cia", false, "Disk full");

        CiaInstallCompletion c1, c2, c3;
        CHECK(worker.TakeCompletion(c1));
        CHECK(c1.path == "sdmc:/cias/One.cia" && c1.succeeded && c1.error.empty());
        CHECK(worker.TakeCompletion(c2));
        CHECK(c2.path == "sdmc:/cias/Two.cia" && !c2.succeeded && c2.error == "Disk full");
        CHECK(!worker.TakeCompletion(c3));
    }

    // 6. P2-06: Fail-Closed Installer Preflight
    {
        std::string reason;
        const uint64_t k10MiB = 10ULL * 1024 * 1024;
        const uint64_t k50MiB = 50ULL * 1024 * 1024;
        CHECK(!CheckInstallPreflight(false, 4, true, true, true, k50MiB, k10MiB, reason));
        CHECK(!CheckInstallPreflight(true, 4, false, true, true, k50MiB, k10MiB, reason));
        CHECK(!CheckInstallPreflight(true, 4, true, false, false, k50MiB, k10MiB, reason));
        CHECK(!CheckInstallPreflight(true, 1, true, false, true, k50MiB, k10MiB, reason));
        CHECK(!CheckInstallPreflight(true, 4, true, false, true, k50MiB, 0, reason));
        CHECK(!CheckInstallPreflight(true, 4, true, false, true, k10MiB + 32ULL * 1024 * 1024 - 1, k10MiB, reason));
        CHECK(CheckInstallPreflight(true, 1, true, true, true, k10MiB + 32ULL * 1024 * 1024, k10MiB, reason));
        CHECK(CheckInstallPreflight(true, 2, true, false, true, k50MiB, k10MiB, reason));
    }

    // 7. P2-07: App-Owned Pending-Install Ownership
    {
        const std::string txPath = "/tmp/aura_test_cia_tx_" + pidStr + ".json";
        std::remove(txPath.c_str());
        const uint64_t ownedTid = 0x00040000001BFB00ULL;
        const uint64_t foreignTid = 0x0004000000086300ULL;

        CHECK(RecordOwnedPendingInstallId(ownedTid, txPath));
        std::vector<uint64_t> loaded;
        CHECK(LoadOwnedPendingInstallIds(loaded, txPath));
        CHECK(loaded.size() == 1 && loaded[0] == ownedTid);

        std::vector<uint64_t> outOwned, outForeign;
        FilterOwnedPendingTitles({foreignTid, ownedTid}, loaded, outOwned, outForeign);
        CHECK(outOwned.size() == 1 && outOwned[0] == ownedTid);
        CHECK(outForeign.size() == 1 && outForeign[0] == foreignTid);

        std::string clrErr;
        CHECK(!ClearPendingCiaTitle(foreignTid, clrErr, txPath));
        CHECK(clrErr.find("foreign") != std::string::npos);

        CHECK(RemoveOwnedPendingInstallId(ownedTid, txPath));
        CHECK(LoadOwnedPendingInstallIds(loaded, txPath) && loaded.empty());
        std::remove(txPath.c_str());
    }

    // 8. P1-08: Old 3DS Decoded Asset & Swap Budget
    {
        auto o3ds = HardwareProfile::ForHardware(false);
        auto n3ds = HardwareProfile::ForHardware(true);
        CHECK(o3ds.maxInlineAssetBytes == 8u * 1024u * 1024u);
        CHECK(n3ds.maxInlineAssetBytes == 24u * 1024u * 1024u);
        CHECK(o3ds.maxBackdropSpriteBytes == 256u * 1024u);
        CHECK(n3ds.maxBackdropSpriteBytes == 1024u * 1024u);
        CHECK(o3ds.maxSaveTreeBytes == 8ULL * 1024ULL * 1024ULL);
        CHECK(n3ds.maxSaveTreeBytes == 16ULL * 1024ULL * 1024ULL);

        // Enforce inline asset cap in SaveLibraryIndex / LoadLibraryIndex while keeping all metadata entries
        std::vector<TitleEntry> lib(4);
        for (size_t i = 0; i < 4; ++i) {
            lib[i].titleId = 0x0004000000300000ULL + i;
            lib[i].name = "AssetTitle" + std::to_string(i);
            lib[i].smdhIcon48.assign(4608, static_cast<uint8_t>(i + 1));
        }
        const std::string capIdx = "/tmp/aura_test_p108_idx_" + pidStr + ".bin";
        CHECK(SaveLibraryIndex(capIdx, 0x11223344u, lib, 10000u));  // only room for 2 * 4608 = 9216 bytes
        std::vector<TitleEntry> capLoaded;
        CHECK(LoadLibraryIndex(capIdx, 0x11223344u, capLoaded, 10000u));
        CHECK(capLoaded.size() == 4);
        CHECK(capLoaded[0].smdhIcon48.size() == 4608);
        CHECK(capLoaded[1].smdhIcon48.size() == 4608);
        CHECK(capLoaded[2].smdhIcon48.empty());
        CHECK(capLoaded[3].smdhIcon48.empty());
        CHECK(capLoaded[3].name == "AssetTitle3");
        std::remove(capIdx.c_str());

        // Enforce backdrop FX decoded sprite budget
        const std::string fxBudgetRoot = "/tmp/aura_test_p108_fx_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(fxBudgetRoot);
        aura::swap_detail::EnsureDirTree(fxBudgetRoot + "/alpha");
        aura::swap_detail::EnsureDirTree(fxBudgetRoot + "/beta");
        auto writeBmp = [](const std::string& p, int w, int h) {
            size_t rowBytes = (static_cast<size_t>(w) * 3u + 3u) & ~3u;
            std::vector<uint8_t> bmp(54 + rowBytes * static_cast<size_t>(h), 0);
            bmp[0] = 'B'; bmp[1] = 'M';
            bmp[10] = 54; bmp[14] = 40;
            bmp[18] = static_cast<uint8_t>(w & 0xFF);
            bmp[22] = static_cast<uint8_t>(h & 0xFF);
            bmp[26] = 1; bmp[28] = 24;
            aura_atomic_write_bytes(p.c_str(), bmp.data(), bmp.size());
        };
        writeBmp(fxBudgetRoot + "/alpha/sp.bmp", 4, 4);  // 32 bytes RGBA4444
        writeBmp(fxBudgetRoot + "/beta/sp.bmp", 4, 4);   // 32 bytes RGBA4444
        const char* jAlpha = R"({"schemaVersion":1,"id":"alpha","name":"Alpha","targets":["o3ds"],"layers":[{"kind":"particles","shape":"sprite","sprite":"sp.bmp"}]})";
        const char* jBeta = R"({"schemaVersion":1,"id":"beta","name":"Beta","targets":["o3ds"],"layers":[{"kind":"particles","shape":"sprite","sprite":"sp.bmp"}]})";
        CHECK(aura_atomic_write_bytes((fxBudgetRoot + "/alpha/effect.json").c_str(), jAlpha, std::strlen(jAlpha)));
        CHECK(aura_atomic_write_bytes((fxBudgetRoot + "/beta/effect.json").c_str(), jBeta, std::strlen(jBeta)));

        auto cappedFx = ScanBackdropEffects("", fxBudgetRoot, 40u);
        size_t totalDecodedSpriteBytes = 0;
        for (const auto& fx : cappedFx) {
            totalDecodedSpriteBytes += fx.spriteRgba4444.size() * sizeof(uint16_t);
        }
        CHECK(totalDecodedSpriteBytes <= 40u);
        aura::swap_detail::RemoveDirRecursive(fxBudgetRoot);

        // Save swap budget enforcement
        const std::string swapRoot = "/tmp/aura_test_p108_swap_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(swapRoot);
        Mock3dsSaveSwapHost swapHost;
        const uint64_t tid = 0x00040000000EC300ULL;
        swapHost.archives.push_back({tid, {true, true, {{"/big.sav", std::vector<uint8_t>(2048, 0x5A)}}}});
        auto budgetFail = SwapTitleSaveProfileOn3ds(
            swapRoot, swapHost, tid, 1, "owner001", "alice002", "20261215_150000", 1024ULL);
        CHECK(budgetFail.outcome == aura::SwapOutcome::StepFailed);
        CHECK(budgetFail.error.find("budget") != std::string::npos);
        aura::swap_detail::RemoveDirRecursive(swapRoot);
    }

    // 9. P2-02 & P2-03: Shared Profile Formats & Immutable Library Cache (AIDX v3) + Signature
    {
        const std::string sdRoot = "/tmp/aura_test_p202_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(sdRoot);
        aura::swap_detail::EnsureDirTree(sdRoot + "/_aura/p/alice002");

        TitleEntry t1{};
        t1.titleId = 0x00040000000EC300ULL;
        t1.mediaType = 1;
        t1.platform = PlatformKind::Ctr3ds;
        t1.name = "Zelda ALBW";
        t1.favorite = true;
        t1.playCount = 12;
        t1.playMinutes = 420;

        TitleEntry t2{};
        t2.titleId = 0x0004000000086300ULL;
        t2.mediaType = 1;
        t2.platform = PlatformKind::Ctr3ds;
        t2.name = "Animal Crossing";
        t2.favorite = false;
        t2.playCount = 5;
        t2.playMinutes = 90;

        // Legacy favorites JSON array format
        const std::string favPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::FavoritesPath("alice002"));
        const std::string legacyArr = R"(["0004000000086300"])";
        CHECK(aura_atomic_write_bytes(favPath.c_str(), legacyArr.data(), legacyArr.size()));
        std::vector<TitleEntry> lib = {t1, t2};
        CHECK(LoadProfileFavorites(sdRoot, "alice002", false, lib));
        CHECK(!lib[0].favorite && lib[1].favorite);

        // Legacy playtime.txt fallback + SaveProfilePlaytime preserving absent entries & appliedSessions
        const std::string ptTxtPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::ProfileDir("alice002") + "/playtime.txt");
        const std::string legacyPt = "00040000000EC300=300\n0004000000999900=55\n";
        CHECK(aura_atomic_write_bytes(ptTxtPath.c_str(), legacyPt.data(), legacyPt.size()));
        CHECK(LoadProfilePlaytime(sdRoot, "alice002", lib));
        CHECK(lib[0].playMinutes == 300);

        // Write canonical playtime.json with an applied session and an absent title
        aura::ProfilePlaytimeDoc seedDoc;
        seedDoc.uid8 = "alice002";
        seedDoc.appliedSessions = {"sess-001"};
        seedDoc.entries = {
            {"00040000000EC300", 12, 420},
            {"0004000000777700", 3, 180},  // Not in `lib`! Must be preserved on SaveProfilePlaytime
        };
        const std::string ptJsonPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::PlaytimePath("alice002"));
        const std::string seedJson = aura::SerializeProfilePlaytimeJson(seedDoc);
        CHECK(aura_atomic_write_bytes(ptJsonPath.c_str(), seedJson.data(), seedJson.size()));

        lib[0].playCount = 15;
        lib[0].playMinutes = 500;
        CHECK(SaveProfilePlaytime(sdRoot, "alice002", lib));

        aura::ProfilePlaytimeDoc checkDoc;
        CHECK(aura::ParseProfilePlaytimeJson(aura::swap_detail::ReadTextFile(ptJsonPath), checkDoc));
        CHECK(checkDoc.appliedSessions.size() == 1 && checkDoc.appliedSessions[0] == "sess-001");
        CHECK(aura::LookupPlaytimeMinutes(checkDoc, "00040000000EC300") == 500);
        CHECK(aura::LookupPlaytimeMinutes(checkDoc, "0004000000777700") == 180);

        // AIDX v3 zeros per-profile favorite/playCount/playMinutes and rejects v2
        const std::string idxV3 = sdRoot + "/library_index.bin";
        CHECK(SaveLibraryIndex(idxV3, 0xABCD1234u, {t1, t2}));
        std::vector<TitleEntry> v3Loaded;
        CHECK(LoadLibraryIndex(idxV3, 0xABCD1234u, v3Loaded));
        CHECK(v3Loaded.size() == 2);
        CHECK(!v3Loaded[0].favorite && v3Loaded[0].playCount == 0 && v3Loaded[0].playMinutes == 0);

        std::string rawIdx = aura::swap_detail::ReadTextFile(idxV3);
        CHECK(rawIdx.size() >= 16);
        rawIdx[4] = 2;  // downgrade version to 2
        const std::string idxV2 = sdRoot + "/library_v2.bin";
        CHECK(aura_atomic_write_bytes(idxV2.c_str(), rawIdx.data(), rawIdx.size()));
        CHECK(!LoadLibraryIndex(idxV2, 0xABCD1234u, v3Loaded));

        // ComputeLibrarySignatureFromInputs detects same-count SD title & .nds substitutions
        const std::string sigDir = sdRoot + "/nds";
        aura::swap_detail::EnsureDirTree(sigDir);
        CHECK(aura_atomic_write_bytes((sigDir + "/GameA.nds").c_str(), "ROM_A", 5));
        uint32_t sig1 = ComputeLibrarySignatureFromInputs({0x00040000000EC300ULL}, {sigDir}, {}, false, false, 0);
        std::remove((sigDir + "/GameA.nds").c_str());
        CHECK(aura_atomic_write_bytes((sigDir + "/GameB.nds").c_str(), "ROM_B", 5));
        uint32_t sig2 = ComputeLibrarySignatureFromInputs({0x00040000000EC300ULL}, {sigDir}, {}, false, false, 0);
        uint32_t sig3 = ComputeLibrarySignatureFromInputs({0x0004000000086300ULL}, {sigDir}, {}, false, false, 0);
        CHECK(sig1 != sig2);
        CHECK(sig2 != sig3);

        aura::swap_detail::RemoveDirRecursive(sdRoot);
    }

    ++gPassed;
}

void TestConvenienceLockAndPinDisclosures() {
    using namespace aura3ds;

    AuraController ctrl;
    ctrl.InitDefaultDemoLibrary();

    // 1. ToggleGuestLock + OpenView + CanAccessAdminAction convey convenience-only / local-unlock limits
    CHECK(ctrl.ToggleGuestLock());
    CHECK(ctrl.State().toastText.find("convenience") != std::string::npos);
    CHECK(ctrl.State().toastText.find("unlockable locally") != std::string::npos);

    ctrl.OpenView(AppView::AuraInstaller);
    CHECK(ctrl.State().view != AppView::AuraInstaller);
    CHECK(ctrl.State().toastText.find("convenience only") != std::string::npos);
    CHECK(ctrl.State().toastText.find("unlock") != std::string::npos);

    ctrl.OpenView(AppView::DisplayStudio);
    CHECK(ctrl.State().view != AppView::DisplayStudio);
    CHECK(ctrl.State().toastText.find("convenience only") != std::string::npos);

    std::string reason;
    CHECK(!ctrl.CanAccessAdminAction(reason));
    CHECK(reason.find("convenience only") != std::string::npos);
    CHECK(reason.find("unlock locally") != std::string::npos);

    CHECK(!ctrl.ToggleGuestLock());
    CHECK(ctrl.State().toastText.find("local convenience") != std::string::npos);
    CHECK(ctrl.CanAccessAdminAction(reason) && reason.empty());

    // 2. Kid-Lock PIN setup, wrong-PIN rejection, and local ClearProfilePin disclosures
    CHECK(ctrl.CreateProfile("GuestKid", 1));
    const std::string kidUid = ctrl.State().profilesManifest.profiles.back().uid8;

    CHECK(ctrl.BeginSetPinPrompt(kidUid));
    CHECK(ctrl.State().toastText.find("convenience only") != std::string::npos);
    CHECK(ctrl.State().toastText.find("clearable locally") != std::string::npos);
    CHECK(!ctrl.PushPinInput('U'));
    CHECK(!ctrl.PushPinInput('D'));
    CHECK(!ctrl.PushPinInput('L'));
    CHECK(ctrl.PushPinInput('R'));
    CHECK(!ctrl.State().pinPromptOpen);
    CHECK(ctrl.State().toastText.find("convenience only") != std::string::npos);
    CHECK(ctrl.State().toastText.find("clearable locally") != std::string::npos);

    CHECK(!ctrl.SwitchActiveProfile(kidUid, "AAAA"));
    CHECK(ctrl.State().toastText.find("convenience control") != std::string::npos);
    CHECK(ctrl.State().toastText.find("clearable locally") != std::string::npos);

    // Local clear requires no prior PIN and emits explicit local-convenience disclosure
    CHECK(ctrl.ClearProfilePin(kidUid));
    CHECK(ctrl.State().toastText == "Cleared Kid-Lock PIN (local convenience control)");
    CHECK(ctrl.FindProfile(kidUid)->pinCombo.empty());
    CHECK(!ctrl.ClearProfilePin(kidUid));  // Already cleared
    CHECK(ctrl.SwitchActiveProfile(kidUid));
    CHECK(ctrl.ActiveProfile().uid8 == kidUid);

    ++gPassed;
}

void TestR2HardeningRegressions() {
    using namespace aura3ds;
    const std::string pidStr = std::to_string(static_cast<long>(getpid()));

    // 1. P0-06 & P0-07: 3DS restore preflights (duplicateData / recoveryBlocked / quarantine),
    //    sequential RAM budget, persisted .restore_journal.json recovery, and fresh-save consent.
    {
        const std::string sdRoot = "/tmp/aura_test_r2_restore_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(sdRoot);
        aura::swap_detail::EnsureDirTree(sdRoot + "/_aura/profiles");

        const uint64_t tid = 0x00040000000EC300ULL;
        TitleEntry ctrEntry{};
        ctrEntry.titleId = tid;
        ctrEntry.mediaType = 1;
        ctrEntry.platform = PlatformKind::Ctr3ds;
        ctrEntry.name = "Zelda ALBW";

        Mock3dsSaveSwapHost host;
        host.archives.push_back({tid, {true, true, {{"/live.bin", MakeBytes("LIVE_V1")}}}});

        // Seed manifested backup snapshot using canonical WriteSnapshotWithManifestAtomic
        const std::string snapDir = sdRoot + "/snap_v2";
        const std::vector<aura::SaveFileEntry> snapFiles = {{"/live.bin", MakeBytes("SNAP_V2")}};
        std::string snapWriteErr;
        CHECK(aura::WriteSnapshotWithManifestAtomic(
            snapDir,
            snapDir + ".meta.json",
            "00040000000EC300",
            snapFiles,
            aura::ComputeSaveFingerprint(snapFiles),
            snapWriteErr));

        RestorePreview prev = BuildRestorePreviewFromDir(ctrEntry, snapDir, false, "owner001", true);
        CHECK(prev.valid && prev.manifestVerified);

        // Preflight blocks if duplicateData == false without touching live SaveData
        host.Find(tid)->duplicateData = false;
        std::string safetyOut, err;
        CHECK(!RestoreTitleSaveWithSafetyBackupHost(
            sdRoot, host, ctrEntry, prev, sdRoot + "/safety", safetyOut, err));
        CHECK(host.Find(tid)->files[0].data == MakeBytes("LIVE_V1"));
        host.Find(tid)->duplicateData = true;

        // Preflight blocks when quarantined save exists
        aura::swap_detail::EnsureDirTree(sdRoot + "/_aura/profiles/.quarantine/00040000000EC300/20261215_000000");
        CHECK(!RestoreTitleSaveWithSafetyBackupHost(
            sdRoot, host, ctrEntry, prev, sdRoot + "/safety", safetyOut, err));
        CHECK(host.Find(tid)->files[0].data == MakeBytes("LIVE_V1"));
        aura::swap_detail::RemoveDirRecursive(sdRoot + "/_aura/profiles/.quarantine");

        // Tight budget check fails before mutating live SaveData
        CHECK(!RestoreTitleSaveWithSafetyBackupHost(
            sdRoot, host, ctrEntry, prev, sdRoot + "/safety_budget", safetyOut, err, 4));
        CHECK(host.Find(tid)->files[0].data == MakeBytes("LIVE_V1"));

        // Healthy restore succeeds and tracks active owner SHA-256
        CHECK(RestoreTitleSaveWithSafetyBackupHost(
            sdRoot, host, ctrEntry, prev, sdRoot + "/safety_ok", safetyOut, err));
        CHECK(host.Find(tid)->files[0].data == MakeBytes("SNAP_V2"));
        auto ownerRec = LookupActive3dsSaveOwner(sdRoot, tid);
        CHECK(ownerRec.has_value() && ownerRec->ownerUid == "owner001");
        CHECK(ownerRec->sha256Hex == aura::ComputeSaveFingerprint(snapFiles));

        // Interrupted restore journal scenarios (`P0-06`):
        const std::string rbDir = sdRoot + "/_aura/saves/.restore_tx/rb_00040000000EC300";
        const std::vector<aura::SaveFileEntry> safetyFiles = {{"/live.bin", MakeBytes("SAFETY_BEFORE")}};
        std::string rbWriteErr;
        CHECK(aura::WriteSnapshotWithManifestAtomic(
            rbDir, rbDir + ".meta.json", "00040000000EC300", safetyFiles,
            aura::ComputeSaveFingerprint(safetyFiles), rbWriteErr));
        const std::string journalPath = JoinProfileSdPath(sdRoot, "/_aura/profiles/.restore_journal.json");
        auto writeJournal = [&](const std::string& phase) {
            const std::string j =
                "{\n"
                "  \"schemaVersion\": 1,\n"
                "  \"phase\": \"" + phase + "\",\n"
                "  \"titleIdHex\": \"00040000000EC300\",\n"
                "  \"mediaType\": 1,\n"
                "  \"targetUid\": \"owner001\",\n"
                "  \"safetyDir\": \"" + rbDir + "\",\n"
                "  \"sourceDir\": \"" + snapDir + "\",\n"
                "  \"safetySha256\": \"" + aura::ComputeSaveFingerprint(safetyFiles) + "\",\n"
                "  \"incomingSha256\": \"" + aura::ComputeSaveFingerprint(snapFiles) + "\"\n"
                "}\n";
            CHECK(aura_atomic_write_bytes(journalPath.c_str(), j.data(), j.size()));
        };

        // 1a. Crash before live write completes -> RolledBack cleanly
        host.Find(tid)->files = safetyFiles;
        writeJournal("COMMITTING_LIVE");
        CHECK(HasPending3dsRestoreJournal(sdRoot));
        std::string recNote;
        CHECK(RecoverInterrupted3dsRestore(sdRoot, host, recNote) == aura::RecoverOutcome::RolledBack);
        CHECK(!HasPending3dsRestoreJournal(sdRoot));

        // 1b. Crash after live commit -> FinalizedForward (deletes secure value, updates owner)
        host.Find(tid)->files = snapFiles;
        writeJournal("COMMITTED_LIVE");
        int secCallsBefore = host.deleteSecureValueCalls;
        CHECK(RecoverInterrupted3dsRestore(sdRoot, host, recNote) == aura::RecoverOutcome::FinalizedForward);
        CHECK(host.deleteSecureValueCalls == secCallsBefore + 1);
        CHECK(!HasPending3dsRestoreJournal(sdRoot));

        // 1c. Contradictory state -> BlockedNeedsIntervention without overwriting evidence
        host.Find(tid)->files = {{"/partial.bin", MakeBytes("PARTIAL")}};
        writeJournal("COMMITTING_LIVE");
        CHECK(RecoverInterrupted3dsRestore(sdRoot, host, recNote) == aura::RecoverOutcome::BlockedNeedsIntervention);
        CHECK(HasPending3dsRestoreJournal(sdRoot));
        std::remove(journalPath.c_str());

        aura::swap_detail::RemoveDirRecursive(sdRoot);
    }

    // 2. P1-01 & P0-07: Same-UID launch reconciles live hash & quarantines pre-launch external drift
    {
        const std::string sdRoot = "/tmp/aura_test_r2_p101_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(sdRoot);
        const uint64_t tid = 0x00040000000EC300ULL;
        TitleEntry ctrEntry{};
        ctrEntry.titleId = tid;
        ctrEntry.mediaType = 1;
        ctrEntry.platform = PlatformKind::Ctr3ds;
        ctrEntry.name = "Zelda ALBW";

        aura::ProfilesManifest manifest;
        manifest.schemaVersion = aura::ProfilesManifest::kSchemaVersion;
        manifest.activeUid = "owner001";
        manifest.profiles.push_back(aura::DefaultOwnerProfile());

        Mock3dsSaveSwapHost host;
        const std::vector<aura::SaveFileEntry> v1 = {{"/main.dat", MakeBytes("OWNER_V1")}};
        host.archives.push_back({tid, {true, true, v1}});
        CHECK(aura::SaveActiveSaveOwners(
            sdRoot + aura::ProfilePaths::ActiveSaveOwnerPath(),
            {aura::ActiveSaveOwnerRecord{"00040000000EC300", "owner001", aura::ComputeSaveFingerprint(v1)}}));

        // Same-UID launch with matching hash passes cleanly
        aura::SwapResult swapRes;
        bool blockedQ = false;
        std::string err;
        CHECK(PrepareCtr3dsSaveBeforeLaunch(
            sdRoot, host, ctrEntry, manifest, "20261215_130000", swapRes, blockedQ, err));
        CHECK(!blockedQ);

        // External HOME-Menu modification on same-UID launch quarantines instead of trusting!
        host.Find(tid)->files = {{"/main.dat", MakeBytes("EXTERNAL_DRIFT")}};
        CHECK(!PrepareCtr3dsSaveBeforeLaunch(
            sdRoot, host, ctrEntry, manifest, "20261215_130100", swapRes, blockedQ, err));
        CHECK(blockedQ);
        CHECK(swapRes.outcome == aura::SwapOutcome::QuarantinedNeedsOwnerChoice);
        CHECK(ScanQuarantinedSaves(sdRoot).size() == 1);

        aura::swap_detail::RemoveDirRecursive(sdRoot);
    }

    // 3. P1-09 & P2-02: Non-ENOENT profiles manifest error, identity-write gating & DS key load-merge
    {
        const std::string sdRoot = "/tmp/aura_test_r2_p109_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(sdRoot);
        const std::string profilesDir = sdRoot + "/_aura/profiles/profiles.json";
        // Make profiles.json a directory so stat()!=ENOENT / S_ISDIR triggers CorruptOrUnsupported!
        aura::swap_detail::EnsureDirTree(profilesDir);
        aura::ProfilesManifest m;
        CHECK(LoadProfilesManifest(sdRoot, m) == aura::ManifestLoadStatus::CorruptOrUnsupported);

        AuraController ctrl;
        ctrl.InitDefaultDemoLibrary();
        ctrl.State().profileSdRoot = sdRoot;
        ctrl.State().profilesManifestCorrupt = true;
        CHECK(!ctrl.CreateProfile("BlockedKid", 1));
        CHECK(!ctrl.SwitchActiveProfile("owner001"));
        CHECK(!ctrl.RequestLaunchSelected());

        // Load-merge preserves unrecognized DS keys written by Aura Lite
        aura::swap_detail::RemoveDirRecursive(sdRoot);
        aura::swap_detail::EnsureDirTree(sdRoot + "/_aura/p/owner001");
        const std::string favPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::FavoritesPath("owner001"));
        const std::string dsAndCtrFav = aura::SerializeProfileFavoritesJson("owner001", {
            "00040000000EC300",
            "DS:NTR-AMCE",
            "nds:/roms/nds/Mario64.nds"
        });
        CHECK(aura_atomic_write_bytes(favPath.c_str(), dsAndCtrFav.data(), dsAndCtrFav.size()));
        TitleEntry ctrOnly{};
        ctrOnly.titleId = 0x00040000000EC300ULL;
        ctrOnly.mediaType = 1;
        ctrOnly.platform = PlatformKind::Ctr3ds;
        std::vector<TitleEntry> lib = {ctrOnly};
        CHECK(LoadProfileFavorites(sdRoot, "owner001", true, lib));
        CHECK(lib[0].favorite);
        lib[0].favorite = false;
        CHECK(SaveProfileFavorites(sdRoot, "owner001", true, lib));
        std::vector<std::string> mergedFav;
        CHECK(aura::ParseProfileFavoritesJson(aura::swap_detail::ReadTextFile(favPath), mergedFav));
        CHECK(std::find(mergedFav.begin(), mergedFav.end(), "DS:NTR-AMCE") != mergedFav.end());
        CHECK(std::find(mergedFav.begin(), mergedFav.end(), "nds:/roms/nds/Mario64.nds") != mergedFav.end());
        CHECK(std::find(mergedFav.begin(), mergedFav.end(), "00040000000EC300") == mergedFav.end());

        aura::swap_detail::RemoveDirRecursive(sdRoot);
    }

    // 4. P0-10, P0-11, R2-07: Partitioned DS backups, provenance, slot-aware INI & overflow rejection
    {
        const std::string sdRoot = "/tmp/aura_test_r2_ds_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(sdRoot);
        TitleEntry ds{};
        ds.platform = PlatformKind::NdsSd;
        ds.name = "Mario Kart DS";
        ds.productCode = "NTR-AMCE";
        ds.ndsPath = "/roms/nds/MarioKart.nds";
        ds.saveSlot = 2;

        const std::string baseDir = BuildDsBackupBaseDir(sdRoot, ds, "alice002");
        CHECK(baseDir.find("/_aura/saves/alice002/AMCE_") != std::string::npos);
        CHECK(baseDir.find("/slot2") != std::string::npos);

        // Overflow path fails closed without /_aura/saves/fallback.sav substitution
        TitleEntry longDs = ds;
        longDs.ndsPath = "/roms/nds/" + std::string(300, 'x') + ".nds";
        CHECK(AuraController::BuildNdsBootstrapIni(longDs, false, false, "alice002").empty());
        std::string validIni = AuraController::BuildNdsBootstrapIni(ds, false, false, "alice002");
        CHECK(validIni.find(".sav2") != std::string::npos);
        CHECK(validIni.find("fallback.sav") == std::string::npos);

        // Partitioned DS backup -> preview -> restore provenance
        char aliceSavRel[AURA_MAX_SAVE_PATH]{};
        CHECK(aura_resolve_ds_slot_save_path(false, "alice002", "NTR-AMCE", ds.ndsPath.c_str(), 2, aliceSavRel, sizeof(aliceSavRel)));
        const std::string aliceSavFull = JoinProfileSdPath(sdRoot, aliceSavRel);
        aura::swap_detail::EnsureDirTree(aliceSavFull.substr(0, aliceSavFull.find_last_of('/')));
        CHECK(aura_atomic_write_bytes(aliceSavFull.c_str(), "MKDS_BACKUP_DATA", 16));

        std::string savedDir, bkErr;
        CHECK(BackupTitleSaveAndExtData(ds, "slot2", savedDir, bkErr, "alice002", false, sdRoot));
        CHECK(savedDir.find("/alice002/AMCE_") != std::string::npos);
        CHECK(savedDir.find("/slot2/") != std::string::npos);

        RestorePreview pv = PrepareLatestRestorePreview(ds, "alice002", false, sdRoot);
        CHECK(pv.valid && pv.manifestVerified);
        CHECK(pv.sourceProfileUid == "alice002");
        CHECK(pv.sourceRomPath == "/roms/nds/MarioKart.nds");
        CHECK(pv.sourceSaveSlot == 2);

        // Wrong slot fails provenance verification
        TitleEntry wrongSlot = ds;
        wrongSlot.saveSlot = 1;
        RestorePreview wrongPv = BuildRestorePreviewFromDir(wrongSlot, savedDir, false, "alice002", false);
        CHECK(!wrongPv.valid);

        aura::swap_detail::RemoveDirRecursive(sdRoot);
    }

    // 5. P3-03: Shared TopActiveModal() priority order
    {
        AuraAppState st;
        st.pendingQrConfirm = QrInstallRequest{"https://x.test/a.cia", std::string(64, 'a'), "x.test", "https://x.test", "a.cia"};
        CHECK(st.TopActiveModal() == ActiveModalKind::QrConfirm);
        st.pendingPushConfirm = PendingIncomingPush{};
        CHECK(st.TopActiveModal() == ActiveModalKind::PushConfirm);
        st.cartSpotlight = TitleEntry{};
        CHECK(st.TopActiveModal() == ActiveModalKind::CartSpotlight);
        st.pendingExternalImportConfirm = PendingExternalImportConfirm{};
        CHECK(st.TopActiveModal() == ActiveModalKind::ExternalImportConfirm);
        st.pendingFreshSaveConfirm = PendingFreshSaveConfirm{};
        CHECK(st.TopActiveModal() == ActiveModalKind::FreshSaveConfirm);
        st.pendingSharedLaunchConsent = AuraAppState::PendingSharedLaunchConsent{};
        CHECK(st.TopActiveModal() == ActiveModalKind::SharedLaunchConsent);
        st.pendingUninstallConfirm = AuraAppState::PendingUninstallTarget{};
        CHECK(st.TopActiveModal() == ActiveModalKind::UninstallConfirm);
        st.pendingRestoreConfirm = RestorePreview{};
        CHECK(st.TopActiveModal() == ActiveModalKind::RestoreConfirm);
        st.pendingCiaConfirm = PendingCiaConfirm{};
        CHECK(st.TopActiveModal() == ActiveModalKind::CiaConfirm);
    }

    // 6. P1-11, R2-10, R2-11, P2-07, P1-08, P1-12: Authenticated ACCEPT, free-space bool,
    //    exclusive .part creation, SHA-256 enforcement in InstallCiaFile, v2 CIA tx ledger, sprite caps
    {
        const std::string tmp = "/tmp/aura_test_r2_net_" + pidStr;
        aura::swap_detail::RemoveDirRecursive(tmp);
        aura::swap_detail::EnsureDirTree(tmp);

        const std::array<uint8_t, 8> nonce = {1, 2, 3, 4, 5, 6, 7, 8};
        const auto sha = Sha256Compute("PAYLOAD", 7);
        const std::string acc = FormatAuthenticatedPushAccept(nonce, sha, "654321");
        CHECK(acc.rfind("ACCEPT:", 0) == 0);
        CHECK(VerifyAuthenticatedPushAccept(acc, nonce, sha, "654321"));
        CHECK(!VerifyAuthenticatedPushAccept("ACCEPT\n", nonce, sha, "654321"));
        CHECK(!VerifyAuthenticatedPushAccept(acc, nonce, sha, "111111"));

        // freeSpaceOk == false fails closed even when sdFreeBytes == 0
        AuraLensPushServer srv;
        srv.BeginHostTestSession("654321", tmp + "/fx", 1000);
        PushV2Header h{};
        h.kind = PushKind::Cia;
        h.nameLen = 8;
        h.payloadSize = 1024;
        h.nonce = nonce;
        h.payloadSha256 = sha;
        uint8_t wire[kPushV2HeaderSize]{};
        CHECK(EncodePushV2Header(h, "Game.cia", "654321", wire));
        std::string errReply;
        CHECK(!srv.ProcessReceivedHeaderAndName(wire, "Game.cia", false, 0, errReply));
        CHECK(errReply.find("unavailable") != std::string::npos);

        // OpenExclusiveTempPartFile never truncates pre-existing .part files (`R2-10`)
        const std::string targetFile = tmp + "/pkg.cia";
        CHECK(aura_atomic_write_bytes((targetFile + ".part").c_str(), "KEEP_EXISTING_PART", 18));
        std::string partPath, partErr;
        FILE* partFp = nullptr;
        bool ownsPart = false;
        CHECK(OpenExclusiveTempPartFile(targetFile, partPath, partFp, ownsPart, partErr));
        CHECK(ownsPart && partFp != nullptr && partPath != (targetFile + ".part"));
        std::fclose(partFp);
        std::remove(partPath.c_str());
        CHECK(aura::swap_detail::ReadTextFile(targetFile + ".part") == "KEEP_EXISTING_PART");

        // InstallCiaFile rejects empty/missing approved SHA-256 (`P1-11`)
        std::string instErr;
        ApprovedCiaInstall noSha{};
        noSha.path = tmp + "/missing.cia";
        CHECK(!InstallCiaFile(noSha, nullptr, instErr));
        CHECK(instErr.find("SHA-256") != std::string::npos);

        // CIA Install Tx Ledger v2 tracks pre-existing pending titles & fails closed on corrupt ledger (`P2-07`)
        const std::string txPath = tmp + "/cia_install_tx.json";
        CHECK(BeginCiaInstallTransaction(0x0004000000111100ULL, {0x0004000000999900ULL}, txPath));
        CiaInstallTxLedger led{};
        CHECK(LoadCiaInstallTxLedger(led, txPath));
        CHECK(led.phase == "STARTING");
        CHECK(led.preExistingPendingTitleIds.size() == 1 && led.preExistingPendingTitleIds[0] == 0x0004000000999900ULL);
        CHECK(led.ownedPendingTitleIds.size() == 1 && led.ownedPendingTitleIds[0] == 0x0004000000111100ULL);
        CHECK(FinishOrCancelCiaInstallTransaction(0x0004000000111100ULL, false, txPath));
        CHECK(LoadCiaInstallTxLedger(led, txPath));
        CHECK(led.phase == "CANCEL_PENDING");
        CHECK(led.ownedPendingTitleIds.size() == 1);
        CHECK(aura_atomic_write_bytes(txPath.c_str(), "{corrupt", 8));
        CHECK(!RecordOwnedPendingInstallId(0x0004000000222200ULL, txPath));

        // ProbeSpriteDims rejects oversized BMP dimensions before decoding pixels (`P1-08`)
        const std::string okBmp = tmp + "/ok4x4.bmp";
        std::vector<uint8_t> okHdr(54 + 4 * 4 * 4, 0);
        okHdr[0] = 'B'; okHdr[1] = 'M';
        okHdr[2] = static_cast<uint8_t>(okHdr.size());
        okHdr[10] = 54; okHdr[14] = 40;
        okHdr[18] = 4; okHdr[22] = 4;
        okHdr[26] = 1; okHdr[28] = 32;
        CHECK(aura_atomic_write_bytes(okBmp.c_str(), okHdr.data(), okHdr.size()));
        int pw = 0, ph = 0;
        CHECK(ProbeSpriteDims(okBmp, pw, ph) && pw == 4 && ph == 4);

        const std::string bigBmp = tmp + "/huge.bmp";
        std::array<uint8_t, 58> hdr{};
        hdr[0] = 'B'; hdr[1] = 'M';
        hdr[2] = 58;
        hdr[10] = 54; hdr[14] = 40;
        hdr[18] = 128;  // width = 128 (> 64 limit)
        hdr[22] = 64;
        hdr[26] = 1;
        hdr[28] = 32;
        CHECK(aura_atomic_write_bytes(bigBmp.c_str(), hdr.data(), hdr.size()));
        CHECK(!ProbeSpriteDims(bigBmp, pw, ph));
        std::vector<uint16_t> pixels;
        CHECK(!LoadSpriteRgba4444(bigBmp, pw, ph, pixels));

        aura::swap_detail::RemoveDirRecursive(tmp);
    }

    ++gPassed;
}

void TestCoverLookupBmpDecodeAndSingleOwnerLaunch() {
    // 1. Cover lookup codes extract 4-char GameTDB code first, then full code, then 16-hex Title ID
    {
        auto ctrCodes = aura3ds::ExtractCoverLookupCodes("CTR-P-BZLE", 0x0004000000055D00ULL);
        CHECK(ctrCodes.size() == 3);
        CHECK(ctrCodes[0] == "BZLE");
        CHECK(ctrCodes[1] == "CTR-P-BZLE");
        CHECK(ctrCodes[2] == "0004000000055D00");

        auto ndsCodes = aura3ds::ExtractCoverLookupCodes("NTR-AENE", 0);
        CHECK(ndsCodes.size() == 2);
        CHECK(ndsCodes[0] == "AENE");
        CHECK(ndsCodes[1] == "NTR-AENE");

        auto placeholderCodes = aura3ds::ExtractCoverLookupCodes("CTR-CART", 0x000400000011C500ULL);
        CHECK(placeholderCodes.size() == 1);
        CHECK(placeholderCodes[0] == "000400000011C500");
    }

    // 2. DecodeCoverBmpToRgb565 handles 8-bit indexed and 24-bit uncompressed BMPs safely
    {
        std::vector<uint8_t> bmp8(54 + 256 * 4 + 4 * 2, 0);
        bmp8[0] = 'B'; bmp8[1] = 'M';
        uint32_t pixOff8 = 54 + 256 * 4;
        bmp8[10] = static_cast<uint8_t>(pixOff8 & 0xFF);
        bmp8[11] = static_cast<uint8_t>((pixOff8 >> 8) & 0xFF);
        bmp8[14] = 40;
        bmp8[18] = 4; bmp8[22] = 2;
        bmp8[26] = 1; bmp8[28] = 8;
        bmp8[54 + 1 * 4 + 2] = 255;  // index 1 -> R=255,G=0,B=0
        bmp8[pixOff8 + 0] = 1;       // bottom row left pixel -> logical y=1, x=0

        int w = 0, h = 0;
        std::vector<uint16_t> rgb565;
        CHECK(aura3ds::DecodeCoverBmpToRgb565(bmp8.data(), bmp8.size(), 128, 128, w, h, rgb565));
        CHECK(w == 4 && h == 2 && rgb565.size() == 8);
        CHECK(rgb565[1 * 4 + 0] == static_cast<uint16_t>(31u << 11));

        std::vector<uint8_t> bmp24(54 + 8 * 2, 0);
        bmp24[0] = 'B'; bmp24[1] = 'M';
        bmp24[10] = 54; bmp24[14] = 40;
        bmp24[18] = 2; bmp24[22] = 2;
        bmp24[26] = 1; bmp24[28] = 24;
        bmp24[54 + 8 + 0] = 0; bmp24[54 + 8 + 1] = 255; bmp24[54 + 8 + 2] = 0;  // top-left -> green
        CHECK(aura3ds::DecodeCoverBmpToRgb565(bmp24.data(), bmp24.size(), 128, 128, w, h, rgb565));
        CHECK(w == 2 && h == 2 && rgb565[0] == static_cast<uint16_t>(63u << 5));
    }

    // 3. Single-profile Owner launches cleanly without ARCHIVE_USER_SAVEDATA access errors blocking,
    //    while multi-profile still strictly enforces AccessOrStorageError (`P1-02`).
    {
        std::string tmp = "/tmp/aura_single_owner_test";
        aura::swap_detail::RemoveDirRecursive(tmp);
        std::filesystem::create_directories(tmp);

        struct SingleOwnerProbeHost : public aura::ISaveSwapHost {
            bool returnStorageError = true;
            bool CheckTitleEligibleAndDuplicateData(
                uint64_t, uint8_t, bool& outDup, std::string& outErr) override {
                outDup = false;
                if (returnStorageError) {
                    outErr = "Save archive access error (0xC9204400)";
                    return false;
                }
                return true;
            }
            bool ExportLiveSaveFiles(uint64_t, uint8_t, std::vector<aura::SaveFileEntry>& out, std::string&) override {
                out.clear();
                return true;
            }
            bool WriteAndCommitLiveSaveFiles(uint64_t, uint8_t, const std::vector<aura::SaveFileEntry>&, std::string&) override {
                return true;
            }
            bool DeleteSdSecureValue(uint64_t, std::string&) override { return true; }
        } probeHost;

        aura::ProfilesManifest singleOwner;
        singleOwner.activeUid = "owner001";
        singleOwner.profiles.push_back(aura::DefaultOwnerProfile());

        aura3ds::TitleEntry sdCtr{};
        sdCtr.titleId = 0x00040000000EC300ULL;
        sdCtr.mediaType = 1;
        sdCtr.platform = aura3ds::PlatformKind::Ctr3ds;
        sdCtr.name = "Test CTR";

        aura::SwapResult sr;
        bool bq = false, nsc = false, nfc = false;
        std::string ownerDisp, reason, err;
        CHECK(aura3ds::PrepareCtr3dsSaveBeforeLaunch(
            tmp, probeHost, sdCtr, singleOwner, "20261216_080000", false, false,
            sr, bq, nsc, nfc, ownerDisp, reason, err));

        // Adding a second profile restores strict P1-02 storage error hard-block.
        auto second = aura::DefaultOwnerProfile();
        second.uid8 = "alice002";
        second.isOwner = false;
        singleOwner.profiles.push_back(second);
        CHECK(!aura3ds::PrepareCtr3dsSaveBeforeLaunch(
            tmp, probeHost, sdCtr, singleOwner, "20261216_080000", false, false,
            sr, bq, nsc, nfc, ownerDisp, reason, err));

        aura::swap_detail::RemoveDirRecursive(tmp);
    }

    ++gPassed;
}

void TestMenuTouchHitboxes() {
    using namespace aura3ds;
    AuraController ctrl;
    AuraRenderer renderer;

    std::vector<TitleEntry> lib;
    for (int i = 0; i < 6; ++i) {
        TitleEntry t{};
        t.titleId = 0x0004000000100000ULL + static_cast<uint64_t>(i);
        t.mediaType = 1;
        t.platform = (i % 2 == 0) ? PlatformKind::Ctr3ds : PlatformKind::NdsSd;
        t.name = "Game " + std::to_string(i);
        t.publisher = "Pub";
        t.playMinutes = static_cast<uint32_t>(i * 30 + 10);
        t.playCount = static_cast<uint32_t>(i + 1);
        lib.push_back(t);
    }
    ctrl.SetLibrary(lib);
    ctrl.SetCiaFiles({
        {"sdmc:/cias/Alpha.cia", "Alpha.cia", "Alpha", 1024},
        {"sdmc:/cias/Beta.cia",  "Beta.cia",  "Beta",  2048},
        {"sdmc:/cias/Gamma.cia", "Gamma.cia", "Gamma", 4096},
        {"sdmc:/cias/Delta.cia", "Delta.cia", "Delta", 8192},
    });

    // 1. HomeGrid top-bar filter cycle pill + CIA/Hub/UI + dock buttons
    CHECK(ctrl.State().view == AppView::HomeGrid);
    CHECK(ctrl.State().filter == FilterMode::All);
    renderer.HandleBottomTap(ctrl, 136, 15);  // Filter pill center (92..180)
    CHECK(ctrl.State().filter == FilterMode::Only3ds);
    renderer.HandleBottomTap(ctrl, 204, 15);  // CIA shortcut
    CHECK(ctrl.State().view == AppView::AuraInstaller);
    renderer.HandleBottomTap(ctrl, 280, 18);  // Done
    CHECK(ctrl.State().view == AppView::HomeGrid);
    renderer.HandleBottomTap(ctrl, 282, 218); // Dock -> Options
    CHECK(ctrl.State().view == AppView::GameDrawer);

    // 2. GameDrawer option rows (even across tight gaps) & Close
    const bool favBefore = ctrl.SelectedTitle()->favorite;
    renderer.HandleBottomTap(ctrl, 160, 86);  // Gap/row boundary inside Favorite band (no badge -> 72..98)
    CHECK(ctrl.SelectedTitle()->favorite != favBefore);
    const auto ribBefore = ctrl.SelectedTitle()->ribbon;
    renderer.HandleBottomTap(ctrl, 160, 115); // Ribbon row
    CHECK(ctrl.SelectedTitle()->ribbon != ribBefore);
    const bool patchBefore = ctrl.SelectedTitle()->lumaPatchOrWide;
    renderer.HandleBottomTap(ctrl, 160, 178); // Installation source is informational.
    CHECK(ctrl.SelectedTitle()->lumaPatchOrWide == patchBefore);
    renderer.HandleBottomTap(ctrl, 220, 178);
    CHECK(ctrl.State().requestMinutesKeyboard);
    ctrl.State().requestMinutesKeyboard = false;
    renderer.HandleBottomTap(ctrl, 160, 209); // Details row
    CHECK(ctrl.State().drawerDetailsOpen);
    renderer.HandleBottomTap(ctrl, 90, 50);   // < Back to Options
    CHECK(!ctrl.State().drawerDetailsOpen);
    renderer.HandleBottomTap(ctrl, 278, 22);  // Close ("B")
    CHECK(ctrl.State().view == AppView::HomeGrid);

    // 3. DisplayStudio tabs + Themes/FX/Options row taps
    ctrl.OpenView(AppView::DisplayStudio);
    renderer.HandleBottomTap(ctrl, 128, 18);  // Backdrop tab
    CHECK(ctrl.State().studioTab == StudioTab::BackdropFx);
    if (ctrl.State().backdropEffects.size() >= 2) {
        const std::string fx1 = ctrl.State().backdropEffects[1].spec.id;
        renderer.HandleBottomTap(ctrl, 160, 96);  // Row 1 (y=77..114)
        CHECK(ctrl.State().settings.backdropFxId == fx1);
    }
    renderer.HandleBottomTap(ctrl, 210, 18);  // 3D & UI tab
    CHECK(ctrl.State().studioTab == StudioTab::Motion3D);
    const uint8_t dBefore = ctrl.State().settings.depth3dPercent;
    renderer.HandleBottomTap(ctrl, 160, 146); // 3D Depth Scale row
    CHECK(ctrl.State().settings.depth3dPercent != dBefore);
    renderer.HandleBottomTap(ctrl, 46, 18);   // Themes tab
    CHECK(ctrl.State().studioTab == StudioTab::Themes);
    renderer.HandleBottomTap(ctrl, 260, 216); // Next > page
    CHECK(ctrl.State().studioThemePage == 1);
    renderer.HandleBottomTap(ctrl, 160, 54);  // Row 0 of page 1 (themes[4])
    CHECK(ctrl.State().theme.id == aura::CanonicalThemes()[4].id);

    // 4. LibraryManager row tap -> opens GameDrawer on tapped title + paging
    ctrl.SetFilter(FilterMode::All);
    ctrl.OpenView(AppView::LibraryManager);
    renderer.HandleBottomTap(ctrl, 260, 190); // Next > page
    CHECK(ctrl.State().libraryManagerPage == 1);
    renderer.HandleBottomTap(ctrl, 140, 58);  // Row 0 on page 1 -> Game 3
    CHECK(ctrl.State().view == AppView::GameDrawer);
    CHECK(ctrl.SelectedTitle() != nullptr && ctrl.SelectedTitle()->name == "Game 3");

    // 5. ActivityLog ranked row tap -> opens GameDrawer on #1 top-played title (Game 5)
    ctrl.OpenView(AppView::ActivityLog);
    renderer.HandleBottomTap(ctrl, 140, 55);  // Top ranked row
    CHECK(ctrl.State().view == AppView::GameDrawer);
    CHECK(ctrl.SelectedTitle() != nullptr && ctrl.SelectedTitle()->name == "Game 5");

    // 6. AuraInstaller pagination + full row tap (including +Del & Cancel)
    ctrl.OpenView(AppView::AuraInstaller);
    renderer.HandleBottomTap(ctrl, 260, 216); // Next > page (Delta.cia)
    CHECK(ctrl.State().sdCiaPage == 1);
    renderer.HandleBottomTap(ctrl, 100, 60);  // Tapping left side of row 0 stages Install
    CHECK(ctrl.State().selectedCiaIdx == 3);
    CHECK(!ctrl.State().pendingCiaInstallPath.empty());
    CHECK(!ctrl.State().deleteCiaAfterInstall);

    // 7. BannerList & CoverFlow top-bar Layout cycle pill tap (Home -> CoverFlow -> BannerList -> Home)
    ctrl.OpenView(AppView::CoverFlow);
    renderer.HandleBottomTap(ctrl, 200, 15);
    CHECK(ctrl.State().view == AppView::BannerList);
    renderer.HandleBottomTap(ctrl, 200, 15);
    CHECK(ctrl.State().view == AppView::HomeGrid);

    ++gPassed;
}

void TestDualRead() {
    using namespace probe;
    const unsigned base = Twl | SlotDriver | Pico;
    Sample dual{true,true,123,456,0,true,true};
    CHECK(evaluate(base,dual,dual) == 0x3fe);
    CHECK(evaluate(base|Bridge,dual,dual) == 0x3ff);
    CHECK((evaluate(SlotDriver|Pico,dual,dual)&Distinct)==0);
    CHECK((evaluate(Twl,dual,dual)&Distinct)==0);
    auto alias = dual;
    alias.cartLacksFirmware = false;
    CHECK(!(evaluate(base,alias,alias)&Distinct));
    auto changed = dual;
    changed.loader++;
    CHECK(!(evaluate(base,dual,changed)&(Stable|Distinct)));
    CHECK(evaluate(Bridge,Sample{},Sample{}) == Bridge);
    CHECK(checksum(0x3fe) == 0x64 && checksum(0x3ff) == 0x63);
    CHECK(checksum(0x253) == 0x3b);
    ++gPassed;
}

void TestPlayDuration() {
    using namespace aura3ds::duration;
    const Anchor a{{12,Launch,300},42,97,304,3,7,"player01"};
    std::vector<Event> log{a.source,{12,Exit,304},{42,Launch,305},{42,Leave,312},
        {0,AppletLaunch,312},{0,AppletExit,325},{42,Jump,325},{0,LidClose,328},
        {0,LidOpen,335},{42,Exit,339},{55,Launch,450}};
    CHECK(measuredMinutes(a,log)==14);
    for (auto e : {Event{0,OldTime,320},Event{0,NewTime,321},Event{0,Shutdown,325},
                   Event{7,Launch,320},Event{0,LidClose,310}}) {
        auto wrong = log;
        wrong[4] = e;
        CHECK(measuredMinutes(a,wrong)==0);
    }
    auto wrong = log;
    wrong[2].title = 59;
    CHECK(measuredMinutes(a,wrong)==0);
    wrong[2] = {42,Launch,310};
    CHECK(measuredMinutes(a,wrong)==0);
    wrong = log;
    wrong[0].minute = 301;
    CHECK(measuredMinutes(a,wrong)==0);
    wrong = log;
    wrong.resize(9);
    CHECK(measuredMinutes(a,wrong)==0);
    aura::ProfilePlaytimeDoc doc;
    doc.entries.push_back({aura::FormatTitleIdHex(42),3,7});
    CHECK(!aura3ds::duration::apply(doc,a,log));
    doc.uid8 = "player01";
    CHECK(aura3ds::duration::apply(doc,a,log));
    CHECK(doc.entries[0].playMinutes==21 && doc.entries[0].playCount==3);
    const auto json = aura::SerializeProfilePlaytimeJson(doc);
    CHECK(aura::ParseProfilePlaytimeJson(json,doc));
    CHECK(!aura3ds::duration::apply(doc,a,log));
    CHECK(doc.entries[0].playMinutes==21 && doc.entries[0].playCount==3);
    doc.entries[0].playMinutes = 7;
    CHECK(!aura3ds::duration::apply(doc,a,log));
    ++gPassed;
}

void TestAuditRegressions() {
    using namespace aura3ds;
    namespace fs = std::filesystem;
    char pattern[] = "/tmp/aura-safety-XXXXXX";
    const auto temp = mkdtemp(pattern);
    CHECK(temp != nullptr);
    if (!temp) return;
    const std::string root(temp);
    std::vector<TitleEntry> titles(1);
    auto& t = titles[0];
    t.titleId = 0x000400000011C500ULL;
    for (const bool owner : {true,false}) {
        const std::string uid = owner ? "owner001" : "test0001";
        t.favorite = true;
        t.playCount = 99;
        t.playMinutes = 44;
        CHECK(LoadProfileFavorites(root, uid, owner, titles));
        CHECK(LoadProfilePlaytime(root, uid, titles));
        CHECK(!t.favorite && !t.playMinutes && !t.playCount);
        t.favorite = true;
        t.playCount = 1;
        CHECK(SaveProfileFavorites(root, uid, owner, titles));
        CHECK(SaveProfilePlaytime(root, uid, titles));
        t.favorite = false;
        t.playCount = 0;
        CHECK(LoadProfileFavorites(root, uid, owner, titles) && t.favorite);
        CHECK(LoadProfilePlaytime(root, uid, titles) && t.playCount == 1);
        auto stale = t;
        CHECK(!AddMissingMinutes(root, uid,t,0) && !AddMissingMinutes(root,uid,t,1441));
        CHECK(AddMissingMinutes(root,uid,t,14));
        CHECK(!AddMissingMinutes(root,uid,stale,14));
        CHECK(LoadProfilePlaytime(root,uid,titles) && t.playMinutes==14 && t.playCount==1);
        std::ofstream(JoinProfileSdPath(root, aura::ProfilePaths::PlaytimePath(uid))) << "bad";
        CHECK(!LoadProfilePlaytime(root, uid, titles));
        CHECK(!SaveProfilePlaytime(root, uid, titles));
    }
    const auto ribbons = root+"/ribbons.json";
    t.ribbon = aura::BacklogRibbon::Playing;
    CHECK(LoadBacklogRibbons(titles, ribbons.c_str()) && t.ribbon == aura::BacklogRibbon::None);
    t.ribbon = aura::BacklogRibbon::Playing;
    CHECK(SaveBacklogRibbons(titles, ribbons.c_str()));
    t.ribbon = aura::BacklogRibbon::None;
    CHECK(LoadBacklogRibbons(titles, ribbons.c_str()) && t.ribbon == aura::BacklogRibbon::Playing);
    AuraController ctrl;
    ctrl.SetLibrary(titles);
    CHECK(ctrl.RequestLaunchSelected());
    CHECK(ctrl.SelectedTitle()->playCount == 1);
    ctrl.RecordPreparedLaunch(t);
    CHECK(ctrl.SelectedTitle()->playCount == 2);
    CHECK(AuraController::FormatPlayHours(0) == "Time unavailable");
    CHECK(AuraController::FormatPlayHours(17) == "17m");
    CHECK(AuraController::FormatPlayHours(98) == "1h 38m");
    ctrl.State().library.emplace_back();
    CHECK(ctrl.GetRankedTitles().size() == 1);
    ctrl.State().library.back().playMinutes = 90;
    CHECK(ctrl.GetRankedTitles().size() == 2 && ctrl.GetRankedTitles()[0] == 1);
    ctrl.State().libraryIsDemo = true;
    CHECK(ctrl.GetRankedTitles().empty());
    ctrl.State().libraryIsDemo = false;
    ctrl.State().playtimeOverlayLoaded = false;
    CHECK(ctrl.GetRankedTitles().empty());
    uint8_t header[0x160]{};
    char id1[32]{}, id2[32]{};
    CHECK(!LegacyCartIdentity(header, sizeof(header), id1, sizeof(id1)));
    std::memcpy(header+12, "ABCD", 4);
    CHECK(LegacyCartIdentity(header, sizeof(header), id1, sizeof(id1)));
    header[0x15e] = 4;
    CHECK(LegacyCartIdentity(header, sizeof(header), id2, sizeof(id2)));
    CHECK(std::strcmp(id1, id2) != 0);

    const std::string live = root+"/config", backup = root+"/copy", journal = root+"/tx", pending = root+"/pending";
    std::ofstream(live) << "";
    std::ofstream(backup) << "";
    CHECK(aura::RestoreNdsBootstrapIniTx(live,backup,journal) == aura::BootstrapRestoreStatus::Clean);
    CHECK(!fs::exists(backup));
    std::ofstream(backup) << "other";
    CHECK(aura::RestoreNdsBootstrapIniTx(live,backup,journal) == aura::BootstrapRestoreStatus::FailedPreserveEvidence);
    CHECK(fs::file_size(backup) == 5 && fs::file_size(live) == 0);
    fs::remove(backup);
    std::ofstream(pending) << "temporary";
    std::string error;
    CHECK(!aura::StageNdsBootstrapIniTx(pending,live,backup,root+"/missing/tx","test",error));
    CHECK(!fs::exists(backup));
    CHECK(aura::StageNdsBootstrapIniTx(pending,live,backup,journal,"test",error));
    CHECK(aura::RestoreNdsBootstrapIniTx(live,backup,journal) == aura::BootstrapRestoreStatus::RestoredOriginal);
    CHECK(fs::file_size(live) == 0);

    uint8_t bootstrap[512]{};
    std::memcpy(bootstrap, "NDSBOOTSTRAPKBSE", 16);
    bootstrap[0x12] = 3;
    for (int i : {0x20, 0x30, 0x1c0, 0x1d0}) {
        bootstrap[i+1] = 2;
        bootstrap[i+7] = bootstrap[i+11] = 2;
        bootstrap[i+12] = 16;
    }
    CHECK(aura_bridge::CompatibleBootstrap(bootstrap, sizeof(bootstrap), 528));
    CHECK(!aura_bridge::CompatibleBootstrap(bootstrap, 511, 528));
    CHECK(!aura_bridge::CompatibleBootstrap(bootstrap, sizeof(bootstrap), 527));
    bootstrap[0x1df] = 255;
    CHECK(!aura_bridge::CompatibleBootstrap(bootstrap, sizeof(bootstrap), 528));
    bootstrap[0x1df] = 0;
    bootstrap[0] = 0;
    CHECK(!aura_bridge::CompatibleBootstrap(bootstrap, sizeof(bootstrap), 528));
    CHECK(aura_bridge::FreshRequest(100,190));
    CHECK(!aura_bridge::FreshRequest(100,191) && !aura_bridge::FreshRequest(100,99));
    const auto unicode = Utf8ToUtf16Z("保存é.bin");
    CHECK(Utf16ZToUtf8(unicode.data(), unicode.size()) == "保存é.bin");
    CHECK(!SaveLibraryIndex(root+"/oversize", 0, std::vector<TitleEntry>(4097)));
    const auto save = root + "/demo.sav";
    const auto longPath = "/" + std::string(220, 'a') + "/" + std::string(100, 'b') + ".nds";
    CHECK(aura_check_or_bind_ds_save_rom(save.c_str(),longPath.c_str(),true)==AURA_BIND_OK_NEW);
    CHECK(aura_check_or_bind_ds_save_rom(save.c_str(),longPath.c_str(),false)==AURA_BIND_OK_MATCH);
    fs::remove_all(root);
    ++gPassed;
}

void TestDirectDsLaunch() {
    using namespace aura3ds;
    namespace fs = std::filesystem;
    char pattern[] = "/tmp/aura-ds-XXXXXX";
    const auto temp = mkdtemp(pattern);
    CHECK(temp != nullptr);
    if (!temp) return;
    const std::string root(temp);
    fs::create_directories(root+"/_aura/ds");
    fs::create_directories(root+"/roms/nds/saves");
    auto pref = root+"/_aura/ds/route.txt";
    CHECK(ReadDsRoute(root) == DsRoute::Ask);
    std::ofstream(pref) << "card\n";
    CHECK(ReadDsRoute(root) == DsRoute::Card);
    std::ofstream(pref) << "aura\n";
    CHECK(ReadDsRoute(root) == DsRoute::Aura);
    std::ofstream(pref) << "aura\ncard\n";
    CHECK(ReadDsRoute(root) == DsRoute::Ask);
    TitleEntry game, card;
    game.platform = PlatformKind::NdsSd;
    game.ndsPath = "/roms/nds/Game.nds";
    game.productCode = "NTR-ABCD";
    game.sizeBytes = 1024;
    card.platform = PlatformKind::Slot1Cart;
    AuraController ctrl;
    ctrl.State().dsChoice = DsChoice{game,card,false};
    CHECK(ctrl.State().HasBlockingModal());
    ctrl.GoBack();
    CHECK(!ctrl.State().pendingLaunch && !ctrl.State().dsChoice);
    ctrl.State().dsChoice = DsChoice{game,card,true};
    ctrl.ChooseDsRoute(true);
    CHECK(ctrl.State().pendingLaunch->platform == PlatformKind::Slot1Cart);
    ctrl.State().dsChoice = DsChoice{game,card,false};
    ctrl.ChooseDsRoute(false);
    CHECK(ctrl.State().pendingLaunch->ndsPath == game.ndsPath);
    std::string error;
    CHECK(!CheckDsGame(root,game,error));
    std::string rom(1024, '\0');
    rom.replace(12,4,"ABCD");
    rom[0x21]=rom[0x31]=2;
    rom[0x2c]=rom[0x3c]=16;
    std::ofstream(root+game.ndsPath) << rom;
    CHECK(CheckDsGame(root,game,error));
    auto other=game;
    other.productCode="NTR-DIIF";
    CHECK(!CheckDsGame(root,other,error));
    other.ndsPath="/roms/nds/a\nSAV_PATH=bad.nds";
    CHECK(AuraController::BuildNdsBootstrapIni(other,false).empty());
    const std::string sav="/roms/nds/Game.sav";
    CHECK(!PrepareDsSave(root,game,true,sav,error));
    std::ofstream(root+"/_aura/ds/ROMList.h") << "\t{0x44434241, 0x00000002},\n";
    std::ofstream(root+"/roms/nds/saves/Game.sav") << "existing";
    CHECK(!PrepareDsSave(root,game,true,sav,error));
    CHECK(!fs::exists(root+sav));
    fs::remove(root+"/roms/nds/saves/Game.sav");
    CHECK(PrepareDsSave(root,game,true,sav,error));
    CHECK(fs::file_size(root+sav)==8192);
    std::ofstream(root+sav) << "short";
    CHECK(!PrepareDsSave(root,game,true,sav,error));
    CHECK(fs::file_size(root+sav)==5);
    fs::remove(root+sav);
    std::ofstream(root+sav+".bak") << "backup";
    CHECK(!PrepareDsSave(root,game,true,sav,error));
    CHECK(!fs::exists(root+sav));
    fs::remove_all(root);
    ++gPassed;
}

}  // namespace

int main() {
    TestDualRead();
    TestDirectDsLaunch();
    TestPlayDuration();
    TestAuditRegressions();
    TestOver300TitlesBypassAndFilters();
    TestLayoutsDrawerTogglesAndNdsBootstrap();
    TestGiftUnwrapThemesAnd3DDepth();
    TestInstallerQueueSelection();
    TestPushV2SecurityAndFuzzing();
    TestQrPinningHardening();
    TestAmErrorPathsAndPowerGate();
    TestHardwareScalingAndBinaryIndex();
    TestSmdhColorNotesActivityAndThemePagination();
    TestV03NonceGuardRibbonsGuestLockAndSaves();
    TestLargeGridAndEmptyResults();
    TestTitleIdentityAndCartridgePersistence();
    TestTactileAudioShelvesSpotlightDayNightAndMemories();
    TestBackdropFxLoaderControllerAndPushV2();
    TestMultiProfilesPinThemesSaveTransferAndSharedBadge();
    Test3dsSaveProfileSwapAndRecovery();
    TestValidatedAtomicRecoveryAndSaves();
    Test3dsSwapWave2RecoveryAndPreLaunchGuards();
    TestWave3SelectionModalsSafeguardsConsentAndManifestGuard();
    TestWave4SaveIdentityTransferAndBootstrapTx();
    TestWave5HardeningAndRemediations();
    TestConvenienceLockAndPinDisclosures();
    TestR2HardeningRegressions();
    TestCoverLookupBmpDecodeAndSingleOwnerLaunch();
    TestMenuTouchHitboxes();

    std::printf("=== Aura 3DS Host Tests ===\nSummary: %d passed, %d failed\n", gPassed, gFailed);
    return (gFailed == 0) ? 0 : 1;
}
