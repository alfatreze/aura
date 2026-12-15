#pragma once

#include <array>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <sys/stat.h>

namespace aura3ds {

enum class PushKind : uint8_t {
    Cia = 1,
    NdsRom = 2,
    ThemeJson = 3,
    CoverBmp = 4,
    EffectJson = 5,
    EffectSprite = 6,
};

constexpr uint8_t kPushProtocolVersion = 2;
constexpr uint16_t kPushTcpPort = 5000;
constexpr uint16_t kPushUdpDiscoveryPort = 5001;
constexpr size_t kPushV2HeaderSize = 96;
constexpr uint64_t kPushMaxPayloadBytes = 0xFFFFFFFFULL;  // 4 GiB - 1 (FAT32 cap)
constexpr std::string_view kPushDiscoveryProbe = "AURA_DISCOVER_V2";

struct PushV2Header {
    uint8_t version = kPushProtocolVersion;
    PushKind kind = PushKind::Cia;
    uint16_t nameLen = 0;
    uint64_t payloadSize = 0;
    uint64_t titleId = 0;
    std::array<uint8_t, 8> nonce{};
    std::array<uint8_t, 32> payloadSha256{};
    std::array<uint8_t, 32> headerHmac{};
};

/// @brief Compact FIPS 180-4 SHA-256 implementation with zero heap allocations.
class Sha256 {
public:
    Sha256() { Init(); }

    void Init() {
        _state[0] = 0x6a09e667u;
        _state[1] = 0xbb67ae85u;
        _state[2] = 0x3c6ef372u;
        _state[3] = 0xa54ff53au;
        _state[4] = 0x510e527fu;
        _state[5] = 0x9b05688cu;
        _state[6] = 0x1f83d9abu;
        _state[7] = 0x5be0cd19u;
        _bitLen = 0;
        _bufLen = 0;
    }

    void Update(const void* data, size_t len) {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < len; ++i) {
            _buf[_bufLen++] = p[i];
            if (_bufLen == 64) {
                Transform(_buf);
                _bitLen += 512ULL;
                _bufLen = 0;
            }
        }
    }

    std::array<uint8_t, 32> Final() {
        size_t idx = _bufLen;
        uint64_t totalBits = _bitLen + static_cast<uint64_t>(_bufLen) * 8ULL;

        if (_bufLen < 56) {
            _buf[idx++] = 0x80;
            while (idx < 56) _buf[idx++] = 0x00;
        } else {
            _buf[idx++] = 0x80;
            while (idx < 64) _buf[idx++] = 0x00;
            Transform(_buf);
            std::memset(_buf, 0, 56);
        }

        for (int i = 0; i < 8; ++i) {
            _buf[56 + i] = static_cast<uint8_t>((totalBits >> ((7 - i) * 8)) & 0xFFu);
        }
        Transform(_buf);

        std::array<uint8_t, 32> out{};
        for (size_t i = 0; i < 8; ++i) {
            out[i * 4 + 0] = static_cast<uint8_t>((_state[i] >> 24) & 0xFFu);
            out[i * 4 + 1] = static_cast<uint8_t>((_state[i] >> 16) & 0xFFu);
            out[i * 4 + 2] = static_cast<uint8_t>((_state[i] >> 8) & 0xFFu);
            out[i * 4 + 3] = static_cast<uint8_t>(_state[i] & 0xFFu);
        }
        return out;
    }

private:
    uint32_t _state[8]{};
    uint64_t _bitLen = 0;
    uint8_t _buf[64]{};
    size_t _bufLen = 0;

    static constexpr uint32_t RotR(uint32_t v, uint32_t b) { return (v >> b) | (v << (32 - b)); }

