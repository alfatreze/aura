#include "aura3ds/profile_store.hpp"
#include "aura/aura_atomic_fs.h"
#include "aura/metadata.hpp"
#include "aura/theme.hpp"

#include <algorithm>
#include <cstdio>
#include <sstream>
#include <sys/stat.h>

namespace aura3ds {
namespace {

std::string TitleKey(const TitleEntry& t) {
    return !t.ndsPath.empty() ? t.ndsPath : aura::FormatTitleIdHex(t.titleId);
}

std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        if (static_cast<unsigned char>(c) >= 32) out.push_back(c);
    }
    return out;
}

bool ReadSmallTextFile(const std::string& path, std::string& outText) {
    outText.clear();
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[1024];
    while (size_t n = std::fread(buf, 1, sizeof(buf), f)) {
        outText.append(buf, n);
        if (outText.size() > 256u * 1024u) break;
    }
    std::fclose(f);
    return true;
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
    if (ReadSmallTextFile(jsonPath, text)) {
        size_t pos = aura::detail::SkipWs(text, 0);
        if (pos < text.size() && text[pos] == '{') {
            ++pos;
            while (pos < text.size()) {
                pos = aura::detail::SkipWs(text, pos);
                if (pos >= text.size() || text[pos] == '}') break;
                if (text[pos] == ',') { ++pos; continue; }
                std::string k;
                if (!aura::detail::ParseJsonString(text, pos, k)) break;
                pos = aura::detail::SkipWs(text, pos);
                if (pos >= text.size() || text[pos] != ':') break;
                ++pos;
                pos = aura::detail::SkipWs(text, pos);
                if (k == "keys" && pos < text.size() && text[pos] == '[') {
                    ++pos;
                    while (pos < text.size()) {
                        pos = aura::detail::SkipWs(text, pos);
                        if (pos >= text.size() || text[pos] == ']') { ++pos; break; }
                        if (text[pos] == ',') { ++pos; continue; }
                        std::string item;
                        if (!aura::detail::ParseJsonString(text, pos, item)) break;
                        if (!item.empty()) keys.push_back(std::move(item));
                    }
                } else {
                    if (!aura::detail::SkipJsonValue(text, pos)) break;
                }
            }
            for (auto& t : titles) {
                std::string tk = TitleKey(t);
                t.favorite = (std::find(keys.begin(), keys.end(), tk) != keys.end());
            }
            return true;
        }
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

    std::ostringstream oss;
    oss << "{\n"
        << "  \"schemaVersion\": 1,\n"
        << "  \"uid8\": \"" << cleanUid << "\",\n"
        << "  \"keys\": [";
    bool first = true;
    std::string legacyTxt;
    for (const auto& t : titles) {
        if (!t.favorite) continue;
        std::string tk = TitleKey(t);
        if (!first) oss << ", ";
        first = false;
        oss << "\"" << JsonEscape(tk) << "\"";
        if (isOwner) {
            legacyTxt += tk;
            legacyTxt.push_back('\n');
        }
    }
    oss << "]\n}\n";

    std::string jsonStr = oss.str();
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
    std::string jsonPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::PlaytimePath(cleanUid));
    aura_recover_atomic_file(jsonPath.c_str());

    std::string text;
    if (!ReadSmallTextFile(jsonPath, text)) return false;

    struct PlayRecord {
        std::string id;
        uint32_t count = 0;
        uint32_t minutes = 0;
    };
    std::vector<PlayRecord> recs;

    size_t pos = aura::detail::SkipWs(text, 0);
    if (pos >= text.size() || text[pos] != '{') return false;
    ++pos;
    bool sawEntries = false;
    while (pos < text.size()) {
        pos = aura::detail::SkipWs(text, pos);
        if (pos >= text.size() || text[pos] == '}') break;
        if (text[pos] == ',') { ++pos; continue; }
        std::string k;
        if (!aura::detail::ParseJsonString(text, pos, k)) break;
        pos = aura::detail::SkipWs(text, pos);
        if (pos >= text.size() || text[pos] != ':') break;
        ++pos;
        pos = aura::detail::SkipWs(text, pos);

        if (k == "entries" && pos < text.size() && text[pos] == '[') {
            sawEntries = true;
            ++pos;
            while (pos < text.size()) {
                pos = aura::detail::SkipWs(text, pos);
                if (pos >= text.size() || text[pos] == ']') { ++pos; break; }
                if (text[pos] == ',') { ++pos; continue; }
                if (text[pos] != '{') {
                    if (!aura::detail::SkipJsonValue(text, pos)) break;
                    continue;
                }
                ++pos;
                PlayRecord rec;
                while (pos < text.size()) {
                    pos = aura::detail::SkipWs(text, pos);
                    if (pos >= text.size() || text[pos] == '}') { ++pos; break; }
                    if (text[pos] == ',') { ++pos; continue; }
                    std::string ek;
                    if (!aura::detail::ParseJsonString(text, pos, ek)) break;
                    pos = aura::detail::SkipWs(text, pos);
                    if (pos >= text.size() || text[pos] != ':') break;
                    ++pos;
                    pos = aura::detail::SkipWs(text, pos);
                    if (ek == "id") {
                        aura::detail::ParseJsonString(text, pos, rec.id);
                    } else if (ek == "playCount") {
                        int v = 0;
                        if (aura::detail::ParseJsonInt(text, pos, v)) rec.count = static_cast<uint32_t>(std::max(0, v));
                    } else if (ek == "playMinutes") {
                        int v = 0;
                        if (aura::detail::ParseJsonInt(text, pos, v)) rec.minutes = static_cast<uint32_t>(std::max(0, v));
                    } else {
                        aura::detail::SkipJsonValue(text, pos);
                    }
                }
                if (!rec.id.empty()) recs.push_back(std::move(rec));
            }
        } else {
            if (!aura::detail::SkipJsonValue(text, pos)) break;
        }
    }

    if (!sawEntries) return false;
    for (auto& t : titles) {
        std::string tk = TitleKey(t);
        t.playCount = 0;
        t.playMinutes = 0;
        for (const auto& r : recs) {
            if (r.id == tk) {
                t.playCount = r.count;
                t.playMinutes = r.minutes;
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

    std::ostringstream oss;
    oss << "{\n"
        << "  \"schemaVersion\": 1,\n"
        << "  \"uid8\": \"" << cleanUid << "\",\n"
        << "  \"entries\": [\n";
    bool first = true;
    for (const auto& t : titles) {
        if (t.playCount == 0 && t.playMinutes == 0) continue;
        if (!first) oss << ",\n";
        first = false;
        oss << "    { \"id\": \"" << JsonEscape(TitleKey(t))
            << "\", \"playCount\": " << t.playCount
            << ", \"playMinutes\": " << t.playMinutes << " }";
    }
    oss << "\n  ]\n}\n";

    std::string jsonStr = oss.str();
    std::string jsonPath = JoinProfileSdPath(sdRoot, aura::ProfilePaths::PlaytimePath(cleanUid));
    return aura_atomic_write_bytes(jsonPath.c_str(), jsonStr.data(), jsonStr.size());
}

}  // namespace aura3ds
