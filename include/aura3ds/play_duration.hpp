#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <vector>
#include "aura/profile_state_format.hpp"
#include "aura/metadata.hpp"
#include "aura3ds/types.hpp"

namespace aura3ds::duration {

// Values mirror libctru's PtmPlayEventType. Never infer a game's ending from the
// time Aura next starts. Only count observed, foreground, open-lid intervals.
enum EventKind : uint32_t {
    Launch = 0, Exit, AppletLaunch, AppletExit, Jump, Leave, JumpApplet, LeaveApplet,
    LidClose, LidOpen, Shutdown, OldTime, NewTime
};
struct Event { uint64_t title; uint32_t type, minute; };
struct Anchor {
    Event source;
    uint64_t title;
    uint32_t index, armedMinute, launches, priorMinutes;
    char uid[9];
};
constexpr uint32_t maxMinutes = 24 * 60;
constexpr size_t maxEvents = 512;

inline bool same(const Event& a, const Event& b) {
    return a.title == b.title && a.type == b.type && a.minute == b.minute;
}

inline uint32_t measuredMinutes(const Anchor& a, std::span<const Event> events) {
    if (events.size() < 4 || events.size() > maxEvents || !same(a.source, events.front()) ||
        !a.title || a.title == a.source.title || !a.source.title ||
        (a.source.type != Launch && a.source.type != Jump) ||
        a.source.minute > a.armedMinute) return 0;
    bool sourceExited = false, started = false, foreground = false, lidOpen = true;
    uint32_t last = a.armedMinute, minutes = 0;
    for (const Event& e : events.subspan(1)) {
        if (e.minute < last || e.minute - a.armedMinute > maxMinutes || e.type >= Shutdown) return 0;
        if (!started) {
            // The very next application after Aura must be the one we armed.
            if (e.minute - a.armedMinute > 2) return 0;
            if (e.type == Exit && e.title == a.source.title && !sourceExited) sourceExited = true;
            else if (e.type == Launch && sourceExited && e.title == a.title) {
                started = foreground = true;
            } else if (e.type != Leave || e.title != a.source.title || sourceExited) return 0;
        } else {
            if (foreground && lidOpen) minutes += e.minute - last;
            switch (e.type) {
                case Exit: return e.title == a.title ? minutes : 0;
                case Jump:
                case Leave:
                    if (e.title != a.title) return 0;
                    foreground = e.type == Jump;
                    break;
                case AppletLaunch: case JumpApplet: case AppletExit: case LeaveApplet:
                    // Resume only on an explicit return to this title.
                    foreground = false;
                    break;
                case LidClose: lidOpen = false; break;
                case LidOpen: lidOpen = true; break;
                default: return 0;
            }
        }
        last = e.minute;
    }
    return 0;
}

inline bool apply(aura::ProfilePlaytimeDoc& doc, const Anchor& a, std::span<const Event> events) {
    if (a.uid[8] != 0 || !a.uid[0] || doc.uid8 != a.uid || !a.launches) return false;
    const auto key = aura::FormatTitleIdHex(a.title);
    const auto minutes = measuredMinutes(a, events);
    if (!minutes || a.priorMinutes > INT32_MAX - minutes) return false;
    char sid[96]{};
    std::snprintf(sid, sizeof(sid), "ptm-%s-%lu-%lu-%lu", key.c_str(),
        static_cast<unsigned long>(a.index), static_cast<unsigned long>(a.armedMinute),
        static_cast<unsigned long>(a.launches));
    auto& applied = doc.appliedSessions;
    if (std::find(applied.begin(), applied.end(), sid) != applied.end()) return false;
    auto* entry = static_cast<aura::ProfilePlaytimeEntry*>(nullptr);
    for (auto& row : doc.entries) {
        if (row.id != key) continue;
        if (entry || row.playCount != a.launches || row.playMinutes != a.priorMinutes) return false;
        entry = &row;
    }
    if (!entry) return false;
    entry->playMinutes += minutes; // Launch count was recorded at handoff.
    applied.emplace_back(sid);
    while (applied.size() > doc.kMaxAppliedSessions) applied.erase(applied.begin());
    return true;
}

#ifdef __3DS__
void arm(const std::string& root, const std::string& uid, const TitleEntry& game);
bool reconcile(const std::string& root, aura::ProfilePlaytimeDoc& doc);
#endif
} // namespace aura3ds::duration
