#include "aura3ds/profile_store.hpp"
#include "aura3ds/play_duration.hpp"
#include "aura/aura_atomic_fs.h"
#include "aura/metadata.hpp"
#include "aura/profile_state_format.hpp"
#include "aura/theme.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <sys/stat.h>

namespace aura3ds {
namespace {

std::string TitleKey(const TitleEntry& t) {
    if (t.platform == PlatformKind::Slot1Cart && t.productCode.starts_with("NTR-SLOT1-")) return t.productCode;
    if (!t.homebrewPath.empty()) return t.homebrewPath;
    return !t.ndsPath.empty() ? t.ndsPath : aura::FormatTitleIdHex(t.titleId);
}

bool ReadSmallTextFile(const std::string& path, std::string& outText) {
    outText.clear();
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[1024];
    while (size_t n = std::fread(buf, 1, sizeof(buf), f)) {
        if (outText.size() + n > 256u * 1024u) {
            std::fclose(f);
            outText.clear();
            return false;
        }
        outText.append(buf, n);
    }
    bool ioErr = std::ferror(f) != 0;
    if (std::fclose(f) != 0 || ioErr) {
        outText.clear();
        return false;
    }
    return true;
}

enum class OverlayReadStatus : uint8_t {
    Ok = 0,
    Missing,
    CorruptOrError,
};

bool ValidateFavoritesJsonFile(const char* path, void*) {
    if (!path) return false;
    std::string text;
    if (!ReadSmallTextFile(path, text)) return false;
    std::vector<std::string> dummy;
    return aura::ParseProfileFavoritesJson(text, dummy);
}

OverlayReadStatus LoadFavoritesKeysInternal(
    const std::string& sdRoot,
    const std::string& cleanUid,
    bool isOwner,
    std::vector<std::string>& outKeys) {

    outKeys.clear();
    const std::string jsonPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::FavoritesPath(cleanUid));
    const AuraAtomicRecoverStatus rec =
        aura_recover_atomic_file_validated(jsonPath.c_str(), ValidateFavoritesJsonFile, nullptr);
    if (rec == AURA_RECOVER_BLOCKED_CORRUPT) {
        return OverlayReadStatus::CorruptOrError;
    }

    const AuraProbeStatus probe = aura_fs_probe_file(jsonPath.c_str());
    if (probe == AURA_PROBE_ERROR) {
        return OverlayReadStatus::CorruptOrError;
    }
    if (probe == AURA_PROBE_REGULAR) {
        std::string text;
        if (!ReadSmallTextFile(jsonPath, text) || !aura::ParseProfileFavoritesJson(text, outKeys)) {
            outKeys.clear();
            return OverlayReadStatus::CorruptOrError;
        }
        return OverlayReadStatus::Ok;
    }

    if (isOwner) {
        const std::string legacyPath = JoinProfileSdPath(sdRoot, "/_aura/favorites.txt");
        const AuraProbeStatus legProbe = aura_fs_probe_file(legacyPath.c_str());
        if (legProbe == AURA_PROBE_ERROR) {
            return OverlayReadStatus::CorruptOrError;
        }
        if (legProbe == AURA_PROBE_REGULAR) {
            FILE* f = std::fopen(legacyPath.c_str(), "rb");
            if (!f) {
                return OverlayReadStatus::CorruptOrError;
            }
            char line[256];
            while (std::fgets(line, sizeof(line), f)) {
                std::string s(line);
                while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
                if (!s.empty() && std::find(outKeys.begin(), outKeys.end(), s) == outKeys.end()) {
                    outKeys.push_back(std::move(s));
                }
            }
            const bool ioErr = std::ferror(f) != 0;
            if (std::fclose(f) != 0 || ioErr) {
                outKeys.clear();
                return OverlayReadStatus::CorruptOrError;
            }
            return OverlayReadStatus::Ok;
        }
    }

    return OverlayReadStatus::Missing;
}

OverlayReadStatus LoadPlaytimeDocInternal(
    const std::string& sdRoot,
    const std::string& cleanUid,
    aura::ProfilePlaytimeDoc& outDoc) {

    outDoc = aura::ProfilePlaytimeDoc{};
    outDoc.uid8 = cleanUid;
    std::string jsonPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::PlaytimePath(cleanUid));
    const AuraAtomicRecoverStatus rec =
        aura_recover_atomic_file_validated(jsonPath.c_str(), aura_validate_json_object_file, nullptr);
    if (rec == AURA_RECOVER_BLOCKED_CORRUPT) {
        return OverlayReadStatus::CorruptOrError;
    }

