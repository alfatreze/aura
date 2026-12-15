#include "aura3ds/backdrop_fx_loader.hpp"
#include "aura3ds/push_protocol.hpp"
#include "aura/aura_atomic_fs.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __3DS__
#include <png.h>
#endif

namespace aura3ds {
namespace {

constexpr size_t kMaxEffectJsonBytes = 32 * 1024;
constexpr size_t kMaxSpriteFileBytes = 64 * 1024;

inline uint16_t PackRgba4444(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    return static_cast<uint16_t>(
        ((static_cast<uint16_t>(r >> 4) & 0xFu) << 12) |
        ((static_cast<uint16_t>(g >> 4) & 0xFu) << 8) |
        ((static_cast<uint16_t>(b >> 4) & 0xFu) << 4) |
        (static_cast<uint16_t>(a >> 4) & 0xFu));
}

bool EndsWithInsensitive(std::string_view s, std::string_view suffix) {
    if (s.size() < suffix.size()) return false;
    size_t off = s.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(s[off + i])) !=
            std::tolower(static_cast<unsigned char>(suffix[i]))) {
            return false;
        }
    }
    return true;
}

std::string ReadSmallFile(const std::string& path, size_t maxBytes) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return {};
    std::string out;
    out.resize(maxBytes);
    size_t n = std::fread(out.data(), 1, maxBytes, f);
    std::fclose(f);
    out.resize(n);
    return out;
}

uint16_t ReadU16Le(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t ReadU32Le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

int32_t ReadS32Le(const uint8_t* p) {
    return static_cast<int32_t>(ReadU32Le(p));
}

bool ProbeBmpDims(const std::string& path, int& outW, int& outH) {
    outW = 0;
    outH = 0;
    struct stat st{};
    if (stat(path.c_str(), &st) != 0 || S_ISDIR(st.st_mode) ||
        st.st_size < 54 || static_cast<size_t>(st.st_size) > kMaxSpriteFileBytes) {
        return false;
    }
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    uint8_t d[54]{};
    const size_t got = std::fread(d, 1, sizeof(d), f);
    std::fclose(f);
    if (got != sizeof(d)) return false;
    if (d[0] != 'B' || d[1] != 'M') return false;

    uint32_t pixelOff = ReadU32Le(d + 10);
    uint32_t dibSz = ReadU32Le(d + 14);
    if (dibSz < 40 || pixelOff >= static_cast<uint64_t>(st.st_size)) return false;

    int32_t w = ReadS32Le(d + 18);
    int32_t hSigned = ReadS32Le(d + 22);
    int32_t h = (hSigned < 0) ? -hSigned : hSigned;
    uint16_t bpp = ReadU16Le(d + 28);
    uint32_t comp = ReadU32Le(d + 30);

    if (w <= 0 || h <= 0 ||
        w > aura::BackdropEffectSpec::kMaxSpriteDim ||
        h > aura::BackdropEffectSpec::kMaxSpriteDim) {
        return false;
    }
    if ((bpp != 24 && bpp != 32) || (comp != 0 && comp != 3)) {
        return false;
    }
    size_t rowBytes = (bpp == 24)
        ? ((static_cast<size_t>(w) * 3u + 3u) & ~3u)
        : (static_cast<size_t>(w) * 4u);
    if (pixelOff + rowBytes * static_cast<size_t>(h) > static_cast<size_t>(st.st_size)) {
        return false;
    }
    outW = w;
    outH = h;
    return true;
}

bool DecodeBmpRgba4444(const std::string& path, int& outW, int& outH, std::vector<uint16_t>& outPixels) {
    int pw = 0, ph = 0;
    if (!ProbeBmpDims(path, pw, ph)) return false;
    std::string raw = ReadSmallFile(path, kMaxSpriteFileBytes);
    if (raw.size() < 54) return false;
    const uint8_t* d = reinterpret_cast<const uint8_t*>(raw.data());

    uint32_t pixelOff = ReadU32Le(d + 10);
    int32_t w = pw;
    int32_t hSigned = ReadS32Le(d + 22);
    bool topDown = (hSigned < 0);
    int32_t h = ph;
    uint16_t bpp = ReadU16Le(d + 28);
    size_t rowBytes = (bpp == 24)
        ? ((static_cast<size_t>(w) * 3u + 3u) & ~3u)
        : (static_cast<size_t>(w) * 4u);
    if (pixelOff + rowBytes * static_cast<size_t>(h) > raw.size()) {
        return false;
    }

    outW = w;
    outH = h;
    outPixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
    for (int y = 0; y < h; ++y) {
        int srcY = topDown ? y : (h - 1 - y);
        const uint8_t* row = d + pixelOff + static_cast<size_t>(srcY) * rowBytes;
        for (int x = 0; x < w; ++x) {
            uint8_t b = row[x * (bpp / 8) + 0];
            uint8_t g = row[x * (bpp / 8) + 1];
            uint8_t r = row[x * (bpp / 8) + 2];
            uint8_t a = (bpp == 32) ? row[x * 4 + 3] : ((r == 255 && g == 0 && b == 255) ? 0 : 255);
            outPixels[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] =
                PackRgba4444(r, g, b, a);
        }
    }
    return true;
}

#ifdef __3DS__
bool ProbePngDims(const std::string& path, int& outW, int& outH) {
    outW = 0;
    outH = 0;
    struct stat st{};
    if (stat(path.c_str(), &st) != 0 || S_ISDIR(st.st_mode) ||
        st.st_size < 24 || static_cast<size_t>(st.st_size) > kMaxSpriteFileBytes) {
        return false;
    }
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    uint8_t sig[8]{};
    if (std::fread(sig, 1, 8, f) != 8 || png_sig_cmp(sig, 0, 8) != 0) {
        std::fclose(f);
        return false;
    }
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png) {
        std::fclose(f);
        return false;
    }
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, nullptr, nullptr);
        std::fclose(f);
        return false;
    }
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_read_struct(&png, &info, nullptr);
        std::fclose(f);
        return false;
    }
    png_init_io(png, f);
    png_set_sig_bytes(png, 8);
    png_read_info(png, info);
    int w = static_cast<int>(png_get_image_width(png, info));
    int h = static_cast<int>(png_get_image_height(png, info));
    png_destroy_read_struct(&png, &info, nullptr);
    std::fclose(f);
    if (w <= 0 || h <= 0 ||
        w > aura::BackdropEffectSpec::kMaxSpriteDim ||
        h > aura::BackdropEffectSpec::kMaxSpriteDim) {
        return false;
    }
    outW = w;
    outH = h;
    return true;
}

