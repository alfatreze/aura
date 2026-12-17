// SPDX-License-Identifier: Apache-2.0
// Headless Aura TWL Bridge starter ([N8]/[N9]):
// - Crash-safe atomic .bak backup & restore of /_nds/nds-bootstrap.ini
// - RAM-staged DMA handoff to nds-bootstrap via Pico-Loader (no bytewise VRAM writes)

#include "aura/aura_atomic_fs.h"
#include "aura/aura_launch_state.h"
#include "../../../include/aura3ds/bridge_runtime.hpp"
#include <ctime>
#include "aura/nds_bootstrap_tx.hpp"
#include "picoLoader7.h"
#include "../../../ds-probe/source/display.hpp"

#include <fat.h>
#include <nds.h>
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/stat.h>

namespace {

bool FileExists(const char* path) {
    return aura_fs_file_exists(path);
}

void WaitForStartExit() {
    std::printf("\nPress START to exit.\n");
    while (1) {
        swiWaitForVBlank();
        scanKeys();
        if (keysDown() & KEY_START) break;
    }
}

void AppendBridgeLog(const char* line) {
    mkdir("/_aura", 0777);
    mkdir("/_aura/logs", 0777);
    const char* log = "/_aura/logs/twl_bridge.log";
    struct stat st{};
    if (!stat(log,&st) && st.st_size >= 32768) {
        std::remove("/_aura/logs/twl_bridge.log.1");
        if (std::rename(log,"/_aura/logs/twl_bridge.log.1")) return;
    }
    FILE* f = std::fopen(log, "ab");
    if (f) {
        std::fprintf(f, "[TWL] %s\n", line);
        std::fflush(f);
        std::fclose(f);
    }
}

bool ReadWholeAligned(const char* path, u8*& outBuf, size_t& outSize, size_t minSz) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    std::fseek(f, 0, SEEK_END);
    long sz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (sz < static_cast<long>(minSz) || sz > 256L * 1024L) {
        std::fclose(f);
        return false;
    }
    const size_t rawSize = static_cast<size_t>(sz);
    const size_t paddedSize = (rawSize + 31u) & ~31u;
    outBuf = static_cast<u8*>(aligned_alloc(32, paddedSize));
    if (!outBuf) {
        std::fclose(f);
        return false;
    }
    std::memset(outBuf, 0, paddedSize);
    size_t n = std::fread(outBuf, 1, rawSize, f);
    std::fclose(f);
    if (n != rawSize) {
        std::free(outBuf);
        outBuf = nullptr;
        return false;
    }
    outSize = n;
    return true;
}

bool ValidateNdsRomHeader(const char* path, char* errOut, size_t errLen) {
    if (!path || path[0] == '\0') {
        std::snprintf(errOut, errLen, "Missing target .nds path");
        return false;
    }
    struct stat st{};
    if (stat(path, &st) != 0 || S_ISDIR(st.st_mode) || st.st_size < 0x200) {
        std::snprintf(errOut, errLen, "Target .nds missing or smaller than 0x200 bytes");
        return false;
    }
    const uint64_t romSize = static_cast<uint64_t>(st.st_size);
    FILE* f = std::fopen(path, "rb");
    if (!f) {
        std::snprintf(errOut, errLen, "Cannot open target .nds");
        return false;
    }
    uint8_t hdr[0x200]{};
    const size_t n = std::fread(hdr, 1, sizeof(hdr), f);
    std::fclose(f);
    if (n != sizeof(hdr)) {
        std::snprintf(errOut, errLen, "Failed reading target .nds header");
        return false;
    }
    auto rd32 = [](const uint8_t* p) -> uint32_t {
        return static_cast<uint32_t>(p[0]) |
               (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) |
               (static_cast<uint32_t>(p[3]) << 24);
    };
    const uint32_t arm9Offset = rd32(hdr + 0x20);
    const uint32_t arm9Entry = rd32(hdr + 0x24);
    const uint32_t arm9Size = rd32(hdr + 0x2C);
    const uint32_t arm7Offset = rd32(hdr + 0x30);
    const uint32_t arm7Entry = rd32(hdr + 0x34);
    const uint32_t arm7Size = rd32(hdr + 0x3C);
    if (arm9Size == 0 || arm7Size == 0 || arm9Entry == 0 || arm7Entry == 0 ||
        arm9Offset < 0x200 || arm7Offset < 0x200 ||
        static_cast<uint64_t>(arm9Offset) + static_cast<uint64_t>(arm9Size) > romSize ||
        static_cast<uint64_t>(arm7Offset) + static_cast<uint64_t>(arm7Size) > romSize) {
        std::snprintf(errOut, errLen, "Corrupt target .nds header offsets");
        return false;
    }
    return true;
}

