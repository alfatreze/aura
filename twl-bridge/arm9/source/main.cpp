// SPDX-License-Identifier: Apache-2.0
// Headless Aura TWL Bridge starter ([N8]/[N9]):
// - Crash-safe atomic .bak backup & restore of /_nds/nds-bootstrap.ini
// - RAM-staged DMA handoff to nds-bootstrap or Aura Lite via Pico-Loader (no bytewise VRAM writes)

#include "aura/aura_atomic_fs.h"
#include "picoLoader7.h"

#include <fat.h>
#include <nds.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

namespace {

bool FileExists(const char* path) {
    return aura_fs_file_exists(path);
}

void AppendBridgeLog(const char* line) {
    mkdir("/_aura", 0777);
    mkdir("/_aura/logs", 0777);
    FILE* f = std::fopen("/_aura/logs/twl_bridge.log", "ab");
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
    outBuf = static_cast<u8*>(aligned_alloc(32, (static_cast<size_t>(sz) + 31u) & ~31u));
    if (!outBuf) {
        std::fclose(f);
        return false;
    }
    size_t n = std::fread(outBuf, 1, static_cast<size_t>(sz), f);
    std::fclose(f);
    if (n != static_cast<size_t>(sz)) {
        std::free(outBuf);
        outBuf = nullptr;
        return false;
    }
    outSize = n;
    return true;
}

bool BootTargetViaPicoLoader(const char* targetNdsPath, char* errOut, size_t errLen) {
    u8* buf9 = nullptr;
    size_t size9 = 0;
    if (!ReadWholeAligned("/_pico/picoLoader9.bin", buf9, size9, 512)) {
        std::snprintf(errOut, errLen, "Missing /_pico/picoLoader9.bin");
        return false;
    }
    u8* buf7 = nullptr;
    size_t size7 = 0;
    if (!ReadWholeAligned("/_pico/picoLoader7.bin", buf7, size7, sizeof(pload_header7_t))) {
        std::free(buf9);
        std::snprintf(errOut, errLen, "Missing /_pico/picoLoader7.bin");
        return false;
    }

    auto* hdrRam = reinterpret_cast<pload_header7_t*>(buf7);
    hdrRam->bootDrive = PLOAD_BOOT_DRIVE_DSI_SD;
    std::memset(&hdrRam->loadParams, 0, sizeof(hdrRam->loadParams));
    std::snprintf(hdrRam->loadParams.romPath, sizeof(hdrRam->loadParams.romPath), "%s", targetNdsPath);
    if (hdrRam->apiVersion >= 2) {
        std::memset(&hdrRam->v2, 0, sizeof(hdrRam->v2));
        std::snprintf(hdrRam->v2.launcherPath, sizeof(hdrRam->v2.launcherPath), "/_aura/lite_3ds.nds");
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

    DC_FlushRange(buf9, size9);
    dmaCopyHalfWords(3, buf9, (void*)0x06800000, (size9 + 1u) & ~1u);
    std::free(buf9);

    DC_FlushRange(buf7, size7);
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

const char* LocateBootstrapOrFallback() {
    static constexpr const char* kCandidates[] = {
        "/_nds/nds-bootstrap-release.nds",
        "/_nds/nds-bootstrap.nds",
        "/_aura/lite_3ds.nds",
        "/_picoboot.nds",
    };
    for (const char* p : kCandidates) {
        if (FileExists(p)) return p;
    }
    return nullptr;
}

}  // namespace

int main(void) {
    consoleDemoInit();
    std::printf("Aura TWL Bridge v0.3\n");
    std::printf("Mode: %s\n\n", isDSiMode() ? "TWL / DSi" : "NTR");

    if (!fatInitDefault()) {
        std::printf("FAT init failed.\nPress START to exit.\n");
        while (1) {
            swiWaitForVBlank();
            scanKeys();
            if (keysDown() & KEY_START) break;
        }
        return 1;
    }

    mkdir("/_aura", 0777);
    mkdir("/_aura/backups", 0777);
    mkdir("/_aura/logs", 0777);
    mkdir("/_nds", 0777);

    static constexpr const char* kAuraIni = "/_aura/nds-bootstrap.ini";
    static constexpr const char* kGlobalIni = "/_nds/nds-bootstrap.ini";
    static constexpr const char* kBackupIni = "/_aura/backups/nds-bootstrap.ini.bak";

    aura_recover_atomic_file(kGlobalIni);
    aura_recover_atomic_file(kBackupIni);

    if (FileExists(kAuraIni)) {
        if (FileExists(kGlobalIni) && !FileExists(kBackupIni)) {
            if (aura_atomic_copy_file(kGlobalIni, kBackupIni)) {
                AppendBridgeLog("Backed up /_nds/nds-bootstrap.ini -> /_aura/backups/");
            }
        }
        if (aura_atomic_copy_file(kAuraIni, kGlobalIni)) {
            std::remove(kAuraIni);
            AppendBridgeLog("Staged Aura ini atomically to /_nds/nds-bootstrap.ini");
        }
    } else if (FileExists(kBackupIni)) {
        // Restore user's original nds-bootstrap.ini when invoked without a pending Aura launch.
        if (aura_atomic_copy_file(kBackupIni, kGlobalIni)) {
            std::remove(kBackupIni);
            AppendBridgeLog("Restored /_nds/nds-bootstrap.ini from backup");
            std::printf("Restored original /_nds/nds-bootstrap.ini.\n");
        }
    }

    const char* target = LocateBootstrapOrFallback();
    if (target) {
        char bootErr[64]{};
        AppendBridgeLog(target);
        std::printf("Booting %s...\n", target);
        if (!BootTargetViaPicoLoader(target, bootErr, sizeof(bootErr))) {
            AppendBridgeLog(bootErr);
            std::printf("Boot error: %s\n", bootErr);
        }
    } else {
        AppendBridgeLog("No nds-bootstrap or Aura Lite binary found on SD");
        std::printf("Missing nds-bootstrap / Aura Lite on SD.\nCopy /_nds/nds-bootstrap.nds or /_aura/lite_3ds.nds.\n");
    }

    std::printf("\nPress START to exit.\n");
    while (1) {
        swiWaitForVBlank();
        scanKeys();
        if (keysDown() & KEY_START) break;
    }
    return 0;
}