bool DecodePngRgba4444(const std::string& path, int& outW, int& outH, std::vector<uint16_t>& outPixels) {
    int pw = 0, ph = 0;
    if (!ProbePngDims(path, pw, ph)) return false;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    uint8_t sig[8]{};
    if (std::fread(sig, 1, 8, f) != 8 || png_sig_cmp(sig, 0, 8) != 0) {
        std::fclose(f);
        return false;
    }
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png) {
        std::fclose(f);
        return false;
    }
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, nullptr, nullptr);
        std::fclose(f);
        return false;
    }
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_read_struct(&png, &info, nullptr);
        std::fclose(f);
        return false;
    }
    png_init_io(png, f);
    png_set_sig_bytes(png, 8);
    png_read_info(png, info);

    int w = static_cast<int>(png_get_image_width(png, info));
    int h = static_cast<int>(png_get_image_height(png, info));
    if (w <= 0 || h <= 0 ||
        w > aura::BackdropEffectSpec::kMaxSpriteDim ||
        h > aura::BackdropEffectSpec::kMaxSpriteDim) {
        png_destroy_read_struct(&png, &info, nullptr);
        std::fclose(f);
        return false;
    }

    png_byte colorType = png_get_color_type(png, info);
    png_byte bitDepth = png_get_bit_depth(png, info);
    if (bitDepth == 16) png_set_strip_16(png);
    if (colorType == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (colorType == PNG_COLOR_TYPE_GRAY && bitDepth < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (colorType == PNG_COLOR_TYPE_RGB || colorType == PNG_COLOR_TYPE_GRAY || colorType == PNG_COLOR_TYPE_PALETTE) {
        png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
    }
    if (colorType == PNG_COLOR_TYPE_GRAY || colorType == PNG_COLOR_TYPE_GRAY_ALPHA) {
        png_set_gray_to_rgb(png);
    }
    png_read_update_info(png, info);

    std::vector<uint8_t> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
    std::vector<png_bytep> rows(static_cast<size_t>(h));
    for (int y = 0; y < h; ++y) {
        rows[static_cast<size_t>(y)] = rgba.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
    }
    png_read_image(png, rows.data());
    png_destroy_read_struct(&png, &info, nullptr);
    std::fclose(f);

    outW = w;
    outH = h;
    outPixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
    for (size_t i = 0; i < outPixels.size(); ++i) {
        outPixels[i] = PackRgba4444(rgba[i * 4 + 0], rgba[i * 4 + 1], rgba[i * 4 + 2], rgba[i * 4 + 3]);
    }
    return true;
}
#endif

void TryLoadPackSprite(LoadedBackdropEffect& fx, size_t remainingBudgetBytes) {
    if (fx.dirPath.empty() || remainingBudgetBytes == 0) return;
    for (const auto& layer : fx.spec.layers) {
        if (layer.kind != aura::FxLayerKind::Particles || layer.spriteFile.empty()) continue;
        std::string spPath = fx.dirPath + "/" + layer.spriteFile;
        int pw = 0, ph = 0;
        if (!ProbeSpriteDims(spPath, pw, ph)) continue;
        const size_t expectedBytes = static_cast<size_t>(pw) * static_cast<size_t>(ph) * sizeof(uint16_t);
        if (expectedBytes == 0 || expectedBytes > remainingBudgetBytes) {
            return;  // P1-08: Reject before allocating pixel buffer
        }
        int w = 0, h = 0;
        std::vector<uint16_t> px;
        if (LoadSpriteRgba4444(spPath, w, h, px)) {
            fx.spriteW = w;
            fx.spriteH = h;
            fx.spriteRgba4444 = std::move(px);
            return;
        }
    }
}

bool DirExists(const std::string& path) {
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool RemoveDirRecursiveFx(const std::string& path) {
    DIR* dir = opendir(path.c_str());
    if (!dir) return errno == ENOENT;
    bool allOk = true;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) continue;
        std::string child = path + "/" + ent->d_name;
        struct stat st{};
        if (lstat(child.c_str(), &st) != 0) {
            allOk = false;
            continue;
        }
        if (S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode)) {
            if (!RemoveDirRecursiveFx(child)) allOk = false;
        } else {
            if (std::remove(child.c_str()) != 0) allOk = false;
        }
    }
    closedir(dir);
    return allOk && (rmdir(path.c_str()) == 0);
}