    const AuraProbeStatus jsonProbe = aura_fs_probe_file(jsonPath.c_str());
    if (jsonProbe == AURA_PROBE_ERROR) {
        return OverlayReadStatus::CorruptOrError;
    }
    std::string text;
    if (jsonProbe == AURA_PROBE_REGULAR) {
        if (!ReadSmallTextFile(jsonPath, text) || !aura::ParseProfilePlaytimeJson(text, outDoc)
            || outDoc.uid8 != cleanUid || outDoc.schemaVersion != aura::ProfilePlaytimeDoc::kSchemaVersion) {
            return OverlayReadStatus::CorruptOrError;
        }
        return OverlayReadStatus::Ok;
    }

    std::string legacyProfTxt = JoinProfileSdPath(sdRoot, aura::ProfilePaths::ProfileDir(cleanUid) + "/playtime.txt");
    const AuraProbeStatus profTxtProbe = aura_fs_probe_file(legacyProfTxt.c_str());
    if (profTxtProbe == AURA_PROBE_ERROR) {
        return OverlayReadStatus::CorruptOrError;
    }
    if (profTxtProbe == AURA_PROBE_REGULAR) {
        if (!ReadSmallTextFile(legacyProfTxt, text) || !aura::ParseLegacyPlaytimeTxt(text, cleanUid, outDoc)) {
            return OverlayReadStatus::CorruptOrError;
        }
        return OverlayReadStatus::Ok;
    }

    if (cleanUid == "owner001") {
        std::string legacyGlobalTxt = JoinProfileSdPath(sdRoot, "/_aura/playtime.txt");
        const AuraProbeStatus globProbe = aura_fs_probe_file(legacyGlobalTxt.c_str());
        if (globProbe == AURA_PROBE_ERROR) {
            return OverlayReadStatus::CorruptOrError;
        }
        if (globProbe == AURA_PROBE_REGULAR) {
            if (!ReadSmallTextFile(legacyGlobalTxt, text) || !aura::ParseLegacyPlaytimeTxt(text, cleanUid, outDoc)) {
                return OverlayReadStatus::CorruptOrError;
            }
            return OverlayReadStatus::Ok;
        }
    }
    return OverlayReadStatus::Missing;
}

}  // namespace

std::string JoinProfileSdPath(const std::string& sdRoot, const std::string& relPath) {
    if (sdRoot.empty()) return relPath;
    std::string base = sdRoot;
    while (base.size() > 1 && base.back() == '/') base.pop_back();
    if (relPath.empty()) return base;
    if (relPath.front() == '/') return base + relPath;
    return base + "/" + relPath;
}