bool BootTargetViaPicoLoader(const char* targetNdsPath, char* errOut, size_t errLen) {
    if (!isDSiMode()) {
        std::snprintf(errOut, errLen, "TWL Bridge requires DSi mode SD access");
        return false;
    }
    if (!ValidateNdsRomHeader(targetNdsPath, errOut, errLen)) {
        return false;
    }

    u8* buf9 = nullptr;
    size_t size9 = 0;
    if (!ReadWholeAligned("/_aura/picoLoader9.bin", buf9, size9, PLOAD_MIN_ARM9_SIZE)) {
        std::snprintf(errOut, errLen, "Missing or invalid /_aura/picoLoader9.bin");
        return false;
    }
    u8* buf7 = nullptr;
    size_t size7 = 0;
    if (!ReadWholeAligned("/_aura/picoLoader7.bin", buf7, size7, offsetof(pload_header7_t, v2))) {
        std::free(buf9);
        std::snprintf(errOut, errLen, "Missing or invalid /_aura/picoLoader7.bin");
        return false;
    }

    bool hasSafePle1 = false;
    if (!pload_validate_images(buf9, size9, buf7, size7, &hasSafePle1, errOut, errLen)) {
        std::free(buf9);
        std::free(buf7);
        return false;
    }
    (void)hasSafePle1;
    if (!aura_bridge::RouteLoaderFiles(buf7, size7)) {
        std::free(buf9);
        std::free(buf7);
        std::snprintf(errOut, errLen, "Incompatible DS loader. Update DS support in Lens.");
        return false;
    }

    auto* hdrRam = reinterpret_cast<pload_header7_t*>(buf7);
    hdrRam->bootDrive = PLOAD_BOOT_DRIVE_DSI_SD;
    std::memset(&hdrRam->loadParams, 0, sizeof(hdrRam->loadParams));
    std::snprintf(hdrRam->loadParams.romPath, sizeof(hdrRam->loadParams.romPath), "%s", targetNdsPath);
    // The loader provides argv[0]. Do not pass another copy as argv[1].
    if (hdrRam->apiVersion >= 2) {
        std::memset(&hdrRam->v2, 0, sizeof(hdrRam->v2));
    }
    if (hdrRam->apiVersion >= 3) {
        hdrRam->v3.cheats = nullptr;
    }

    REG_MASTER_BRIGHT = 0x4010;
    REG_MASTER_BRIGHT_SUB = 0x4010;
    REG_DISPCNT = 0;
    REG_DISPCNT_SUB = 0;

    vramSetBankA(VRAM_A_LCD);
    vramSetBankB(VRAM_B_LCD);
    vramSetBankC(VRAM_C_LCD);
    vramSetBankD(VRAM_D_LCD);

    DC_FlushRange(buf9, (size9 + 31u) & ~31u);
    dmaCopyHalfWords(3, buf9, (void*)0x06800000, (size9 + 1u) & ~1u);
    std::free(buf9);

    DC_FlushRange(buf7, (size7 + 31u) & ~31u);
    dmaCopyHalfWords(3, buf7, (void*)0x06840000, (size7 + 1u) & ~1u);
    std::free(buf7);

    REG_IME = 0;
    irqDisable(0xFFFFFFFF);
    for (int ch = 0; ch < 4; ++ch) DMA_CR(ch) = 0;
    if (isDSiMode()) {
        REG_NDMA0_CR = 0;
        REG_NDMA1_CR = 0;
        REG_NDMA2_CR = 0;
        REG_NDMA3_CR = 0;
    }

    DC_FlushAll();
    DC_InvalidateAll();
    IC_InvalidateAll();

    vramSetBankC(VRAM_C_ARM7_0x06000000);
    vramSetBankD(VRAM_D_ARM7_0x06020000);
    fifoSendValue32(FIFO_CHANNEL_PLOAD, 0u);

    ((void (*)(void))0x06800000)();
    return true;
}