void RestoreOrphanBackupDirs(const std::string& rootStr) {
    DIR* dir = opendir(rootStr.c_str());
    if (!dir) return;
    std::vector<std::string> bakNames;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        std::string name(ent->d_name);
        if (name.size() > 4 && EndsWithInsensitive(name, ".bak")) {
            std::string full = rootStr + "/" + name;
            if (DirExists(full)) {
                bakNames.push_back(std::move(name));
            }
        }
    }
    closedir(dir);

    for (const auto& bak : bakNames) {
        std::string id = bak.substr(0, bak.size() - 4);
        if (!IsValidEffectId(id)) continue;
        std::string liveDir = rootStr + "/" + id;
        std::string bakDir = rootStr + "/" + bak;
        if (!DirExists(liveDir)) {
            if (std::rename(bakDir.c_str(), liveDir.c_str()) != 0) {
                continue;
            }
        }
    }
}

size_t ComputeTotalSpriteBytes(const std::vector<LoadedBackdropEffect>& list) {
    size_t total = 0;
    for (const auto& fx : list) {
        total += fx.spriteRgba4444.size() * sizeof(uint16_t);
    }
    return total;
}

void ScanDirectoryPacks(
    std::string_view rootDir,
    bool isBuiltIn,
    size_t maxSpriteBytes,
    std::vector<LoadedBackdropEffect>& out) {

    if (rootDir.empty()) return;
    std::string rootStr(rootDir);
    if (!isBuiltIn) {
        RestoreOrphanBackupDirs(rootStr);
    }

    DIR* dir = opendir(rootStr.c_str());
    if (!dir) return;

    std::vector<std::string> subdirs;
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        std::string name(ent->d_name);
        if (name.empty() || name[0] == '.') continue;
        if (name == ".staging" || EndsWithInsensitive(name, ".bak") || EndsWithInsensitive(name, ".part")) continue;
        std::string full = rootStr + "/" + name;
        if (!DirExists(full)) continue;
        subdirs.push_back(std::move(name));
    }
    closedir(dir);
    std::sort(subdirs.begin(), subdirs.end());

    for (const auto& sub : subdirs) {
        std::string packDir = rootStr + "/" + sub;
        std::string jsonPath = packDir + "/effect.json";
        std::string raw = ReadSmallFile(jsonPath, kMaxEffectJsonBytes);
        if (raw.empty()) continue;

        aura::BackdropEffectSpec spec;
        if (!aura::ParseBackdropEffectJson(raw, sub, spec)) continue;

        LoadedBackdropEffect fx;
        fx.spec = std::move(spec);
        fx.isBuiltIn = isBuiltIn;
        fx.dirPath = std::move(packDir);

        size_t currentTotal = ComputeTotalSpriteBytes(out);
        for (const auto& existing : out) {
            if (existing.spec.id == fx.spec.id) {
                currentTotal -= existing.spriteRgba4444.size() * sizeof(uint16_t);
                break;
            }
        }
        const size_t remaining = (maxSpriteBytes > currentTotal) ? (maxSpriteBytes - currentTotal) : 0;
        TryLoadPackSprite(fx, remaining);

        bool replaced = false;
        for (auto& existing : out) {
            if (existing.spec.id == fx.spec.id) {
                existing = std::move(fx);
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            out.push_back(std::move(fx));
        }
    }
}

}  // namespace

