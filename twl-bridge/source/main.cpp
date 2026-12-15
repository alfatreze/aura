// SPDX-License-Identifier: Apache-2.0
// Headless Aura TWL Bridge starter: validates /_aura/nds-bootstrap.ini,
// preserves existing /_nds/nds-bootstrap.ini via /_aura/backups/, and stages
// handoff to /_nds/nds-bootstrap*.nds or Aura Lite (/ _aura/lite_3ds.nds).

#include <fat.h>
#include <nds.h>

#include <cstdio>
#include <cstring>
#include <sys/stat.h>

namespace {

bool FileExists(const char* path) {
    struct stat st{};
    return stat(path, &st) == 0 && !S_ISDIR(st.st_mode);
}

bool AtomicCopyFile(const char* src, const char* dst) {
    FILE* in = std::fopen(src, "rb");
    if (!in) return false;

    char partPath[256]{};
    std::snprintf(partPath, sizeof(partPath), "%s.part", dst);
    FILE* out = std::fopen(partPath, "wb");
    if (!out) {
        std::fclose(in);
        return false;
    }

    char buf[4096]{};
    size_t n = 0;
    bool writeOk = true;
    while ((n = std::fread(buf, 1, sizeof(buf), in)) > 0) {
        if (std::fwrite(buf, 1, n, out) != n) {
            writeOk = false;
            break;
        }
    }
    std::fclose(in);
    std::fflush(out);
    std::fclose(out);

    if (!writeOk) {
        std::remove(partPath);
        return false;
    }
    std::remove(dst);
    if (std::rename(partPath, dst) != 0) {
        std::remove(partPath);
        return false;
    }
    return true;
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
    std::printf("Aura TWL Bridge v0.2 Starter\n");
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

    static constexpr const char* kAuraIni = "/_aura/nds-bootstrap.ini";
    static constexpr const char* kGlobalIni = "/_nds/nds-bootstrap.ini";
    static constexpr const char* kBackupIni = "/_aura/backups/nds-bootstrap.ini.bak";

    if (!FileExists(kAuraIni)) {
        AppendBridgeLog("Missing /_aura/nds-bootstrap.ini");
        std::printf("No staged /_aura/nds-bootstrap.ini.\nLaunch an .nds title from Aura first.\n");
    } else {
        // Protect user's existing TWiLight/nds-bootstrap config before staging Aura's profile.
        if (FileExists(kGlobalIni) && !FileExists(kBackupIni)) {
            if (AtomicCopyFile(kGlobalIni, kBackupIni)) {
                AppendBridgeLog("Backed up /_nds/nds-bootstrap.ini -> /_aura/backups/");
            }
        }
        mkdir("/_nds", 0777);
        if (AtomicCopyFile(kAuraIni, kGlobalIni)) {
            AppendBridgeLog("Staged Aura ini atomically to /_nds/nds-bootstrap.ini");
        }
    }

    const char* target = LocateBootstrapOrFallback();
    if (target) {
        AppendBridgeLog(target);
        std::printf("Staged launch target:\n  %s\n", target);
        std::printf("\nINI backed up safely to:\n  %s\n", kBackupIni);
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
