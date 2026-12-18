#include "aura3ds/title_scanner.hpp"
#include "aura3ds/icon_cache.hpp"
#include "aura3ds/logger.hpp"
#include "aura/aura_atomic_fs.h"
#include "aura/metadata.hpp"
#include "aura/profiles.hpp"
#include <map>
#include "aura/nds_banner.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <memory>
#include <sys/stat.h>

#ifdef __3DS__
#include <3ds.h>
#include <sys/statvfs.h>
#endif

namespace aura3ds {
namespace {

#ifdef __3DS__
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
#endif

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

#ifdef __3DS__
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
bool TryReadTitleSmdh(uint64_t titleId, uint8_t mediaType, std::string& outName, std::string& outPub,
                      std::vector<uint8_t>& outIcon48, aura::Rgb8& outAccent) {
    u32 archiveData[4] = {
        static_cast<u32>(titleId & 0xFFFFFFFFULL),
        static_cast<u32>(titleId >> 32),
        mediaType,
        0,
    };
    static const u32 fileData[5] = {
        0x00000000u,
        0x00000000u,
        0x00000002u,
        0x6E6F6369u,  // "icon" in ExeFS
        0x00000000u,
    };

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
        for (u32 slot = 0; slot < 12; ++slot) {
            const u32 slotOff = 0x08u + slot * 0x200u;
            if (slotOff + 0x200u > readBytes) break;
            std::string cand = Utf16LeToAscii(reinterpret_cast<const uint16_t*>(smdh.data() + slotOff), 0x40);
            if (!cand.empty()) {
                name = std::move(cand);
                if (pub.empty()) {
                    pub = Utf16LeToAscii(reinterpret_cast<const uint16_t*>(smdh.data() + slotOff + 0x180u), 0x40);
                }
                break;
            }
        }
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

bool ScanNdsDir(
    const char* dirPath,
    std::vector<TitleEntry>& out,
    uint64_t& outNdsBytes,
    size_t& usedInlineAssetBytes,
    size_t maxInlineAssetBytes) {
    errno = 0;
    DIR* dir = opendir(dirPath);
    if (!dir) {
        return errno == ENOENT;
    }
    struct dirent* ent = nullptr;
    for (;;) {
        errno = 0;
        ent = readdir(dir);
        if (!ent) {
            if (errno != 0) {
                closedir(dir);
                return false;
            }
            break;
        }
        if (ent->d_name[0] == '.') continue;
        std::string fname = ent->d_name;
        if (!EndsWithCaseInsensitive(fname, ".nds")) continue;

        std::string fullPath = std::string(dirPath) + "/" + fname;
        struct stat st{};
        if (stat(fullPath.c_str(), &st) != 0) {
            closedir(dir);
            return false;
        }

        if (!S_ISREG(st.st_mode)) continue;
        TitleEntry e;
        e.platform = PlatformKind::NdsSd;
        e.mediaType = 1;
        e.ndsPath = fullPath.rfind("sdmc:", 0) == 0 ? fullPath.substr(5) : fullPath;
        e.sizeBytes = static_cast<uint64_t>(st.st_size);
        outNdsBytes += e.sizeBytes;
        e.name = CleanFilenameDisplay(fname);
        e.publisher = "DS · nds-bootstrap";
        e.productCode = "NTR-NDS";

        uint64_t hash = 14695981039346656037ULL;
        for (char c : e.ndsPath) hash = (hash ^ static_cast<uint8_t>(c)) * 1099511628211ULL;
        e.coverAccent = AccentFromSeed(hash);

        FILE* f = std::fopen(fullPath.c_str(), "rb");
        if (f) {
            u8 hdr[0x6C]{};
            if (std::fread(hdr, 1, sizeof(hdr), f) == sizeof(hdr)) {
                char code[8] = {};
                aura::CopyGameCode4(code, sizeof(code), reinterpret_cast<const char*>(hdr + 12));
                if (code[0] != 0) e.productCode = std::string("NTR-") + code;

                u32 bannerOff = static_cast<u32>(hdr[0x68]) |
                                (static_cast<u32>(hdr[0x69]) << 8) |
                                (static_cast<u32>(hdr[0x6A]) << 16) |
                                (static_cast<u32>(hdr[0x6B]) << 24);
                if (bannerOff >= 0x160 && static_cast<uint64_t>(bannerOff) + 0x0240ULL <= e.sizeBytes) {
                    if (std::fseek(f, static_cast<long>(bannerOff), SEEK_SET) == 0) {
                        std::vector<u8> raw(0x23C0, 0);
                        size_t got = std::fread(raw.data(), 1, raw.size(), f);
                        if (got >= 0x0240) {
                            raw.resize(got);
                            auto decoded = std::make_unique<aura::NdsBannerAnim>();
                            if (aura::DecodeNdsBanner32(raw.data(), raw.size(), *decoded)) {
                                e.coverAccent = ExtractDominantAccentFromRgb565(decoded->frames[0].data(), 32 * 32);
                                if (usedInlineAssetBytes + raw.size() <= maxInlineAssetBytes) {
                                    usedInlineAssetBytes += raw.size();
                                    e.ndsBannerRaw = std::move(raw);
                                }
                            }
                        }
                    }
                }
            }
            std::fclose(f);
        }

        if (out.size() >= 4096) {
            closedir(dir);
            return false;
        }
        out.push_back(std::move(e));
    }
    closedir(dir);
    return true;
}

void TryLoad3dsxSmdh(const std::string& fullPath, std::string& outName, std::string& outPub,
                     std::vector<uint8_t>& outIcon48, aura::Rgb8& outAccent) {
    FILE* f = std::fopen(fullPath.c_str(), "rb");
    if (!f) return;
    u8 hdr[44]{};
    if (std::fread(hdr, 1, sizeof(hdr), f) == sizeof(hdr) &&
        hdr[0] == '3' && hdr[1] == 'D' && hdr[2] == 'S' && hdr[3] == 'X') {
        u16 hdrSize = static_cast<u16>(hdr[4] | (hdr[5] << 8));
        if (hdrSize >= 44) {
            u32 smdhOff = static_cast<u32>(hdr[32]) | (static_cast<u32>(hdr[33]) << 8) |
                          (static_cast<u32>(hdr[34]) << 16) | (static_cast<u32>(hdr[35]) << 24);
            u32 smdhSz = static_cast<u32>(hdr[36]) | (static_cast<u32>(hdr[37]) << 8) |
                         (static_cast<u32>(hdr[38]) << 16) | (static_cast<u32>(hdr[39]) << 24);
            if (smdhOff >= hdrSize && smdhSz >= 0x24C0 && std::fseek(f, static_cast<long>(smdhOff), SEEK_SET) == 0) {
                std::vector<u8> smdh(std::min<u32>(smdhSz, 0x36C0), 0);
                size_t got = std::fread(smdh.data(), 1, smdh.size(), f);
                if (got >= 0x1000 && smdh[0] == 'S' && smdh[1] == 'M' && smdh[2] == 'D' && smdh[3] == 'H') {
                    std::string n = Utf16LeToAscii(reinterpret_cast<const uint16_t*>(smdh.data() + 0x208), 0x40);
                    std::string p = Utf16LeToAscii(reinterpret_cast<const uint16_t*>(smdh.data() + 0x208 + 0x180), 0x40);
                    if (!n.empty()) outName = n;
                    if (!p.empty()) outPub = p + " · 3DSX";
                    if (got >= 0x24C0 + 4608) {
                        outIcon48.assign(smdh.begin() + 0x24C0, smdh.begin() + 0x24C0 + 4608);
                        outAccent = ExtractDominantAccentFromRgb565(
                            reinterpret_cast<const uint16_t*>(outIcon48.data()), 48 * 48);
                    }
                }
            }
        }
    }
    std::fclose(f);
}

bool Scan3dsxDir(
    const char* dirPath,
    std::vector<TitleEntry>& out,
    size_t& usedInlineAssetBytes,
    size_t maxInlineAssetBytes,
    int depth = 0) {
    errno = 0;
    DIR* dir = opendir(dirPath);
    if (!dir) {
        return errno == ENOENT;
    }
    struct dirent* ent = nullptr;
    for (;;) {
        errno = 0;
        ent = readdir(dir);
        if (!ent) {
            if (errno != 0) {
                closedir(dir);
                return false;
            }
            break;
        }
        if (ent->d_name[0] == '.') continue;
        std::string fname = ent->d_name;
        std::string fullPath = std::string(dirPath) + "/" + fname;
        struct stat st{};
        if (stat(fullPath.c_str(), &st) != 0) {
            closedir(dir);
            return false;
        }
        if (S_ISDIR(st.st_mode)) {
            if (depth == 0) {
                if (!Scan3dsxDir(fullPath.c_str(), out, usedInlineAssetBytes, maxInlineAssetBytes, depth + 1)) {
                    closedir(dir);
                    return false;
                }
            }
            continue;
        }
        if (!S_ISREG(st.st_mode) || !EndsWithCaseInsensitive(fname, ".3dsx")) continue;

        TitleEntry e;
        e.platform = PlatformKind::Homebrew;
        e.mediaType = 1;
        e.homebrewPath = fullPath.rfind("sdmc:", 0) == 0 ? fullPath.substr(5) : fullPath;
        e.sizeBytes = static_cast<uint64_t>(st.st_size);
        e.name = CleanFilenameDisplay(fname);
        e.publisher = "Homebrew · .3dsx (hb:ldr)";
        e.productCode = "CTR-3DSX";
        uint64_t hash = 14695981039346656037ULL;
        for (char c : e.homebrewPath) hash = (hash ^ static_cast<uint8_t>(c)) * 1099511628211ULL;
        e.coverAccent = AccentFromSeed(hash);
        TryLoad3dsxSmdh(fullPath, e.name, e.publisher, e.smdhIcon48, e.coverAccent);
        if (!e.smdhIcon48.empty()) {
            if (usedInlineAssetBytes + e.smdhIcon48.size() <= maxInlineAssetBytes) {
                usedInlineAssetBytes += e.smdhIcon48.size();
            } else {
                e.smdhIcon48.clear();
                e.smdhIcon48.shrink_to_fit();
            }
        }
        if (out.size() >= 4096) {
            closedir(dir);
            return false;
        }
        out.push_back(std::move(e));
    }
    closedir(dir);
    return true;
}
#endif

}  // namespace

void RefreshStorageTotals(StorageSummary& outStorage) {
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

#else
    (void)outStorage;
#endif
}

TitleScanResult ScanInstalledTitlesChecked(
    size_t maxInlineAssetBytes,
    const std::function<void(const char*)>& onProgress) {
    TitleScanResult result;
    StorageSummary& outStorage = result.storage;
    std::vector<TitleEntry>& out = result.titles;
    size_t usedInlineAssetBytes = 0;

#ifdef __3DS__
    auto emitProgress = [&](const char* msg) {
        if (onProgress && msg && msg[0] != '\0') {
            onProgress(msg);
        }
    };

    RefreshStorageTotals(outStorage);
    emitProgress("Scanning 3DS titles...");

    // 1. Scan SDMC 3DS & DSiWare/Virtual Console titles without a 300-title cap.
    u32 count = 0;
    if (R_FAILED(AM_GetTitleCount(MEDIATYPE_SD, &count))) {
        result.ok = false;
        result.amSdOk = false;
        result.error = "AM_GetTitleCount(MEDIATYPE_SD) failed";
    } else if (count > 16384) {
        result.ok = false;
        result.amSdOk = false;
        result.error = "Too many installed title records";
        return result;
    } else if (count > 0) {
        std::vector<u64> ids(count);
        u32 read = 0;
        if (R_FAILED(AM_GetTitleList(&read, MEDIATYPE_SD, count, ids.data())) || read != count) {
            result.ok = false;
            result.amSdOk = false;
            result.error = "AM_GetTitleList(MEDIATYPE_SD) failed";
        } else {
            std::vector<AM_TitleInfo> infos(read);
            if (R_FAILED(AM_GetTitleInfo(MEDIATYPE_SD, read, ids.data(), infos.data()))) {
                result.ok = result.amSdOk = false;
                result.error = "AM_GetTitleInfo(MEDIATYPE_SD) failed";
            }

            u32 scannedEligible = 0;
            for (u32 i = 0; i < read; ++i) {
                u64 tid = ids[i];
                u32 high = static_cast<u32>(tid >> 32);
                // Show full 3DS apps (0x00040000) and DSiWare/VC (0x00048004); skip updates/DLC/system.
                if (high != 0x00040000u && high != 0x00048004u) continue;

                if (out.size() >= 4096) {
                    result.ok = false;
                    result.error = "Library exceeds 4096 entries";
                    return result;
                }
                ++scannedEligible;
                if ((scannedEligible % 8u) == 0u) {
                    char progBuf[64]{};
                    std::snprintf(
                        progBuf,
                        sizeof(progBuf),
                        "Scanning 3DS titles (%u/%u)...",
                        static_cast<unsigned>(i + 1u),
                        static_cast<unsigned>(read));
                    emitProgress(progBuf);
                }

                TitleEntry e;
                e.titleId = tid;
                e.mediaType = MEDIATYPE_SD;
                e.sizeBytes = infos[i].size;
                outStorage.ctr3dsBytes += e.sizeBytes;

                char pcode[17] = {};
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
                if (!e.smdhIcon48.empty()) {
                    if (usedInlineAssetBytes + e.smdhIcon48.size() <= maxInlineAssetBytes) {
                        usedInlineAssetBytes += e.smdhIcon48.size();
                    } else {
                        e.smdhIcon48.clear();
                        e.smdhIcon48.shrink_to_fit();
                    }
                }
                out.push_back(std::move(e));
            }
        }
    }

    // 2. Scan Game Card / Slot-1 Flashcart if inserted.
    emitProgress("Checking Game Card...");
    TitleEntry cart;
    if (TryScanInsertedCart(cart)) {
        if (out.size() >= 4096) {
            result.ok = false;
            result.error = "Library exceeds 4096 entries";
            return result;
        }
        if (usedInlineAssetBytes + cart.smdhIcon48.size() > maxInlineAssetBytes)
            std::vector<uint8_t>().swap(cart.smdhIcon48);
        usedInlineAssetBytes += cart.smdhIcon48.size();
        out.push_back(std::move(cart));
    }

    // 3. Scan SD .nds ROMs and /3ds/*.3dsx homebrew executables.
    emitProgress("Scanning DS ROMs...");
    if (!ScanNdsDir("sdmc:/roms/nds", out, outStorage.ndsBytes, usedInlineAssetBytes, maxInlineAssetBytes) ||
        !ScanNdsDir("sdmc:/nds", out, outStorage.ndsBytes, usedInlineAssetBytes, maxInlineAssetBytes)) {
        result.ok = false;
        if (result.error.empty()) result.error = "SD directory enumeration error";
    } else {
        emitProgress("Scanning homebrew...");
        const size_t firstApp = out.size();
        if (!Scan3dsxDir("sdmc:/3ds", out, usedInlineAssetBytes, maxInlineAssetBytes)) {
            result.ok = false;
            if (result.error.empty()) result.error = "SD directory enumeration error";
        }
        for (size_t i = firstApp; i < out.size(); ++i) outStorage.ctr3dsBytes += out[i].sizeBytes;
    }
#else
    (void)usedInlineAssetBytes;
    (void)maxInlineAssetBytes;
    (void)onProgress;
#endif

    outStorage.installedCount = static_cast<uint32_t>(out.size());
    return result;
}

std::vector<TitleEntry> ScanInstalledTitles(StorageSummary& outStorage, size_t maxInlineAssetBytes) {
    TitleScanResult res = ScanInstalledTitlesChecked(maxInlineAssetBytes);
    outStorage = res.storage;
    return res.titles;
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
        if (stat(full.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
        files.push_back(CiaFileEntry{full, fname, CleanFilenameDisplay(fname), static_cast<uint64_t>(st.st_size)});
    }
    closedir(dir);
    return files;
}

namespace {

using aura::EscapeJsonString;

bool ValidateAidxHeaderFn(const char* path, void* ctx) {
    (void)ctx;
    if (!path || path[0] == '\0') return false;
    struct stat st{};
    if (stat(path, &st) != 0 || S_ISDIR(st.st_mode) || st.st_size < 16) {
        return false;
    }
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    char magic[4]{};
    uint32_t version = 0;
    uint32_t sig = 0;
    uint32_t count = 0;
    const bool ok =
        std::fread(magic, 1, 4, f) == 4 &&
        std::memcmp(magic, "AIDX", 4) == 0 &&
        std::fread(&version, 4, 1, f) == 1 &&
        version == 3u &&
        std::fread(&sig, 4, 1, f) == 1 &&
        std::fread(&count, 4, 1, f) == 1 &&
        count <= 4096u;
    std::fclose(f);
    return ok;
}

bool RecoverBeforeLoad(const char* path, aura_fs_validator_fn validator) {
    if (!path || path[0] == '\0') return false;
    const AuraAtomicRecoverStatus st = aura_recover_atomic_file_validated(path, validator, nullptr);
    if (st == AURA_RECOVER_RESTORED_BAK) {
        AuraLog(LogLevel::Warn, std::string("Recovered ") + path + " from validated .bak");
    } else if (st == AURA_RECOVER_PROMOTED_PART) {
        AuraLog(LogLevel::Warn, std::string("Promoted validated .part for ") + path);
    } else if (st == AURA_RECOVER_BLOCKED_CORRUPT) {
        AuraLog(
            LogLevel::Error,
            std::string("Blocked corrupt recovery for ") + path + " (all generations invalid)");
        return false;
    }
    return true;
}

}  // namespace

bool LoadAuraSettings(aura::AuraSettings& outSettings, const char* path) {
    if (!RecoverBeforeLoad(path, aura_validate_json_object_file)) {
        return false;
    }
    FILE* f = std::fopen(path, "rb");
    if (!f && std::strcmp(path, "sdmc:/_aura/settings.json") == 0) {
        f = std::fopen("sdmc:/_pico/settings.json", "rb");
    }
    if (!f) return false;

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

    auto extractBool = [&](const char* key, bool fallback) -> bool {
        size_t k = text.find(std::string("\"") + key + "\"");
        if (k == std::string::npos) return fallback;
        size_t col = text.find(':', k);
        if (col == std::string::npos) return fallback;
        size_t p = col + 1;
        while (p < text.size() && (text[p] == ' ' || text[p] == '\t')) ++p;
        if (text.compare(p, 4, "true") == 0) return true;
        if (text.compare(p, 5, "false") == 0) return false;
        return std::atoi(text.c_str() + p) != 0;
    };

    std::string tid = extractStr("themeId");
    if (tid.empty()) tid = extractStr("theme");
    if (!tid.empty()) outSettings.themeId = tid;
    outSettings.darkModeOverride = static_cast<uint8_t>(extractInt("darkModeOverride", outSettings.darkModeOverride));
    outSettings.accentPreset = static_cast<uint8_t>(extractInt("accentPreset", outSettings.accentPreset));
    outSettings.petalDensity = static_cast<uint8_t>(extractInt("petalDensity", outSettings.petalDensity));
    outSettings.depth3dPercent = static_cast<uint8_t>(extractInt("depth3dPercent", outSettings.depth3dPercent));
    outSettings.glassPrismHero = extractBool("glassPrismHero", outSettings.glassPrismHero);
    outSettings.frostedGlass = extractBool("frostedGlass", outSettings.frostedGlass);
    outSettings.lumaAutoboot = extractBool("lumaAutoboot", outSettings.lumaAutoboot);
    outSettings.kioskMode = extractBool("kioskMode", outSettings.kioskMode);
    std::string gpin = extractStr("guestPin");
    if (!gpin.empty()) outSettings.guestPin = gpin;
    std::string loc = extractStr("locale");
    if (!loc.empty()) outSettings.locale = loc;
    outSettings.highContrast = extractBool("highContrast", outSettings.highContrast);
    outSettings.reducedMotion = extractBool("reducedMotion", outSettings.reducedMotion);
    outSettings.autoDayNight = extractBool("autoDayNight", outSettings.autoDayNight);
    std::string dt = extractStr("dayThemeId");
    if (!dt.empty()) outSettings.dayThemeId = dt;
    std::string nt = extractStr("nightThemeId");
    if (!nt.empty()) outSettings.nightThemeId = nt;
    outSettings.dayStartHour = static_cast<uint8_t>(extractInt("dayStartHour", outSettings.dayStartHour));
    outSettings.nightStartHour = static_cast<uint8_t>(extractInt("nightStartHour", outSettings.nightStartHour));
    outSettings.audioMuted = extractBool("audioMuted", outSettings.audioMuted);
    outSettings.bgmEnabled = extractBool("bgmEnabled", outSettings.bgmEnabled);
    std::string bfx = extractStr("backdropFxId");
    if (!bfx.empty()) outSettings.backdropFxId = bfx;
    outSettings.Clamp();
    return true;
}

bool SaveAuraSettings(const aura::AuraSettings& settings, const char* path) {
    if (!path || path[0] == '\0') return false;
#ifdef __3DS__
    mkdir("sdmc:/_aura", 0777);
#endif
    aura::AuraSettings clean = settings;
    clean.Clamp();
    std::string json;
    json.reserve(640);
    json += "{\n";
    json += "  \"themeId\": \"" + EscapeJsonString(clean.themeId) + "\",\n";
    json += "  \"darkModeOverride\": " + std::to_string(static_cast<unsigned>(clean.darkModeOverride)) + ",\n";
    json += "  \"accentPreset\": " + std::to_string(static_cast<unsigned>(clean.accentPreset)) + ",\n";
    json += "  \"petalDensity\": " + std::to_string(static_cast<unsigned>(clean.petalDensity)) + ",\n";
    json += "  \"depth3dPercent\": " + std::to_string(static_cast<unsigned>(clean.depth3dPercent)) + ",\n";
    json += std::string("  \"glassPrismHero\": ") + (clean.glassPrismHero ? "true" : "false") + ",\n";
    json += std::string("  \"frostedGlass\": ") + (clean.frostedGlass ? "true" : "false") + ",\n";
    json += std::string("  \"lumaAutoboot\": ") + (clean.lumaAutoboot ? "true" : "false") + ",\n";
    json += std::string("  \"kioskMode\": ") + (clean.kioskMode ? "true" : "false") + ",\n";
    json += "  \"guestPin\": \"" + EscapeJsonString(clean.guestPin) + "\",\n";
    json += "  \"locale\": \"" + EscapeJsonString(clean.locale) + "\",\n";
    json += std::string("  \"highContrast\": ") + (clean.highContrast ? "true" : "false") + ",\n";
    json += std::string("  \"reducedMotion\": ") + (clean.reducedMotion ? "true" : "false") + ",\n";
    json += std::string("  \"autoDayNight\": ") + (clean.autoDayNight ? "true" : "false") + ",\n";
    json += "  \"dayThemeId\": \"" + EscapeJsonString(clean.dayThemeId) + "\",\n";
    json += "  \"nightThemeId\": \"" + EscapeJsonString(clean.nightThemeId) + "\",\n";
    json += "  \"dayStartHour\": " + std::to_string(static_cast<unsigned>(clean.dayStartHour)) + ",\n";
    json += "  \"nightStartHour\": " + std::to_string(static_cast<unsigned>(clean.nightStartHour)) + ",\n";
    json += std::string("  \"audioMuted\": ") + (clean.audioMuted ? "true" : "false") + ",\n";
    json += std::string("  \"bgmEnabled\": ") + (clean.bgmEnabled ? "true" : "false") + ",\n";
    json += "  \"backdropFxId\": \"" + EscapeJsonString(clean.backdropFxId) + "\"\n";
    json += "}\n";
    return aura_atomic_write_bytes(path, json.data(), json.size());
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
        std::string key = TitlePersistenceKey(t);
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
        std::string key = TitlePersistenceKey(t);
        std::fprintf(f, "%s\n", key.c_str());
    }
    std::fclose(f);
}

namespace {

// Read both v1 collections using the shared JSON string parser. Searching for the next
// quote or ']' corrupts names with escapes and DS paths such as "Game [USA].nds".
struct CollectionReader {
    std::string_view text;
    size_t pos = 0;

