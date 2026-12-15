#pragma once

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace aura3ds {

enum class PushKind : uint8_t {
    Cia = 1,
    NdsRom = 2,
    ThemeJson = 3,
    CoverBmp = 4,
};

constexpr uint8_t kPushFlagAutoInstallDelete = 0x01;
constexpr size_t kPushHeaderSize = 20;
constexpr uint64_t kPushMaxPayloadBytes = 4ULL * 1024ULL * 1024ULL * 1024ULL;  // 4 GiB

struct PushHeader {
    PushKind kind = PushKind::Cia;
    uint8_t flags = 0;
    uint16_t nameLen = 0;
    uint64_t payloadSize = 0;
    uint32_t crc32 = 0;
};

inline uint32_t Crc32Update(uint32_t crc, const uint8_t* data, size_t len) {
    uint32_t c = ~crc;
    for (size_t i = 0; i < len; ++i) {
        c ^= static_cast<uint32_t>(data[i]);
        for (int b = 0; b < 8; ++b) {
            c = (c & 1u) ? ((c >> 1) ^ 0xEDB88320u) : (c >> 1);
        }
    }
    return ~c;
}

inline uint32_t Crc32Compute(const uint8_t* data, size_t len) {
    return Crc32Update(0u, data, len);
}

inline bool EncodePushHeader(const PushHeader& h, uint8_t out[kPushHeaderSize]) {
    if (h.nameLen == 0 || h.nameLen > 128 || h.payloadSize == 0 || h.payloadSize > kPushMaxPayloadBytes) {
        return false;
    }
    out[0] = 'A';
    out[1] = 'U';
    out[2] = 'R';
    out[3] = 'A';
    out[4] = static_cast<uint8_t>(h.kind);
    out[5] = h.flags;
    out[6] = static_cast<uint8_t>((h.nameLen >> 8) & 0xFF);
    out[7] = static_cast<uint8_t>(h.nameLen & 0xFF);
    for (int i = 0; i < 8; ++i) {
        out[8 + i] = static_cast<uint8_t>((h.payloadSize >> ((7 - i) * 8)) & 0xFF);
    }
    out[16] = static_cast<uint8_t>((h.crc32 >> 24) & 0xFF);
    out[17] = static_cast<uint8_t>((h.crc32 >> 16) & 0xFF);
    out[18] = static_cast<uint8_t>((h.crc32 >> 8) & 0xFF);
    out[19] = static_cast<uint8_t>(h.crc32 & 0xFF);
    return true;
}

inline bool DecodePushHeader(const uint8_t in[kPushHeaderSize], PushHeader& out) {
    if (in[0] != 'A' || in[1] != 'U' || in[2] != 'R' || in[3] != 'A') return false;
    uint8_t k = in[4];
    if (k < 1 || k > 4) return false;
    uint16_t nameLen = static_cast<uint16_t>((static_cast<uint16_t>(in[6]) << 8) | in[7]);
    if (nameLen == 0 || nameLen > 128) return false;

    uint64_t payloadSize = 0;
    for (int i = 0; i < 8; ++i) {
        payloadSize = (payloadSize << 8) | static_cast<uint64_t>(in[8 + i]);
    }
    if (payloadSize == 0 || payloadSize > kPushMaxPayloadBytes) return false;

    uint32_t crc = (static_cast<uint32_t>(in[16]) << 24) |
                   (static_cast<uint32_t>(in[17]) << 16) |
                   (static_cast<uint32_t>(in[18]) << 8) |
                   static_cast<uint32_t>(in[19]);

    out.kind = static_cast<PushKind>(k);
    out.flags = in[5];
    out.nameLen = nameLen;
    out.payloadSize = payloadSize;
    out.crc32 = crc;
    return true;
}

inline bool SanitizePushFilename(std::string_view raw, std::string& outSafe) {
    if (raw.empty() || raw.size() > 128) return false;
    if (raw.front() == '.') return false;
    if (raw.find("..") != std::string_view::npos) return false;

    std::string cleaned;
    cleaned.reserve(raw.size());
    for (unsigned char ch : raw) {
        if (ch < 32 || ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') {
            return false;
        }
        cleaned.push_back(static_cast<char>(ch));
    }
    outSafe = std::move(cleaned);
    return true;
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
        default:
            return {};
    }
}

}  // namespace aura3ds
