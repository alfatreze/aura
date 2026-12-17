// SPDX-License-Identifier: Apache-2.0
// Headless Aura TWL Bridge starter ([N8]/[N9]):
// - Crash-safe atomic .bak backup & restore of /_nds/nds-bootstrap.ini
// - Embedded, console SD only ARM7/ARM9 stages for nds-bootstrap

#include "aura/aura_atomic_fs.h"
#include "aura/aura_launch_state.h"
#include "../../../include/aura3ds/bridge_runtime.hpp"
#include <ctime>
#include "aura/nds_bootstrap_tx.hpp"
extern "C" const unsigned char aura_sd7[], aura_sd7_end[], aura_sd9[], aura_sd9_end[];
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
    if (!aura_bridge::CompatibleBootstrap(hdr, n, romSize)) {
        std::snprintf(errOut, errLen, "Check nds-bootstrap on your console SD in Aura Lens.");
        return false;
    }
    return true;
}

bool BootBootstrap(char* errOut, size_t errLen) {
    const auto size7 = uintptr_t(aura_sd7_end) - uintptr_t(aura_sd7);
    const auto size9 = uintptr_t(aura_sd9_end) - uintptr_t(aura_sd9);
    if (!isDSiMode() || size7 < 0x418 || size9 < 512 || size7 > 0x40000 || size9 > 0x20000 ||
        (size7 | size9) & 3u) {
        std::snprintf(errOut, errLen, "Check Aura DS Bridge installation and DSi mode.");
        return false;
    }

    REG_MASTER_BRIGHT = 0x4010;
    REG_MASTER_BRIGHT_SUB = 0x4010;
    REG_DISPCNT = 0;
    REG_DISPCNT_SUB = 0;

    vramSetBankA(VRAM_A_LCD);
    vramSetBankB(VRAM_B_LCD);
    vramSetBankC(VRAM_C_LCD);
    vramSetBankD(VRAM_D_LCD);

    DC_FlushRange(aura_sd9, (size9 + 31u) & ~31u);
    dmaCopyHalfWords(3, aura_sd9, (void*)0x06800000, size9);
    DC_FlushRange(aura_sd7, (size7 + 31u) & ~31u);
    dmaCopyHalfWords(3, aura_sd7, (void*)0x06840000, size7);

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
    fifoSendValue32(FIFO_USER_01, 1u);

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
    BootBootstrap(err, sizeof(err));
    // A successful handoff never returns. Restore immediately on local failure.
    AppendBridgeLog("DS1.handoff_failed");
    aura::RestoreNdsBootstrapIniTx(kGlobal, kBackup, kJournal);
    return Fail(err);
}
