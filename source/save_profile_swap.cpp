#include "aura3ds/save_profile_swap.hpp"
#include "aura/aura_atomic_fs.h"
#include "aura3ds/logger.hpp"
#include "aura3ds/profile_store.hpp"
#include "aura3ds/save_manager.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>

#ifdef __3DS__
#include <3ds.h>
#endif

namespace aura3ds {
namespace {

std::string ResolveOwnerFallbackUid(const aura::ProfilesManifest& manifest) {
    for (const auto& p : manifest.profiles) {
        if (p.isOwner) return aura::SanitizeProfileUid8(p.uid8);
    }
    if (!manifest.profiles.empty()) {
        return aura::SanitizeProfileUid8(manifest.profiles[0].uid8);
    }
    return "owner001";
}

std::string ResolveProfileDisplayName(const aura::ProfilesManifest& manifest, const std::string& uid8) {
    const std::string clean = aura::SanitizeProfileUid8(uid8);
    for (const auto& p : manifest.profiles) {
        if (p.uid8 == clean) return p.displayName;
    }
    return clean;
}

bool IsCtrSdEligibleKind(const TitleEntry& entry) {
    return (entry.platform == PlatformKind::Ctr3ds || entry.platform == PlatformKind::VirtualConsole) &&
           entry.mediaType == 1 && entry.titleId != 0;
}

bool ActiveProfileIsOwner(const aura::ProfilesManifest& manifest) {
    const std::string cleanActive = aura::SanitizeProfileUid8(manifest.activeUid);
    for (const auto& p : manifest.profiles) {
        if (p.uid8 == cleanActive) return p.isOwner;
    }
    return true;
}

bool ContainsAsciiInsensitive(std::string_view hay, std::string_view needle) {
    if (needle.empty()) return true;
    auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
    });
    return it != hay.end();
}

CtrSaveSwapStatus ClassifyProbeFailureStatus(const std::string& err) {
    if (ContainsAsciiInsensitive(err, "uninitialized") ||
        ContainsAsciiInsensitive(err, "no initialized") ||
        ContainsAsciiInsensitive(err, "not found")) {
        return CtrSaveSwapStatus::UninitializedSave;
    }
    return CtrSaveSwapStatus::AccessOrStorageError;
}

bool HasPendingSwapJournalFile(const std::string& sdRoot) {
    if (sdRoot.empty()) return false;
    const std::string j = aura::SwapJournalFile(sdRoot);
    return aura_fs_file_exists(j.c_str()) ||
           aura_fs_file_exists((j + ".bak").c_str()) ||
           aura_fs_file_exists((j + ".part").c_str()) ||
           HasPending3dsRestoreJournal(sdRoot);
}

bool ParseHex16(const std::string& s, uint64_t& outTid) {
    if (s.size() != 16) return false;
    uint64_t tid = 0;
    for (char c : s) {
        tid <<= 4;
        if (c >= '0' && c <= '9') tid |= static_cast<uint64_t>(c - '0');
        else if (c >= 'A' && c <= 'F') tid |= static_cast<uint64_t>(c - 'A' + 10);
        else if (c >= 'a' && c <= 'f') tid |= static_cast<uint64_t>(c - 'a' + 10);
        else return false;
    }
    outTid = tid;
    return tid != 0;
}

#ifdef __3DS__
struct ArchiveGuard {
    FS_Archive handle = 0;
    bool open = false;
    ~ArchiveGuard() {
        if (open && handle != 0) {
            FSUSER_CloseArchive(handle);
        }
    }
};

struct DirGuard {
    Handle handle = 0;
    bool open = false;
    ~DirGuard() {
        if (open && handle != 0) {
            FSDIR_Close(handle);
        }
    }
};

struct FileGuard {
    Handle handle = 0;
    bool open = false;
    ~FileGuard() {
        if (open && handle != 0) {
            FSFILE_Close(handle);
        }
    }
};

void FillUserSaveArchivePath(uint64_t titleId, u32 (&outData)[3]) {
    outData[0] = MEDIATYPE_SD;
    outData[1] = static_cast<u32>(titleId & 0xFFFFFFFFULL);
    outData[2] = static_cast<u32>(titleId >> 32);
}

std::string Utf16ZToUtf8(const u16* src, size_t maxUnits) {
    std::string out;
    for (size_t i = 0; i < maxUnits; ++i) {
        u32 cp = src[i];
        if (cp == 0) break;
        if (cp >= 0xD800u && cp <= 0xDBFFu && (i + 1) < maxUnits) {
            u32 lo = src[i + 1];
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                ++i;
            }
        }
        if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return out;
}

