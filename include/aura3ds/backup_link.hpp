#pragma once
#include <array>
#include <string_view>

namespace aura3ds {
// Read-only backup permissions, with no suffix stripping. Do not reuse for writes.
// Checkpoint and Aura save archives contain title-defined paths, so the complete
// folder may be read only below a validated title/slot boundary.
inline bool AllowBackupLink(std::string_view rel, bool directory) {
    using S = std::string_view;
    if (rel.empty()) return directory;
    if (rel.size() > 490) return false;
    std::array<S, 18> p{};
    size_t n = 0;
    for (;;) {
        const auto end = rel.find('/');
        const auto part = rel.substr(0, end);
        if (n == p.size() || part.empty() || part.size() > 250 ||
            part == "." || part == ".." || part.back() == '.' || part.back() == ' ') return false;
        for (unsigned char c : part)
            if (c < 32 || c == 127 || S("\\:*?\"<>|").find(c) != S::npos) return false;
        p[n++] = part;
        if (end == S::npos) break;
        rel.remove_prefix(end + 1);
    }
    auto hex = [](S s, size_t width) {
        return s.size() == width && s.find_first_not_of("0123456789ABCDEFabcdef") == S::npos;
    };
    auto normal = [](S s) {
        return !s.empty() && s.front() != '.' && !s.ends_with(".part") &&
               !s.ends_with(".tmp") && !s.ends_with(".bak");
    };
    if (p[0] == "Nintendo 3DS") {
        if (n == 1) return directory;
        if (!hex(p[1], 32)) return false;
        if (n == 2) return directory;
        if (!hex(p[2], 32)) return false;
        if (n == 3) return directory;
        if (p[3] != "title") return false;
        if (n == 4) return directory;
        if (p[4] != "00040000") return false;
        if (n == 5) return directory;
        if (!hex(p[5], 8)) return false;
        if (n == 6) return directory;
        if (p[6] != "data") return false;
        return directory ? n == 7 : n == 8 && p[7] == "00000001.sav";
    }
    if (p[0] == "3ds") {
        if (n == 1) return directory;
        if (p[1] != "Checkpoint") return false;
        if (n == 2) return directory;
        if (p[2] != "saves") return false;
        if (n == 3) return directory;
        if (!normal(p[3])) return false;
        if (n == 4) return directory;
        return normal(p[4]) && (directory || n > 5);
    }
    auto equal = [](S value, S folded) {
        if (value.size() != folded.size()) return false;
        for (size_t i = 0; i < value.size(); ++i) {
            char c = value[i];
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if (c != folded[i]) return false;
        }
        return true;
    };
    size_t base = 1;
    if (p[0] == "_aura") {
        if (n == 1) return directory;
        if (p[1] != "p" && p[1] != "saves") return false;
        if (n == 2) return directory;
        if (p[2].size() > 8 || p[2].find_first_not_of(
            "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != S::npos) return false;
        if (n == 3) return directory;
        if (p[1] == "saves") {
            if (p[3].size() != 13 || p[3][4] != '_' || !hex(p[3].substr(5), 8) ||
                p[3].substr(0, 4).find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ_abcdefghijklmnopqrstuvwxyz") != S::npos)
                return false;
            if (n == 4) return directory;
            return p[4].size() == 5 && p[4].starts_with("slot") &&
                   p[4][4] >= '0' && p[4][4] <= '3' && (directory || n > 5);
        }
        if (p[3] == "3ds") {
            if (n == 4) return directory;
            S title = p[4];
            const bool meta = title.ends_with(".meta.json");
            if (meta) title.remove_suffix(10);
            if (!hex(title, 8) && !hex(title, 16)) return false;
            return meta ? n == 5 && !directory : directory || n > 5;
        }
        if (p[3] != "nds") return false;
        base = 4;
    } else if (n == 1 && !directory) {
        base = 0;
    } else if (!equal(p[0], "rom") && !equal(p[0], "roms") && !equal(p[0], "games") &&
               !equal(p[0], "nds") && !equal(p[0], "saves")) return false;
    if (n > base + (directory ? 4 : 5)) return false;
    for (size_t i = base; i < n; ++i) if (!normal(p[i])) return false;
    if (directory) return true;
    if (n <= base) return false;
    const auto dot = p[n-1].rfind('.');
    if (dot == S::npos || dot == 0) return false;
    auto ext = p[n-1].substr(dot);
    return equal(ext, ".sav") || equal(ext, ".sav1") || equal(ext, ".sav2") ||
           equal(ext, ".sav3") || equal(ext, ".dsv");
}
} // namespace aura3ds