bool ProbeSpriteDims(const std::string& path, int& outW, int& outH) {
    outW = 0;
    outH = 0;
    if (EndsWithInsensitive(path, ".bmp")) {
        return ProbeBmpDims(path, outW, outH);
    }
#ifdef __3DS__
    if (EndsWithInsensitive(path, ".png")) {
        return ProbePngDims(path, outW, outH);
    }
#endif
    return false;
}

bool LoadSpriteRgba4444(const std::string& path, int& outW, int& outH, std::vector<uint16_t>& outPixels) {
    outW = 0;
    outH = 0;
    outPixels.clear();
    if (EndsWithInsensitive(path, ".bmp")) {
        return DecodeBmpRgba4444(path, outW, outH, outPixels);
    }
#ifdef __3DS__
    if (EndsWithInsensitive(path, ".png")) {
        return DecodePngRgba4444(path, outW, outH, outPixels);
    }
#endif
    return false;
}

std::vector<LoadedBackdropEffect> ScanBackdropEffects(
    std::string_view romfsRoot,
    std::string_view sdRoot,
    size_t maxSpriteBytes) {
    std::vector<LoadedBackdropEffect> out;

    // Seed built-ins in canonical display order first (overridable by romfs/SD files).
    for (auto& b : aura::LoadBuiltInBackdropEffects()) {
        LoadedBackdropEffect fx;
        fx.spec = std::move(b);
        fx.isBuiltIn = true;
        if (!romfsRoot.empty()) {
            fx.dirPath = std::string(romfsRoot) + "/" + fx.spec.id;
            const size_t used = ComputeTotalSpriteBytes(out);
            const size_t remaining = (maxSpriteBytes > used) ? (maxSpriteBytes - used) : 0;
            TryLoadPackSprite(fx, remaining);
        }
        out.push_back(std::move(fx));
    }

    ScanDirectoryPacks(romfsRoot, true, maxSpriteBytes, out);
    ScanDirectoryPacks(sdRoot, false, maxSpriteBytes, out);
    return out;
}