std::vector<u16> Utf8ToUtf16Z(std::string_view s) {
    std::vector<u16> out;
    out.reserve(s.size() + 1);
    size_t i = 0;
    while (i < s.size()) {
        u32 cp = static_cast<unsigned char>(s[i]);
        if (cp < 0x80u) {
            ++i;
        } else if ((cp & 0xE0u) == 0xC0u && i + 1 < s.size()) {
            cp = ((cp & 0x1Fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
            i += 2;
        } else if ((cp & 0xF0u) == 0xE0u && i + 2 < s.size()) {
            cp = ((cp & 0x0Fu) << 12) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
            i += 3;
        } else if ((cp & 0xF8u) == 0xF0u && i + 3 < s.size()) {
            cp = ((cp & 0x07u) << 18) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(s[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(s[i + 3]) & 0x3Fu);
            i += 4;
        } else {
            cp = '?';
            ++i;
        }
        if (cp <= 0xFFFFu) {
            out.push_back(static_cast<u16>(cp));
        } else {
            cp -= 0x10000u;
            out.push_back(static_cast<u16>(0xD800u + (cp >> 10)));
            out.push_back(static_cast<u16>(0xDC00u + (cp & 0x3FFu)));
        }
    }
    out.push_back(0);
    return out;
}

bool ExportArchiveDirRecursive(
    FS_Archive arch,
    const std::string& archDir,
    std::vector<aura::SaveFileEntry>& outFiles,
    std::string& outError,
    int depth = 0,
    uint64_t maxTotalBytes = 16ULL * 1024ULL * 1024ULL,
    uint64_t* runningTotalBytes = nullptr) {

    uint64_t localTotalBytes = 0;
    if (!runningTotalBytes) {
        runningTotalBytes = &localTotalBytes;
    }
    if (depth > 12) {
        outError = "Save archive exceeds maximum directory depth (12)";
        return false;
    }

    std::vector<u16> dirPathU16 = Utf8ToUtf16Z(archDir);
    DirGuard dir;
    Result rc = FSUSER_OpenDirectory(
        &dir.handle,
        arch,
        FS_Path{PATH_UTF16, static_cast<u32>(dirPathU16.size() * sizeof(u16)), dirPathU16.data()});
    if (R_FAILED(rc)) {
        outError = "FSUSER_OpenDirectory failed reading save archive";
        return false;
    }
    dir.open = true;

    uint32_t nonIgnoredChildren = 0;
    std::vector<u8> chunk(32 * 1024);
    FS_DirectoryEntry entries[16]{};
    for (;;) {
        u32 readCount = 0;
        rc = FSDIR_Read(dir.handle, &readCount, 16, entries);
        if (R_FAILED(rc)) {
            outError = "FSDIR_Read failed enumerating save archive";
            return false;
        }
        if (readCount == 0) break;

        for (u32 i = 0; i < readCount; ++i) {
            std::string ename = Utf16ZToUtf8(entries[i].name, 0x106);
            if (ename.empty() || ename == "." || ename == "..") continue;
            ++nonIgnoredChildren;
            std::string childPath = (archDir == "/") ? ("/" + ename) : (archDir + "/" + ename);

            if (entries[i].attributes & FS_ATTRIBUTE_DIRECTORY) {
                if (!ExportArchiveDirRecursive(
                        arch, childPath, outFiles, outError, depth + 1, maxTotalBytes, runningTotalBytes)) {
                    return false;
                }
            } else {
                std::vector<u16> filePathU16 = Utf8ToUtf16Z(childPath);
                FileGuard srcFile;
                rc = FSUSER_OpenFile(
                    &srcFile.handle,
                    arch,
                    FS_Path{PATH_UTF16, static_cast<u32>(filePathU16.size() * sizeof(u16)), filePathU16.data()},
                    FS_OPEN_READ,
                    0);
                if (R_FAILED(rc)) {
                    outError = "FSUSER_OpenFile failed reading save entry";
                    return false;
                }
                srcFile.open = true;

                u64 fileSize = 0;
                rc = FSFILE_GetSize(srcFile.handle, &fileSize);
                if (R_FAILED(rc)) {
                    fileSize = entries[i].fileSize;
                }
                if (maxTotalBytes > 0 &&
                    (fileSize > maxTotalBytes || *runningTotalBytes + fileSize > maxTotalBytes)) {
                    outError = "Live save tree exceeds hardware RAM budget before allocation";
                    return false;
                }
                *runningTotalBytes += fileSize;

                aura::SaveFileEntry sfe;
                sfe.relPath = std::move(childPath);
                sfe.isDir = false;
                sfe.data.resize(static_cast<size_t>(fileSize));

                u64 offset = 0;
                while (offset < fileSize) {
                    u32 want = static_cast<u32>(std::min<u64>(chunk.size(), fileSize - offset));
                    u32 got = 0;
                    rc = FSFILE_Read(srcFile.handle, &got, offset, chunk.data(), want);
                    if (R_FAILED(rc) || got == 0) {
                        outError = "FSFILE_Read failed exporting save file";
                        return false;
                    }
                    std::memcpy(sfe.data.data() + static_cast<size_t>(offset), chunk.data(), got);
                    offset += got;
                }
                outFiles.push_back(std::move(sfe));
            }
        }
    }
    if (archDir != "/" && nonIgnoredChildren == 0) {
        outFiles.push_back(aura::SaveFileEntry{archDir, {}, true});
    }
    return true;
}

bool ClearArchiveRootContents(FS_Archive arch, std::string& outError) {
    std::vector<u16> rootU16 = Utf8ToUtf16Z("/");
    FS_Path rootPath{PATH_UTF16, static_cast<u32>(rootU16.size() * sizeof(u16)), rootU16.data()};

    struct TopEntry {
        std::string path;
        bool isDir = false;
    };
    std::vector<TopEntry> toDelete;

    {
        DirGuard dir;
        Result rc = FSUSER_OpenDirectory(&dir.handle, arch, rootPath);
        if (R_FAILED(rc)) {
            outError = "FSUSER_OpenDirectory failed clearing save archive";
            return false;
        }
        dir.open = true;

        FS_DirectoryEntry entries[16]{};
        for (;;) {
            u32 readCount = 0;
            rc = FSDIR_Read(dir.handle, &readCount, 16, entries);
            if (R_FAILED(rc)) {
                outError = "FSDIR_Read failed clearing save archive";
                return false;
            }
            if (readCount == 0) break;
            for (u32 i = 0; i < readCount; ++i) {
                std::string ename = Utf16ZToUtf8(entries[i].name, 0x106);
                if (ename.empty() || ename == "." || ename == "..") continue;
                toDelete.push_back({std::string("/") + ename, (entries[i].attributes & FS_ATTRIBUTE_DIRECTORY) != 0});
            }
        }
    }

    for (const auto& item : toDelete) {
        std::vector<u16> itemU16 = Utf8ToUtf16Z(item.path);
        FS_Path itemPath{PATH_UTF16, static_cast<u32>(itemU16.size() * sizeof(u16)), itemU16.data()};
        Result rc = item.isDir
            ? FSUSER_DeleteDirectoryRecursively(arch, itemPath)
            : FSUSER_DeleteFile(arch, itemPath);
        if (R_FAILED(rc)) {
            outError = "Failed clearing existing entry in save archive";
            return false;
        }
    }
    return true;
}

bool EnsureArchiveDir(
    FS_Archive arch,
    const std::string& dirPath,
    std::vector<std::string>& createdDirs,
    const char* errorLabel,
    std::string& outError) {

    if (std::find(createdDirs.begin(), createdDirs.end(), dirPath) != createdDirs.end()) {
        return true;
    }
    std::vector<u16> dirU16 = Utf8ToUtf16Z(dirPath);
    FS_Path ap{PATH_UTF16, static_cast<u32>(dirU16.size() * sizeof(u16)), dirU16.data()};
    Result rc = FSUSER_CreateDirectory(arch, ap, 0);
    if (R_FAILED(rc) && R_SUMMARY(rc) != RS_INVALIDSTATE) {
        DirGuard testDir;
        if (R_FAILED(FSUSER_OpenDirectory(&testDir.handle, arch, ap))) {
            outError = errorLabel;
            return false;
        }
        testDir.open = true;
    }
    createdDirs.push_back(dirPath);
    return true;
}

bool EnsureArchiveParentDirs(
    FS_Archive arch,
    const std::string& cleanRelPath,
    std::vector<std::string>& createdDirs,
    std::string& outError) {

    size_t pos = 1;
    while (pos < cleanRelPath.size()) {
        size_t slash = cleanRelPath.find('/', pos);
        if (slash == std::string::npos) break;
        std::string dirPath = cleanRelPath.substr(0, slash);
        if (!EnsureArchiveDir(arch, dirPath, createdDirs, "FSUSER_CreateDirectory failed during save restore", outError)) {
            return false;
        }
        pos = slash + 1;
    }
    return true;
}
#endif

}  // namespace

#ifdef __3DS__
CtrArchiveProbeResult Ctr3dsSaveSwapHost::ProbeTitleEligibility(
    uint64_t titleId, uint8_t mediaType, bool& outDuplicateData, std::string& outError) {

    outDuplicateData = false;
    if (titleId == 0 || mediaType != MEDIATYPE_SD) {
        outError = "Only installed SD digital 3DS titles support save profile swapping";
        return CtrArchiveProbeResult::IneligibleTitle;
    }

    u32 archivePathData[3]{};
    FillUserSaveArchivePath(titleId, archivePathData);
    FS_Path archPath{PATH_BINARY, sizeof(archivePathData), archivePathData};

    ArchiveGuard arch;
    Result openRc = FSUSER_OpenArchive(&arch.handle, ARCHIVE_USER_SAVEDATA, archPath);
    if (R_FAILED(openRc)) {
        if (R_SUMMARY(openRc) == RS_NOTFOUND) {
            outError = "Title save data is uninitialized (no initialized User SaveData archive)";
            return CtrArchiveProbeResult::UninitializedSave;
        }
        char buf[80]{};
        std::snprintf(buf, sizeof(buf), "Save archive access error (0x%08X)", static_cast<unsigned>(openRc));
        outError = buf;
        return CtrArchiveProbeResult::AccessOrStorageError;
    }
    arch.open = true;

    u32 totalSize = 0;
    u32 dirs = 0;
    u32 files = 0;
    bool dup = false;
    Result fmtRc = FSUSER_GetFormatInfo(&totalSize, &dirs, &files, &dup, ARCHIVE_USER_SAVEDATA, archPath);
    if (R_FAILED(fmtRc)) {
        if (R_SUMMARY(fmtRc) == RS_NOTFOUND) {
            outError = "Title save data is uninitialized";
            return CtrArchiveProbeResult::UninitializedSave;
        }
        char buf[80]{};
        std::snprintf(buf, sizeof(buf), "Save format query failed (0x%08X)", static_cast<unsigned>(fmtRc));
        outError = buf;
        return CtrArchiveProbeResult::AccessOrStorageError;
    }

    outDuplicateData = dup;
    if (!dup) {
        outError = "Title SaveData archive has duplicateData=false";
        return CtrArchiveProbeResult::DuplicateUnsupported;
    }
    return CtrArchiveProbeResult::Eligible;
}

bool Ctr3dsSaveSwapHost::CheckTitleEligibleAndDuplicateData(
    uint64_t titleId, uint8_t mediaType, bool& outDuplicateData, std::string& outError) {

    CtrArchiveProbeResult probe = ProbeTitleEligibility(titleId, mediaType, outDuplicateData, outError);
    return probe == CtrArchiveProbeResult::Eligible || probe == CtrArchiveProbeResult::DuplicateUnsupported;
}

bool Ctr3dsSaveSwapHost::ExportLiveSaveFiles(
    uint64_t titleId, uint8_t mediaType, std::vector<aura::SaveFileEntry>& outFiles, std::string& outError) {

    outFiles.clear();
    if (titleId == 0 || mediaType != MEDIATYPE_SD) {
        outError = "Only installed SD digital 3DS titles support save export";
        return false;
    }

    u32 archivePathData[3]{};
    FillUserSaveArchivePath(titleId, archivePathData);
    ArchiveGuard arch;
    Result rc = FSUSER_OpenArchive(
        &arch.handle,
        ARCHIVE_USER_SAVEDATA,
        FS_Path{PATH_BINARY, sizeof(archivePathData), archivePathData});
    if (R_FAILED(rc)) {
        outError = "Failed opening User SaveData archive for export";
        return false;
    }
    arch.open = true;

    return ExportArchiveDirRecursive(arch.handle, "/", outFiles, outError, 0, _maxSaveTreeBytes, nullptr);
}

bool Ctr3dsSaveSwapHost::WriteAndCommitLiveSaveFiles(
    uint64_t titleId, uint8_t mediaType, const std::vector<aura::SaveFileEntry>& files, std::string& outError) {

    if (titleId == 0 || mediaType != MEDIATYPE_SD) {
        outError = "Only installed SD digital 3DS titles support save restore";
        return false;
    }

    u32 archivePathData[3]{};
    FillUserSaveArchivePath(titleId, archivePathData);
    ArchiveGuard arch;
    Result rc = FSUSER_OpenArchive(
        &arch.handle,
        ARCHIVE_USER_SAVEDATA,
        FS_Path{PATH_BINARY, sizeof(archivePathData), archivePathData});
    if (R_FAILED(rc)) {
        outError = "Failed opening User SaveData archive for restore";
        return false;
    }
    arch.open = true;

    if (!ClearArchiveRootContents(arch.handle, outError)) {
        return false;
    }

    std::vector<std::string> createdDirs;
    for (const auto& f : files) {
        std::string rel = f.relPath;
        while (rel.size() > 1 && rel.back() == '/') rel.pop_back();
        if (rel.empty()) continue;
        if (rel.front() != '/') rel.insert(rel.begin(), '/');
        if (rel.find("..") != std::string::npos) {
            outError = "Rejected invalid relative save path";
            return false;
        }
        if (rel == "/") continue;
        if (!EnsureArchiveParentDirs(arch.handle, rel, createdDirs, outError)) {
            return false;
        }
        if (f.isDir) {
            if (!EnsureArchiveDir(
                    arch.handle,
                    rel,
                    createdDirs,
                    "FSUSER_CreateDirectory failed restoring empty save directory",
                    outError)) {
                return false;
            }
            continue;
        }

        std::vector<u16> fileU16 = Utf8ToUtf16Z(rel);
        FS_Path filePath{PATH_UTF16, static_cast<u32>(fileU16.size() * sizeof(u16)), fileU16.data()};

        FSUSER_DeleteFile(arch.handle, filePath);
        rc = FSUSER_CreateFile(arch.handle, filePath, 0, static_cast<u64>(f.data.size()));
        if (R_FAILED(rc)) {
            outError = "FSUSER_CreateFile failed writing save archive";
            return false;
        }

        FileGuard dstFile;
        rc = FSUSER_OpenFile(&dstFile.handle, arch.handle, filePath, FS_OPEN_WRITE, 0);
        if (R_FAILED(rc)) {
            outError = "FSUSER_OpenFile failed writing save archive";
            return false;
        }
        dstFile.open = true;

        u64 offset = 0;
        const u64 total = static_cast<u64>(f.data.size());
        while (offset < total) {
            u32 chunk = static_cast<u32>(std::min<u64>(32 * 1024, total - offset));
            u32 written = 0;
            rc = FSFILE_Write(
                dstFile.handle,
                &written,
                offset,
                f.data.data() + static_cast<size_t>(offset),
                chunk,
                FS_WRITE_FLUSH);
            if (R_FAILED(rc) || written != chunk) {
                outError = "FSFILE_Write failed writing save archive";
                return false;
            }
            offset += written;
        }
    }

    rc = FSUSER_ControlArchive(arch.handle, ARCHIVE_ACTION_COMMIT_SAVE_DATA, nullptr, 0, nullptr, 0);
    if (R_FAILED(rc)) {
        outError = "ARCHIVE_ACTION_COMMIT_SAVE_DATA failed";
        return false;
    }
    return true;
}

bool Ctr3dsSaveSwapHost::DeleteSdSecureValue(uint64_t titleId, std::string& outError) {
    if (titleId == 0) {
        outError = "Invalid Title ID for secure value deletion";
        return false;
    }
    u64 secInput = (static_cast<u64>(SECUREVALUE_SLOT_SD) << 32) | (titleId & 0x0FFFFFFFULL);
    u8 existed = 0;
    Result rc = FSUSER_ControlSecureSave(
        SECURESAVE_ACTION_DELETE,
        &secInput, sizeof(secInput),
        &existed, sizeof(existed));
    if (R_FAILED(rc) && R_SUMMARY(rc) != RS_NOTFOUND) {
        char buf[64]{};
        std::snprintf(buf, sizeof(buf), "FSUSER_ControlSecureSave failed (0x%08X)", static_cast<unsigned>(rc));
        outError = buf;
        return false;
    }
    return true;
}
#endif

std::string MakeSwapTimestamp() {
    time_t now = std::time(nullptr);
    struct tm* tmNow = std::localtime(&now);
    char tbuf[32] = "20261215_000000";
    if (tmNow) {
        std::snprintf(tbuf, sizeof(tbuf), "%04d%02d%02d_%02d%02d%02d",
            tmNow->tm_year + 1900, tmNow->tm_mon + 1, tmNow->tm_mday,
            tmNow->tm_hour, tmNow->tm_min, tmNow->tm_sec);
    }
    return std::string(tbuf);
}

std::optional<aura::ActiveSaveOwnerRecord> LookupActive3dsSaveOwner(
    const std::string& sdRoot,
    uint64_t titleId) {

    if (sdRoot.empty() || titleId == 0) return std::nullopt;
    const std::string path = aura::ActiveSaveOwnersFile(sdRoot);
    std::vector<aura::ActiveSaveOwnerRecord> recs;
    std::string err;
    if (!aura::LoadActiveSaveOwnersStrict(path, recs, err)) {
        return std::nullopt;
    }
    const std::string tidHex = aura::FormatTitleId16Hex(titleId);
    for (const auto& r : recs) {
        if (r.titleIdHex == tidHex) return r;
    }
    return std::nullopt;
}

bool RecoverInterrupted3dsSaveSwap(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    std::string& outNote) {

    outNote.clear();
    const aura::RecoverOutcome outcome = aura::RecoverInterruptedSwapEx(sdRoot, host, outNote);
    if (outcome == aura::RecoverOutcome::BlockedNeedsIntervention) {
        if (!outNote.empty()) {
            AuraLog(LogLevel::Warn, "3DS save recovery blocked: " + outNote);
        }
        return false;
    }
    std::string restoreNote;
    const aura::RecoverOutcome restoreOutcome = RecoverInterrupted3dsRestore(sdRoot, host, restoreNote);
    if (restoreOutcome == aura::RecoverOutcome::BlockedNeedsIntervention) {
        outNote = restoreNote;
        if (!outNote.empty()) {
            AuraLog(LogLevel::Warn, "3DS restore recovery blocked: " + outNote);
        }
        return false;
    }
    if (outNote.empty() && !restoreNote.empty()) {
        outNote = restoreNote;
    }
    if (aura::ConsumeAndTrustPendingCtrLaunchSession(sdRoot, host)) {
        AuraLog(LogLevel::Info, "Trusted completed Aura 3DS play session save fingerprint");
    }
    if (!outNote.empty()) {
        AuraLog(LogLevel::Info, "3DS save recovery: " + outNote);
    }
    return true;
}

aura::SwapResult SwapTitleSaveProfileOn3ds(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    uint64_t titleId,
    uint8_t mediaType,
    const std::string& fromUid,
    const std::string& toUid,
    const std::string& timestamp,
    uint64_t maxSaveTreeBytes,
    bool allowCreateFreshEmpty) {

    const std::string stamp = timestamp.empty() ? MakeSwapTimestamp() : timestamp;
    aura::SwapResult res = aura::Swap3dsSaveProfile(
        sdRoot, host, titleId, mediaType, fromUid, toUid, stamp, 0, maxSaveTreeBytes, allowCreateFreshEmpty);
    if (res.outcome == aura::SwapOutcome::Swapped) {
        AuraLog(LogLevel::Info,
            "Swapped 3DS save " + res.titleIdHex + ": " + res.outgoingUid + " -> " + res.incomingUid);
    } else if (res.outcome == aura::SwapOutcome::QuarantinedNeedsOwnerChoice) {
        AuraLog(LogLevel::Warn,
            "Quarantined HOME Menu modified save for " + res.titleIdHex + " -> " + res.quarantineDir);
    } else if (res.outcome == aura::SwapOutcome::StepFailed) {
        AuraLog(LogLevel::Error,
            "3DS save swap failed (" + res.titleIdHex + "): " + res.error);
    }
    return res;
}

std::vector<QuarantinedSaveEntry> ScanQuarantinedSaves(const std::string& sdRoot) {
    std::vector<QuarantinedSaveEntry> out;
    if (sdRoot.empty()) return out;

    const std::string qRoot = JoinProfileSdPath(sdRoot, aura::ProfilePaths::QuarantineDir());
    DIR* dir = opendir(qRoot.c_str());
    if (!dir) return out;

    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
        if (std::strncmp(ent->d_name, "._", 2) == 0) continue;

        std::string name(ent->d_name);
        if (name.size() < 16) continue;
        std::string rawHex = name.substr(0, 16);
        uint64_t tid = 0;
        if (!ParseHex16(rawHex, tid)) continue;

        std::string full = qRoot + "/" + name;
        struct stat st{};
        if (stat(full.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;

        QuarantinedSaveEntry q;
        q.quarantineDir = std::move(full);
        q.titleIdHex = aura::FormatTitleId16Hex(tid);
        q.titleId = tid;
        if (name.size() > 17 && name[16] == '_') {
            q.timestamp = name.substr(17);
        } else if (name.size() > 16) {
            q.timestamp = name.substr(16);
        }
        out.push_back(std::move(q));
    }
    closedir(dir);

    std::sort(out.begin(), out.end(), [](const QuarantinedSaveEntry& a, const QuarantinedSaveEntry& b) {
        if (a.titleIdHex != b.titleIdHex) return a.titleIdHex < b.titleIdHex;
        return a.timestamp < b.timestamp;
    });
    return out;
}

bool ResolveQuarantinedSaveOn3ds(
    const std::string& sdRoot,
    aura::ISaveSwapHost* hostOrNull,
    const std::string& quarantineDir,
    uint64_t titleId,
    const std::string& assignedUid,
    std::string& outError) {

    bool ok = aura::ResolveQuarantinedSaveEx(
        sdRoot, hostOrNull, quarantineDir, titleId, assignedUid, true, true, outError, nullptr);
    if (ok) {
        AuraLog(LogLevel::Info,
            "Resolved quarantine " + aura::FormatTitleId16Hex(titleId) + " -> " +
                aura::SanitizeProfileUid8(assignedUid));
    } else {
        AuraLog(LogLevel::Error,
            "Failed resolving quarantine " + aura::FormatTitleId16Hex(titleId) + ": " + outError);
    }
    return ok;
}

bool ResolveQuarantinedSaveOn3ds(
    const std::string& sdRoot,
    const std::string& quarantineDir,
    uint64_t titleId,
    const std::string& assignedUid,
    std::string& outError) {

#ifdef __3DS__
    Ctr3dsSaveSwapHost host;
    return ResolveQuarantinedSaveOn3ds(sdRoot, &host, quarantineDir, titleId, assignedUid, outError);
#else
    return ResolveQuarantinedSaveOn3ds(sdRoot, nullptr, quarantineDir, titleId, assignedUid, outError);
#endif
}

SelectedCtrSaveInfo QuerySelectedCtrSaveInfo(
    const std::string& sdRoot,
    aura::ISaveSwapHost* host,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest) {

    SelectedCtrSaveInfo info;
    info.titleId = entry.titleId;
    info.mediaType = entry.mediaType;

    const std::string ownerFallbackUid = ResolveOwnerFallbackUid(manifest);
    const std::string ownerFallbackDisp = ResolveProfileDisplayName(manifest, ownerFallbackUid);

    if (entry.platform == PlatformKind::Slot1Cart || entry.mediaType == 2 ||
        ((entry.platform == PlatformKind::Ctr3ds || entry.platform == PlatformKind::VirtualConsole) &&
         entry.mediaType == 0)) {
        info.status = CtrSaveSwapStatus::CartOrSharedSave;
        info.ownerUid = ownerFallbackUid;
        info.ownerDisplay = ownerFallbackDisp;
        return info;
    }

    if (!IsCtrSdEligibleKind(entry)) {
        info.status = CtrSaveSwapStatus::NotApplicable;
        return info;
    }

    if (HasPendingSwapJournalFile(sdRoot)) {
        info.status = CtrSaveSwapStatus::RecoveryPending;
        info.ownerUid = ownerFallbackUid;
        info.ownerDisplay = ownerFallbackDisp;
        return info;
    }
    for (const auto& q : ScanQuarantinedSaves(sdRoot)) {
        if (q.titleId == entry.titleId) {
            info.status = CtrSaveSwapStatus::RecoveryPending;
            info.ownerUid = ownerFallbackUid;
            info.ownerDisplay = ownerFallbackDisp;
            return info;
        }
    }

    if (host) {
        bool dup = false;
        std::string err;
        if (!host->CheckTitleEligibleAndDuplicateData(entry.titleId, entry.mediaType, dup, err)) {
            info.status = ClassifyProbeFailureStatus(err);
            info.ownerUid = ownerFallbackUid;
            info.ownerDisplay = ownerFallbackDisp;
            return info;
        }
        if (!dup) {
            info.status = CtrSaveSwapStatus::DuplicateUnsupported;
            info.ownerUid = ownerFallbackUid;
            info.ownerDisplay = ownerFallbackDisp;
            return info;
        }
    }

    info.status = CtrSaveSwapStatus::Eligible;
    auto rec = LookupActive3dsSaveOwner(sdRoot, entry.titleId);
    info.ownerUid = rec ? rec->ownerUid : ownerFallbackUid;
    info.ownerDisplay = ResolveProfileDisplayName(manifest, info.ownerUid);
    return info;
}

bool PrepareCtr3dsSaveBeforeLaunch(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest,
    const std::string& timestamp,
    bool sharedLaunchConsented,
    bool allowCreateFreshEmpty,
    aura::SwapResult& outSwapResult,
    bool& outBlockedByQuarantine,
    bool& outNeedsSharedConsent,
    bool& outNeedsFreshSaveConsent,
    std::string& outSharedOwnerDisplay,
    std::string& outSharedReason,
    std::string& outError,
    uint64_t maxSaveTreeBytes) {

    outBlockedByQuarantine = false;
    outNeedsSharedConsent = false;
    outNeedsFreshSaveConsent = false;
    outSharedOwnerDisplay.clear();
    outSharedReason.clear();
    outSwapResult = aura::SwapResult{};
    outError.clear();

    const bool activeIsOwner = ActiveProfileIsOwner(manifest);
    const std::string ownerFallbackUid = ResolveOwnerFallbackUid(manifest);
    const std::string ownerFallbackDisp = ResolveProfileDisplayName(manifest, ownerFallbackUid);

    if (entry.platform == PlatformKind::NdsSd) {
        return true;
    }

    const bool isSharedNonSdCtr =
        entry.platform == PlatformKind::Slot1Cart ||
        entry.mediaType == 2 ||
        entry.platform == PlatformKind::Homebrew ||
        ((entry.platform == PlatformKind::Ctr3ds || entry.platform == PlatformKind::VirtualConsole) &&
         entry.mediaType == 0);

    if (isSharedNonSdCtr) {
        if (!activeIsOwner && !sharedLaunchConsented) {
            outNeedsSharedConsent = true;
            outSharedOwnerDisplay = ownerFallbackDisp;
            if (entry.platform == PlatformKind::Slot1Cart || entry.mediaType == 2) {
                outSharedReason = entry.productCode == "NTR-SLOT1"
                    ? "Slot-1 uses its own saves. Choose your player on the flashcart."
                    : "Slot-1 cartridge save is stored on the cart and shared with " + ownerFallbackDisp + ".";
            } else if (entry.platform == PlatformKind::Homebrew) {
                outSharedReason = "Homebrew app writes directly to SD and shares data with " +
                                  ownerFallbackDisp + ".";
            } else {
                outSharedReason = "NAND title save is shared with " + ownerFallbackDisp +
                                  " and cannot be swapped per profile.";
            }
            outError = outSharedReason;
            return false;
        }
        return true;
    }

    if (!IsCtrSdEligibleKind(entry)) {
        return true;
    }

    // P0-03 + P0-02: Always recover interrupted swaps BEFORE reading owner metadata or checking same-profile no-op.
    std::string recNote;
    if (!RecoverInterrupted3dsSaveSwap(sdRoot, host, recNote)) {
        outError = recNote.empty() ? "Swap recovery blocked — evidence preserved" : recNote;
        outBlockedByQuarantine = !ScanQuarantinedSaves(sdRoot).empty();
        outSwapResult.outcome = aura::SwapOutcome::BlockedByRecovery;
        outSwapResult.titleIdHex = aura::FormatTitleId16Hex(entry.titleId);
        outSwapResult.error = outError;
        return false;
    }

    const auto quarantines = ScanQuarantinedSaves(sdRoot);
    for (const auto& q : quarantines) {
        if (q.titleId == entry.titleId) {
            outBlockedByQuarantine = true;
            outError = "Quarantined save needs owner selection";
            return false;
        }
    }

    bool duplicateData = false;
    std::string checkErr;
    if (!host.CheckTitleEligibleAndDuplicateData(entry.titleId, entry.mediaType, duplicateData, checkErr)) {
        const CtrSaveSwapStatus failStatus = ClassifyProbeFailureStatus(checkErr);
        if (failStatus == CtrSaveSwapStatus::AccessOrStorageError) {
            // Single-profile Owner has no secondary profile saves to isolate, so do not block launch
            // if ARCHIVE_USER_SAVEDATA cannot be probed under .3dsx / least-privilege permissions.
            if (manifest.profiles.size() <= 1 && activeIsOwner &&
                !HasPendingSwapJournalFile(sdRoot) && quarantines.empty()) {
                return true;
            }
            // Hard-block on storage/access errors; NEVER bypass with shared consent!
            outError = checkErr.empty() ? "Save archive access error — launch blocked" : checkErr;
            outSwapResult.outcome = aura::SwapOutcome::StepFailed;
            outSwapResult.titleIdHex = aura::FormatTitleId16Hex(entry.titleId);
            outSwapResult.error = outError;
            return false;
        }
        if (!activeIsOwner && !sharedLaunchConsented) {
            outNeedsSharedConsent = true;
            outSharedOwnerDisplay = ownerFallbackDisp;
            outSharedReason = "Save data is uninitialized. Launching creates an initial save shared with " +
                              ownerFallbackDisp + ".";
            outError = outSharedReason;
            return false;
        }
        return true;
    }

    if (!duplicateData) {
        if (!activeIsOwner && !sharedLaunchConsented) {
            outNeedsSharedConsent = true;
            outSharedOwnerDisplay = ownerFallbackDisp;
            outSharedReason = "Save duplication is disabled (duplicateData=false) — live save is shared with " +
                              ownerFallbackDisp + ".";
            outError = outSharedReason;
            return false;
        }
        return true;
    }

    const std::string activeUid = aura::SanitizeProfileUid8(manifest.activeUid);
    const std::string tidHex = aura::FormatTitleId16Hex(entry.titleId);
    const std::string ownersPath = aura::ActiveSaveOwnersFile(sdRoot);
    std::vector<aura::ActiveSaveOwnerRecord> owners;
    std::string ownerLoadErr;
    uint32_t ownersDigestVer = 2;
    if (!aura::LoadActiveSaveOwnersStrict(ownersPath, owners, ownerLoadErr, &ownersDigestVer)) {
        outError = ownerLoadErr.empty() ? "active_save_owner.json is corrupt or unreadable" : ownerLoadErr;
        outSwapResult.outcome = aura::SwapOutcome::BlockedByRecovery;
        outSwapResult.titleIdHex = tidHex;
        outSwapResult.error = outError;
        return false;
    }

    aura::ActiveSaveOwnerRecord* matchedOwner = nullptr;
    for (auto& rec : owners) {
        if (rec.titleIdHex == tidHex) {
            matchedOwner = &rec;
            break;
        }
    }
    const std::string outgoingUid = matchedOwner ? matchedOwner->ownerUid : ownerFallbackUid;

    if (outgoingUid == activeUid) {
        // P1-01 + R2-05: Always verify live SaveData hash against active_save_owner.json on same-UID launch!
        std::vector<aura::SaveFileEntry> liveFiles;
        std::string expErr;
        if (!host.ExportLiveSaveFiles(entry.titleId, entry.mediaType, liveFiles, expErr)) {
            outError = expErr.empty() ? "Failed reading live SaveData before launch" : expErr;
            outSwapResult.outcome = aura::SwapOutcome::StepFailed;
            outSwapResult.titleIdHex = tidHex;
            outSwapResult.error = outError;
            return false;
        }
        if (maxSaveTreeBytes > 0 && aura::ComputeSaveTreeBytes(liveFiles) > maxSaveTreeBytes) {
            outError = "Live save tree exceeds hardware RAM budget before launch";
            outSwapResult.outcome = aura::SwapOutcome::StepFailed;
            outSwapResult.titleIdHex = tidHex;
            outSwapResult.error = outError;
            return false;
        }
        const std::string liveSha = aura::ComputeSaveFingerprint(liveFiles);

        if (matchedOwner && matchedOwner->sha256Hex != liveSha) {
            bool hasEmptyDir = false;
            for (const auto& lf : liveFiles) {
                if (lf.isDir) { hasEmptyDir = true; break; }
            }
            if (ownersDigestVer == 1 && !hasEmptyDir &&
                aura::ComputeLegacyUntaggedFingerprint(liveFiles) == matchedOwner->sha256Hex) {
                matchedOwner->sha256Hex = liveSha;
                if (!aura::SaveActiveSaveOwners(ownersPath, owners)) {
                    outError = "Failed upgrading active_save_owner.json digest";
                    outSwapResult.outcome = aura::SwapOutcome::StepFailed;
                    outSwapResult.titleIdHex = tidHex;
                    outSwapResult.error = outError;
                    return false;
                }
            } else {
                const std::string stamp = timestamp.empty() ? MakeSwapTimestamp() : timestamp;
                const std::string qDir =
                    sdRoot + aura::ProfilePaths::QuarantineDir() + "/" + tidHex + "_" + stamp;
                if (!aura::AtomicQuarantineSaveTree(qDir, liveFiles)) {
                    outError = "Failed quarantining modified HOME Menu save";
                    outSwapResult.outcome = aura::SwapOutcome::StepFailed;
                    outSwapResult.titleIdHex = tidHex;
                    outSwapResult.error = outError;
                    return false;
                }
                outBlockedByQuarantine = true;
                outSwapResult.outcome = aura::SwapOutcome::QuarantinedNeedsOwnerChoice;
                outSwapResult.titleIdHex = tidHex;
                outSwapResult.outgoingUid = outgoingUid;
                outSwapResult.incomingUid = activeUid;
                outSwapResult.liveSha256Before = liveSha;
                outSwapResult.quarantineDir = qDir;
                outSwapResult.error = "Live save changed outside Aura — quarantined for owner selection";
                outError = outSwapResult.error;
                return false;
            }
        } else if (!matchedOwner) {
            owners.push_back({tidHex, activeUid, liveSha});
            if (!aura::SaveActiveSaveOwners(ownersPath, owners)) {
                outError = "Failed persisting initial active_save_owner.json";
                outSwapResult.outcome = aura::SwapOutcome::StepFailed;
                outSwapResult.titleIdHex = tidHex;
                outSwapResult.error = outError;
                return false;
            }
        }

        outSwapResult.outcome = aura::SwapOutcome::NoOpSameProfile;
        outSwapResult.titleIdHex = tidHex;
        outSwapResult.outgoingUid = outgoingUid;
        outSwapResult.incomingUid = activeUid;
        outSwapResult.liveSha256Before = liveSha;
        outSwapResult.incomingSha256After = liveSha;
        return true;
    }

    outSwapResult = SwapTitleSaveProfileOn3ds(
        sdRoot,
        host,
        entry.titleId,
        entry.mediaType,
        outgoingUid,
        activeUid,
        timestamp,
        maxSaveTreeBytes,
        allowCreateFreshEmpty);

    switch (outSwapResult.outcome) {
        case aura::SwapOutcome::Swapped:
        case aura::SwapOutcome::NoOpSameProfile:
            return true;
        case aura::SwapOutcome::FreshSaveNeedsConfirmation:
            outNeedsFreshSaveConsent = true;
            outSharedOwnerDisplay = ResolveProfileDisplayName(manifest, activeUid);
            outError = outSwapResult.error.empty()
                ? "No snapshot exists for target profile — opt-in required before creating empty save"
                : outSwapResult.error;
            return false;
        case aura::SwapOutcome::DuplicateDataUnsupported:
            if (!activeIsOwner && !sharedLaunchConsented) {
                outNeedsSharedConsent = true;
                outSharedOwnerDisplay = ownerFallbackDisp;
                outSharedReason = "Save duplication is disabled (duplicateData=false) — live save is shared with " +
                                  ownerFallbackDisp + ".";
                outError = outSharedReason;
                return false;
            }
            return true;
        case aura::SwapOutcome::QuarantinedNeedsOwnerChoice:
            outBlockedByQuarantine = true;
            outError = outSwapResult.error.empty()
                ? "Quarantined save needs owner selection"
                : outSwapResult.error;
            return false;
        case aura::SwapOutcome::BlockedByRecovery:
            outBlockedByQuarantine = !ScanQuarantinedSaves(sdRoot).empty();
            outError = outSwapResult.error.empty()
                ? "Swap recovery blocked — evidence preserved"
                : outSwapResult.error;
            return false;
        case aura::SwapOutcome::CorruptIncomingSnapshot:
            outError = outSwapResult.error.empty()
                ? "Incoming profile save snapshot is corrupt or unreadable"
                : outSwapResult.error;
            return false;
        case aura::SwapOutcome::StaleOwnerNeedsRetry:
            outError = outSwapResult.error.empty()
                ? "Active save owner changed during recovery — retry swap"
                : outSwapResult.error;
            return false;
        default:
            outError = outSwapResult.error.empty() ? "3DS save profile swap failed" : outSwapResult.error;
            return false;
    }
}

bool PrepareCtr3dsSaveBeforeLaunch(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest,
    const std::string& timestamp,
    bool sharedLaunchConsented,
    aura::SwapResult& outSwapResult,
    bool& outBlockedByQuarantine,
    bool& outNeedsSharedConsent,
    std::string& outSharedOwnerDisplay,
    std::string& outSharedReason,
    std::string& outError,
    uint64_t maxSaveTreeBytes) {

    bool needsFresh = false;
    return PrepareCtr3dsSaveBeforeLaunch(
        sdRoot,
        host,
        entry,
        manifest,
        timestamp,
        sharedLaunchConsented,
        false,
        outSwapResult,
        outBlockedByQuarantine,
        outNeedsSharedConsent,
        needsFresh,
        outSharedOwnerDisplay,
        outSharedReason,
        outError,
        maxSaveTreeBytes);
}

bool PrepareCtr3dsSaveBeforeLaunch(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest,
    const std::string& timestamp,
    aura::SwapResult& outSwapResult,
    bool& outBlockedByQuarantine,
    std::string& outError) {

    bool needsConsent = false;
    bool needsFresh = false;
    std::string ownerDisp;
    std::string reason;
    return PrepareCtr3dsSaveBeforeLaunch(
        sdRoot,
        host,
        entry,
        manifest,
        timestamp,
        false,
        false,
        outSwapResult,
        outBlockedByQuarantine,
        needsConsent,
        needsFresh,
        ownerDisp,
        reason,
        outError);
}

#ifdef __3DS__
bool RecoverInterrupted3dsSaveSwap(const std::string& sdRoot, std::string& outNote) {
    Ctr3dsSaveSwapHost host;
    return RecoverInterrupted3dsSaveSwap(sdRoot, host, outNote);
}

aura::SwapResult SwapTitleSaveProfileOn3ds(
    const std::string& sdRoot,
    uint64_t titleId,
    uint8_t mediaType,
    const std::string& fromUid,
    const std::string& toUid,
    const std::string& timestamp,
    uint64_t maxSaveTreeBytes,
    bool allowCreateFreshEmpty) {

    Ctr3dsSaveSwapHost host(maxSaveTreeBytes);
    return SwapTitleSaveProfileOn3ds(
        sdRoot, host, titleId, mediaType, fromUid, toUid, timestamp, maxSaveTreeBytes, allowCreateFreshEmpty);
}

SelectedCtrSaveInfo QuerySelectedCtrSaveInfo(
    const std::string& sdRoot,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest) {

    Ctr3dsSaveSwapHost host;
    return QuerySelectedCtrSaveInfo(sdRoot, &host, entry, manifest);
}

bool PrepareCtr3dsSaveBeforeLaunch(
    const std::string& sdRoot,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest,
    bool sharedLaunchConsented,
    bool allowCreateFreshEmpty,
    aura::SwapResult& outSwapResult,
    bool& outBlockedByQuarantine,
    bool& outNeedsSharedConsent,
    bool& outNeedsFreshSaveConsent,
    std::string& outSharedOwnerDisplay,
    std::string& outSharedReason,
    std::string& outError,
    uint64_t maxSaveTreeBytes) {

    Ctr3dsSaveSwapHost host(maxSaveTreeBytes);
    return PrepareCtr3dsSaveBeforeLaunch(
        sdRoot,
        host,
        entry,
        manifest,
        MakeSwapTimestamp(),
        sharedLaunchConsented,
        allowCreateFreshEmpty,
        outSwapResult,
        outBlockedByQuarantine,
        outNeedsSharedConsent,
        outNeedsFreshSaveConsent,
        outSharedOwnerDisplay,
        outSharedReason,
        outError,
        maxSaveTreeBytes);
}

bool PrepareCtr3dsSaveBeforeLaunch(
    const std::string& sdRoot,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest,
    bool sharedLaunchConsented,
    aura::SwapResult& outSwapResult,
    bool& outBlockedByQuarantine,
    bool& outNeedsSharedConsent,
    std::string& outSharedOwnerDisplay,
    std::string& outSharedReason,
    std::string& outError,
    uint64_t maxSaveTreeBytes) {

    bool needsFresh = false;
    return PrepareCtr3dsSaveBeforeLaunch(
        sdRoot,
        entry,
        manifest,
        sharedLaunchConsented,
        false,
        outSwapResult,
        outBlockedByQuarantine,
        outNeedsSharedConsent,
        needsFresh,
        outSharedOwnerDisplay,
        outSharedReason,
        outError,
        maxSaveTreeBytes);
}

bool PrepareCtr3dsSaveBeforeLaunch(
    const std::string& sdRoot,
    const TitleEntry& entry,
    const aura::ProfilesManifest& manifest,
    aura::SwapResult& outSwapResult,
    bool& outBlockedByQuarantine,
    std::string& outError) {

    Ctr3dsSaveSwapHost host;
    return PrepareCtr3dsSaveBeforeLaunch(
        sdRoot, host, entry, manifest, MakeSwapTimestamp(), outSwapResult, outBlockedByQuarantine, outError);
}
#endif

}  // namespace aura3ds
