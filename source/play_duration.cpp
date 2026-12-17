#include "aura3ds/play_duration.hpp"
#include "aura3ds/profile_store.hpp"
#include "aura/aura_atomic_fs.h"

#ifdef __3DS__
#include <3ds.h>
#include <3ds/services/ptmplays.h>

namespace aura3ds::duration {
namespace {
static_assert(PTMPLAYEVENT_APPLICATION_EXIT == 1 && PTMPLAYEVENT_JUMP_TO_APPLICATION == 4 &&
              PTMPLAYEVENT_SYSTEM_SHUTDOWN == 10 && PTMPLAYEVENT_USER_TIME_CHANGE_NEW_TIME == 12);
struct Plays {
    bool open = R_SUCCEEDED(ptmPlaysInit());
    ~Plays() { if (open) ptmPlaysExit(); }
};

std::string location(const std::string& root, const std::string& uid) {
    return JoinProfileSdPath(root, aura::ProfilePaths::ProfileDir(uid) + "/ptm.pending");
}

bool window(uint32_t& start, uint32_t& size) {
    s32 first, count;
    if (R_FAILED(PTMPLAYS_GetPlayHistoryStart(&first)) || R_FAILED(PTMPLAYS_GetPlayHistorySize(&count)) ||
        first < 0 || static_cast<uint32_t>(first) >= PTM_MAX_PLAY_EVENTS || count < 1 ||
        static_cast<uint32_t>(count) > PTM_MAX_PLAY_EVENTS) return false;
    start = first;
    size = count;
    return true;
}

// Keep the PTM buffer small on Old 3DS and never read unrelated historical sessions.
bool read(uint32_t index, uint32_t count, std::vector<Event>& events) {
    if (!count || count > maxEvents || index >= PTM_MAX_PLAY_EVENTS) return false;
    while (count) {
        PtmPlayEvent block[32]{};
        const auto n = std::min<uint32_t>({count, 32u, static_cast<uint32_t>(PTM_MAX_PLAY_EVENTS-index)});
        s32 end = 0;
        if (R_FAILED(PTMPLAYS_GetPlayHistory(&end, block, index, n)) || end < 0 ||
            static_cast<uint32_t>(end) % PTM_MAX_PLAY_EVENTS != (index+n) % PTM_MAX_PLAY_EVENTS) return false;
        for (uint32_t i = 0; i < n; ++i) {
            events.push_back({ptmGetPlayEventTitleId(block[i]), static_cast<uint32_t>(block[i].type),
                              static_cast<uint32_t>(block[i].minutesSince2000)});
        }
        count -= n;
        index = (index+n) % PTM_MAX_PLAY_EVENTS;
    }
    return true;
}
} // namespace

void arm(const std::string& root, const std::string& uid, const TitleEntry& game) {
    if (uid.empty() || uid.size() > 8 || aura::SanitizeProfileUid8(uid) != uid ||
        !game.playCount || game.mediaType != 1 || game.titleId >> 32 != 0x40000 ||
        (game.platform != PlatformKind::Ctr3ds && game.platform != PlatformKind::VirtualConsole)) return;
    Plays service;
    uint32_t first, count;
    u64 program = 0;
    if (!service.open || R_FAILED(APT_GetProgramID(&program)) || !window(first, count)) return;
    Anchor a{};
    a.index = (first+count-1) % PTM_MAX_PLAY_EVENTS;
    std::vector<Event> events;
    if (!read(a.index, 1, events)) return;
    a.source = events.front();
    if (a.source.title != program || (a.source.type != Launch && a.source.type != Jump)) return;
    a.armedMinute = static_cast<uint32_t>(osGetTime() / 60000ULL);
    a.title = game.titleId;
    a.launches = game.playCount;
    a.priorMinutes = game.playMinutes;
    std::memcpy(a.uid, uid.data(), uid.size());
    const auto path = location(root, uid);
    aura_atomic_write_bytes(path.c_str(), &a, sizeof(a));
}

bool reconcile(const std::string& root, aura::ProfilePlaytimeDoc& doc) {
    const auto path = location(root,doc.uid8);
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    Anchor a{};
    const bool valid = std::fread(&a, 1, sizeof(a), f) == sizeof(a) && std::fgetc(f) == EOF && !std::ferror(f);
    std::fclose(f);
    if (!valid || a.index >= PTM_MAX_PLAY_EVENTS || a.uid[8] || doc.uid8 != a.uid) return false;
    Plays service;
    uint32_t first, count;
    u64 program = 0;
    if (!service.open || R_FAILED(APT_GetProgramID(&program)) || program != a.source.title ||
        !window(first, count)) return false;
    const uint32_t offset = (a.index + PTM_MAX_PLAY_EVENTS - first) % PTM_MAX_PLAY_EVENTS;
    if (offset >= count) return false;
    std::vector<Event> events;
    if (!read(a.index, std::min<uint32_t>(count-offset,maxEvents), events)) return false;
    auto updated = doc;
    if (!apply(updated, a, events)) return false;
    const auto raw = aura::SerializeProfilePlaytimeJson(updated);
    const auto json = JoinProfileSdPath(root, aura::ProfilePaths::PlaytimePath(doc.uid8));
    if (raw.size() > 256u*1024u || !aura_atomic_write_bytes(json.c_str(), raw.data(), raw.size())) return false;
    doc = std::move(updated);
    std::remove(path.c_str());
    return true;
}
} // namespace aura3ds::duration
#endif
