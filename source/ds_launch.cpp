#include "aura3ds/ds_launch.hpp"
#include "aura/aura_atomic_fs.h"
#include <cstdio>
#include <cstring>

namespace aura3ds {
DsRoute ReadDsRoute(const std::string& root) {
    FILE* f = std::fopen((root + "/_aura/ds/route.txt").c_str(), "rb");
    if (!f) return DsRoute::Ask;
    char data[10]{};
    const auto n = std::fread(data, 1, sizeof(data), f);
    std::fclose(f);
    if (n == 5 && !std::memcmp(data, "aura\n", n)) return DsRoute::Aura;
    if (n == 5 && !std::memcmp(data, "card\n", n)) return DsRoute::Card;
    return DsRoute::Ask;
}

bool CheckDsGame(const std::string& root, const TitleEntry& game, std::string& error) {
    const auto& path = game.ndsPath;
    error = "Refresh the DS library and check the game file";
    if (game.saveSlot > 3 || game.productCode.size() != 8 || !game.productCode.starts_with("NTR-") ||
        path.size() > 251 || (!path.starts_with("/roms/nds/") && !path.starts_with("/nds/")) ||
        path.find_first_of("\r\n\\:") != std::string::npos || path.find("/../") != std::string::npos ||
        path.find('\0') != std::string::npos) return false;
    const auto full = root + path;
    struct stat st{};
    if (stat(full.c_str(), &st) || !S_ISREG(st.st_mode) || st.st_size < 512 ||
        static_cast<uint64_t>(st.st_size) != game.sizeBytes) return false;
    FILE* f = std::fopen(full.c_str(), "rb");
    if (!f) return false;
    unsigned char hdr[0x40]{};
    const auto n = std::fread(hdr, 1, sizeof(hdr), f);
    std::fclose(f);
    if (n != sizeof(hdr) || std::memcmp(hdr + 12, game.productCode.data()+4, 4) ||
        (hdr[18] != 0 && hdr[18] != 2)) return false;
    for (unsigned i = 12; i < 16; ++i)
        if (!(hdr[i] >= 'A' && hdr[i] <= 'Z') && !(hdr[i] >= '0' && hdr[i] <= '9')) return false;
    for (unsigned pos : {0x20, 0x30}) {
        uint32_t offset, length;
        std::memcpy(&offset, hdr+pos, 4);
        std::memcpy(&length, hdr+pos+12, 4);
        if (offset < 512 || length == 0 || uint64_t(offset)+length > game.sizeBytes) return false;
    }
    error.clear();
    return true;
}

static bool LookupSize(const std::string& root, const std::string& code, unsigned& size) {
    // Lens caches the unmodified melonDS ROMList data. Treat it as data only.
    FILE* f = std::fopen((root + "/_aura/ds/ROMList.h").c_str(), "rb");
    if (!f) return false;
    unsigned key;
    std::memcpy(&key, code.data()+4, 4);
    constexpr unsigned sizes[] = {0,512,8192,65536,131072,262144,524288,1048576,8388608,16777216,67108864};
    char line[128];
    bool found = false;
    while (std::fgets(line, sizeof(line), f)) {
        unsigned id, type;
        if (std::sscanf(line, " {0x%x, 0x%x}", &id, &type) == 2 && id == key) {
            if (type < sizeof(sizes)/sizeof(*sizes)) {
                size = sizes[type];
                found = true;
            }
            break;
        }
    }
    std::fclose(f);
    return found;
}

bool PrepareDsSave(const std::string& root, const TitleEntry& game, bool owner,
                   const std::string& relative, std::string& error) {
    const auto dest = root + relative;
    error = "Check the DS save and its backup in Profiles";
    if (game.productCode.size() != 8 || relative.empty() || relative[0] != '/') return false;
    unsigned expected = 0;
    const bool known = LookupSize(root, game.productCode, expected);
    const auto probe = aura_fs_probe_file(dest.c_str());
    if (probe == AURA_PROBE_ERROR) return false;
    if (probe == AURA_PROBE_REGULAR) {
        struct stat st{};
        if (stat(dest.c_str(), &st) || st.st_size <= 0 ||
            (known && expected && static_cast<uint64_t>(st.st_size) < expected)) return false;
        return true; // Never resize, truncate, or replace a player's file.
    }
    for (const char* suffix : {".bak", ".part", ".sha256", ".new"})
        if (aura_fs_probe_file((dest+suffix).c_str()) != AURA_PROBE_ABSENT) return false;
    if (owner && game.saveSlot == 0) {
        auto other = dest;
        other.insert(other.rfind('/') + 1, "saves/");
        if (aura_fs_probe_file(other.c_str()) != AURA_PROBE_ABSENT) {
            error = "Existing save in saves/ · import it before playing";
            return false;
        }
    }
    if (!known) {
        error = "Unknown DS save size · use an existing save or check Lens";
        return false;
    }
    if (expected == 0) return true;
    const auto tmp = dest + ".new";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return false;
    static const char blank[8192]{};
    for (unsigned left = expected; left;) {
        const unsigned n = left < sizeof(blank) ? left : sizeof(blank);
        if (std::fwrite(blank, 1, n, f) != n) break;
        left -= n;
    }
    const bool flushed = aura_fs_sync_file(f);
    const bool ok = std::fclose(f) == 0 && flushed;
    struct stat st{};
    if (!ok || stat(tmp.c_str(), &st) || static_cast<uint64_t>(st.st_size) != expected ||
        aura_fs_probe_file(dest.c_str()) != AURA_PROBE_ABSENT || std::rename(tmp.c_str(), dest.c_str())) {
        std::remove(tmp.c_str());
        error = "Could not create save · check SD space";
        return false;
    }
    return true;
}
}  // namespace aura3ds
