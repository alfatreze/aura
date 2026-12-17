#pragma once
#include <array>
#include <string_view>

namespace aura3ds {
// Only the application directories that Lens inventories, and the exact
// executable layouts used by homebrew::candidates. Call after stripping one
// transaction suffix. No homebrew permission extends into the save tree.
inline bool AllowHomebrewLink(std::string_view rel, bool directory, bool write) {
    using S = std::string_view;
    if (rel.empty() || rel.size() > 255 || (directory && write)) return false;
    std::array<S, 7> p{};
    size_t n = 0;
    for (;;) {
        const auto end = rel.find('/');
        const auto part = rel.substr(0, end);
        if (n == p.size() || part.empty() || part.front() == '.' ||
            part.back() == '.' || part.back() == ' ') return false;
        for (unsigned char c : part) {
            if (c < 32 || c == 127 || S("\\:*?\"<>|").find(c) != S::npos) return false;
        }
        p[n++] = part;
        if (end == S::npos) break;
        rel.remove_prefix(end + 1);
    }
    if (p[0] == "Nintendo 3DS") {
        if (!directory || write) return false;
        auto hex = [](S s, size_t length) {
            return s.size() == length && s.find_first_not_of("0123456789ABCDEFabcdef") == S::npos;
        };
        // List ID0, ID1, application IDs and installed content. Never read a title file.
        if (n == 1) return true;
        if (!hex(p[1], 32)) return false;
        if (n == 2) return true;
        if (!hex(p[2], 32) || p[3] != "title" || p[4] != "00040000") return false;
        return n == 5 || (n == 7 && hex(p[5], 8) && p[6] == "content");
    }
    if (n == 1 && p[0] == "boot.3dsx") return !directory && !write;
    if (p[0] != "3ds" && p[0] != "Homebrew" && p[0] != "cias" && p[0] != "cia") return false;
    if (directory) return n <= 2;
    if (n < 2 || n > 3 || p[0] == "cia") return false;
    const auto name = p[n-1];
    if (name.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-_.") != S::npos)
        return false;
    const auto dot = name.rfind('.');
    if (dot == S::npos || dot == 0) return false;
    const auto stem = name.substr(0, dot);
    const auto ext = name.substr(dot);
    if (stem.back() == '.' || (n == 3 && p[1] != stem)) return false;
    // Block reserved startup/maintenance files and long-name aliases.
    auto eq = [](S a, S b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            char c = a[i];
            if (c >= 'A' && c <= 'Z') c += 'a'-'A';
            if (c != b[i]) return false;
        }
        return true;
    };
    if (eq(stem, "boot") || eq(stem, "aura") || eq(stem, "sysupdater")) return false;
    if (p[0] == "cias") return n == 2 && ext == ".cia" && stem.find('-') != S::npos;
    return name.size() <= 110 && ((p[0] == "3ds" && ext == ".3dsx") ||
                                  (p[0] == "Homebrew" && ext == ".nds"));
}
} // namespace aura3ds
