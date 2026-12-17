#include "aura3ds/archive_names.hpp"
#include "aura3ds/title_scanner.hpp"
#include "aura3ds/save_manager.hpp"
#include "aura/aura_atomic_fs.h"
#include "aura/aura_resolve_save.h"
#include "aura3ds/logger.hpp"
#include "aura3ds/profile_store.hpp"
#include "aura3ds/save_profile_swap.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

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

bool CountDirFilesRecursive(const std::string& dirPath, uint32_t& outFiles, uint64_t& outBytes,
                            size_t& remaining, unsigned depth = 0) {
    if (depth > 24) return false;
    DIR* dir = opendir(dirPath.c_str());
    if (!dir) return false;
    struct dirent* ent = nullptr;
    for (;;) {
        errno = 0;
        ent = readdir(dir);
        if (!ent) {
            const bool ok = errno == 0;
            closedir(dir);
            return ok;
        }
        if (!remaining) { closedir(dir); return false; }
        --remaining;
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
        if (std::strncmp(ent->d_name, "._", 2) == 0) continue;
        std::string child = dirPath + "/" + ent->d_name;
        struct stat st{};
        if (lstat(child.c_str(), &st) != 0 || S_ISLNK(st.st_mode)) { closedir(dir); return false; }
        if (S_ISDIR(st.st_mode)) {
            if (!CountDirFilesRecursive(child, outFiles, outBytes, remaining, depth+1)) { closedir(dir); return false; }
        } else if (S_ISREG(st.st_mode)) {
            ++outFiles;
            outBytes += static_cast<uint64_t>(st.st_size);
        }
    }
}

std::string TitleSaveBaseDir(
    const TitleEntry& entry,
    bool isExtData,
    const std::string& activeUid = "owner001",
    const std::string& sdRoot = "sdmc:") {
    if (entry.platform == PlatformKind::NdsSd || entry.platform == PlatformKind::Slot1Cart) {
        return BuildDsBackupBaseDir(sdRoot, entry, activeUid);
    }
    std::string base = isExtData ? "/3ds/Checkpoint/extdata/" : "/3ds/Checkpoint/saves/";
    return JoinProfileSdPath(sdRoot, base + FormatLow32Hex(entry.titleId) + " " + SanitizeCheckpointFolderName(entry.name));
}

bool HasSuffix(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.substr(s.size() - suffix.size()) == suffix;
}

struct DsBackupProvenance {
    bool hasProvenance = false;
    std::string sourceProfileUid;
    std::string sourceRomPath;
    std::string sourceGameCode;
    uint8_t sourceSaveSlot = 0;
    std::string sourceTitleName;
};

std::string MakeDsPseudoTitleIdHex(const std::string& romPath) {
    const uint32_t fnv = !romPath.empty() ? aura_fnv32_path(romPath.c_str()) : 0u;
    char buf[20]{};
    std::snprintf(buf, sizeof(buf), "00000000%08X", static_cast<unsigned>(fnv));
    return std::string(buf);
}

bool ParseDsBackupProvenance(const std::string& json, DsBackupProvenance& out) {
    out = DsBackupProvenance{};
    size_t pos = aura::detail::SkipWs(json, 0);
    if (pos >= json.size() || json[pos] != '{') return false;
    ++pos;
    bool sawUid = false;
    bool sawRom = false;
    bool sawSlot = false;
    while (pos < json.size()) {
        pos = aura::detail::SkipWs(json, pos);
        if (pos >= json.size()) return false;
        if (json[pos] == '}') { ++pos; break; }
        if (json[pos] == ',') { ++pos; continue; }
        const size_t before = pos;
        std::string key;
        if (!aura::detail::ParseJsonString(json, pos, key)) return false;
        pos = aura::detail::SkipWs(json, pos);
        if (pos >= json.size() || json[pos] != ':') return false;
        ++pos;
        pos = aura::detail::SkipWs(json, pos);
        if (key == "sourceProfileUid") {
            std::string sv;
            if (!aura::detail::ParseJsonString(json, pos, sv)) return false;
            out.sourceProfileUid = aura::SanitizeProfileUid8(sv);
            sawUid = true;
        } else if (key == "sourceRomPath") {
            if (!aura::detail::ParseJsonString(json, pos, out.sourceRomPath)) return false;
            sawRom = true;
        } else if (key == "sourceGameCode") {
            if (!aura::detail::ParseJsonString(json, pos, out.sourceGameCode)) return false;
        } else if (key == "sourceTitleName") {
            if (!aura::detail::ParseJsonString(json, pos, out.sourceTitleName)) return false;
        } else if (key == "sourceSaveSlot") {
            int64_t v = 0;
            if (!aura::detail::ParseJsonInt64(json, pos, v) || v < 0 || v > 3) return false;
            out.sourceSaveSlot = static_cast<uint8_t>(v);
            sawSlot = true;
        } else {
            if (!aura::detail::SkipJsonValue(json, pos)) return false;
        }
        if (pos <= before) return false;
    }
    out.hasProvenance = sawUid && sawRom && sawSlot;
    return true;
}

