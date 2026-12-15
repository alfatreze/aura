#include "aura3ds/save_manager.hpp"
#include "aura3ds/logger.hpp"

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

std::string FormatLow32Hex(uint64_t titleId) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "0x%08X", static_cast<unsigned>(titleId & 0xFFFFFFFFULL));
    return std::string(buf);
}

#ifdef __3DS__
void EnsureDirRecursive(const std::string& path) {
    if (path.empty()) return;
    std::string cur;
    size_t start = 0;
    if (path.rfind("sdmc:/", 0) == 0) {
        cur = "sdmc:";
        start = 5;
    } else if (path[0] == '/') {
        cur = "/";
        start = 1;
    }
    while (start < path.size()) {
        size_t slash = path.find('/', start);
        std::string part = (slash == std::string::npos)
            ? path.substr(start)
            : path.substr(start, slash - start);
        if (!part.empty()) {
            if (!cur.empty() && cur.back() != '/') cur.push_back('/');
            cur += part;
            mkdir(cur.c_str(), 0777);
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
}
#endif

void CountDirFilesRecursive(const std::string& dirPath, uint32_t& outFiles, uint64_t& outBytes) {
    DIR* dir = opendir(dirPath.c_str());
    if (!dir) return;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
        if (std::strncmp(ent->d_name, "._", 2) == 0) continue;
        std::string child = dirPath + "/" + ent->d_name;
        struct stat st{};
        if (stat(child.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            CountDirFilesRecursive(child, outFiles, outBytes);
        } else if (S_ISREG(st.st_mode)) {
            ++outFiles;
            outBytes += static_cast<uint64_t>(st.st_size);
        }
    }
    closedir(dir);
}

std::string TitleSaveBaseDir(const TitleEntry& entry, bool isExtData) {
    if (entry.platform == PlatformKind::NdsSd || entry.platform == PlatformKind::Slot1Cart) {
        std::string code = entry.productCode.empty() ? "NTR-NDS" : SanitizeCheckpointFolderName(entry.productCode);
        return std::string("sdmc:/_aura/saves/") + code;
    }
    std::string base = isExtData ? "sdmc:/3ds/Checkpoint/extdata/" : "sdmc:/3ds/Checkpoint/saves/";
    return base + FormatLow32Hex(entry.titleId) + " " + SanitizeCheckpointFolderName(entry.name);
}

#ifdef __3DS__
std::string MakeTimestampLabel(const std::string& slotLabel) {
    time_t now = std::time(nullptr);
    struct tm* tmNow = std::localtime(&now);
    char tbuf[32] = "20261215_000000";
    if (tmNow) {
        std::snprintf(tbuf, sizeof(tbuf), "%04d%02d%02d_%02d%02d%02d",
            tmNow->tm_year + 1900, tmNow->tm_mon + 1, tmNow->tm_mday,
            tmNow->tm_hour, tmNow->tm_min, tmNow->tm_sec);
    }
    std::string cleanSlot = SanitizeCheckpointFolderName(slotLabel.empty() ? "manual" : slotLabel);
    if (cleanSlot.empty()) cleanSlot = "manual";
    return std::string(tbuf) + "_" + cleanSlot;
}

std::string Utf16EntryName(const u16* name) {
    std::string out;
    for (int i = 0; i < 0x105; ++i) {
        u16 ch = name[i];
        if (ch == 0) break;
        out.push_back((ch >= 32 && ch < 127) ? static_cast<char>(ch) : '_');
    }
    return out;
}

bool CopyArchiveDirToSd(FS_Archive arch, const std::string& archRelDir, const std::string& sdDestDir,
                        uint32_t& outFiles, uint64_t& outBytes, std::string& outError) {
    EnsureDirRecursive(sdDestDir);
    Handle dirHandle = 0;
    Result rc = FSUSER_OpenDirectory(&dirHandle, arch, fsMakePath(PATH_ASCII, archRelDir.c_str()));
    if (R_FAILED(rc)) {
        outError = "FSUSER_OpenDirectory failed for archive save";
        return false;
    }

    std::vector<u8> copyBuf(32 * 1024);
    FS_DirectoryEntry entries[16]{};
    u32 readCount = 0;
    bool ok = true;

    while (R_SUCCEEDED(FSDIR_Read(dirHandle, &readCount, 16, entries)) && readCount > 0) {
        for (u32 i = 0; i < readCount; ++i) {
            std::string ename = Utf16EntryName(entries[i].name);
            if (ename.empty() || ename == "." || ename == "..") continue;
            std::string childArch = (archRelDir == "/") ? ("/" + ename) : (archRelDir + "/" + ename);
            std::string childSd = sdDestDir + "/" + ename;

            if (entries[i].attributes & FS_ATTRIBUTE_DIRECTORY) {
                if (!CopyArchiveDirToSd(arch, childArch, childSd, outFiles, outBytes, outError)) {
                    ok = false;
                    break;
                }
            } else {
                Handle srcFile = 0;
                rc = FSUSER_OpenFile(&srcFile, arch, fsMakePath(PATH_ASCII, childArch.c_str()), FS_OPEN_READ, 0);
                if (R_FAILED(rc)) {
                    outError = "FSUSER_OpenFile failed reading save entry";
                    ok = false;
                    break;
                }

                std::string partFile = childSd + ".part";
                FILE* dst = std::fopen(partFile.c_str(), "wb");
                if (!dst) {
                    FSFILE_Close(srcFile);
                    outError = "Failed creating SD save file";
                    ok = false;
                    break;
                }

                u64 fileSize = entries[i].fileSize;
                u64 offset = 0;
                while (offset < fileSize) {
                    u32 want = static_cast<u32>(std::min<u64>(copyBuf.size(), fileSize - offset));
                    u32 got = 0;
                    rc = FSFILE_Read(srcFile, &got, offset, copyBuf.data(), want);
                    if (R_FAILED(rc) || got == 0) {
                        ok = false;
                        outError = "FSFILE_Read failed during save backup";
                        break;
                    }
                    if (std::fwrite(copyBuf.data(), 1, got, dst) != got) {
                        ok = false;
                        outError = "SD write failed during save backup";
                        break;
                    }
                    offset += got;
                }
                std::fclose(dst);
                FSFILE_Close(srcFile);
                if (!ok) {
                    std::remove(partFile.c_str());
                    break;
                }
                std::remove(childSd.c_str());
                if (std::rename(partFile.c_str(), childSd.c_str()) != 0) {
                    std::remove(partFile.c_str());
                    outError = "Failed finalizing save file";
                    ok = false;
                    break;
                }
                ++outFiles;
                outBytes += fileSize;
            }
        }
        if (!ok) break;
    }

    FSDIR_Close(dirHandle);
    return ok;
}

bool RestoreSdDirToArchive(FS_Archive arch, const std::string& sdSrcDir, const std::string& archRelDir, std::string& outError) {
    DIR* dir = opendir(sdSrcDir.c_str());
    if (!dir) {
        outError = "Cannot open backup directory";
        return false;
    }

    if (archRelDir != "/") {
        FSUSER_CreateDirectory(arch, fsMakePath(PATH_ASCII, archRelDir.c_str()), 0);
    }

    std::vector<u8> copyBuf(32 * 1024);
    bool ok = true;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
        if (std::strncmp(ent->d_name, "._", 2) == 0) continue;

        std::string childSd = sdSrcDir + "/" + ent->d_name;
        std::string childArch = (archRelDir == "/") ? (std::string("/") + ent->d_name) : (archRelDir + "/" + ent->d_name);
        struct stat st{};
        if (stat(childSd.c_str(), &st) != 0) continue;

        if (S_ISDIR(st.st_mode)) {
            if (!RestoreSdDirToArchive(arch, childSd, childArch, outError)) {
                ok = false;
                break;
            }
        } else if (S_ISREG(st.st_mode)) {
            FILE* f = std::fopen(childSd.c_str(), "rb");
            if (!f) {
                outError = "Failed opening backup file for restore";
                ok = false;
                break;
            }
            u64 fileSize = static_cast<u64>(st.st_size);
            FS_Path ap = fsMakePath(PATH_ASCII, childArch.c_str());
            FSUSER_DeleteFile(arch, ap);
            Result rc = FSUSER_CreateFile(arch, ap, 0, fileSize);
            if (R_FAILED(rc)) {
                std::fclose(f);
                outError = "FSUSER_CreateFile failed during save restore";
                ok = false;
                break;
            }
            Handle dstFile = 0;
            rc = FSUSER_OpenFile(&dstFile, arch, ap, FS_OPEN_WRITE, 0);
            if (R_FAILED(rc)) {
                std::fclose(f);
                outError = "FSUSER_OpenFile failed during save restore";
                ok = false;
                break;
            }
            u64 offset = 0;
            while (offset < fileSize) {
                size_t got = std::fread(copyBuf.data(), 1, copyBuf.size(), f);
                if (got == 0) break;
                u32 written = 0;
                rc = FSFILE_Write(dstFile, &written, offset, copyBuf.data(), static_cast<u32>(got), FS_WRITE_FLUSH);
                if (R_FAILED(rc) || written != got) {
                    outError = "FSFILE_Write failed during save restore";
                    ok = false;
                    break;
                }
                offset += written;
            }
            FSFILE_Close(dstFile);
            std::fclose(f);
            if (!ok) break;
        }
    }
    closedir(dir);
    return ok;
}

bool CopyRawFile(const std::string& srcPath, const std::string& dstPath, std::string& outError) {
    FILE* in = std::fopen(srcPath.c_str(), "rb");
    if (!in) {
        outError = "Source save file not found";
        return false;
    }
    std::string part = dstPath + ".part";
    FILE* out = std::fopen(part.c_str(), "wb");
    if (!out) {
        std::fclose(in);
        outError = "Cannot open destination save file";
        return false;
    }
    u8 buf[16384];
    bool ok = true;
    while (true) {
        size_t n = std::fread(buf, 1, sizeof(buf), in);
        if (n == 0) break;
        if (std::fwrite(buf, 1, n, out) != n) {
            ok = false;
            break;
        }
    }
    std::fclose(in);
    std::fclose(out);
    if (!ok) {
        std::remove(part.c_str());
        outError = "Write error copying save file";
        return false;
    }
    std::remove(dstPath.c_str());
    if (std::rename(part.c_str(), dstPath.c_str()) != 0) {
        std::remove(part.c_str());
        outError = "Rename failed committing save file";
        return false;
    }
    return true;
}
#endif

}  // namespace

