#include "aura3ds/profile_store.hpp"
#include "aura/aura_atomic_fs.h"
#include "aura/metadata.hpp"
#include "aura/profile_state_format.hpp"
#include "aura/theme.hpp"

#include <algorithm>
#include <cstdio>
#include <sys/stat.h>

namespace aura3ds {
namespace {

std::string TitleKey(const TitleEntry& t) {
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

bool LoadPlaytimeDocInternal(const std::string& sdRoot, const std::string& cleanUid, aura::ProfilePlaytimeDoc& outDoc) {
    std::string jsonPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::PlaytimePath(cleanUid));
    const AuraAtomicRecoverStatus rec =
        aura_recover_atomic_file_validated(jsonPath.c_str(), aura_validate_json_object_file, nullptr);
    std::string text;
    if (rec != AURA_RECOVER_BLOCKED_CORRUPT &&
        ReadSmallTextFile(jsonPath, text) &&
        aura::ParseProfilePlaytimeJson(text, outDoc)) {
        return true;
    }

    std::string legacyProfTxt = JoinProfileSdPath(sdRoot, aura::ProfilePaths::ProfileDir(cleanUid) + "/playtime.txt");
    if (ReadSmallTextFile(legacyProfTxt, text)) {
        return aura::ParseLegacyPlaytimeTxt(text, cleanUid, outDoc);
    }
    if (cleanUid == "owner001") {
        std::string legacyGlobalTxt = JoinProfileSdPath(sdRoot, "/_aura/playtime.txt");
        if (ReadSmallTextFile(legacyGlobalTxt, text)) {
            return aura::ParseLegacyPlaytimeTxt(text, cleanUid, outDoc);
        }
    }
    return false;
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
    const AuraAtomicRecoverStatus rec =
        aura_recover_atomic_file_validated(path.c_str(), aura_validate_json_object_file, nullptr);
    if (rec == AURA_RECOVER_BLOCKED_CORRUPT) {
        setDefaultFallback();
        return aura::ManifestLoadStatus::CorruptOrUnsupported;
    }

    struct stat st{};
    if (stat(path.c_str(), &st) != 0) {
        setDefaultFallback();
        return aura::ManifestLoadStatus::Missing;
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
    std::string jsonPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::FavoritesPath(cleanUid));
    aura_recover_atomic_file(jsonPath.c_str());

    std::vector<std::string> keys;
    std::string text;
    if (ReadSmallTextFile(jsonPath, text) && aura::ParseProfileFavoritesJson(text, keys)) {
        for (auto& t : titles) {
            std::string tk = TitleKey(t);
            t.favorite = (std::find(keys.begin(), keys.end(), tk) != keys.end());
        }
        return true;
    }

    if (isOwner) {
        std::string legacyPath = JoinProfileSdPath(sdRoot, "/_aura/favorites.txt");
        FILE* f = std::fopen(legacyPath.c_str(), "rb");
        if (f) {
            char line[256];
            while (std::fgets(line, sizeof(line), f)) {
                std::string s(line);
                while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
                if (!s.empty()) keys.push_back(std::move(s));
            }
            std::fclose(f);
            for (auto& t : titles) {
                std::string tk = TitleKey(t);
                t.favorite = (std::find(keys.begin(), keys.end(), tk) != keys.end());
            }
            return true;
        }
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
    EnsureDirRecursive(JoinProfileSdPath(sdRoot, aura::ProfilePaths::ProfileDir(cleanUid)));

    std::vector<std::string> keys;
    std::string legacyTxt;
    for (const auto& t : titles) {
        if (!t.favorite) continue;
        std::string tk = TitleKey(t);
        keys.push_back(tk);
        if (isOwner) {
            legacyTxt += tk;
            legacyTxt.push_back('\n');
        }
    }

    std::string jsonStr = aura::SerializeProfileFavoritesJson(cleanUid, keys);
    std::string jsonPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::FavoritesPath(cleanUid));
    bool ok = aura_atomic_write_bytes(jsonPath.c_str(), jsonStr.data(), jsonStr.size());

    if (isOwner) {
        EnsureDirRecursive(JoinProfileSdPath(sdRoot, "/_aura"));
        std::string legacyPath = JoinProfileSdPath(sdRoot, "/_aura/favorites.txt");
        aura_atomic_write_bytes(legacyPath.c_str(), legacyTxt.data(), legacyTxt.size());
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
    if (!LoadPlaytimeDocInternal(sdRoot, cleanUid, doc)) {
        return false;
    }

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

bool SaveProfilePlaytime(
    const std::string& sdRoot,
    const std::string& uid8,
    const std::vector<TitleEntry>& titles) {

    if (sdRoot.empty()) return false;
    std::string cleanUid = aura::SanitizeProfileUid8(uid8);
    EnsureDirRecursive(JoinProfileSdPath(sdRoot, aura::ProfilePaths::ProfileDir(cleanUid)));

    aura::ProfilePlaytimeDoc doc;
    LoadPlaytimeDocInternal(sdRoot, cleanUid, doc);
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
    std::string jsonPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::PlaytimePath(cleanUid));
    return aura_atomic_write_bytes(jsonPath.c_str(), jsonStr.data(), jsonStr.size());
}

}  // namespace aura3ds
