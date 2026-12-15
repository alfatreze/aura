#include "aura3ds/save_manager.hpp"
#include "aura/aura_atomic_fs.h"
#include "aura/aura_resolve_save.h"
#include "aura3ds/logger.hpp"
#include "aura3ds/profile_store.hpp"
#include "aura3ds/save_profile_swap.hpp"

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

bool HasSuffix(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

bool ValidateOptionalSnapshotManifest(
    const std::string& snapshotDir,
    uint64_t expectedTitleId,
    const std::vector<aura::SaveFileEntry>& files,
    const std::string& actualSha,
    bool& outMetaPresent,
    std::string& outError) {

    outMetaPresent = false;
    const std::string metaPath = snapshotDir + ".meta.json";
    const AuraAtomicRecoverStatus rec =
        aura_recover_atomic_file_validated(metaPath.c_str(), aura_validate_json_object_file, nullptr);
    if (rec == AURA_RECOVER_BLOCKED_CORRUPT) {
        outError = "Backup manifest is corrupt";
        return false;
    }
    if (!aura_fs_file_exists(metaPath.c_str())) {
        return true;
    }
    outMetaPresent = true;

    aura::SaveSnapshotManifest m;
    const std::string raw = aura::swap_detail::ReadTextFile(metaPath);
    if (raw.empty() || !aura::ParseSnapshotManifest(raw, m)) {
        outError = "Corrupt backup manifest JSON";
        return false;
    }
    if (expectedTitleId != 0 && m.titleIdHex != aura::FormatTitleId16Hex(expectedTitleId)) {
        outError = "Backup manifest Title ID mismatch";
        return false;
    }
    uint32_t fc = 0;
    uint32_t dc = 0;
    uint64_t totalBytes = 0;
    for (const auto& f : files) {
        if (f.isDir) {
            ++dc;
        } else {
            ++fc;
            totalBytes += static_cast<uint64_t>(f.data.size());
        }
    }
    if (m.fileCount != fc || m.dirCount != dc || m.totalBytes != totalBytes || m.sha256 != actualSha) {
        outError = "Backup failed manifest verification (truncated or modified)";
        return false;
    }
    return true;
}

bool ValidateCommonRestoreEligibility(
    const TitleEntry& entry,
    const RestorePreview& preview,
    std::string& outError) {

    if (!preview.valid || preview.sourceDir.empty() || preview.expectedSha256.empty()) {
        outError = preview.error.empty() ? "Invalid restore preview" : preview.error;
        return false;
    }
    if (entry.titleId != preview.targetTitleId ||
        entry.mediaType != preview.targetMediaType ||
        entry.platform != preview.targetPlatform ||
        entry.ndsPath != preview.targetNdsPath) {
        outError = "Restore aborted: target title no longer matches preview";
        return false;
    }
    if (preview.isExtData) {
        outError = "ExtData restore is not supported";
        return false;
    }
    if (entry.platform == PlatformKind::Slot1Cart || entry.mediaType == 2) {
        outError = "Slot-1 cartridge save restore is not supported";
        return false;
    }
    if (entry.platform == PlatformKind::Homebrew) {
        outError = "Homebrew save restore is not supported";
        return false;
    }
    if (entry.platform != PlatformKind::NdsSd && (entry.mediaType != 1 || entry.titleId == 0)) {
        outError = "Only SD digital 3DS titles and DS ROM saves support restore";
        return false;
    }
    return true;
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
                if (!aura_atomic_replace_file(partFile.c_str(), childSd.c_str())) {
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

bool CopyRawFile(const std::string& srcPath, const std::string& dstPath, std::string& outError) {
    if (!aura_fs_file_exists(srcPath.c_str())) {
        outError = "Source save file not found";
        return false;
    }
    if (!aura_atomic_copy_file(srcPath.c_str(), dstPath.c_str())) {
        outError = "Atomic copy failed committing save file";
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
        if (ent->d_name[0] == '.' || std::strncmp(ent->d_name, "._", 2) == 0) continue;
        std::string_view dname(ent->d_name);
        if (HasSuffix(dname, ".part") || HasSuffix(dname, ".bak") || HasSuffix(dname, ".incoming")) {
            continue;
        }
        std::string full = rootDir + "/" + ent->d_name;
        struct stat st{};
        if (lstat(full.c_str(), &st) != 0 || S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) continue;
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
    const TitleEntry& entry,
    const std::string& snapshotDir,
    bool isExtData,
    const std::string& activeUid,
    bool activeIsOwner) {

    RestorePreview preview;
    preview.titleName = entry.name;
    preview.sourceDir = snapshotDir;
    preview.isExtData = isExtData;
    preview.targetTitleId = entry.titleId;
    preview.targetMediaType = entry.mediaType;
    preview.targetPlatform = entry.platform;
    preview.targetNdsPath = entry.ndsPath;
    preview.targetProfileUid = aura::SanitizeProfileUid8(activeUid);
    preview.targetProfileIsOwner = activeIsOwner;

    if (isExtData) {
        preview.error = "ExtData restore is not supported";
        return preview;
    }

    struct stat st{};
    if (lstat(snapshotDir.c_str(), &st) != 0 || S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
        preview.error = "No Checkpoint save backup found";
        return preview;
    }

    std::vector<aura::SaveFileEntry> files;
    std::string collectErr;
    if (!aura::CollectSdSaveTree(snapshotDir, "", files, &collectErr)) {
        preview.error = collectErr.empty() ? "Failed reading save backup tree" : collectErr;
        return preview;
    }

    for (const auto& f : files) {
        if (!f.isDir) {
            ++preview.fileCount;
            preview.totalBytes += static_cast<uint64_t>(f.data.size());
        }
    }

    const std::string actualSha = aura::ComputeSaveFingerprint(files);
    bool metaPresent = false;
    if (!ValidateOptionalSnapshotManifest(snapshotDir, entry.titleId, files, actualSha, metaPresent, preview.error)) {
        return preview;
    }

    if (preview.fileCount == 0 && !metaPresent) {
        preview.error = "Selected backup folder contains no files";
        return preview;
    }

    preview.expectedSha256 = actualSha;
    preview.valid = true;
    return preview;
}

RestorePreview BuildRestorePreviewFromDir(
    const std::string& titleName,
    const std::string& snapshotDir,
    bool isExtData) {

    TitleEntry entry{};
    entry.name = titleName;
    return BuildRestorePreviewFromDir(entry, snapshotDir, isExtData, "owner001", true);
}

RestorePreview PrepareLatestRestorePreview(
    const TitleEntry& entry,
    const std::string& activeUid,
    bool activeIsOwner) {

    RestorePreview empty;
    empty.titleName = entry.name;
    empty.targetTitleId = entry.titleId;
    empty.targetMediaType = entry.mediaType;
    empty.targetPlatform = entry.platform;
    empty.targetNdsPath = entry.ndsPath;
    empty.targetProfileUid = aura::SanitizeProfileUid8(activeUid);
    empty.targetProfileIsOwner = activeIsOwner;

    if (entry.platform == PlatformKind::Slot1Cart || entry.mediaType == 2) {
        empty.error = "Slot-1 cartridge save restore is not supported";
        return empty;
    }
    if (entry.platform == PlatformKind::Homebrew) {
        empty.error = "Homebrew titles have no managed save archive";
        return empty;
    }

    std::string baseDir = TitleSaveBaseDir(entry, false);
    auto backups = ListSaveBackupsForDir(baseDir, false);
    if (backups.empty()) {
        empty.error = "No save backup found for " + entry.name;
        return empty;
    }
    return BuildRestorePreviewFromDir(entry, backups.front().fullPath, false, activeUid, activeIsOwner);
}

bool BackupTitleSaveAndExtData(
    const TitleEntry& entry,
    const std::string& slotLabel,
    std::string& outSavedDir,
    std::string& outError,
    const std::string& activeUid,
    bool activeIsOwner) {

#ifdef __3DS__
    std::string snap = MakeTimestampLabel(slotLabel);
    if (entry.platform == PlatformKind::NdsSd) {
        if (entry.ndsPath.empty()) {
            outError = "Missing .nds ROM path";
            return false;
        }
        const std::string cleanUid = aura::SanitizeProfileUid8(activeUid);
        char resolvedSav[192]{};
        if (!aura_resolve_effective_ds_sav_path(
                activeIsOwner, cleanUid.c_str(), entry.productCode.c_str(), entry.ndsPath.c_str(),
                resolvedSav, sizeof(resolvedSav))) {
            outError = "Failed resolving DS save path";
            return false;
        }
        std::string savPath = std::string("sdmc:") + resolvedSav;

        struct stat st{};
        if (stat(savPath.c_str(), &st) != 0 && !activeIsOwner) {
            char legacySav[192]{};
            if (aura_resolve_legacy_crc8_save(
                    cleanUid.c_str(), entry.productCode.c_str(), entry.ndsPath.c_str(),
                    legacySav, sizeof(legacySav))) {
                std::string legacyPath = std::string("sdmc:") + legacySav;
                if (stat(legacyPath.c_str(), &st) == 0) {
                    savPath = std::move(legacyPath);
                }
            }
        }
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

    if ((entry.platform == PlatformKind::Ctr3ds || entry.platform == PlatformKind::VirtualConsole) &&
        entry.mediaType == MEDIATYPE_SD) {
        Ctr3dsSaveSwapHost host;
        std::vector<aura::SaveFileEntry> files;
        if (!host.ExportLiveSaveFiles(entry.titleId, entry.mediaType, files, outError)) {
            return false;
        }
        const std::string tidHex = aura::FormatTitleId16Hex(entry.titleId);
        const std::string sha = aura::ComputeSaveFingerprint(files);
        std::string destDir = BuildCheckpointSaveDir(entry.titleId, entry.name, false, snap);
        EnsureDirRecursive(BuildCheckpointSaveDir(entry.titleId, entry.name, false, ""));
        if (!aura::WriteSnapshotWithManifestAtomic(destDir, destDir + ".meta.json", tidHex, files, sha, outError)) {
            return false;
        }
        aura::swap_detail::RemoveDirRecursive(destDir + ".bak");
        std::remove((destDir + ".bak.meta.json").c_str());
        outSavedDir = destDir;
        AuraLog(LogLevel::Info, "Checkpoint-compatible verified backup -> " + destDir);
        return true;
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
    } else {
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

    outSavedDir = destDir;
    AuraLog(LogLevel::Info, "Checkpoint-compatible backup -> " + destDir);
    return true;
#else
    (void)entry;
    (void)slotLabel;
    (void)outSavedDir;
    (void)activeUid;
    (void)activeIsOwner;
    outError = "Live Save backup requires 3DS hardware";
    return false;
#endif
}

bool RestoreTitleSaveWithSafetyBackupHost(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    const TitleEntry& entry,
    const RestorePreview& preview,
    const std::string& safetySnapshotDir,
    std::string& outSafetyDir,
    std::string& outError) {

    outSafetyDir.clear();
    if (!ValidateCommonRestoreEligibility(entry, preview, outError)) {
        return false;
    }

    std::vector<aura::SaveFileEntry> incomingFiles;
    std::string collectErr;
    if (!aura::CollectSdSaveTree(preview.sourceDir, "", incomingFiles, &collectErr)) {
        outError = collectErr.empty() ? "Failed reading restore backup tree" : collectErr;
        return false;
    }
    const std::string incomingSha = aura::ComputeSaveFingerprint(incomingFiles);
    bool metaPresent = false;
    if (!ValidateOptionalSnapshotManifest(preview.sourceDir, entry.titleId, incomingFiles, incomingSha, metaPresent, outError)) {
        return false;
    }
    if (incomingSha != preview.expectedSha256) {
        outError = "Backup contents changed or corrupted since preview";
        return false;
    }

    const std::string targetUid = preview.targetProfileUid.empty()
        ? std::string("owner001")
        : aura::SanitizeProfileUid8(preview.targetProfileUid);

    if (entry.platform == PlatformKind::NdsSd) {
        if (entry.ndsPath.empty()) {
            outError = "Missing .nds ROM path";
            return false;
        }
        char resolvedSav[192]{};
        if (!aura_resolve_effective_ds_sav_path(
                preview.targetProfileIsOwner, targetUid.c_str(), entry.productCode.c_str(),
                entry.ndsPath.c_str(), resolvedSav, sizeof(resolvedSav))) {
            outError = "Failed resolving DS save path";
            return false;
        }
        const std::string savPath = JoinProfileSdPath(sdRoot, resolvedSav);
        const std::string srcSav = preview.sourceDir + "/game.sav";
        if (!aura_fs_file_exists(srcSav.c_str())) {
            outError = "Source DS save file game.sav not found";
            return false;
        }
        if (aura_fs_file_exists(savPath.c_str())) {
            if (!aura::swap_detail::EnsureDirTree(safetySnapshotDir) ||
                !aura_atomic_copy_file(savPath.c_str(), (safetySnapshotDir + "/game.sav").c_str())) {
                outError = "Aborted restore (pre-restore DS safety backup failed)";
                return false;
            }
            outSafetyDir = safetySnapshotDir;
        }
        const size_t slash = savPath.find_last_of('/');
        if (slash != std::string::npos) {
            aura::swap_detail::EnsureDirTree(savPath.substr(0, slash));
        }
        if (!aura_atomic_copy_file(srcSav.c_str(), savPath.c_str())) {
            outError = "Atomic copy failed committing DS .sav";
            return false;
        }
        return true;
    }

    bool duplicateData = false;
    if (!host.CheckTitleEligibleAndDuplicateData(entry.titleId, entry.mediaType, duplicateData, outError)) {
        if (outError.empty()) outError = "Title SaveData archive is uninitialized or inaccessible";
        return false;
    }
    if (!duplicateData) {
        outError = "Title SaveData archive has duplicateData=false";
        return false;
    }

    std::vector<aura::SaveFileEntry> liveFiles;
    if (!host.ExportLiveSaveFiles(entry.titleId, entry.mediaType, liveFiles, outError)) {
        outError = "Aborted restore (pre-restore safety export failed): " + outError;
        return false;
    }
    const std::string tidHex = aura::FormatTitleId16Hex(entry.titleId);
    const std::string liveSha = aura::ComputeSaveFingerprint(liveFiles);
    if (!aura::WriteSnapshotWithManifestAtomic(
            safetySnapshotDir, safetySnapshotDir + ".meta.json", tidHex, liveFiles, liveSha, outError)) {
        outError = "Aborted restore (pre-restore safety backup failed): " + outError;
        return false;
    }
    aura::swap_detail::RemoveDirRecursive(safetySnapshotDir + ".bak");
    std::remove((safetySnapshotDir + ".bak.meta.json").c_str());
    outSafetyDir = safetySnapshotDir;

    if (!host.WriteAndCommitLiveSaveFiles(entry.titleId, entry.mediaType, incomingFiles, outError)) {
        return false;
    }

    std::vector<aura::SaveFileEntry> verifyLive;
    std::string verifyErr;
    if (!host.ExportLiveSaveFiles(entry.titleId, entry.mediaType, verifyLive, verifyErr) ||
        aura::ComputeSaveFingerprint(verifyLive) != preview.expectedSha256) {
        outError = "Live save readback verification failed after commit";
        return false;
    }

    std::string secErr;
    if (!host.DeleteSdSecureValue(entry.titleId, secErr)) {
        outError = secErr.empty() ? "Failed deleting SD secure value after restore" : secErr;
        return false;
    }

    const std::string ownersPath = aura::ActiveSaveOwnersFile(sdRoot);
    if (aura_recover_atomic_file_validated(ownersPath.c_str(), aura_validate_json_object_file, nullptr) ==
        AURA_RECOVER_BLOCKED_CORRUPT) {
        outError = "active_save_owner.json is corrupt — owner record update failed";
        return false;
    }
    std::vector<aura::ActiveSaveOwnerRecord> owners;
    const std::string ownersRaw = aura::swap_detail::ReadTextFile(ownersPath);
    if (!ownersRaw.empty() && !aura::ParseActiveSaveOwnersStrict(ownersRaw, owners)) {
        outError = "active_save_owner.json parse failed";
        return false;
    }
    bool found = false;
    for (auto& rec : owners) {
        if (rec.titleIdHex == tidHex) {
            rec.ownerUid = targetUid;
            rec.sha256Hex = preview.expectedSha256;
            found = true;
            break;
        }
    }
    if (!found) {
        owners.push_back({tidHex, targetUid, preview.expectedSha256});
    }
    if (!aura::SaveActiveSaveOwners(ownersPath, owners)) {
        outError = "Failed updating active_save_owner.json after restore";
        return false;
    }

    std::vector<aura::ActiveSaveOwnerRecord> readback;
    if (!aura::ParseActiveSaveOwnersStrict(aura::swap_detail::ReadTextFile(ownersPath), readback)) {
        outError = "Failed verifying active_save_owner.json readback";
        return false;
    }
    bool verifiedOwner = false;
    for (const auto& rec : readback) {
        if (rec.titleIdHex == tidHex && rec.ownerUid == targetUid &&
            rec.sha256Hex == preview.expectedSha256) {
            verifiedOwner = true;
            break;
        }
    }
    if (!verifiedOwner) {
        outError = "Owner manifest readback mismatch after restore";
        return false;
    }

    AuraLog(LogLevel::Info, "Restored save for " + tidHex + " (safety backup: " + outSafetyDir + ")");
    return true;
}

bool RestoreTitleSaveWithSafetyBackup(
    const TitleEntry& entry,
    const RestorePreview& preview,
    std::string& outSafetyDir,
    std::string& outError) {

    if (!ValidateCommonRestoreEligibility(entry, preview, outError)) {
        return false;
    }

#ifdef __3DS__
    const std::string snap = MakeTimestampLabel("pre_restore_auto");
    const std::string safetyDir = (entry.platform == PlatformKind::NdsSd)
        ? (TitleSaveBaseDir(entry, false) + "/" + snap)
        : BuildCheckpointSaveDir(entry.titleId, entry.name, false, snap);
    Ctr3dsSaveSwapHost host;
    return RestoreTitleSaveWithSafetyBackupHost("sdmc:", host, entry, preview, safetyDir, outSafetyDir, outError);
#else
    (void)outSafetyDir;
    outError = "Live Save restore requires 3DS hardware";
    return false;
#endif
}

}  // namespace aura3ds
