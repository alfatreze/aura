#include "aura3ds/title_scanner.hpp"
#include "aura3ds/icon_cache.hpp"
#include "aura/metadata.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>

#ifdef __3DS__
#include <3ds.h>
#include <sys/statvfs.h>
#endif

namespace aura3ds {
namespace {

aura::Rgb8 AccentFromSeed(uint64_t seed) {
    static constexpr aura::Rgb8 kPalette[8] = {
        aura::Rgb8(255, 142, 184),
        aura::Rgb8(108, 184, 255),
        aura::Rgb8(110, 227, 174),
        aura::Rgb8(255, 197, 107),
        aura::Rgb8(184, 146, 255),
        aura::Rgb8(255, 158, 138),
        aura::Rgb8(99, 220, 232),
        aura::Rgb8(155, 229, 100),
    };
    return kPalette[(seed ^ (seed >> 16)) & 7ULL];
}

bool EndsWithCaseInsensitive(const std::string& s, const char* ext) {
    size_t elen = std::strlen(ext);
    if (s.size() < elen) return false;
    size_t off = s.size() - elen;
    for (size_t i = 0; i < elen; ++i) {
        if (std::tolower(static_cast<unsigned char>(s[off + i])) != std::tolower(static_cast<unsigned char>(ext[i]))) {
            return false;
        }
    }
    return true;
}

std::string CleanFilenameDisplay(const std::string& fname) {
    std::string out = fname;
    size_t dot = out.find_last_of('.');
    if (dot != std::string::npos) out = out.substr(0, dot);
    for (char& c : out) {
        if (c == '_' || c == '-') c = ' ';
    }
    return out;
}

std::string Utf16LeToAscii(const uint16_t* src, size_t maxUnits) {
    std::string out;
    for (size_t i = 0; i < maxUnits; ++i) {
        uint16_t ch = src[i];
        if (ch == 0) break;
        out.push_back((ch >= 32 && ch < 127) ? static_cast<char>(ch) : ' ');
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

#ifdef __3DS__
bool TryReadTitleSmdh(uint64_t titleId, uint8_t mediaType, std::string& outName, std::string& outPub,
                      std::vector<uint8_t>& outIcon48, aura::Rgb8& outAccent) {
    u32 archiveData[4] = {
        static_cast<u32>(titleId & 0xFFFFFFFFULL),
        static_cast<u32>(titleId >> 32),
        mediaType,
        0,
    };
    static const u32 fileData[5] = {0, 0, 2, 0, 0};

    Handle file = 0;
    Result rc = FSUSER_OpenFileDirectly(
        &file,
        ARCHIVE_SAVEDATA_AND_CONTENT,
        FS_Path{PATH_BINARY, sizeof(archiveData), archiveData},
        FS_Path{PATH_BINARY, sizeof(fileData), fileData},
        FS_OPEN_READ,
        0);
    if (R_FAILED(rc)) return false;

    std::vector<u8> smdh(0x36C0, 0);
    u32 readBytes = 0;
    rc = FSFILE_Read(file, &readBytes, 0, smdh.data(), static_cast<u32>(smdh.size()));
    FSFILE_Close(file);

    if (R_FAILED(rc) || readBytes < 0x1000) return false;
    if (smdh[0] != 'S' || smdh[1] != 'M' || smdh[2] != 'D' || smdh[3] != 'H') return false;

    // English application title slot sits at offset 0x208 (slot 1 * 0x200 + 0x08).
    const uint16_t* shortTitle = reinterpret_cast<const uint16_t*>(smdh.data() + 0x208);
    const uint16_t* pubPtr = reinterpret_cast<const uint16_t*>(smdh.data() + 0x208 + 0x180);
    std::string name = Utf16LeToAscii(shortTitle, 0x40);
    std::string pub = Utf16LeToAscii(pubPtr, 0x40);
    if (name.empty()) {
        name = Utf16LeToAscii(reinterpret_cast<const uint16_t*>(smdh.data() + 0x08), 0x40);
    }
    if (!name.empty()) outName = name;
    if (!pub.empty()) outPub = pub;

    if (readBytes >= 0x24C0 + 4608) {
        outIcon48.assign(smdh.begin() + 0x24C0, smdh.begin() + 0x24C0 + 4608);
        outAccent = ExtractDominantAccentFromRgb565(
            reinterpret_cast<const uint16_t*>(outIcon48.data()), 48 * 48);
    }
    return !name.empty();
}

void ScanNdsDir(const char* dirPath, std::vector<TitleEntry>& out, uint64_t& outNdsBytes) {
    DIR* dir = opendir(dirPath);
    if (!dir) return;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (ent->d_name[0] == '.') continue;
        std::string fname = ent->d_name;
        if (!EndsWithCaseInsensitive(fname, ".nds")) continue;

        std::string fullPath = std::string(dirPath) + "/" + fname;
        struct stat st{};
        if (stat(fullPath.c_str(), &st) != 0) continue;

        TitleEntry e;
        e.platform = PlatformKind::NdsSd;
        e.mediaType = 1;
        e.ndsPath = fullPath.rfind("sdmc:", 0) == 0 ? fullPath.substr(5) : fullPath;
        e.sizeBytes = static_cast<uint64_t>(st.st_size);
        outNdsBytes += e.sizeBytes;
        e.name = CleanFilenameDisplay(fname);
        e.publisher = "DS · nds-bootstrap";
        e.productCode = "NTR-NDS";

        FILE* f = std::fopen(fullPath.c_str(), "rb");
        if (f) {
            char hdr[16] = {};
            if (std::fread(hdr, 1, 16, f) == 16) {
                char code[8] = {};
                aura::CopyGameCode4(code, sizeof(code), hdr + 12);
                if (code[0] != 0) e.productCode = std::string("NTR-") + code;
            }
            std::fclose(f);
        }

        uint64_t hash = 14695981039346656037ULL;
        for (char c : e.ndsPath) hash = (hash ^ static_cast<uint8_t>(c)) * 1099511628211ULL;
        e.coverAccent = AccentFromSeed(hash);
        out.push_back(std::move(e));
    }
    closedir(dir);
}
#endif

}  // namespace

std::vector<TitleEntry> ScanInstalledTitles(StorageSummary& outStorage) {
    outStorage = StorageSummary{};
    std::vector<TitleEntry> out;

#ifdef __3DS__
    struct statvfs vfs{};
    if (statvfs("sdmc:/", &vfs) == 0) {
        outStorage.totalBytes = static_cast<uint64_t>(vfs.f_blocks) * static_cast<uint64_t>(vfs.f_frsize);
        outStorage.freeBytes = static_cast<uint64_t>(vfs.f_bfree) * static_cast<uint64_t>(vfs.f_frsize);
    }

    u32 ticketCount = 0;
    if (R_SUCCEEDED(AM_GetTicketCount(&ticketCount))) {
        outStorage.ticketCount = ticketCount;
    }

    // 1. Scan SDMC 3DS & DSiWare/Virtual Console titles without a 300-title cap.
    u32 count = 0;
    if (R_SUCCEEDED(AM_GetTitleCount(MEDIATYPE_SD, &count)) && count > 0) {
        std::vector<u64> ids(count);
        u32 read = 0;
        if (R_SUCCEEDED(AM_GetTitleList(&read, MEDIATYPE_SD, count, ids.data()))) {
            std::vector<AM_TitleInfo> infos(read);
            AM_GetTitleInfo(MEDIATYPE_SD, read, ids.data(), infos.data());

            for (u32 i = 0; i < read; ++i) {
                u64 tid = ids[i];
                u32 high = static_cast<u32>(tid >> 32);
                // Show full 3DS apps (0x00040000) and DSiWare/VC (0x00048004); skip updates/DLC/system.
                if (high != 0x00040000u && high != 0x00048004u) continue;

                TitleEntry e;
                e.titleId = tid;
                e.mediaType = MEDIATYPE_SD;
                e.sizeBytes = infos[i].size;
                outStorage.ctr3dsBytes += e.sizeBytes;

                char pcode[16] = {};
                if (R_SUCCEEDED(AM_GetTitleProductCode(MEDIATYPE_SD, tid, pcode)) && pcode[0] != 0) {
                    e.productCode = pcode;
                } else {
                    e.productCode = aura::FormatTitleIdHex(tid).substr(8);
                }

                if (high == 0x00048004u) e.platform = PlatformKind::VirtualConsole;
                else e.platform = PlatformKind::Ctr3ds;

                e.name = e.productCode;
                e.publisher = (e.platform == PlatformKind::VirtualConsole) ? "Virtual Console" : "Nintendo 3DS";
                e.coverAccent = AccentFromSeed(tid);
                TryReadTitleSmdh(tid, MEDIATYPE_SD, e.name, e.publisher, e.smdhIcon48, e.coverAccent);
                out.push_back(std::move(e));
            }
        }
    }

    // 2. Scan Game Card / Slot-1 Flashcart if inserted.
    bool cardInserted = false;
    if (R_SUCCEEDED(FSUSER_CardSlotIsInserted(&cardInserted)) && cardInserted) {
        FS_CardType cardType = CARD_CTR;
        FSUSER_GetCardType(&cardType);
        if (cardType == CARD_CTR) {
            u32 cc = 0;
            u64 ctid = 0;
            if (R_SUCCEEDED(AM_GetTitleCount(MEDIATYPE_GAME_CARD, &cc)) && cc > 0 &&
                R_SUCCEEDED(AM_GetTitleList(&cc, MEDIATYPE_GAME_CARD, 1, &ctid))) {
                TitleEntry e;
                e.titleId = ctid;
                e.mediaType = MEDIATYPE_GAME_CARD;
                e.platform = PlatformKind::Slot1Cart;
                e.name = "Game Card";
                e.publisher = "Slot-1 3DS Cart";
                e.productCode = "CTR-CART";
                e.coverAccent = aura::Rgb8(184, 146, 255);
                TryReadTitleSmdh(ctid, MEDIATYPE_GAME_CARD, e.name, e.publisher, e.smdhIcon48, e.coverAccent);
                out.push_back(std::move(e));
            }
        } else {
            TitleEntry e;
            e.titleId = 0x0004800000000000ULL;
            e.mediaType = MEDIATYPE_GAME_CARD;
            e.platform = PlatformKind::Slot1Cart;
            e.name = "Lumen / DS Game Card";
            e.publisher = "Slot-1 DS Flashcart";
            e.productCode = "NTR-SLOT1";
            e.coverAccent = aura::Rgb8(184, 146, 255);
            out.push_back(std::move(e));
        }
    }

    // 3. Scan SD .nds ROMs for unified DS launching via nds-bootstrap.
    ScanNdsDir("sdmc:/roms/nds", out, outStorage.ndsBytes);
    ScanNdsDir("sdmc:/nds", out, outStorage.ndsBytes);
#endif

    outStorage.installedCount = static_cast<uint32_t>(out.size());
    ApplySavedFavorites(out);
    return out;
}

std::vector<CiaFileEntry> ScanCiaFolder(const std::string& dirPath) {
    std::vector<CiaFileEntry> files;
    DIR* dir = opendir(dirPath.c_str());
    if (!dir) return files;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (ent->d_name[0] == '.') continue;
        std::string fname = ent->d_name;
        if (!EndsWithCaseInsensitive(fname, ".cia")) continue;
        std::string full = dirPath + "/" + fname;
        struct stat st{};
        if (stat(full.c_str(), &st) != 0) continue;
        files.push_back(CiaFileEntry{full, fname, CleanFilenameDisplay(fname), static_cast<uint64_t>(st.st_size)});
    }
    closedir(dir);
    return files;
}

void LoadAuraSettings(aura::AuraSettings& outSettings) {
    FILE* f = std::fopen("sdmc:/_aura/settings.json", "rb");
    if (!f) f = std::fopen("sdmc:/_pico/settings.json", "rb");
    if (!f) return;

    char buf[2048] = {};
    size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    buf[n] = '\0';

    std::string text(buf);
    auto extractStr = [&](const char* key) -> std::string {
        size_t k = text.find(std::string("\"") + key + "\"");
        if (k == std::string::npos) return {};
        size_t col = text.find(':', k);
        size_t q1 = text.find('"', col);
        size_t q2 = (q1 != std::string::npos) ? text.find('"', q1 + 1) : std::string::npos;
        return (q1 != std::string::npos && q2 != std::string::npos) ? text.substr(q1 + 1, q2 - q1 - 1) : std::string{};
    };
    auto extractInt = [&](const char* key, int fallback) -> int {
        size_t k = text.find(std::string("\"") + key + "\"");
        if (k == std::string::npos) return fallback;
        size_t col = text.find(':', k);
        if (col == std::string::npos) return fallback;
        return std::atoi(text.c_str() + col + 1);
    };

    std::string tid = extractStr("theme");
    if (!tid.empty()) outSettings.themeId = tid;
    outSettings.darkModeOverride = static_cast<uint8_t>(extractInt("darkModeOverride", outSettings.darkModeOverride));
    outSettings.depth3dPercent = static_cast<uint8_t>(extractInt("depth3dPercent", outSettings.depth3dPercent));
    outSettings.glassPrismHero = extractInt("glassPrismHero", outSettings.glassPrismHero ? 1 : 0) != 0;
    outSettings.lumaAutoboot = extractInt("lumaAutoboot", outSettings.lumaAutoboot ? 1 : 0) != 0;
    outSettings.Clamp();
}

void SaveAuraSettings(const aura::AuraSettings& settings) {
#ifdef __3DS__
    mkdir("sdmc:/_aura", 0777);
#endif
    FILE* f = std::fopen("sdmc:/_aura/settings.json", "wb");
    if (!f) return;
    std::fprintf(f,
        "{\n"
        "  \"theme\": \"%s\",\n"
        "  \"darkModeOverride\": %u,\n"
        "  \"depth3dPercent\": %u,\n"
        "  \"glassPrismHero\": %d,\n"
        "  \"lumaAutoboot\": %d\n"
        "}\n",
        settings.themeId.c_str(),
        static_cast<unsigned>(settings.darkModeOverride),
        static_cast<unsigned>(settings.depth3dPercent),
        settings.glassPrismHero ? 1 : 0,
        settings.lumaAutoboot ? 1 : 0);
    std::fclose(f);
}

void ApplySavedFavorites(std::vector<TitleEntry>& titles) {
    FILE* f = std::fopen("sdmc:/_aura/favorites.txt", "rb");
    if (!f) return;
    char line[256];
    std::vector<std::string> keys;
    while (std::fgets(line, sizeof(line), f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (!s.empty()) keys.push_back(std::move(s));
    }
    std::fclose(f);

    for (auto& t : titles) {
        std::string key = !t.ndsPath.empty() ? t.ndsPath : aura::FormatTitleIdHex(t.titleId);
        if (std::find(keys.begin(), keys.end(), key) != keys.end()) {
            t.favorite = true;
        }
    }
}

void SaveFavorites(const std::vector<TitleEntry>& titles) {
#ifdef __3DS__
    mkdir("sdmc:/_aura", 0777);
#endif
    FILE* f = std::fopen("sdmc:/_aura/favorites.txt", "wb");
    if (!f) return;
    for (const auto& t : titles) {
        if (!t.favorite) continue;
        std::string key = !t.ndsPath.empty() ? t.ndsPath : aura::FormatTitleIdHex(t.titleId);
        std::fprintf(f, "%s\n", key.c_str());
    }
    std::fclose(f);
}

}  // namespace aura3ds