    void Transform(const uint8_t block[64]) {
        static constexpr uint32_t kK[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
        };
        uint32_t m[64]{};
        for (int i = 0; i < 16; ++i) {
            m[i] = (static_cast<uint32_t>(block[i * 4]) << 24) |
                   (static_cast<uint32_t>(block[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(block[i * 4 + 2]) << 8) |
                   static_cast<uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = RotR(m[i - 15], 7) ^ RotR(m[i - 15], 18) ^ (m[i - 15] >> 3);
            uint32_t s1 = RotR(m[i - 2], 17) ^ RotR(m[i - 2], 19) ^ (m[i - 2] >> 10);
            m[i] = m[i - 16] + s0 + m[i - 7] + s1;
        }
        uint32_t a = _state[0], b = _state[1], c = _state[2], d = _state[3];
        uint32_t e = _state[4], f = _state[5], g = _state[6], h = _state[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = RotR(e, 6) ^ RotR(e, 11) ^ RotR(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = h + S1 + ch + kK[i] + m[i];
            uint32_t S0 = RotR(a, 2) ^ RotR(a, 13) ^ RotR(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;
            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        _state[0] += a; _state[1] += b; _state[2] += c; _state[3] += d;
        _state[4] += e; _state[5] += f; _state[6] += g; _state[7] += h;
    }
};

inline std::array<uint8_t, 32> Sha256Compute(const void* data, size_t len) {
    Sha256 ctx;
    if (len > 0) ctx.Update(data, len);
    return ctx.Final();
}

inline std::array<uint8_t, 32> HmacSha256(const uint8_t* key, size_t keyLen, const uint8_t* msg, size_t msgLen) {
    std::array<uint8_t, 64> keyBlock{};
    if (keyLen > 64) {
        auto hashed = Sha256Compute(key, keyLen);
        std::memcpy(keyBlock.data(), hashed.data(), 32);
    } else if (keyLen > 0) {
        std::memcpy(keyBlock.data(), key, keyLen);
    }

    std::array<uint8_t, 64> iPad{};
    std::array<uint8_t, 64> oPad{};
    for (size_t i = 0; i < 64; ++i) {
        iPad[i] = keyBlock[i] ^ 0x36u;
        oPad[i] = keyBlock[i] ^ 0x5cu;
    }

    Sha256 inner;
    inner.Update(iPad.data(), iPad.size());
    if (msgLen > 0) inner.Update(msg, msgLen);
    auto innerHash = inner.Final();

    Sha256 outer;
    outer.Update(oPad.data(), oPad.size());
    outer.Update(innerHash.data(), innerHash.size());
    return outer.Final();
}

inline bool ConstantTimeEquals(const uint8_t* a, const uint8_t* b, size_t len) {
    if (!a || !b) return false;
    volatile uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) {
        diff = static_cast<uint8_t>(diff | static_cast<uint8_t>(a[i] ^ b[i]));
    }
    return diff == 0;
}

inline std::string Sha256ToHex(const std::array<uint8_t, 32>& digest) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(64, '0');
    for (size_t i = 0; i < 32; ++i) {
        out[i * 2 + 0] = kHex[(digest[i] >> 4) & 0x0F];
        out[i * 2 + 1] = kHex[digest[i] & 0x0F];
    }
    return out;
}

inline bool ParseHexSha256(std::string_view hex, std::array<uint8_t, 32>& out) {
    if (hex.size() != 64) return false;
    auto nibble = [](char ch, uint8_t& v) -> bool {
        if (ch >= '0' && ch <= '9') { v = static_cast<uint8_t>(ch - '0'); return true; }
        if (ch >= 'a' && ch <= 'f') { v = static_cast<uint8_t>(ch - 'a' + 10); return true; }
        if (ch >= 'A' && ch <= 'F') { v = static_cast<uint8_t>(ch - 'A' + 10); return true; }
        return false;
    };
    for (size_t i = 0; i < 32; ++i) {
        uint8_t hi = 0, lo = 0;
        if (!nibble(hex[i * 2], hi) || !nibble(hex[i * 2 + 1], lo)) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

inline bool IsValidPairingCode(std::string_view code) {
    if (code.size() != 6) return false;
    for (char ch : code) {
        if (ch < '0' || ch > '9') return false;
    }
    return true;
}

inline std::array<uint8_t, 32> ComputePushV2HeaderHmac(
    const uint8_t prefix64[64],
    std::string_view safeName,
    std::string_view pairingCode) {

    std::array<uint8_t, 64 + 128> msg{};
    std::memcpy(msg.data(), prefix64, 64);
    size_t copyName = safeName.size() <= 128 ? safeName.size() : 128;
    if (copyName > 0) std::memcpy(msg.data() + 64, safeName.data(), copyName);

    return HmacSha256(
        reinterpret_cast<const uint8_t*>(pairingCode.data()),
        pairingCode.size(),
        msg.data(),
        64 + copyName);
}

inline bool EncodePushV2Header(
    const PushV2Header& h,
    std::string_view safeName,
    std::string_view pairingCode,
    uint8_t out[kPushV2HeaderSize]) {

    if (h.version != kPushProtocolVersion) return false;
    if (static_cast<uint8_t>(h.kind) < 1 || static_cast<uint8_t>(h.kind) > 6) return false;
    if (h.nameLen == 0 || h.nameLen > 128 || h.nameLen != safeName.size()) return false;
    if (h.payloadSize == 0 || h.payloadSize > kPushMaxPayloadBytes) return false;
    if (!IsValidPairingCode(pairingCode)) return false;

    out[0] = 'A';
    out[1] = 'U';
    out[2] = 'R';
    out[3] = 'A';
    out[4] = h.version;
    out[5] = static_cast<uint8_t>(h.kind);
    out[6] = static_cast<uint8_t>((h.nameLen >> 8) & 0xFFu);
    out[7] = static_cast<uint8_t>(h.nameLen & 0xFFu);
    for (int i = 0; i < 8; ++i) {
        out[8 + i] = static_cast<uint8_t>((h.payloadSize >> ((7 - i) * 8)) & 0xFFu);
    }
    for (int i = 0; i < 8; ++i) {
        out[16 + i] = static_cast<uint8_t>((h.titleId >> ((7 - i) * 8)) & 0xFFu);
    }
    std::memcpy(out + 24, h.nonce.data(), 8);
    std::memcpy(out + 32, h.payloadSha256.data(), 32);

    auto mac = ComputePushV2HeaderHmac(out, safeName, pairingCode);
    std::memcpy(out + 64, mac.data(), 32);
    return true;
}

inline bool DecodePushV2Header(const uint8_t in[kPushV2HeaderSize], PushV2Header& out) {
    if (in[0] != 'A' || in[1] != 'U' || in[2] != 'R' || in[3] != 'A') return false;
    if (in[4] != kPushProtocolVersion) return false;
    uint8_t k = in[5];
    if (k < 1 || k > 6) return false;

    uint16_t nameLen = static_cast<uint16_t>((static_cast<uint16_t>(in[6]) << 8) | in[7]);
    if (nameLen == 0 || nameLen > 128) return false;

    uint64_t payloadSize = 0;
    for (int i = 0; i < 8; ++i) {
        payloadSize = (payloadSize << 8) | static_cast<uint64_t>(in[8 + i]);
    }
    if (payloadSize == 0 || payloadSize > kPushMaxPayloadBytes) return false;

    uint64_t titleId = 0;
    for (int i = 0; i < 8; ++i) {
        titleId = (titleId << 8) | static_cast<uint64_t>(in[16 + i]);
    }

    out.version = in[4];
    out.kind = static_cast<PushKind>(k);
    out.nameLen = nameLen;
    out.payloadSize = payloadSize;
    out.titleId = titleId;
    std::memcpy(out.nonce.data(), in + 24, 8);
    std::memcpy(out.payloadSha256.data(), in + 32, 32);
    std::memcpy(out.headerHmac.data(), in + 64, 32);
    return true;
}

inline bool VerifyPushV2Hmac(
    const uint8_t rawHeader[kPushV2HeaderSize],
    std::string_view safeName,
    std::string_view pairingCode) {

    if (!IsValidPairingCode(pairingCode)) return false;
    PushV2Header decoded{};
    if (!DecodePushV2Header(rawHeader, decoded)) return false;
    if (safeName.size() != decoded.nameLen) return false;

    auto expected = ComputePushV2HeaderHmac(rawHeader, safeName, pairingCode);
    return ConstantTimeEquals(expected.data(), decoded.headerHmac.data(), 32);
}

inline bool SanitizePushFilename(std::string_view raw, std::string& outSafe) {
    if (raw.empty() || raw.size() > 128) return false;
    if (raw.front() == '.' || raw.back() == '.' || raw.back() == ' ') return false;
    if (raw.find("..") != std::string_view::npos) return false;

    std::string cleaned;
    cleaned.reserve(raw.size());
    for (unsigned char ch : raw) {
        if (ch < 32 || ch >= 127 || ch == '/' || ch == '\\' || ch == ':' || ch == '*' ||
            ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') {
            return false;
        }
        cleaned.push_back(static_cast<char>(ch));
    }

    // Reject Windows / FAT reserved device stems (CON, PRN, AUX, NUL, COM1..9, LPT1..9).
    size_t dot = cleaned.find('.');
    std::string_view stem = (dot == std::string::npos)
        ? std::string_view(cleaned)
        : std::string_view(cleaned).substr(0, dot);
    std::string upperStem;
    upperStem.reserve(stem.size());
    for (char ch : stem) {
        upperStem.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
    }
    if (upperStem == "CON" || upperStem == "PRN" || upperStem == "AUX" || upperStem == "NUL") {
        return false;
    }
    if (upperStem.size() == 4 && upperStem[3] >= '1' && upperStem[3] <= '9') {
        if (upperStem.rfind("COM", 0) == 0 || upperStem.rfind("LPT", 0) == 0) {
            return false;
        }
    }

    outSafe = std::move(cleaned);
    return true;
}

inline std::string SanitizeEffectIdSlug(std::string_view raw) {
    std::string out;
    out.reserve(std::min<size_t>(raw.size(), 40));
    for (char c : raw) {
        if (out.size() >= 40) break;
        unsigned char uc = static_cast<unsigned char>(c);
        if (std::isalnum(uc)) {
            out.push_back(static_cast<char>(std::tolower(uc)));
        } else if ((c == '-' || c == '_') && !out.empty()) {
            out.push_back(c);
        }
    }
    while (!out.empty() && (out.back() == '-' || out.back() == '_')) out.pop_back();
    return out.empty() ? std::string("custom") : out;
}

inline std::string ResolvePushDestination(PushKind kind, std::string_view safeName) {
    switch (kind) {
        case PushKind::Cia:
            return std::string("sdmc:/cias/") + std::string(safeName);
        case PushKind::NdsRom:
            return std::string("sdmc:/roms/nds/") + std::string(safeName);
        case PushKind::ThemeJson: {
            std::string stem(safeName);
            size_t dot = stem.find_last_of('.');
            if (dot != std::string::npos) stem = stem.substr(0, dot);
            if (stem.empty()) stem = "custom";
            return std::string("sdmc:/_aura/themes/") + stem + "/theme.json";
        }
        case PushKind::CoverBmp:
            return std::string("sdmc:/_aura/covers/nds/") + std::string(safeName);
        case PushKind::EffectJson: {
            std::string stem(safeName);
            size_t dot = stem.find_last_of('.');
            if (dot != std::string::npos) stem = stem.substr(0, dot);
            size_t sep = stem.find("__");
            if (sep != std::string::npos) stem = stem.substr(0, sep);
            return std::string("sdmc:/_aura/effects/") + SanitizeEffectIdSlug(stem) + "/effect.json";
        }
        case PushKind::EffectSprite: {
            size_t sep = safeName.find("__");
            std::string idSlug = (sep != std::string_view::npos)
                ? SanitizeEffectIdSlug(safeName.substr(0, sep))
                : std::string("custom");
            std::string filePart = (sep != std::string_view::npos)
                ? std::string(safeName.substr(sep + 2))
                : std::string(safeName);
            if (filePart.empty()) filePart = "sprite.png";
            return std::string("sdmc:/_aura/effects/") + idSlug + "/" + filePart;
        }
        default:
            return {};
    }
}

/// @brief Commits a verified .part file to destPath; refuses silent overwrite unless allowReplace is true (approved packs).
inline bool SafeCommitPartFile(
    const std::string& partPath,
    const std::string& destPath,
    std::string& outError,
    bool allowReplace = false) {
    struct stat st{};
    if (stat(destPath.c_str(), &st) == 0) {
        if (!allowReplace) {
            outError = "Destination file already exists (refusing overwrite)";
            return false;
        }
        std::remove(destPath.c_str());
    }
    if (std::rename(partPath.c_str(), destPath.c_str()) != 0) {
        outError = "Failed committing .part file";
        return false;
    }
    return true;
}

inline bool ParseDiscoveryProbe(const uint8_t* data, size_t len) {
    if (!data || len < kPushDiscoveryProbe.size()) return false;
    return std::memcmp(data, kPushDiscoveryProbe.data(), kPushDiscoveryProbe.size()) == 0;
}

inline std::string FormatDiscoveryReply(std::string_view ip, uint16_t tcpPort, std::string_view modelLabel) {
    return std::string("AURA2|") + std::string(ip) + "|" + std::to_string(tcpPort) + "|" + std::string(modelLabel);
}

/// @brief Fixed-size ring buffer rejecting replayed Push v2 nonces within the active session.
class PushNonceGuard {
public:
    static constexpr size_t kCapacity = 32;

    void Reset() {
        _count = 0;
        _next = 0;
    }

    bool CheckAndRecord(const std::array<uint8_t, 8>& nonce) {
        size_t limit = (_count < kCapacity) ? _count : kCapacity;
        for (size_t i = 0; i < limit; ++i) {
            if (ConstantTimeEquals(_ring[i].data(), nonce.data(), 8)) {
                return false;
            }
        }
        _ring[_next] = nonce;
        _next = (_next + 1) % kCapacity;
        if (_count < kCapacity) ++_count;
        return true;
    }

private:
    std::array<std::array<uint8_t, 8>, kCapacity> _ring{};
    size_t _count = 0;
    size_t _next = 0;
};

}  // namespace aura3ds