bool WriteDsBackupMetaAndProvenance(
    const std::string& snapshotDir,
    const TitleEntry& entry,
    const std::string& activeUid,
    const std::vector<aura::SaveFileEntry>& files,
    const std::string& sha256Hex) {

    const std::string metaPath = snapshotDir + ".meta.json";
    char canonRom[AURA_MAX_SAVE_PATH]{};
    std::string romStr = entry.ndsPath;
    if (!entry.ndsPath.empty() && aura_canonicalize_rom_path(entry.ndsPath.c_str(), canonRom, sizeof(canonRom))) {
        romStr = canonRom;
    }
    const std::string cleanUid = aura::SanitizeProfileUid8(activeUid);
    const std::string pseudoTid = MakeDsPseudoTitleIdHex(romStr);
    uint32_t fc = 0, dc = 0;
    uint64_t bytes = 0;
    for (const auto& f : files) {
        if (f.isDir) ++dc;
        else { ++fc; bytes += static_cast<uint64_t>(f.data.size()); }
    }

    std::string json = "{\n";
    json += "  \"schemaVersion\": 2,\n";
    json += "  \"titleIdHex\": \"" + pseudoTid + "\",\n";
    json += "  \"fileCount\": " + std::to_string(fc) + ",\n";
    json += "  \"dirCount\": " + std::to_string(dc) + ",\n";
    json += "  \"totalBytes\": " + std::to_string(static_cast<unsigned long long>(bytes)) + ",\n";
    json += "  \"sha256\": \"" + aura::swap_detail::ToLowerAscii(sha256Hex) + "\",\n";
    json += "  \"sourceProfileUid\": \"" + aura::EscapeJsonString(cleanUid) + "\",\n";
    json += "  \"sourceRomPath\": \"" + aura::EscapeJsonString(romStr) + "\",\n";
    json += "  \"sourceGameCode\": \"" + aura::EscapeJsonString(entry.productCode) + "\",\n";
    json += "  \"sourceSaveSlot\": " + std::to_string(static_cast<unsigned>(entry.saveSlot)) + ",\n";
    json += "  \"sourceTitleName\": \"" + aura::EscapeJsonString(entry.name) + "\"\n";
    json += "}\n";
    return aura_atomic_write_bytes(metaPath.c_str(), json.data(), json.size());
}

struct RestoreJournalRecord {
    uint32_t schemaVersion = 1;
    std::string phase;  // "COMMITTING_LIVE" | "COMMITTED_LIVE" | "FINALIZING"
    std::string titleIdHex;
    uint64_t titleId = 0;
    uint8_t mediaType = 1;
    std::string targetUid;
    std::string safetyDir;
    std::string sourceDir;
    std::string safetySha256;
    std::string incomingSha256;
};

std::string RestoreJournalFile(const std::string& sdRoot) {
    return JoinProfileSdPath(sdRoot, "/_aura/profiles/.restore_journal.json");
}

bool ParseRestoreJournalJson(const std::string& json, RestoreJournalRecord& out) {
    out = RestoreJournalRecord{};
    out.schemaVersion = 0;
    out.mediaType = 0;
    size_t pos = aura::detail::SkipWs(json, 0);
    if (pos >= json.size() || json[pos] != '{') return false;
    ++pos;
    bool sawClose = false;
    while (pos < json.size()) {
        pos = aura::detail::SkipWs(json, pos);
        if (pos >= json.size()) return false;
        if (json[pos] == '}') { ++pos; sawClose = true; break; }
        if (json[pos] == ',') { ++pos; continue; }
        const size_t before = pos;
        std::string k;
        if (!aura::detail::ParseJsonString(json, pos, k)) return false;
        pos = aura::detail::SkipWs(json, pos);
        if (pos >= json.size() || json[pos] != ':') return false;
        ++pos;
        pos = aura::detail::SkipWs(json, pos);
        if (k == "schemaVersion" || k == "mediaType") {
            int64_t iv = -1;
            if (!aura::detail::ParseJsonInt64(json, pos, iv) || iv < 0) return false;
            if (k == "schemaVersion") out.schemaVersion = static_cast<uint32_t>(iv);
            else out.mediaType = static_cast<uint8_t>(iv);
        } else if (pos < json.size() && json[pos] == '"') {
            std::string sv;
            if (!aura::detail::ParseJsonString(json, pos, sv)) return false;
            if (k == "phase") out.phase = sv;
            else if (k == "titleIdHex") out.titleIdHex = aura::swap_detail::ToUpperAscii(sv);
            else if (k == "targetUid") out.targetUid = aura::swap_detail::ToLowerAscii(sv);
            else if (k == "safetyDir") out.safetyDir = sv;
            else if (k == "sourceDir") out.sourceDir = sv;
            else if (k == "safetySha256") out.safetySha256 = aura::swap_detail::ToLowerAscii(sv);
            else if (k == "incomingSha256") out.incomingSha256 = aura::swap_detail::ToLowerAscii(sv);
        } else {
            return false;
        }
        if (pos <= before) return false;
    }
    if (!sawClose) return false;
    pos = aura::detail::SkipWs(json, pos);
    if (pos != json.size()) return false;
    if (out.schemaVersion != 1 || out.mediaType != 1) return false;
    if (out.phase != "COMMITTING_LIVE" && out.phase != "COMMITTED_LIVE" && out.phase != "FINALIZING") {
        return false;
    }
    if (!aura::swap_detail::ParseHex16Strict(out.titleIdHex, out.titleId)) return false;
    out.titleIdHex = aura::FormatTitleId16Hex(out.titleId);
    if (!aura::swap_detail::IsStrictUid8Token(out.targetUid)) return false;
    if (!aura::swap_detail::IsCanonicalHexN(out.safetySha256, 64) ||
        !aura::swap_detail::IsCanonicalHexN(out.incomingSha256, 64) ||
        out.safetyDir.empty()) {
        return false;
    }
    return true;
}

bool ValidateRestoreJournalFile(const char* path, void*) {
    if (!path || path[0] == '\0') return false;
    std::string raw;
    if (aura::swap_detail::ReadTextFileStrictWithStatus(path, raw, 256u * 1024u) !=
        aura::swap_detail::StrictReadStatus::Ok) {
        return false;
    }
    RestoreJournalRecord r;
    return ParseRestoreJournalJson(raw, r);
}

bool WriteRestoreJournal(const std::string& path, const RestoreJournalRecord& r) {
    size_t slash = path.find_last_of('/');
    if (slash != std::string::npos && !aura::swap_detail::EnsureDirTree(path.substr(0, slash))) {
        return false;
    }
    std::string json = "{\n";
    json += "  \"schemaVersion\": 1,\n";
    json += "  \"phase\": \"" + aura::EscapeJsonString(r.phase) + "\",\n";
    json += "  \"titleIdHex\": \"" + aura::EscapeJsonString(r.titleIdHex) + "\",\n";
    json += "  \"mediaType\": " + std::to_string(static_cast<unsigned>(r.mediaType)) + ",\n";
    json += "  \"targetUid\": \"" + aura::EscapeJsonString(r.targetUid) + "\",\n";
    json += "  \"safetyDir\": \"" + aura::EscapeJsonString(r.safetyDir) + "\",\n";
    json += "  \"sourceDir\": \"" + aura::EscapeJsonString(r.sourceDir) + "\",\n";
    json += "  \"safetySha256\": \"" + aura::EscapeJsonString(r.safetySha256) + "\",\n";
    json += "  \"incomingSha256\": \"" + aura::EscapeJsonString(r.incomingSha256) + "\"\n";
    json += "}\n";
    return aura_atomic_write_bytes(path.c_str(), json.data(), json.size());
}

