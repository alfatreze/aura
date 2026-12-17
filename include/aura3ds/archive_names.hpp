#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace aura3ds {
inline std::string Utf16ZToUtf8(const uint16_t* src, size_t maxUnits) {
    std::string out;
    for (size_t i = 0; i < maxUnits; ++i) {
        uint32_t cp = src[i];
        if (cp == 0) break;
        if (cp >= 0xD800u && cp <= 0xDBFFu && (i + 1) < maxUnits) {
            uint32_t lo = src[i + 1];
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                ++i;
            }
        }
        if (cp >= 0xD800u && cp <= 0xDFFFu) return {};
        if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return out;
}

inline std::vector<uint16_t> Utf8ToUtf16Z(std::string_view s) {
    std::vector<uint16_t> out;
    out.reserve(s.size() + 1);
    size_t i = 0;
    while (i < s.size()) {
        uint32_t cp = static_cast<unsigned char>(s[i]);
        if (cp < 0x80u) {
            ++i;
        } else if ((cp & 0xE0u) == 0xC0u && i + 1 < s.size()) {
            cp = ((cp & 0x1Fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
            i += 2;
        } else if ((cp & 0xF0u) == 0xE0u && i + 2 < s.size()) {
            cp = ((cp & 0x0Fu) << 12) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
            i += 3;
        } else if ((cp & 0xF8u) == 0xF0u && i + 3 < s.size()) {
            cp = ((cp & 0x07u) << 18) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(s[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(s[i + 3]) & 0x3Fu);
            i += 4;
        } else {
            cp = '?';
            ++i;
        }
        if (cp <= 0xFFFFu) {
            out.push_back(static_cast<uint16_t>(cp));
        } else {
            cp -= 0x10000u;
            out.push_back(static_cast<uint16_t>(0xD800u + (cp >> 10)));
            out.push_back(static_cast<uint16_t>(0xDC00u + (cp & 0x3FFu)));
        }
    }
    out.push_back(0);
    return out;
}

} // namespace aura3ds