    bool take(char token) {
        pos = aura::detail::SkipWs(text, pos);
        if (pos == text.size() || text[pos] != token) return false;
        ++pos;
        return true;
    }

    bool string(std::string& value) {
        return aura::detail::ParseJsonString(text, pos, value) && !value.empty();
    }

    template<typename Read>
    bool object(Read field) {
        if (!take('{')) return false;
        if (take('}')) return true;
        std::string key;
        do {
            if (!string(key) || !take(':') || !field(key)) return false;
        } while (take(','));
        return take('}');
    }

    template<typename Read>
    bool array(Read item) {
        if (!take('[')) return false;
        if (take(']')) return true;
        do {
            if (!item()) return false;
        } while (take(','));
        return take(']');
    }

    template<typename Read>
    bool collection(std::string_view name, Read item) {
        int version = 0;
        bool found = false;
        return object([&](const std::string& key) {
            if (key == "version")
                return !version && aura::detail::ParseJsonInt(text, pos, version) && version == 1;
            if (key != name) return aura::detail::SkipJsonValue(text, pos);
            if (found) return false;
            found = true;
            return array(item);
        }) && version == 1 && found && aura::detail::SkipWs(text, pos) == text.size();
    }
};

constexpr size_t kMaxCollectionBytes = 256u * 1024u;

using Ribbons = std::map<std::string, aura::BacklogRibbon>;

bool ParseCollection(CollectionReader r, Ribbons& rows) {
    return r.collection("entries", [&]() {
        std::string id, slug;
        if (!r.object([&](const std::string& key) {
            if (key == "id") return id.empty() && r.string(id);
            if (key == "ribbon") return slug.empty() && r.string(slug);
            return aura::detail::SkipJsonValue(r.text, r.pos);
        }) || id.empty()) return false;
        const auto ribbon = aura::ParseBacklogRibbon(slug);
        if (ribbon == aura::BacklogRibbon::None && slug != "none") return false;
        rows[std::move(id)] = ribbon;
        return true;
    });
}

bool ParseCollection(CollectionReader r, std::vector<aura::CustomShelf>& rows) {
    return r.collection("shelves", [&]() {
        aura::CustomShelf sh;
        bool items = false;
        unsigned colors = 0;
        if (!r.object([&](const std::string& key) {
            if (key == "id") return sh.id.empty() && r.string(sh.id);
            if (key == "name") return sh.name.empty() && r.string(sh.name);
            if (key == "itemKeys") {
                if (items) return false;
                items = true;
                return r.array([&]() { return r.string(sh.itemKeys.emplace_back()); });
            }
            if (key != "accent") return aura::detail::SkipJsonValue(r.text, r.pos);
            return r.object([&](const std::string& component) {
                if (component != "r" && component != "g" && component != "b")
                    return aura::detail::SkipJsonValue(r.text, r.pos);
                int value = 0;
                if (!aura::detail::ParseJsonInt(r.text, r.pos, value) || value < 0 || value > 255) return false;
                if (component == "r") { sh.accent.r = static_cast<uint8_t>(value); colors |= 1; }
                if (component == "g") { sh.accent.g = static_cast<uint8_t>(value); colors |= 2; }
                if (component == "b") { sh.accent.b = static_cast<uint8_t>(value); colors |= 4; }
                return true;
            });
        }) || sh.id.empty() || sh.name.empty() || !items || colors != 7) return false;
        rows.push_back(std::move(sh));
        return true;
    });
}

template<typename Rows>
bool ReadCollection(const char* path, Rows& out) {
    if (!RecoverBeforeLoad(path, aura_validate_json_object_file)) return false;
    FILE* f = std::fopen(path, "rb");
    if (!f) {
        if (errno != ENOENT) return false;
        out.clear();
        return true;
    }
    std::string text;
    char buf[1024];
    while (size_t n = std::fread(buf, 1, sizeof(buf), f)) {
        text.append(buf, n);
        if (text.size() > kMaxCollectionBytes) break;
    }
    const bool invalid = std::ferror(f) || text.size() > kMaxCollectionBytes;
    if (std::fclose(f) != 0 || invalid) return false;
    Rows parsed;
    if (!ParseCollection(CollectionReader{text}, parsed)) return false;
    out = std::move(parsed);
    return true;
}

}  // namespace

bool LoadBacklogRibbons(std::vector<TitleEntry>& titles, const char* path) {
    Ribbons rows;
    if (!ReadCollection(path, rows)) return false;
    for (auto& t : titles) {
        const auto it = rows.find(TitlePersistenceKey(t));
        t.ribbon = it == rows.end() ? aura::BacklogRibbon::None : it->second;
    }
    return true;
}

bool SaveBacklogRibbons(const std::vector<TitleEntry>& titles, const char* path) {
    if (!path || path[0] == '\0') return false;
#ifdef __3DS__
    mkdir("sdmc:/_aura", 0777);
#endif
    // Merge known titles. An ejected cartridge or temporarily absent ROM keeps its ribbon.
    Ribbons rows;
    if (!ReadCollection(path, rows)) return false;
    for (const auto& t : titles) rows[TitlePersistenceKey(t)] = t.ribbon;
    std::string json = "{\n  \"version\": 1,\n  \"entries\": [\n";
    bool first = true;
    for (const auto& [id, ribbon] : rows) {
        if (ribbon == aura::BacklogRibbon::None) continue;
        if (!first) json += ",\n";
        first = false;
        json += "    { \"id\": \"";
        json += EscapeJsonString(id);
        json += "\", \"ribbon\": \"";
        json += aura::BacklogRibbonSlug(ribbon);
        json += "\" }";
    }
    json += "\n  ]\n}\n";
    return json.size() <= kMaxCollectionBytes && aura_atomic_write_bytes(path, json.data(), json.size());
}

bool LegacyCartIdentity(const uint8_t* header, size_t size, char* out, size_t capacity) {
    if (!header || size < 0x160 || !out || capacity == 0) return false;
    uint32_t code = 0;
    for (unsigned i = 12; i < 16; ++i) code = (code << 8) | header[i];
    if (code == 0 || code == UINT32_MAX) return false;
    const unsigned crc = header[0x15E] | (header[0x15F] << 8);
    const int n = std::snprintf(out, capacity, "NTR-SLOT1-%08X-%04X", static_cast<unsigned>(code), crc);
    return n > 0 && static_cast<size_t>(n) < capacity;
}

bool TryScanInsertedCart(TitleEntry& outCart) {
#ifdef __3DS__
    bool cardInserted = false;
    if (R_FAILED(FSUSER_CardSlotIsInserted(&cardInserted)) || !cardInserted) {
        return false;
    }
    FS_CardType cardType = CARD_CTR;
    if (R_FAILED(FSUSER_GetCardType(&cardType))) return false;
    if (cardType == CARD_CTR) {
        u32 cc = 0;
        u64 ctid = 0;
        if (R_SUCCEEDED(AM_GetTitleCount(MEDIATYPE_GAME_CARD, &cc)) && cc > 0 &&
            R_SUCCEEDED(AM_GetTitleList(&cc, MEDIATYPE_GAME_CARD, 1, &ctid)) && cc == 1 && ctid != 0) {
            outCart = TitleEntry{};
            outCart.titleId = ctid;
            outCart.mediaType = MEDIATYPE_GAME_CARD;
            outCart.platform = PlatformKind::Slot1Cart;
            outCart.name = "Game Card";
            outCart.publisher = "Slot-1 3DS Cart";
            char pcode[17]{};
            if (R_SUCCEEDED(AM_GetTitleProductCode(MEDIATYPE_GAME_CARD, ctid, pcode)) && pcode[0] != 0) {
                outCart.productCode = pcode;
            } else {
                outCart.productCode = "CTR-CART";
            }
            outCart.coverAccent = aura::Rgb8(184, 146, 255);
            TryReadTitleSmdh(ctid, MEDIATYPE_GAME_CARD, outCart.name, outCart.publisher, outCart.smdhIcon48, outCart.coverAccent);
            return true;
        }
    }
    if (cardType != CARD_TWL) return false;
    // Keep the generic TWL jump target separate from the cartridge identity.
    // Without a readable legacy header, do not offer a blind cart launch.
    alignas(4) u8 header[0x3B4]{};
    if (R_FAILED(FSUSER_GetLegacyRomHeader(MEDIATYPE_GAME_CARD, 0, header))) return false;
    char identity[32]{};
    if (!LegacyCartIdentity(header, sizeof(header), identity, sizeof(identity))) return false;
    outCart = TitleEntry{};
    outCart.titleId = 0x0004800000000000ULL;
    outCart.mediaType = MEDIATYPE_GAME_CARD;
    outCart.platform = PlatformKind::Slot1Cart;
    outCart.name = "Slot-1 DS Cartridge";
    outCart.publisher = "Slot-1 DS / Flashcart";
    outCart.productCode = identity;
    outCart.coverAccent = aura::Rgb8(184, 146, 255);
    return true;
#else
    (void)outCart;
    return false;
#endif
}

bool LoadCustomShelves(std::vector<aura::CustomShelf>& outShelves, const char* path) {
    return ReadCollection(path, outShelves);
}

bool SaveCustomShelves(const std::vector<aura::CustomShelf>& shelves, const char* path) {
    if (!path || path[0] == '\0') return false;
#ifdef __3DS__
    mkdir("sdmc:/_aura", 0777);
#endif
    // Never overwrite an unreadable or newer schema with an empty list on shutdown.
    std::vector<aura::CustomShelf> existing;
    if (!ReadCollection(path, existing)) return false;
    std::string json = "{\n  \"version\": 1,\n  \"shelves\": [\n";
    for (size_t i = 0; i < shelves.size(); ++i) {
        const auto& sh = shelves[i];
        json += "    {\n";
        json += "      \"id\": \"" + EscapeJsonString(sh.id) + "\",\n";
        json += "      \"name\": \"" + EscapeJsonString(sh.name) + "\",\n";
        json += "      \"accent\": { \"r\": " + std::to_string(static_cast<unsigned>(sh.accent.r)) +
                ", \"g\": " + std::to_string(static_cast<unsigned>(sh.accent.g)) +
                ", \"b\": " + std::to_string(static_cast<unsigned>(sh.accent.b)) + " },\n";
        json += "      \"itemKeys\": [";
        for (size_t j = 0; j < sh.itemKeys.size(); ++j) {
            if (j != 0) json += ", ";
            json += "\"" + EscapeJsonString(sh.itemKeys[j]) + "\"";
        }
        json += "]\n    }";
        json += (i + 1 < shelves.size()) ? ",\n" : "\n";
    }
    json += "  ]\n}\n";
    return json.size() <= kMaxCollectionBytes && aura_atomic_write_bytes(path, json.data(), json.size());
}

namespace {

uint64_t Fnv64Step(uint64_t h, const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

struct DirSigRecord {
    std::string relPath;
    uint64_t sizeBytes = 0;
    int64_t mtimeSec = 0;
};

void CollectSigFiles(
    const std::string& dirPath,
    const char* ext,
    int maxDepth,
    int depth,
    std::vector<DirSigRecord>& out) {

    if (out.size() > 4096) return;
    DIR* dir = opendir(dirPath.c_str());
    if (!dir) return;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (ent->d_name[0] == '.') continue;
        std::string fname = ent->d_name;
        std::string full = dirPath + "/" + fname;
        struct stat st{};
        if (stat(full.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < maxDepth) {
                CollectSigFiles(full, ext, maxDepth, depth + 1, out);
            }
            continue;
        }
        if (!EndsWithCaseInsensitive(fname, ext)) continue;
        if (out.size() > 4096) break;
        out.push_back(DirSigRecord{
            full,
            static_cast<uint64_t>(st.st_size),
            static_cast<int64_t>(st.st_mtime),
        });
    }
    closedir(dir);
}

}  // namespace

uint32_t ComputeLibrarySignatureFromInputs(
    const std::vector<uint64_t>& sdTitleIds,
    const std::vector<std::string>& ndsDirs,
    const std::vector<std::string>& hbDirs,
    bool slot1Inserted,
    bool slot1IsCtr,
    uint64_t slot1TitleId) {

    uint64_t h = 14695981039346656037ULL;
    const char tag[] = "AURA_SIG_V4";
    h = Fnv64Step(h, tag, sizeof(tag) - 1);

    std::vector<uint64_t> sortedIds = sdTitleIds;
    std::sort(sortedIds.begin(), sortedIds.end());
    uint32_t idCount = static_cast<uint32_t>(sortedIds.size());
    h = Fnv64Step(h, &idCount, sizeof(idCount));
    for (uint64_t tid : sortedIds) {
        h = Fnv64Step(h, &tid, sizeof(tid));
    }

    std::vector<DirSigRecord> ndsRecs;
    for (const auto& d : ndsDirs) {
        CollectSigFiles(d, ".nds", 0, 0, ndsRecs);
    }
    std::sort(ndsRecs.begin(), ndsRecs.end(), [](const DirSigRecord& a, const DirSigRecord& b) {
        return a.relPath < b.relPath;
    });
    uint32_t ndsCount = static_cast<uint32_t>(ndsRecs.size());
    h = Fnv64Step(h, &ndsCount, sizeof(ndsCount));
    for (const auto& r : ndsRecs) {
        h = Fnv64Step(h, r.relPath.data(), r.relPath.size());
        uint8_t sep = 0;
        h = Fnv64Step(h, &sep, 1);
        h = Fnv64Step(h, &r.sizeBytes, sizeof(r.sizeBytes));
        h = Fnv64Step(h, &r.mtimeSec, sizeof(r.mtimeSec));
    }

    std::vector<DirSigRecord> hbRecs;
    for (const auto& d : hbDirs) {
        CollectSigFiles(d, ".3dsx", 1, 0, hbRecs);
    }
    std::sort(hbRecs.begin(), hbRecs.end(), [](const DirSigRecord& a, const DirSigRecord& b) {
        return a.relPath < b.relPath;
    });
    uint32_t hbCount = static_cast<uint32_t>(hbRecs.size());
    h = Fnv64Step(h, &hbCount, sizeof(hbCount));
    for (const auto& r : hbRecs) {
        h = Fnv64Step(h, r.relPath.data(), r.relPath.size());
        uint8_t sep = 0;
        h = Fnv64Step(h, &sep, 1);
        h = Fnv64Step(h, &r.sizeBytes, sizeof(r.sizeBytes));
        h = Fnv64Step(h, &r.mtimeSec, sizeof(r.mtimeSec));
    }

    uint8_t slotFlags = static_cast<uint8_t>((slot1Inserted ? 1u : 0u) | (slot1IsCtr ? 2u : 0u));
    h = Fnv64Step(h, &slotFlags, 1);
    h = Fnv64Step(h, &slot1TitleId, sizeof(slot1TitleId));

    uint32_t folded = static_cast<uint32_t>(h ^ (h >> 32));
    return (folded == 0u) ? 0x41555241u : folded;
}

uint32_t ComputeQuickLibrarySignature() {
    std::vector<uint64_t> sdTitleIds;
    bool slot1Inserted = false;
    bool slot1IsCtr = false;
    uint64_t slot1Tid = 0;

#ifdef __3DS__
    u32 sdCount = 0;
    if (R_SUCCEEDED(AM_GetTitleCount(MEDIATYPE_SD, &sdCount)) && sdCount > 0 && sdCount <= 16384) {
        std::vector<u64> ids(sdCount);
        u32 read = 0;
        if (R_SUCCEEDED(AM_GetTitleList(&read, MEDIATYPE_SD, sdCount, ids.data())) && read <= sdCount) {
            for (u32 i = 0; i < read; ++i) {
                uint32_t hi = static_cast<uint32_t>(ids[i] >> 32);
                if (hi == 0x00040000u || hi == 0x00048004u) {
                    sdTitleIds.push_back(ids[i]);
                }
            }
        }
    }

    if (R_SUCCEEDED(FSUSER_CardSlotIsInserted(&slot1Inserted)) && slot1Inserted) {
        FS_CardType cardType = CARD_CTR;
        if (R_SUCCEEDED(FSUSER_GetCardType(&cardType)) && cardType == CARD_CTR) {
            slot1IsCtr = true;
            u32 cc = 0;
            u64 ctid = 0;
            if (R_SUCCEEDED(AM_GetTitleCount(MEDIATYPE_GAME_CARD, &cc)) && cc > 0 &&
                R_SUCCEEDED(AM_GetTitleList(&cc, MEDIATYPE_GAME_CARD, 1, &ctid)) && cc == 1 && ctid != 0) {
                slot1Tid = ctid;
            }
        } else {
            TitleEntry cart;
            if (TryScanInsertedCart(cart))
                slot1Tid = Fnv64Step(14695981039346656037ULL, cart.productCode.data(), cart.productCode.size());
        }
    }
#endif

    return ComputeLibrarySignatureFromInputs(
        sdTitleIds,
        {"sdmc:/roms/nds", "sdmc:/nds"},
        {"sdmc:/3ds"},
        slot1Inserted,
        slot1IsCtr,
        slot1Tid);
}

bool SaveLibraryIndex(
    const std::string& path,
    uint32_t signature,
    const std::vector<TitleEntry>& titles,
    size_t maxInlineAssetBytes) {
    if (titles.size() > 4096) return false;
#ifdef __3DS__
    mkdir("sdmc:/_aura", 0777);
#endif
    std::string part = path + ".part";
    FILE* f = std::fopen(part.c_str(), "wb");
    if (!f) return false;

    auto writeU8 = [&](uint8_t v) -> bool { return std::fwrite(&v, 1, 1, f) == 1; };
    auto writeU32 = [&](uint32_t v) -> bool { return std::fwrite(&v, 4, 1, f) == 1; };
    auto writeU64 = [&](uint64_t v) -> bool { return std::fwrite(&v, 8, 1, f) == 1; };
    auto writeStr = [&](const std::string& s) -> bool {
        uint32_t n = static_cast<uint32_t>(std::min<size_t>(s.size(), 512));
        if (!writeU32(n)) return false;
        return n == 0 || std::fwrite(s.data(), 1, n, f) == n;
    };

    bool ok = (std::fwrite("AIDX", 1, 4, f) == 4) &&
              writeU32(3u) &&
              writeU32(signature) &&
              writeU32(static_cast<uint32_t>(titles.size()));

    size_t usedAssetBytes = 0;
    for (size_t i = 0; ok && i < titles.size(); ++i) {
        const auto& t = titles[i];
        // AIDX v3 stores ONLY immutable title metadata: never persist per-profile favorite/playtime.
        uint8_t flags = (t.lumaPatchOrWide ? 2u : 0u) | (t.giftWrapped ? 4u : 0u);
        uint32_t iconLen = static_cast<uint32_t>(std::min<size_t>(t.smdhIcon48.size(), 16384));
        if (iconLen > 0 && usedAssetBytes + iconLen <= maxInlineAssetBytes) {
            usedAssetBytes += iconLen;
        } else {
            iconLen = 0;
        }
        uint32_t banLen = static_cast<uint32_t>(std::min<size_t>(t.ndsBannerRaw.size(), 0x23C0));
        if (banLen > 0 && usedAssetBytes + banLen <= maxInlineAssetBytes) {
            usedAssetBytes += banLen;
        } else {
            banLen = 0;
        }
        ok = writeU64(t.titleId) &&
             writeU8(t.mediaType) &&
             writeU8(static_cast<uint8_t>(t.platform)) &&
             writeU8(t.saveSlot) &&
             writeU8(flags) &&
             writeU64(t.sizeBytes) &&
             writeU8(t.coverAccent.r) &&
             writeU8(t.coverAccent.g) &&
             writeU8(t.coverAccent.b) &&
             writeStr(t.name) &&
             writeStr(t.publisher) &&
             writeStr(t.ndsPath) &&
             writeStr(t.productCode) &&
             writeStr(t.homebrewPath) &&
             writeU32(iconLen) &&
             (iconLen == 0 || std::fwrite(t.smdhIcon48.data(), 1, iconLen, f) == iconLen) &&
             writeU32(banLen) &&
             (banLen == 0 || std::fwrite(t.ndsBannerRaw.data(), 1, banLen, f) == banLen);
    }

    if (ok && !aura_fs_sync_file(f)) {
        ok = false;
    }
    if (std::fclose(f) != 0) {
        ok = false;
    }
    if (!ok) {
        std::remove(part.c_str());
        return false;
    }
    aura_fs_sync_parent_dir(part.c_str());
    if (!aura_atomic_replace_file_validated(part.c_str(), path.c_str(), ValidateAidxHeaderFn, nullptr)) {
        std::remove(part.c_str());
        return false;
    }
    return true;
}

bool LoadLibraryIndex(
    const std::string& path,
    uint32_t expectedSignature,
    std::vector<TitleEntry>& outTitles,
    size_t maxInlineAssetBytes) {
    outTitles.clear();
    if (!RecoverBeforeLoad(path.c_str(), ValidateAidxHeaderFn)) {
        return false;
    }
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;

    auto readU8 = [&](uint8_t& v) -> bool { return std::fread(&v, 1, 1, f) == 1; };
    auto readU32 = [&](uint32_t& v) -> bool { return std::fread(&v, 4, 1, f) == 1; };
    auto readU64 = [&](uint64_t& v) -> bool { return std::fread(&v, 8, 1, f) == 1; };
    auto readStr = [&](std::string& s) -> bool {
        uint32_t n = 0;
        if (!readU32(n) || n > 512) return false;
        s.resize(n);
        return n == 0 || std::fread(s.data(), 1, n, f) == n;
    };

    char magic[4]{};
    uint32_t version = 0, sig = 0, count = 0;
    if (std::fread(magic, 1, 4, f) != 4 || std::memcmp(magic, "AIDX", 4) != 0 ||
        !readU32(version) || version != 3u ||
        !readU32(sig) || sig != expectedSignature ||
        !readU32(count) || count > 4096) {
        std::fclose(f);
        return false;
    }

    size_t usedAssetBytes = 0;
    outTitles.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        TitleEntry t;
        uint8_t plat = 0, flags = 0;
        uint32_t iconLen = 0, banLen = 0;
        if (!readU64(t.titleId) ||
            !readU8(t.mediaType) ||
            !readU8(plat) ||
            !readU8(t.saveSlot) ||
            !readU8(flags) ||
            !readU64(t.sizeBytes) ||
            !readU8(t.coverAccent.r) ||
            !readU8(t.coverAccent.g) ||
            !readU8(t.coverAccent.b) ||
            !readStr(t.name) ||
            !readStr(t.publisher) ||
            !readStr(t.ndsPath) ||
            !readStr(t.productCode) ||
            !readStr(t.homebrewPath) ||
            !readU32(iconLen) ||
            iconLen > 16384) {
            outTitles.clear();
            std::fclose(f);
            return false;
        }
        t.platform = static_cast<PlatformKind>(plat <= 4 ? plat : 0);
        t.favorite = false;
        t.playCount = 0;
        t.playMinutes = 0;
        t.lumaPatchOrWide = (flags & 2u) != 0;
        t.giftWrapped = (flags & 4u) != 0;
        if (iconLen > 0) {
            if (usedAssetBytes + iconLen <= maxInlineAssetBytes) {
                t.smdhIcon48.resize(iconLen);
                if (std::fread(t.smdhIcon48.data(), 1, iconLen, f) != iconLen) {
                    outTitles.clear();
                    std::fclose(f);
                    return false;
                }
                usedAssetBytes += iconLen;
            } else if (std::fseek(f, static_cast<long>(iconLen), SEEK_CUR) != 0) {
                outTitles.clear();
                std::fclose(f);
                return false;
            }
        }
        if (!readU32(banLen) || banLen > 0x23C0) {
            outTitles.clear();
            std::fclose(f);
            return false;
        }
        if (banLen > 0) {
            if (usedAssetBytes + banLen <= maxInlineAssetBytes) {
                t.ndsBannerRaw.resize(banLen);
                if (std::fread(t.ndsBannerRaw.data(), 1, banLen, f) != banLen) {
                    outTitles.clear();
                    std::fclose(f);
                    return false;
                }
                usedAssetBytes += banLen;
            } else if (std::fseek(f, static_cast<long>(banLen), SEEK_CUR) != 0) {
                outTitles.clear();
                std::fclose(f);
                return false;
            }
        }
        outTitles.push_back(std::move(t));
    }

    std::fclose(f);
    return true;
}

}  // namespace aura3ds