void EnsureDirRecursive(const std::string& dirPath) {
    if (dirPath.empty()) return;
    std::string cur;
    size_t start = 0;
    if (dirPath.rfind("sdmc:/", 0) == 0) {
        cur = "sdmc:";
        start = 5;
    } else if (dirPath.rfind("sdmc:", 0) == 0) {
        cur = "sdmc:";
        start = 5;
    } else if (dirPath[0] == '/') {
        cur = "/";
        start = 1;
    }
    while (start < dirPath.size()) {
        size_t slash = dirPath.find('/', start);
        std::string part = (slash == std::string::npos)
            ? dirPath.substr(start)
            : dirPath.substr(start, slash - start);
        if (!part.empty()) {
            if (!cur.empty() && cur.back() != '/') cur.push_back('/');
            cur += part;
            mkdir(cur.c_str(), 0777);
        }
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
}

aura::ManifestLoadStatus LoadProfilesManifest(const std::string& sdRoot, aura::ProfilesManifest& outManifest) {
    auto setDefaultFallback = [&]() {
        outManifest = aura::ProfilesManifest{};
        outManifest.schemaVersion = aura::ProfilesManifest::kSchemaVersion;
        outManifest.activeUid = "owner001";
        outManifest.showBootPicker = true;
        outManifest.profiles.push_back(aura::DefaultOwnerProfile());
    };

    if (sdRoot.empty()) {
        setDefaultFallback();
        return aura::ManifestLoadStatus::Missing;
    }

    const std::string path = JoinProfileSdPath(sdRoot, aura::ProfilePaths::ManifestPath());
    if (aura_fs_probe_file((path+".lens-bak").c_str()) != AURA_PROBE_ABSENT ||
        aura_fs_probe_file((path+".lens-part").c_str()) != AURA_PROBE_ABSENT) {
        setDefaultFallback();
        return aura::ManifestLoadStatus::CorruptOrUnsupported;
    }
    const AuraAtomicRecoverStatus rec =
        aura_recover_atomic_file_validated(path.c_str(), aura_validate_json_object_file, nullptr);
    if (rec == AURA_RECOVER_BLOCKED_CORRUPT) {
        setDefaultFallback();
        return aura::ManifestLoadStatus::CorruptOrUnsupported;
    }

    struct stat st{};
    errno = 0;
    if (stat(path.c_str(), &st) != 0) {
        const int err = errno;
        setDefaultFallback();
        return (err == ENOENT) ? aura::ManifestLoadStatus::Missing : aura::ManifestLoadStatus::CorruptOrUnsupported;
    }
    if (S_ISDIR(st.st_mode)) {
        setDefaultFallback();
        return aura::ManifestLoadStatus::CorruptOrUnsupported;
    }

    std::string text;
    aura::ProfilesManifest parsed;
    if (!ReadSmallTextFile(path, text) || text.empty() || !aura::ParseProfilesManifestJson(text, parsed)) {
        setDefaultFallback();
        return aura::ManifestLoadStatus::CorruptOrUnsupported;
    }

    outManifest = std::move(parsed);
    return aura::ManifestLoadStatus::Loaded;
}

bool SaveProfilesManifest(const std::string& sdRoot, const aura::ProfilesManifest& manifest) {
    if (sdRoot.empty()) return false;
    EnsureDirRecursive(JoinProfileSdPath(sdRoot, "/_aura/profiles"));
    for (const auto& p : manifest.profiles) {
        EnsureDirRecursive(JoinProfileSdPath(sdRoot, aura::ProfilePaths::NdsSavesDir(p.uid8)));
    }
    std::string path = JoinProfileSdPath(sdRoot, aura::ProfilePaths::ManifestPath());
    std::string json = aura::SerializeProfilesManifestJson(manifest);
    return aura_atomic_write_bytes(path.c_str(), json.data(), json.size());
}

bool LoadProfileFavorites(
    const std::string& sdRoot,
    const std::string& uid8,
    bool isOwner,
    std::vector<TitleEntry>& titles) {

    if (sdRoot.empty()) return false;
    std::string cleanUid = aura::SanitizeProfileUid8(uid8);
    std::vector<std::string> keys;
    const OverlayReadStatus st = LoadFavoritesKeysInternal(sdRoot, cleanUid, isOwner, keys);
    if (st != OverlayReadStatus::CorruptOrError) {
        for (auto& t : titles) {
            std::string tk = TitleKey(t);
            t.favorite = (std::find(keys.begin(), keys.end(), tk) != keys.end());
        }
        return true;
    }
    return false;
}

bool SaveProfileFavorites(
    const std::string& sdRoot,
    const std::string& uid8,
    bool isOwner,
    const std::vector<TitleEntry>& titles) {

    if (sdRoot.empty()) return false;
    std::string cleanUid = aura::SanitizeProfileUid8(uid8);

    std::vector<std::string> existingKeys;
    const OverlayReadStatus existingSt = LoadFavoritesKeysInternal(sdRoot, cleanUid, isOwner, existingKeys);
    if (existingSt == OverlayReadStatus::CorruptOrError) {
        return false;
    }

    EnsureDirRecursive(JoinProfileSdPath(sdRoot, aura::ProfilePaths::ProfileDir(cleanUid)));

    std::vector<std::string> knownTitleKeys;
    knownTitleKeys.reserve(titles.size());
    for (const auto& t : titles) {
        std::string tk = TitleKey(t);
        if (!tk.empty()) knownTitleKeys.push_back(std::move(tk));
    }

    // Preserve unrecognized keys (e.g. DS game-code keys written by Aura Lite or unmounted titles, `P2-02`).
    std::vector<std::string> mergedKeys;
    for (const auto& k : existingKeys) {
        if (!k.empty() &&
            std::find(knownTitleKeys.begin(), knownTitleKeys.end(), k) == knownTitleKeys.end() &&
            std::find(mergedKeys.begin(), mergedKeys.end(), k) == mergedKeys.end()) {
            mergedKeys.push_back(k);
        }
    }
    for (const auto& t : titles) {
        if (!t.favorite) continue;
        std::string tk = TitleKey(t);
        if (!tk.empty() && std::find(mergedKeys.begin(), mergedKeys.end(), tk) == mergedKeys.end()) {
            mergedKeys.push_back(std::move(tk));
        }
    }

    std::string legacyTxt;
    if (isOwner) {
        for (const auto& k : mergedKeys) {
            legacyTxt += k;
            legacyTxt.push_back('\n');
        }
    }

    std::string jsonStr = aura::SerializeProfileFavoritesJson(cleanUid, mergedKeys);
    std::string jsonPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::FavoritesPath(cleanUid));
    bool ok = aura_atomic_write_bytes(jsonPath.c_str(), jsonStr.data(), jsonStr.size());

    if (ok && isOwner) {
        EnsureDirRecursive(JoinProfileSdPath(sdRoot, "/_aura"));
        std::string legacyPath = JoinProfileSdPath(sdRoot, "/_aura/favorites.txt");
        if (!aura_atomic_write_bytes(legacyPath.c_str(), legacyTxt.data(), legacyTxt.size())) {
            ok = false;
        }
    }
    return ok;
}