std::string SanitizeCheckpointFolderName(std::string_view title) {
    std::string out;
    out.reserve(std::min<size_t>(title.size(), 48));
    for (unsigned char ch : title) {
        if (ch < 32 || ch >= 127 || ch == '/' || ch == '\\' || ch == ':' || ch == '*' ||
            ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') {
            out.push_back(' ');
        } else {
            out.push_back(static_cast<char>(ch));
        }
        if (out.size() >= 48) break;
    }
    while (!out.empty() && (out.front() == ' ' || out.front() == '.')) out.erase(out.begin());
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) out.pop_back();
    if (out.empty()) out = "Untitled";
    return out;
}

std::string BuildCheckpointSaveDir(
    uint64_t titleId,
    std::string_view titleName,
    bool isExtData,
    std::string_view snapshotName) {

    std::string root = isExtData ? "sdmc:/3ds/Checkpoint/extdata/" : "sdmc:/3ds/Checkpoint/saves/";
    std::string dir = root + FormatLow32Hex(titleId) + " " + SanitizeCheckpointFolderName(titleName);
    if (!snapshotName.empty()) {
        dir += "/" + SanitizeCheckpointFolderName(snapshotName);
    }
    return dir;
}

std::vector<SaveBackupEntry> ListSaveBackupsForDir(const std::string& rootDir, bool isExtData) {
    std::vector<SaveBackupEntry> list;
    DIR* dir = opendir(rootDir.c_str());
    if (!dir) return list;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (ent->d_name[0] == '.') continue;
        std::string full = rootDir + "/" + ent->d_name;
        struct stat st{};
        if (stat(full.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        SaveBackupEntry e;
        e.snapshotName = ent->d_name;
        e.fullPath = full;
        e.isExtData = isExtData;
        CountDirFilesRecursive(full, e.fileCount, e.totalBytes);
        list.push_back(std::move(e));
    }
    closedir(dir);
    std::sort(list.begin(), list.end(), [](const SaveBackupEntry& a, const SaveBackupEntry& b) {
        return a.snapshotName > b.snapshotName;
    });
    return list;
}

RestorePreview BuildRestorePreviewFromDir(
    const std::string& titleName,
    const std::string& snapshotDir,
    bool isExtData) {

    RestorePreview preview;
    preview.titleName = titleName;
    preview.sourceDir = snapshotDir;
    preview.isExtData = isExtData;

    struct stat st{};
    if (stat(snapshotDir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        preview.error = "No Checkpoint save backup found";
        return preview;
    }

    CountDirFilesRecursive(snapshotDir, preview.fileCount, preview.totalBytes);
    if (preview.fileCount == 0) {
        preview.error = "Selected backup folder contains no files";
        return preview;
    }
    preview.valid = true;
    return preview;
}

RestorePreview PrepareLatestRestorePreview(const TitleEntry& entry) {
    std::string baseDir = TitleSaveBaseDir(entry, false);
    auto backups = ListSaveBackupsForDir(baseDir, false);
    if (backups.empty()) {
        RestorePreview empty;
        empty.titleName = entry.name;
        empty.error = "No save backup found for " + entry.name;
        return empty;
    }
    return BuildRestorePreviewFromDir(entry.name, backups.front().fullPath, false);
}

bool BackupTitleSaveAndExtData(
    const TitleEntry& entry,
    const std::string& slotLabel,
    std::string& outSavedDir,
    std::string& outError) {

#ifdef __3DS__
    std::string snap = MakeTimestampLabel(slotLabel);
    if (entry.platform == PlatformKind::NdsSd) {
        if (entry.ndsPath.empty()) {
            outError = "Missing .nds ROM path";
            return false;
        }
        std::string savPath = "sdmc:" + entry.ndsPath;
        size_t dot = savPath.find_last_of('.');
        if (dot != std::string::npos) savPath = savPath.substr(0, dot);
        savPath += ".sav";

        struct stat st{};
        if (stat(savPath.c_str(), &st) != 0) {
            outError = "No DS .sav file yet for this ROM";
            return false;
        }
        std::string destDir = TitleSaveBaseDir(entry, false) + "/" + snap;
        EnsureDirRecursive(destDir);
        std::string dstFile = destDir + "/game.sav";
        if (!CopyRawFile(savPath, dstFile, outError)) {
            return false;
        }
        outSavedDir = destDir;
        AuraLog(LogLevel::Info, "Backed up DS save -> " + destDir);
        return true;
    }

    if (entry.platform == PlatformKind::Slot1Cart && entry.titleId == 0) {
        outError = "Inserted Slot-1 cart has no Title ID";
        return false;
    }
    if (entry.titleId == 0 || entry.platform == PlatformKind::Homebrew) {
        outError = "Title has no 3DS save archive";
        return false;
    }

    std::string taggedSnap = (entry.platform == PlatformKind::Slot1Cart && snap.find("cart") == std::string::npos)
        ? (snap + "_cart")
        : snap;
    std::string destDir = BuildCheckpointSaveDir(entry.titleId, entry.name, false, taggedSnap);
    std::string partDir = destDir + ".part";
    EnsureDirRecursive(BuildCheckpointSaveDir(entry.titleId, entry.name, false, ""));
    EnsureDirRecursive(partDir);

    FS_Archive saveArch = 0;
    Result rc = -1;
    if (entry.platform == PlatformKind::Slot1Cart) {
        rc = FSUSER_OpenArchive(&saveArch, ARCHIVE_GAMECARD_SAVEDATA, fsMakePath(PATH_EMPTY, ""));
    }
    if (R_FAILED(rc)) {
        u32 archivePathData[3] = {
            entry.mediaType,
            static_cast<u32>(entry.titleId & 0xFFFFFFFFULL),
            static_cast<u32>(entry.titleId >> 32),
        };
        rc = FSUSER_OpenArchive(
            &saveArch,
            ARCHIVE_USER_SAVEDATA,
            FS_Path{PATH_BINARY, sizeof(archivePathData), archivePathData});
    }
    if (R_SUCCEEDED(rc)) {
        uint32_t files = 0;
        uint64_t bytes = 0;
        bool ok = CopyArchiveDirToSd(saveArch, "/", partDir, files, bytes, outError);
        FSUSER_CloseArchive(saveArch);
        if (!ok) {
            return false;
        }
        if (std::rename(partDir.c_str(), destDir.c_str()) != 0) {
            outError = "Failed finalizing Checkpoint save folder";
            return false;
        }
    } else {
        outError = "Title has no initialized User SaveData archive";
        return false;
    }

    // Attempt optional ExtData backup into Checkpoint-compatible extdata folder.
    u32 extId = static_cast<u32>((entry.titleId >> 8) & 0x00FFFFFFULL);
    u32 extDataPath[3] = {MEDIATYPE_SD, extId, 0};
    FS_Archive extArch = 0;
    if (R_SUCCEEDED(FSUSER_OpenArchive(
            &extArch,
            ARCHIVE_EXTDATA,
            FS_Path{PATH_BINARY, sizeof(extDataPath), extDataPath}))) {
        std::string extDest = BuildCheckpointSaveDir(entry.titleId, entry.name, true, snap);
        uint32_t ef = 0;
        uint64_t eb = 0;
        std::string ignoreErr;
        CopyArchiveDirToSd(extArch, "/", extDest, ef, eb, ignoreErr);
        FSUSER_CloseArchive(extArch);
    }

    outSavedDir = destDir;
    AuraLog(LogLevel::Info, "Checkpoint-compatible backup -> " + destDir);
    return true;
#else
    (void)entry;
    (void)slotLabel;
    (void)outSavedDir;
    outError = "Live Save backup requires 3DS hardware";
    return false;
#endif
}

bool RestoreTitleSaveWithSafetyBackup(
    const TitleEntry& entry,
    const RestorePreview& preview,
    std::string& outSafetyDir,
    std::string& outError) {

    if (!preview.valid || preview.sourceDir.empty()) {
        outError = preview.error.empty() ? "Invalid restore preview" : preview.error;
        return false;
    }

#ifdef __3DS__
    // Danger-Zone Rule: ALWAYS snapshot current live save before overwriting it.
    if (!BackupTitleSaveAndExtData(entry, "pre_restore_auto", outSafetyDir, outError)) {
        outError = "Aborted restore (pre-restore safety backup failed): " + outError;
        return false;
    }

    if (entry.platform == PlatformKind::NdsSd) {
        std::string savPath = "sdmc:" + entry.ndsPath;
        size_t dot = savPath.find_last_of('.');
        if (dot != std::string::npos) savPath = savPath.substr(0, dot);
        savPath += ".sav";
        return CopyRawFile(preview.sourceDir + "/game.sav", savPath, outError);
    }

    FS_Archive saveArch = 0;
    Result rc = -1;
    if (entry.platform == PlatformKind::Slot1Cart) {
        rc = FSUSER_OpenArchive(&saveArch, ARCHIVE_GAMECARD_SAVEDATA, fsMakePath(PATH_EMPTY, ""));
    }
    if (R_FAILED(rc)) {
        u32 archivePathData[3] = {
            entry.mediaType,
            static_cast<u32>(entry.titleId & 0xFFFFFFFFULL),
            static_cast<u32>(entry.titleId >> 32),
        };
        rc = FSUSER_OpenArchive(
            &saveArch,
            ARCHIVE_USER_SAVEDATA,
            FS_Path{PATH_BINARY, sizeof(archivePathData), archivePathData});
    }
    if (R_FAILED(rc)) {
        outError = "Failed opening target User SaveData archive";
        return false;
    }

    FSUSER_DeleteDirectoryRecursively(saveArch, fsMakePath(PATH_ASCII, "/"));
    bool restored = RestoreSdDirToArchive(saveArch, preview.sourceDir, "/", outError);
    if (restored) {
        Result commitRc = FSUSER_ControlArchive(saveArch, ARCHIVE_ACTION_COMMIT_SAVE_DATA, nullptr, 0, nullptr, 0);
        if (R_FAILED(commitRc)) {
            restored = false;
            outError = "Save commit failed";
        }
    }
    FSUSER_CloseArchive(saveArch);
    if (restored) {
        AuraLog(LogLevel::Info, "Restored save (safety backup: " + outSafetyDir + ")");
    }
    return restored;
#else
    (void)entry;
    (void)outSafetyDir;
    outError = "Live Save restore requires 3DS hardware";
    return false;
#endif
}

}  // namespace aura3ds
