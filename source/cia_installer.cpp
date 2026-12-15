#include "aura3ds/cia_installer.hpp"
#include "aura/metadata.hpp"

#include <cstdio>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#ifdef __3DS__
#include <3ds.h>
#endif

namespace aura3ds {

bool InstallCiaFile(const std::string& path, bool deleteAfter, const InstallProgressCallback& cb, std::string& outError) {
#ifdef __3DS__
    struct stat st{};
    if (stat(path.c_str(), &st) != 0 || st.st_size <= 0) {
        outError = "Could not open .cia file";
        return false;
    }
    uint64_t totalSize = static_cast<uint64_t>(st.st_size);

    FILE* src = std::fopen(path.c_str(), "rb");
    if (!src) {
        outError = "Failed opening .cia";
        return false;
    }

    Handle ciaHandle = 0;
    Result rc = AM_StartCiaInstall(MEDIATYPE_SD, &ciaHandle);
    if (R_FAILED(rc)) {
        std::fclose(src);
        outError = "AM_StartCiaInstall failed";
        return false;
    }

    std::vector<u8> chunk(128 * 1024);
    uint64_t offset = 0;
    u64 startTick = svcGetSystemTick();

    while (offset < totalSize) {
        size_t n = std::fread(chunk.data(), 1, chunk.size(), src);
        if (n == 0) break;

        u32 written = 0;
        rc = FSFILE_Write(ciaHandle, &written, offset, chunk.data(), static_cast<u32>(n), FS_WRITE_FLUSH);
        if (R_FAILED(rc) || written != n) {
            AM_CancelCIAInstall(ciaHandle);
            std::fclose(src);
            outError = "FSFILE_Write failed during .cia install";
            return false;
        }
        offset += written;

        if (cb) {
            u64 elapsedTicks = svcGetSystemTick() - startTick;
            double secs = static_cast<double>(elapsedTicks) / SYSCLOCK_ARM11;
            double mbps = (secs > 0.05) ? (static_cast<double>(offset) / (1024.0 * 1024.0) / secs) : 0.0;
            InstallProgress prog;
            prog.active = true;
            prog.percent = static_cast<uint8_t>((offset * 100ULL) / totalSize);
            prog.bytesDone = offset;
            prog.bytesTotal = totalSize;
            prog.speedMBs = mbps;
            prog.title = path;
            prog.statusLine = "Installing .cia...";
            cb(prog);
        }
    }

    std::fclose(src);
    rc = AM_FinishCiaInstall(ciaHandle);
    if (R_FAILED(rc)) {
        AM_CancelCIAInstall(ciaHandle);
        outError = "AM_FinishCiaInstall failed";
        return false;
    }

    if (deleteAfter) {
        std::remove(path.c_str());
    }

    if (cb) {
        InstallProgress done;
        done.done = true;
        done.percent = 100;
        done.bytesDone = totalSize;
        done.bytesTotal = totalSize;
        done.title = path;
        done.statusLine = "Installed as Gift!";
        cb(done);
    }
    return true;
#else
    (void)path; (void)deleteAfter; (void)cb;
    outError = "CIA installation requires 3DS AM service";
    return false;
#endif
}

bool DeleteUserTitle(uint64_t titleId, uint8_t mediaType, std::string& outError) {
#ifdef __3DS__
    Result rc = AM_DeleteUserTitle(static_cast<FS_MediaType>(mediaType), titleId);
    if (R_FAILED(rc)) {
        outError = "AM_DeleteUserTitle failed";
        return false;
    }
    return true;
#else
    (void)titleId; (void)mediaType;
    outError = "DeleteUserTitle requires 3DS AM service";
    return false;
#endif
}

uint32_t CleanUnusedTickets(std::string& outError) {
#ifdef __3DS__
    u32 ticketCount = 0;
    if (R_FAILED(AM_GetTicketCount(&ticketCount)) || ticketCount == 0) return 0;
    std::vector<u64> tickets(ticketCount);
    u32 tRead = 0;
    if (R_FAILED(AM_GetTicketList(&tRead, ticketCount, 0, tickets.data()))) {
        outError = "Could not list tickets";
        return 0;
    }

    u32 sdCount = 0;
    std::vector<u64> installed;
    if (R_SUCCEEDED(AM_GetTitleCount(MEDIATYPE_SD, &sdCount)) && sdCount > 0) {
        installed.resize(sdCount);
        u32 r = 0;
        AM_GetTitleList(&r, MEDIATYPE_SD, sdCount, installed.data());
    }

    uint32_t cleaned = 0;
    for (u32 i = 0; i < tRead; ++i) {
        u64 tid = tickets[i];
        u32 hi = static_cast<u32>(tid >> 32);
        // Never touch system title tickets! Only clean orphaned user application tickets.
        if (hi != 0x00040000u) continue;
        bool found = false;
        for (u64 inst : installed) {
            if (inst == tid) { found = true; break; }
        }
        if (!found && R_SUCCEEDED(AM_DeleteTicket(tid))) {
            ++cleaned;
        }
    }
    return cleaned;
#else
    (void)outError;
    return 0;
#endif
}

bool BackupSaveMetadata(const TitleEntry& entry, std::string& outPath) {
#ifdef __3DS__
    mkdir("sdmc:/_aura", 0777);
    mkdir("sdmc:/_aura/saves", 0777);
#endif
    std::string dest = "sdmc:/_aura/saves/" + aura::FormatTitleIdHex(entry.titleId) + ".meta";
    FILE* f = std::fopen(dest.c_str(), "wb");
    if (!f) return false;
    std::fprintf(f, "name=%s\nslot=%u\ntitleId=%s\n", entry.name.c_str(), static_cast<unsigned>(entry.saveSlot), aura::FormatTitleIdHex(entry.titleId).c_str());
    std::fclose(f);
    outPath = dest;
    return true;
}

}  // namespace aura3ds