constexpr const char* kBootstrap = "/_nds/nds-bootstrap-release.nds";
constexpr const char* kPending = "/_aura/ds/pending.ini";
constexpr const char* kConsumed = "/_aura/ds/consumed.ini";
constexpr const char* kGlobal = "/_nds/nds-bootstrap.ini";
constexpr const char* kBackup = "/_aura/backups/nds-bootstrap.ini.bak";
constexpr const char* kJournal = "/_aura/backups/nds-bootstrap.tx.json";

int Fail(const char* message) {
    consoleDemoInit();
    std::printf("Aura DS\n\n%s\n", message);
    WaitForStartExit();
    return 1;
}
}  // namespace

int main() {
    const bool init = fatInitDefault();
    swiWaitForVBlank();
    scanKeys();
    if (!isDSiMode() || !init || (keysHeld() & KEY_X)) return ShowStorageTest(true);
    // Consume a request once. Opening the bridge from HOME must never replay a
    // previous player's game or fall through to someone else's global INI.
    if (!FileExists(kPending)) return ShowStorageTest(true);
    AppendBridgeLog("DS1.boot");
    AppendBridgeLog("DS1.request");
    std::remove(kConsumed);
    if (std::rename(kPending, kConsumed) != 0) {
        AppendBridgeLog("DS1.claim_failed");
        return Fail("Cannot claim launch request.");
    }
    AuraLaunchState request{};
    const auto now = std::time(nullptr);
    if (!aura_peek_launch_state("/_aura/state/launch.json", &request) ||
        std::strcmp(request.loaderId, "nds-bootstrap") != 0 ||
        now <= 0 || !aura_bridge::FreshRequest(request.launchedAtUtc, static_cast<uint64_t>(now))) {
        AppendBridgeLog("DS1.request_expired");
        return Fail("Launch request expired. Open your game again from Aura.");
    }
    std::string claimed;
    if (!aura::swap_detail::ReadTextFileStrict(kConsumed, claimed, 2048) ||
        claimed.find("\n;AURA_SESSION=" + std::string(request.sessionId) + "\n") == std::string::npos ||
        claimed.find("\nNDS_PATH = sd:" + std::string(request.romPath) + "\n") == std::string::npos ||
        claimed.find("\nSAV_PATH = sd:" + std::string(request.savePath) + "\n") == std::string::npos) {
        AppendBridgeLog("DS1.request_invalid");
        return Fail("Launch request changed. Open your game again from Aura.");
    }
    mkdir("/_aura/backups", 0777);
    mkdir("/_aura/logs", 0777);
    char err[160]{};
    if (!ValidateNdsRomHeader(kBootstrap, err, sizeof(err))) {
        AppendBridgeLog("DS1.bootstrap_invalid");
        return Fail(err);
    }
    if (aura::RestoreNdsBootstrapIniTx(kGlobal, kBackup, kJournal) ==
        aura::BootstrapRestoreStatus::FailedPreserveEvidence) {
        AppendBridgeLog("DS1.restore_failed");
        return Fail("Check the previous DS settings backup in Aura.");
    }
    std::string message;
    if (!aura::StageNdsBootstrapIniTx(kConsumed, kGlobal, kBackup, kJournal, "twlbridge", message)) {
        AppendBridgeLog("DS1.stage_failed");
        aura::RestoreNdsBootstrapIniTx(kGlobal, kBackup, kJournal);
        return Fail(message.c_str());
    }
    std::remove(kConsumed);
    AppendBridgeLog("DS1.handoff_started");
    BootTargetViaPicoLoader(kBootstrap, err, sizeof(err));
    // A successful handoff never returns. Restore immediately on local failure.
    AppendBridgeLog("DS1.handoff_failed");
    aura::RestoreNdsBootstrapIniTx(kGlobal, kBackup, kJournal);
    return Fail(err);
}