bool CommitStagedEffectBundleGen(
    const std::string& effectsRoot,
    const std::string& effectId,
    const std::string& stagingDir,
    const std::vector<StagedEffectSprite>& stagedSprites,
    std::string& outError) {

    outError.clear();
    if (!IsValidEffectId(effectId)) {
        outError = "Invalid effect ID";
        return false;
    }

    const std::string liveDir = effectsRoot + "/" + effectId;
    const std::string bakDir = effectsRoot + "/" + effectId + ".bak";
    const std::string stagedJsonPath = stagingDir + "/effect.json";

    if (!DirExists(stagingDir)) {
        outError = "Staged effect directory missing";
        return false;
    }

    std::string rawJson = ReadSmallFile(stagedJsonPath, kMaxEffectJsonBytes + 1);
    if (rawJson.empty() || rawJson.size() > kMaxEffectJsonBytes) {
        outError = "Staged effect.json missing or oversized";
        return false;
    }

    aura::BackdropEffectSpec spec;
    std::string parseErr;
    if (!aura::ParseBackdropEffectJson(rawJson, effectId, spec, &parseErr)) {
        outError = parseErr.empty() ? "Invalid effect.json" : parseErr;
        return false;
    }
    if (spec.id != effectId) {
        outError = "effect.json id mismatches bundle ID";
        return false;
    }

    // P1-12: Require every referenced sprite inside THIS staging generation and verify its SHA-256 manifest;
    // NEVER pull unverified or stale sprites from liveDir!
    for (const auto& layer : spec.layers) {
        if (layer.kind != aura::FxLayerKind::Particles || layer.shape != aura::FxParticleShape::Sprite) {
            continue;
        }
        if (layer.spriteFile.empty() || layer.spriteFile.find("__") != std::string::npos) {
            outError = "Effect sprite layer missing valid sprite filename";
            return false;
        }
        const std::string stagedSprite = stagingDir + "/" + layer.spriteFile;
        if (aura_fs_probe_file(stagedSprite.c_str()) != AURA_PROBE_REGULAR) {
            outError = "Missing referenced sprite in staged generation: " + layer.spriteFile;
            return false;
        }
        if (!stagedSprites.empty()) {
            const StagedEffectSprite* foundManifest = nullptr;
            for (const auto& ss : stagedSprites) {
                if (ss.filename == layer.spriteFile) {
                    foundManifest = &ss;
                    break;
                }
            }
            std::array<uint8_t, 32> actualSha{};
            std::array<uint8_t, 32> expectedSha{};
            uint64_t actualBytes = 0;
            if (!foundManifest ||
                !ParseHexSha256(foundManifest->sha256Hex, expectedSha) ||
                !ComputeFileSha256(stagedSprite, actualSha, actualBytes) ||
                !ConstantTimeEquals(actualSha.data(), expectedSha.data(), 32)) {
                outError = "Staged sprite failed SHA-256 manifest verification: " + layer.spriteFile;
                return false;
            }
        }

        int sw = 0, sh = 0;
        if (!ProbeSpriteDims(stagedSprite, sw, sh) ||
            sw <= 0 || sh <= 0 ||
            sw > aura::BackdropEffectSpec::kMaxSpriteDim ||
            sh > aura::BackdropEffectSpec::kMaxSpriteDim) {
            outError = "Sprite dimensions invalid or exceed 64x64";
            return false;
        }
        std::vector<uint16_t> spPx;
        if (!LoadSpriteRgba4444(stagedSprite, sw, sh, spPx)) {
            outError = "Sprite failed decode validation";
            return false;
        }
    }

    const bool hadLive = DirExists(liveDir);
    if (DirExists(bakDir)) {
        if (!hadLive) {
            outError = "Existing backup directory without live bundle — aborting swap";
            return false;
        }
        if (!RemoveDirRecursiveFx(bakDir)) {
            outError = "Failed removing stale effect backup directory";
            return false;
        }
    }

    if (hadLive) {
        if (std::rename(liveDir.c_str(), bakDir.c_str()) != 0) {
            outError = "Failed backing up existing effect directory";
            return false;
        }
    }

    if (std::rename(stagingDir.c_str(), liveDir.c_str()) != 0) {
        if (hadLive && DirExists(bakDir) && !DirExists(liveDir)) {
            (void)std::rename(bakDir.c_str(), liveDir.c_str());
        }
        outError = "Failed committing staged effect directory";
        return false;
    }

    // Re-open and validate live effect.json before retiring .bak.
    const std::string liveJson = ReadSmallFile(liveDir + "/effect.json", kMaxEffectJsonBytes + 1);
    aura::BackdropEffectSpec verifySpec;
    if (liveJson.empty() || liveJson.size() > kMaxEffectJsonBytes ||
        !aura::ParseBackdropEffectJson(liveJson, effectId, verifySpec) ||
        verifySpec.id != effectId) {
        const bool removedBadLive = RemoveDirRecursiveFx(liveDir);
        bool restoredBak = false;
        if (removedBadLive && hadLive && DirExists(bakDir)) {
            restoredBak = (std::rename(bakDir.c_str(), liveDir.c_str()) == 0);
        }
        outError = restoredBak
            ? "Post-commit effect.json verification failed (rolled back)"
            : "Post-commit effect.json verification failed (rollback incomplete)";
        return false;
    }

    if (DirExists(bakDir) && !RemoveDirRecursiveFx(bakDir)) {
        outError = "Committed effect bundle, but failed removing backup directory";
        return false;
    }
    return true;
}

bool CommitStagedEffectBundle(
    const std::string& effectsRoot,
    const std::string& effectId,
    std::string& outError) {

    return CommitStagedEffectBundleGen(
        effectsRoot,
        effectId,
        effectsRoot + "/.staging/" + effectId,
        {},
        outError);
}

}  // namespace aura3ds