bool ValidateOptionalSnapshotManifest(
    const TitleEntry& entry,
    const std::string& targetUid,
    const std::string& snapshotDir,
    const std::vector<aura::SaveFileEntry>& files,
    const std::string& actualSha,
    bool allowExternalImport,
    bool& outMetaPresent,
    bool& outMissingManifestOnly,
    DsBackupProvenance& outProv,
    std::string& outError) {

    outMetaPresent = false;
    outMissingManifestOnly = false;
    outProv = DsBackupProvenance{};

    const std::string metaPath = snapshotDir + ".meta.json";
    const AuraAtomicRecoverStatus rec =
        aura_recover_atomic_file_validated(metaPath.c_str(), aura_validate_json_object_file, nullptr);
    if (rec == AURA_RECOVER_BLOCKED_CORRUPT) {
        outError = "Backup manifest is corrupt";
        return false;
    }
    const AuraProbeStatus metaProbe = aura_fs_probe_file(metaPath.c_str());
    if (metaProbe == AURA_PROBE_ERROR) {
        outError = "Failed probing backup manifest";
        return false;
    }
    if (metaProbe == AURA_PROBE_ABSENT) {
        if (!allowExternalImport) {
            outMissingManifestOnly = true;
            outError = "Backup missing .meta.json manifest (opt-in external import required)";
            return false;
        }
        return true;
    }
    outMetaPresent = true;

    aura::SaveSnapshotManifest m;
    std::string raw;
    if (aura::swap_detail::ReadTextFileStrictWithStatus(metaPath, raw, 256u * 1024u) !=
            aura::swap_detail::StrictReadStatus::Ok ||
        !aura::ParseSnapshotManifest(raw, m)) {
        outError = "Corrupt backup manifest JSON";
        return false;
    }
    if (entry.titleId != 0 && m.titleIdHex != aura::FormatTitleId16Hex(entry.titleId)) {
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

    if (entry.platform == PlatformKind::NdsSd) {
        if (!ParseDsBackupProvenance(raw, outProv)) {
            outError = "Corrupt DS backup provenance metadata";
            return false;
        }
        if (outProv.hasProvenance) {
            const std::string cleanUid = aura::SanitizeProfileUid8(targetUid);
            if (!allowExternalImport && outProv.sourceProfileUid != cleanUid) {
                outError = "DS backup belongs to profile " + outProv.sourceProfileUid;
                return false;
            }
            char canonRom[AURA_MAX_SAVE_PATH]{};
            if (!entry.ndsPath.empty() &&
                aura_canonicalize_rom_path(entry.ndsPath.c_str(), canonRom, sizeof(canonRom)) &&
                outProv.sourceRomPath != canonRom) {
                outError = "DS backup ROM mismatch (" + outProv.sourceRomPath + ")";
                return false;
            }
            if (outProv.sourceSaveSlot != entry.saveSlot) {
                outError = "DS backup slot mismatch (slot " + std::to_string(outProv.sourceSaveSlot) + ")";
                return false;
            }
        }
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

#ifdef __3DS__
bool CopyArchiveDirToSd(
    FS_Archive arch,
    const std::string& archRelDir,
    const std::string& sdDestDir,
    uint32_t& outFiles,
    uint64_t& outBytes,
    std::string& outError,
    int depth = 0,
    uint64_t maxTotalBytes = 16ULL * 1024ULL * 1024ULL) {

    if (depth > 12) {
        outError = "Save archive exceeds maximum directory depth (12)";
        return false;
    }
    EnsureDirRecursive(sdDestDir);
    Handle dirHandle = 0;
    const auto dirPath = Utf8ToUtf16Z(archRelDir);
    Result rc = FSUSER_OpenDirectory(&dirHandle, arch,
        FS_Path{PATH_UTF16, static_cast<u32>(dirPath.size()*sizeof(u16)), dirPath.data()});
    if (R_FAILED(rc)) {
        outError = "FSUSER_OpenDirectory failed for archive save";
        return false;
    }

    std::vector<u8> copyBuf(32 * 1024);
    std::vector<FS_DirectoryEntry> entries(16);
    u32 readCount = 0;
    bool ok = true;

    for (;;) {
        if (R_FAILED(FSDIR_Read(dirHandle, &readCount, 16, entries.data()))) {
            outError = "Failed listing save archive";
            ok = false;
            break;
        }
        if (!readCount) break;
        for (u32 i = 0; i < readCount; ++i) {
            std::string ename = Utf16ZToUtf8(entries[i].name, std::size(entries[i].name));
            if (ename == "." || ename == "..") continue;
            if (ename.empty() || ename.find_first_of("/\\:") != std::string::npos) {
                outError = "Cannot represent save entry name safely";
                ok = false;
                break;
            }
            std::string childArch = (archRelDir == "/") ? ("/" + ename) : (archRelDir + "/" + ename);
            std::string childSd = sdDestDir + "/" + ename;

            if (entries[i].attributes & FS_ATTRIBUTE_DIRECTORY) {
                if (!CopyArchiveDirToSd(arch, childArch, childSd, outFiles, outBytes, outError, depth + 1, maxTotalBytes)) {
                    ok = false;
                    break;
                }
            } else {
                const u64 fileSize = entries[i].fileSize;
                if (maxTotalBytes > 0 && (fileSize > maxTotalBytes || outBytes + fileSize > maxTotalBytes)) {
                    outError = "Save archive exceeds hardware size budget";
                    ok = false;
                    break;
                }
                Handle srcFile = 0;
                const auto filePath = Utf8ToUtf16Z(childArch);
                rc = FSUSER_OpenFile(&srcFile, arch,
                    FS_Path{PATH_UTF16, static_cast<u32>(filePath.size()*sizeof(u16)), filePath.data()}, FS_OPEN_READ, 0);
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
                const bool synced = aura_fs_sync_file(dst);
                if (std::fclose(dst) != 0 || !synced) {
                    ok = false;
                    outError = "Unable to finish SD save backup";
                }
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

std::string BuildDsBackupBaseDir(
    const std::string& sdRoot,
    const TitleEntry& entry,
    const std::string& activeUid) {

    const std::string cleanUid = aura::SanitizeProfileUid8(activeUid);
    char code4[5]{};
    aura_sanitize_gamecode4(entry.productCode.c_str(), code4);
    char fnvHex[12]{};
    const uint32_t fnv = !entry.ndsPath.empty() ? aura_fnv32_path(entry.ndsPath.c_str()) : 0u;
    std::snprintf(fnvHex, sizeof(fnvHex), "%08x", static_cast<unsigned>(fnv));
    const unsigned slot = static_cast<unsigned>(entry.saveSlot <= 3 ? entry.saveSlot : 0);
    return JoinProfileSdPath(
        sdRoot,
        "/_aura/saves/" + cleanUid + "/" + std::string(code4) + "_" + std::string(fnvHex) + "/slot" + std::to_string(slot));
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
        size_t remaining = 16384;
        if (!CountDirFilesRecursive(full, e.fileCount, e.totalBytes, remaining)) continue;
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
    bool activeIsOwner,
    bool allowExternalImport,
    uint64_t maxSaveTreeBytes) {

    RestorePreview preview;
    preview.titleName = entry.name;
    preview.sourceDir = snapshotDir;
    preview.isExtData = isExtData;
    preview.targetTitleId = entry.titleId;
    preview.targetMediaType = entry.mediaType;
    preview.targetPlatform = entry.platform;
    preview.targetNdsPath = entry.ndsPath;
    preview.targetSaveSlot = entry.saveSlot;
    preview.targetProfileUid = aura::SanitizeProfileUid8(activeUid);
    preview.targetProfileIsOwner = activeIsOwner;
    preview.sourceProfileUid = preview.targetProfileUid;
    preview.sourceSaveSlot = entry.saveSlot;
    preview.allowExternalImport = allowExternalImport;

    if (isExtData) {
        preview.error = "ExtData restore is not supported";
        return preview;
    }

    struct stat st{};
    if (lstat(snapshotDir.c_str(), &st) != 0 || S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
        preview.error = "No save backup found";
        return preview;
    }

    std::vector<aura::SaveFileEntry> files;
    std::string collectErr;
    if (!aura::CollectSdSaveTree(snapshotDir, "", files, &collectErr, 0, maxSaveTreeBytes, nullptr)) {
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
    bool missingManifestOnly = false;
    DsBackupProvenance prov;
    if (!ValidateOptionalSnapshotManifest(
            entry, preview.targetProfileUid, snapshotDir, files, actualSha,
            allowExternalImport, metaPresent, missingManifestOnly, prov, preview.error)) {
        preview.requiresExternalImportOptIn = missingManifestOnly && (preview.fileCount > 0);
        return preview;
    }

    if (preview.fileCount == 0 && !metaPresent) {
        preview.error = "Selected backup folder contains no files";
        return preview;
    }

    if (prov.hasProvenance) {
        preview.sourceProfileUid = prov.sourceProfileUid;
        preview.sourceRomPath = prov.sourceRomPath;
        preview.sourceSaveSlot = prov.sourceSaveSlot;
    } else if (entry.platform == PlatformKind::NdsSd) {
        preview.sourceRomPath = entry.ndsPath;
    }

    preview.manifestVerified = metaPresent;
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
    return BuildRestorePreviewFromDir(entry, snapshotDir, isExtData, "owner001", true, true);
}

RestorePreview PrepareLatestRestorePreview(
    const TitleEntry& entry,
    const std::string& activeUid,
    bool activeIsOwner,
    const std::string& sdRoot,
    bool allowExternalImport,
    uint64_t maxSaveTreeBytes) {

    RestorePreview empty;
    empty.titleName = entry.name;
    empty.targetTitleId = entry.titleId;
    empty.targetMediaType = entry.mediaType;
    empty.targetPlatform = entry.platform;
    empty.targetNdsPath = entry.ndsPath;
    empty.targetSaveSlot = entry.saveSlot;
    empty.targetProfileUid = aura::SanitizeProfileUid8(activeUid);
    empty.targetProfileIsOwner = activeIsOwner;
    empty.sourceProfileUid = empty.targetProfileUid;
    empty.sourceRomPath = entry.ndsPath;
    empty.sourceSaveSlot = entry.saveSlot;
    empty.allowExternalImport = allowExternalImport;

    if (entry.platform == PlatformKind::Slot1Cart || entry.mediaType == 2) {
        empty.error = "Slot-1 cartridge save restore is not supported";
        return empty;
    }
    if (entry.platform == PlatformKind::Homebrew) {
        empty.error = "Homebrew titles have no managed save archive";
        return empty;
    }

    std::string baseDir = TitleSaveBaseDir(entry, false, empty.targetProfileUid, sdRoot);
    auto backups = ListSaveBackupsForDir(baseDir, false);
    if (backups.empty()) {
        empty.error = "No save backup found for " + entry.name;
        return empty;
    }
    return BuildRestorePreviewFromDir(
        entry, backups.front().fullPath, false, activeUid, activeIsOwner, allowExternalImport, maxSaveTreeBytes);
}

bool BackupTitleSaveAndExtData(
    const TitleEntry& entry,
    const std::string& slotLabel,
    std::string& outSavedDir,
    std::string& outError,
    const std::string& activeUid,
    bool activeIsOwner,
    const std::string& sdRoot) {

    std::string snap = MakeTimestampLabel(slotLabel);
    if (entry.platform == PlatformKind::NdsSd) {
        if (entry.ndsPath.empty()) {
            outError = "Missing .nds ROM path";
            return false;
        }
        const std::string cleanUid = aura::SanitizeProfileUid8(activeUid);
        char resolvedSav[AURA_MAX_SAVE_PATH]{};
        if (!aura_resolve_ds_slot_save_path(
                activeIsOwner, cleanUid.c_str(), entry.productCode.c_str(), entry.ndsPath.c_str(),
                entry.saveSlot, resolvedSav, sizeof(resolvedSav))) {
            outError = "Failed resolving DS save path (path overflow)";
            return false;
        }
        std::string savPath = JoinProfileSdPath(sdRoot, resolvedSav);

        const AuraProbeStatus primaryProbe = aura_fs_probe_file(savPath.c_str());
        if (primaryProbe == AURA_PROBE_ERROR) {
            outError = "Failed probing DS .sav file";
            return false;
        }

        if (primaryProbe == AURA_PROBE_ABSENT && !activeIsOwner && entry.saveSlot == 0) {
            char candidates[4][AURA_MAX_SAVE_PATH]{};
            size_t candCount = 0;
            if (aura_enumerate_legacy_crc8_saves(
                    cleanUid.c_str(), entry.productCode.c_str(), entry.ndsPath.c_str(),
                    candidates, 4, &candCount)) {
                std::vector<std::string> existingLegacy;
                for (size_t ci = 0; ci < candCount; ++ci) {
                    const std::string fullCand = JoinProfileSdPath(sdRoot, candidates[ci]);
                    const AuraProbeStatus p = aura_fs_probe_file(fullCand.c_str());
                    if (p == AURA_PROBE_ERROR) {
                        outError = "Failed probing legacy DS .sav candidate";
                        return false;
                    }
                    if (p == AURA_PROBE_REGULAR) {
                        existingLegacy.push_back(fullCand);
                    }
                }
                if (existingLegacy.size() > 1) {
                    outError = "Conflicting legacy CRC-8 DS saves found";
                    return false;
                }
                if (existingLegacy.size() == 1) {
                    savPath = std::move(existingLegacy[0]);
                }
            }
        }
        if (!activeIsOwner) {
            const AuraSaveBindResult bindRes =
                aura_check_or_bind_ds_save_rom(savPath.c_str(), entry.ndsPath.c_str(), false);
            if (bindRes == AURA_BIND_COLLISION) {
                outError = "DS save ROM identity collision detected";
                return false;
            }
            if (bindRes == AURA_BIND_ERROR) {
                outError = "Failed verifying DS save ROM binding";
                return false;
            }
        }

        if (aura_fs_probe_file(savPath.c_str()) != AURA_PROBE_REGULAR) {
            outError = "No DS .sav file yet for this ROM/slot";
            return false;
        }
        const std::string baseDir = BuildDsBackupBaseDir(sdRoot, entry, cleanUid);
        const std::string destDir = baseDir + "/" + snap;
        const std::string stageDir = destDir + ".part";
        aura::swap_detail::RemoveDirRecursive(stageDir);
        EnsureDirRecursive(stageDir);
        std::string dstFile = stageDir + "/game.sav";
        if (!CopyRawFile(savPath, dstFile, outError)) {
            aura::swap_detail::RemoveDirRecursive(stageDir);
            return false;
        }
        std::vector<aura::SaveFileEntry> backedFiles;
        std::string readErr;
        if (!aura::CollectSdSaveTree(stageDir, "", backedFiles, &readErr)) {
            aura::swap_detail::RemoveDirRecursive(stageDir);
            outError = readErr.empty() ? "Failed verifying DS backup readback" : readErr;
            return false;
        }
        const std::string sha = aura::ComputeSaveFingerprint(backedFiles);
        if (std::rename(stageDir.c_str(), destDir.c_str()) != 0) {
            aura::swap_detail::RemoveDirRecursive(stageDir);
            outError = "Failed activating DS backup directory";
            return false;
        }
        if (!WriteDsBackupMetaAndProvenance(destDir, entry, cleanUid, backedFiles, sha)) {
            aura::swap_detail::RemoveDirRecursive(destDir);
            outError = "Failed writing DS backup manifest metadata";
            return false;
        }
        outSavedDir = destDir;
        AuraLog(LogLevel::Info, "Backed up DS save -> " + destDir);
        return true;
    }

    (void)sdRoot;
#ifdef __3DS__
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
    if (entry.platform == PlatformKind::Slot1Cart) {
        TitleEntry live;
        if (!TryScanInsertedCart(live) || live.titleId != entry.titleId || live.productCode != entry.productCode) {
            outError = "Game card changed. Select the inserted card again.";
            return false;
        }
    }
    struct stat destStat{};
    if (lstat(destDir.c_str(), &destStat) == 0 || errno != ENOENT || mkdir(partDir.c_str(), 0777) != 0) {
        outError = "Backup already exists or could not be started. Use another name.";
        return false;
    }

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
            aura::swap_detail::RemoveDirRecursive(partDir);
            return false;
        }
        if (std::rename(partDir.c_str(), destDir.c_str()) != 0) {
            aura::swap_detail::RemoveDirRecursive(partDir);
            outError = "Failed finalizing Checkpoint save folder";
            return false;
        }
    } else {
        aura::swap_detail::RemoveDirRecursive(partDir);
        outError = "Title has no initialized User SaveData archive";
        return false;
    }

    outSavedDir = destDir;
    AuraLog(LogLevel::Info, "Checkpoint-compatible backup -> " + destDir);
    return true;
#else
    (void)entry;
    (void)snap;
    (void)outSavedDir;
    outError = "Live 3DS Save backup requires 3DS hardware";
    return false;
#endif
}

bool HasPending3dsRestoreJournal(const std::string& sdRoot) {
    if (sdRoot.empty()) return false;
    const std::string j = RestoreJournalFile(sdRoot);
    return aura_fs_file_exists(j.c_str()) ||
           aura_fs_file_exists((j + ".bak").c_str()) ||
           aura_fs_file_exists((j + ".part").c_str());
}

aura::RecoverOutcome RecoverInterrupted3dsRestore(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    std::string& outNote) {

    outNote.clear();
    const std::string jPath = RestoreJournalFile(sdRoot);
    if (aura_recover_atomic_file_validated(jPath.c_str(), ValidateRestoreJournalFile, nullptr) ==
        AURA_RECOVER_BLOCKED_CORRUPT) {
        outNote = "Restore journal is corrupt — blocked cleanly leaving evidence intact";
        return aura::RecoverOutcome::BlockedNeedsIntervention;
    }

    std::string raw;
    const aura::swap_detail::StrictReadStatus jRead =
        aura::swap_detail::ReadTextFileStrictWithStatus(jPath, raw, 256u * 1024u);
    if (jRead == aura::swap_detail::StrictReadStatus::Missing) {
        return aura::RecoverOutcome::Clean;
    }
    if (jRead != aura::swap_detail::StrictReadStatus::Ok || raw.empty()) {
        outNote = "Restore journal unreadable — blocked cleanly";
        return aura::RecoverOutcome::BlockedNeedsIntervention;
    }

    RestoreJournalRecord j;
    if (!ParseRestoreJournalJson(raw, j)) {
        outNote = "Malformed restore journal preserved — recovery blocked";
        return aura::RecoverOutcome::BlockedNeedsIntervention;
    }

    const std::string ownersPath = aura::ActiveSaveOwnersFile(sdRoot);
    std::vector<aura::ActiveSaveOwnerRecord> owners;
    std::string ownerErr;
    if (!aura::LoadActiveSaveOwnersStrict(ownersPath, owners, ownerErr)) {
        outNote = ownerErr.empty() ? "active_save_owner.json unreadable — restore recovery blocked" : ownerErr;
        return aura::RecoverOutcome::BlockedNeedsIntervention;
    }

    bool dup = false;
    std::string err;
    if (!host.CheckTitleEligibleAndDuplicateData(j.titleId, j.mediaType, dup, err) || !dup) {
        outNote = "Target title ineligible during restore recovery — evidence preserved";
        return aura::RecoverOutcome::BlockedNeedsIntervention;
    }

    std::vector<aura::SaveFileEntry> liveFiles;
    if (!host.ExportLiveSaveFiles(j.titleId, j.mediaType, liveFiles, err)) {
        outNote = "Failed reading live save during restore recovery — evidence preserved";
        return aura::RecoverOutcome::BlockedNeedsIntervention;
    }
    const std::string liveSha = aura::ComputeSaveFingerprint(liveFiles);
    const bool matchesSafety = (liveSha == j.safetySha256);
    const bool matchesIncoming = (liveSha == j.incomingSha256);

    if (!matchesSafety && !matchesIncoming) {
        const std::string qDir = JoinProfileSdPath(
            sdRoot, std::string(aura::ProfilePaths::QuarantineDir()) + "/" + j.titleIdHex + "_restore_rec");
        if (!aura::AtomicQuarantineSaveTree(qDir, liveFiles)) {
            outNote = "Failed quarantining unexpected live save during restore recovery";
            return aura::RecoverOutcome::BlockedNeedsIntervention;
        }
        outNote = "Live save changed externally during interrupted restore — quarantined & blocked";
        return aura::RecoverOutcome::BlockedNeedsIntervention;
    }

    auto verifySafetyExists = [&]() -> bool {
        if (!aura::swap_detail::DirExists(j.safetyDir)) return false;
        std::vector<aura::SaveFileEntry> snap;
        return aura::CollectSdSaveTree(j.safetyDir, "", snap) &&
               aura::ComputeSaveFingerprint(snap) == j.safetySha256;
    };
    auto cleanupRestoreJournal = [&]() -> bool {
        if (std::remove(jPath.c_str()) != 0 && aura_fs_probe_file(jPath.c_str()) != AURA_PROBE_ABSENT) {
            return false;
        }
        std::remove((jPath + ".bak").c_str());
        std::remove((jPath + ".part").c_str());
        return true;
    };

    if (matchesIncoming &&
        (j.phase == "COMMITTING_LIVE" || j.phase == "COMMITTED_LIVE" || j.phase == "FINALIZING")) {
        if (!verifySafetyExists()) {
            outNote = "Pre-restore safety backup missing/corrupt during restore recovery — blocked";
            return aura::RecoverOutcome::BlockedNeedsIntervention;
        }
        std::string secErr;
        if (!host.DeleteSdSecureValue(j.titleId, secErr)) {
            outNote = "Secure value delete failed during restore recovery — retrying later";
            return aura::RecoverOutcome::BlockedNeedsIntervention;
        }
        bool found = false;
        for (auto& rec : owners) {
            if (rec.titleIdHex == j.titleIdHex) {
                rec.ownerUid = j.targetUid;
                rec.sha256Hex = j.incomingSha256;
                found = true;
                break;
            }
        }
        if (!found) owners.push_back({j.titleIdHex, j.targetUid, j.incomingSha256});
        if (!aura::SaveActiveSaveOwners(ownersPath, owners)) {
            outNote = "Failed persisting active_save_owner.json during restore recovery";
            return aura::RecoverOutcome::BlockedNeedsIntervention;
        }
        if (!cleanupRestoreJournal()) {
            outNote = "Finalized restore but failed clearing restore journal";
            return aura::RecoverOutcome::BlockedNeedsIntervention;
        }
        outNote = "Recovered and finalized interrupted save restore";
        return aura::RecoverOutcome::FinalizedForward;
    }

    if (matchesSafety && j.phase == "COMMITTING_LIVE") {
        if (!cleanupRestoreJournal()) {
            outNote = "Failed cleaning rolled-back restore journal";
            return aura::RecoverOutcome::BlockedNeedsIntervention;
        }
        outNote = "Rolled back interrupted restore safely (live unchanged)";
        return aura::RecoverOutcome::RolledBack;
    }

    outNote = "Contradictory restore journal state (" + j.phase + ") — blocked cleanly";
    return aura::RecoverOutcome::BlockedNeedsIntervention;
}

bool RestoreTitleSaveWithSafetyBackupHost(
    const std::string& sdRoot,
    aura::ISaveSwapHost& host,
    const TitleEntry& entry,
    const RestorePreview& preview,
    const std::string& safetySnapshotDir,
    std::string& outSafetyDir,
    std::string& outError,
    uint64_t maxSaveTreeBytes) {

    outSafetyDir.clear();
    if (!ValidateCommonRestoreEligibility(entry, preview, outError)) {
        return false;
    }
    if (!preview.manifestVerified && !preview.allowExternalImport) {
        outError = "Restore aborted: unmanifested backup requires explicit external import opt-in";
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
        std::string incomingSha;
        {
            std::vector<aura::SaveFileEntry> incomingFiles;
            std::string collectErr;
            if (!aura::CollectSdSaveTree(preview.sourceDir, "", incomingFiles, &collectErr, 0, maxSaveTreeBytes, nullptr)) {
                outError = collectErr.empty() ? "Failed reading restore backup tree" : collectErr;
                return false;
            }
            incomingSha = aura::ComputeSaveFingerprint(incomingFiles);
            bool metaPresent = false;
            bool missingMetaOnly = false;
            DsBackupProvenance prov;
            if (!ValidateOptionalSnapshotManifest(
                    entry, targetUid, preview.sourceDir, incomingFiles, incomingSha,
                    preview.allowExternalImport, metaPresent, missingMetaOnly, prov, outError)) {
                return false;
            }
            if (incomingSha != preview.expectedSha256) {
                outError = "Backup contents changed or corrupted since preview";
                return false;
            }
        }

        char resolvedSav[AURA_MAX_SAVE_PATH]{};
        if (!aura_resolve_ds_slot_save_path(
                preview.targetProfileIsOwner, targetUid.c_str(), entry.productCode.c_str(),
                entry.ndsPath.c_str(), preview.targetSaveSlot, resolvedSav, sizeof(resolvedSav))) {
            outError = "Failed resolving DS save path (path overflow)";
            return false;
        }
        const std::string savPath = JoinProfileSdPath(sdRoot, resolvedSav);
        if (!preview.targetProfileIsOwner) {
            const AuraSaveBindResult bindRes =
                aura_check_or_bind_ds_save_rom(savPath.c_str(), entry.ndsPath.c_str(), false);
            if (bindRes == AURA_BIND_COLLISION) {
                outError = "DS save ROM identity collision detected";
                return false;
            }
            if (bindRes == AURA_BIND_ERROR) {
                outError = "Failed verifying DS save ROM binding";
                return false;
            }
        }

        const std::string srcSav = preview.sourceDir + "/game.sav";
        if (!aura_fs_file_exists(srcSav.c_str())) {
            outError = "Source DS save file game.sav not found";
            return false;
        }
        const AuraProbeStatus liveProbe = aura_fs_probe_file(savPath.c_str());
        if (liveProbe == AURA_PROBE_ERROR) {
            outError = "Failed probing destination DS .sav file";
            return false;
        }
        if (liveProbe == AURA_PROBE_REGULAR) {
            if (!aura::swap_detail::EnsureDirTree(safetySnapshotDir) ||
                !aura_atomic_copy_file(savPath.c_str(), (safetySnapshotDir + "/game.sav").c_str())) {
                outError = "Aborted restore (pre-restore DS safety backup failed)";
                return false;
            }
            std::vector<aura::SaveFileEntry> safetyFiles;
            if (!aura::CollectSdSaveTree(safetySnapshotDir, "", safetyFiles, nullptr, 0, maxSaveTreeBytes, nullptr) ||
                !WriteDsBackupMetaAndProvenance(
                    safetySnapshotDir, entry, targetUid, safetyFiles, aura::ComputeSaveFingerprint(safetyFiles))) {
                outError = "Aborted restore (DS safety manifest write failed)";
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
        if (!preview.targetProfileIsOwner &&
            aura_check_or_bind_ds_save_rom(savPath.c_str(), entry.ndsPath.c_str(), true) == AURA_BIND_ERROR) {
            outError = "Restored DS .sav, but failed writing ROM binding sidecar";
            return false;
        }
        return true;
    }

    // P0-06 + P0-07 + R2-05: Preflight ALL recovery/quarantine/eligibility/owner checks BEFORE mutating live SaveData!
    std::string recoverNote;
    if (aura::RecoverInterruptedSwapEx(sdRoot, host, recoverNote) == aura::RecoverOutcome::BlockedNeedsIntervention) {
        outError = recoverNote.empty() ? "Restore blocked by unresolved swap recovery" : recoverNote;
        return false;
    }
    if (RecoverInterrupted3dsRestore(sdRoot, host, recoverNote) == aura::RecoverOutcome::BlockedNeedsIntervention) {
        outError = recoverNote.empty() ? "Restore blocked by unresolved restore recovery" : recoverNote;
        return false;
    }
    for (const auto& q : ScanQuarantinedSaves(sdRoot)) {
        if (q.titleId == entry.titleId) {
            outError = "Title has quarantined save — resolve quarantine before restoring";
            return false;
        }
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

    const std::string ownersPath = aura::ActiveSaveOwnersFile(sdRoot);
    std::vector<aura::ActiveSaveOwnerRecord> owners;
    if (!aura::LoadActiveSaveOwnersStrict(ownersPath, owners, outError)) {
        if (outError.empty()) outError = "active_save_owner.json is corrupt or unreadable — restore blocked";
        return false;
    }

    // P1-08: Step 1 — Validate incoming backup inside inner scope and release immediately.
    {
        std::vector<aura::SaveFileEntry> incomingFiles;
        std::string collectErr;
        if (!aura::CollectSdSaveTree(preview.sourceDir, "", incomingFiles, &collectErr, 0, maxSaveTreeBytes, nullptr)) {
            outError = collectErr.empty() ? "Failed reading restore backup tree" : collectErr;
            return false;
        }
        if (maxSaveTreeBytes > 0 && aura::ComputeSaveTreeBytes(incomingFiles) > maxSaveTreeBytes) {
            outError = "Incoming backup exceeds hardware RAM budget";
            return false;
        }
        const std::string incomingSha = aura::ComputeSaveFingerprint(incomingFiles);
        bool metaPresent = false;
        bool missingMetaOnly = false;
        DsBackupProvenance prov;
        if (!ValidateOptionalSnapshotManifest(
                entry, targetUid, preview.sourceDir, incomingFiles, incomingSha,
                preview.allowExternalImport, metaPresent, missingMetaOnly, prov, outError)) {
            return false;
        }
        if (incomingSha != preview.expectedSha256) {
            outError = "Backup contents changed or corrupted since preview";
            return false;
        }
    }

    // P1-08: Step 2 — Export live save + write verified safety backup inside inner scope and release immediately.
    const std::string tidHex = aura::FormatTitleId16Hex(entry.titleId);
    std::string liveSha;
    {
        std::vector<aura::SaveFileEntry> liveFiles;
        if (!host.ExportLiveSaveFiles(entry.titleId, entry.mediaType, liveFiles, outError)) {
            outError = "Aborted restore (pre-restore safety export failed): " + outError;
            return false;
        }
        if (maxSaveTreeBytes > 0 && aura::ComputeSaveTreeBytes(liveFiles) > maxSaveTreeBytes) {
            outError = "Aborted restore: live save tree exceeds hardware RAM budget";
            return false;
        }
        liveSha = aura::ComputeSaveFingerprint(liveFiles);
        if (!aura::WriteSnapshotWithManifestAtomic(
                safetySnapshotDir, safetySnapshotDir + ".meta.json", tidHex, liveFiles, liveSha, outError)) {
            outError = "Aborted restore (pre-restore safety backup failed): " + outError;
            return false;
        }
        aura::swap_detail::RemoveDirRecursive(safetySnapshotDir + ".bak");
        std::remove((safetySnapshotDir + ".bak.meta.json").c_str());
    }
    outSafetyDir = safetySnapshotDir;

    // P0-06: Step 3 — Persist restore phase journal BEFORE mutating live SaveData.
    const std::string jPath = RestoreJournalFile(sdRoot);
    RestoreJournalRecord journal;
    journal.schemaVersion = 1;
    journal.phase = "COMMITTING_LIVE";
    journal.titleIdHex = tidHex;
    journal.titleId = entry.titleId;
    journal.mediaType = entry.mediaType;
    journal.targetUid = targetUid;
    journal.safetyDir = safetySnapshotDir;
    journal.sourceDir = preview.sourceDir;
    journal.safetySha256 = liveSha;
    journal.incomingSha256 = preview.expectedSha256;
    if (!WriteRestoreJournal(jPath, journal)) {
        outError = "Aborted restore (failed writing restore phase journal)";
        return false;
    }

    // P1-08: Step 4 — Reload incoming backup inside inner scope, commit live archive, release immediately.
    {
        std::vector<aura::SaveFileEntry> incomingFiles;
        std::string collectErr;
        if (!aura::CollectSdSaveTree(preview.sourceDir, "", incomingFiles, &collectErr, 0, maxSaveTreeBytes, nullptr) ||
            aura::ComputeSaveFingerprint(incomingFiles) != preview.expectedSha256) {
            outError = "Backup contents changed or corrupted before live commit";
            return false;
        }
        if (!host.WriteAndCommitLiveSaveFiles(entry.titleId, entry.mediaType, incomingFiles, outError)) {
            return false;
        }
    }

    // P1-08: Step 5 — Readback verification inside inner scope, release immediately.
    {
        std::vector<aura::SaveFileEntry> verifyLive;
        std::string verifyErr;
        if (!host.ExportLiveSaveFiles(entry.titleId, entry.mediaType, verifyLive, verifyErr) ||
            aura::ComputeSaveFingerprint(verifyLive) != preview.expectedSha256) {
            outError = "Live save readback verification failed after commit";
            return false;
        }
    }

    journal.phase = "COMMITTED_LIVE";
    if (!WriteRestoreJournal(jPath, journal)) {
        outError = "Failed updating COMMITTED_LIVE restore journal";
        return false;
    }

    std::string secErr;
    if (!host.DeleteSdSecureValue(entry.titleId, secErr)) {
        outError = secErr.empty() ? "Failed deleting SD secure value after restore" : secErr;
        return false;
    }

    journal.phase = "FINALIZING";
    if (!WriteRestoreJournal(jPath, journal)) {
        outError = "Failed updating FINALIZING restore journal";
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
        outError = "Failed updating or verifying active_save_owner.json after restore";
        return false;
    }

    if (std::remove(jPath.c_str()) != 0 && aura_fs_probe_file(jPath.c_str()) != AURA_PROBE_ABSENT) {
        outError = "Restored save but failed clearing restore journal";
        return false;
    }
    std::remove((jPath + ".bak").c_str());
    std::remove((jPath + ".part").c_str());

    AuraLog(LogLevel::Info, "Restored save for " + tidHex + " (safety backup: " + outSafetyDir + ")");
    return true;
}

bool RestoreTitleSaveWithSafetyBackup(
    const TitleEntry& entry,
    const RestorePreview& preview,
    std::string& outSafetyDir,
    std::string& outError,
    uint64_t maxSaveTreeBytes) {

    if (!ValidateCommonRestoreEligibility(entry, preview, outError)) {
        return false;
    }

#ifdef __3DS__
    const std::string snap = MakeTimestampLabel("pre_restore_auto");
    const std::string uid = preview.targetProfileUid.empty() ? "owner001" : preview.targetProfileUid;
    const std::string safetyDir = (entry.platform == PlatformKind::NdsSd)
        ? (BuildDsBackupBaseDir("sdmc:", entry, uid) + "/" + snap)
        : BuildCheckpointSaveDir(entry.titleId, entry.name, false, snap);
    Ctr3dsSaveSwapHost host(maxSaveTreeBytes);
    return RestoreTitleSaveWithSafetyBackupHost(
        "sdmc:", host, entry, preview, safetyDir, outSafetyDir, outError, maxSaveTreeBytes);
#else
    (void)outSafetyDir;
    (void)maxSaveTreeBytes;
    outError = "Live Save restore requires 3DS hardware";
    return false;
#endif
}

}  // namespace aura3ds