bool LoadProfilePlaytime(
    const std::string& sdRoot,
    const std::string& uid8,
    std::vector<TitleEntry>& titles) {

    if (sdRoot.empty()) return false;
    std::string cleanUid = aura::SanitizeProfileUid8(uid8);
    aura::ProfilePlaytimeDoc doc;
    if (LoadPlaytimeDocInternal(sdRoot, cleanUid, doc) == OverlayReadStatus::CorruptOrError) {
        return false;
    }

#ifdef __3DS__
    if (sdRoot == "sdmc:" && cleanUid == uid8 && doc.uid8 == uid8) {
        duration::reconcile(sdRoot,doc);
    }
#endif
    for (auto& t : titles) {
        std::string tk = TitleKey(t);
        t.playCount = 0;
        t.playMinutes = 0;
        for (const auto& e : doc.entries) {
            if (e.id == tk) {
                t.playCount = e.playCount;
                t.playMinutes = e.playMinutes;
                break;
            }
        }
    }
    return true;
}

// A confirmed correction changes only the minutes for the selected title. Refuse a
// stale UI after a device swap or a concurrent change, including a prior retry.
bool AddMissingMinutes(const std::string& root, const std::string& uid, TitleEntry& title, uint32_t minutes) {
    if (root.empty() || !minutes || minutes > duration::maxMinutes || !title.playCount ||
        title.playMinutes > INT32_MAX - minutes || uid.empty() || uid != aura::SanitizeProfileUid8(uid)) return false;
    aura::ProfilePlaytimeDoc doc;
    if (LoadPlaytimeDocInternal(root,uid,doc) != OverlayReadStatus::Ok || doc.uid8 != uid) return false;
    const auto key = TitleKey(title);
    aura::ProfilePlaytimeEntry* record = nullptr;
    for (auto& entry : doc.entries) {
        if (entry.id != key) continue;
        if (record || entry.playCount != title.playCount || entry.playMinutes != title.playMinutes) return false;
        record = &entry;
    }
    if (!record) return false;
    record->playMinutes += minutes;
    const auto raw = aura::SerializeProfilePlaytimeJson(doc);
    const auto path = JoinProfileSdPath(root, aura::ProfilePaths::PlaytimePath(uid));
    if (raw.size() > 256u*1024u || !aura_atomic_write_bytes(path.c_str(), raw.data(), raw.size())) return false;
    title.playMinutes = record->playMinutes;
    return true;
}

bool SaveProfilePlaytime(
    const std::string& sdRoot,
    const std::string& uid8,
    const std::vector<TitleEntry>& titles) {

    if (sdRoot.empty()) return false;
    std::string cleanUid = aura::SanitizeProfileUid8(uid8);

    aura::ProfilePlaytimeDoc doc;
    if (LoadPlaytimeDocInternal(sdRoot, cleanUid, doc) == OverlayReadStatus::CorruptOrError) {
        return false;
    }
    EnsureDirRecursive(JoinProfileSdPath(sdRoot, aura::ProfilePaths::ProfileDir(cleanUid)));
    doc.schemaVersion = aura::ProfilePlaytimeDoc::kSchemaVersion;
    doc.uid8 = cleanUid;

    for (const auto& t : titles) {
        std::string tk = TitleKey(t);
        if (tk.empty()) continue;
        bool found = false;
        for (auto& e : doc.entries) {
            if (e.id == tk) {
                e.playCount = t.playCount;
                e.playMinutes = t.playMinutes;
                found = true;
                break;
            }
        }
        if (!found && (t.playCount > 0 || t.playMinutes > 0)) {
            doc.entries.push_back(aura::ProfilePlaytimeEntry{std::move(tk), t.playCount, t.playMinutes});
        }
    }

    std::string jsonStr = aura::SerializeProfilePlaytimeJson(doc);
    if (jsonStr.size() > 256u*1024u) return false;
    std::string jsonPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::PlaytimePath(cleanUid));
    return aura_atomic_write_bytes(jsonPath.c_str(), jsonStr.data(), jsonStr.size());
}

}  // namespace aura3ds
