#include "aura3ds/backup_link.hpp"
#include <cassert>
#include <string>
int main() {
    using aura3ds::AllowBackupLink;
    const std::string id(32, 'f');
    const auto title = "Nintendo 3DS/" + id + "/" + id + "/title/00040000/123abc00/";
    assert(AllowBackupLink(title + "data", true));
    assert(AllowBackupLink(title + "data/00000001.sav", false));
    assert(!AllowBackupLink(title + "data/00000001.sav.bak", false));
    assert(!AllowBackupLink(title + "data/00000002.sav", false));
    assert(!AllowBackupLink(title + "content/00000001.app", false));
    assert(!AllowBackupLink("Nintendo 3DS/" + id + "/" + id + "/title/00040010/123abc00/data/00000001.sav", false));
    for (auto s : {"3ds/Checkpoint/saves/ABC Game/slot one/main", "Game.dsv", "nds/test.SAV",
                   "roms/nds/saves/test.sav2", "_aura/p/guest001/nds/test.sav1",
                   "_aura/p/guest001/3ds/000400001234abcd/save/data",
                   "_aura/p/guest001/3ds/1234abcd.meta.json",
                   "_aura/saves/abcd0012/ABCD_1234abcd/slot0/snapshot/game.sav"})
        assert(AllowBackupLink(s,false));
    for (auto s : {"", "3ds/Checkpoint/saves", "3ds/Checkpoint/saves/ABC Game/slot one",
                   "_aura/p/guest001/3ds", "_aura/saves/abcd0012/ABCD_1234abcd/slot0"})
        assert(AllowBackupLink(s,true) && !AllowBackupLink(s,false));
    for (auto s : {"_aura/library_index.bin","_aura/profiles/profiles.json", "_aura/p/guest001/profile.json",
                   "3ds/Checkpoint/extdata/game/a/main", "3ds/Checkpoint/saves/game/.partial/main",
                   "_aura/saves/guest001/ABCD_1234abcd/slot4/main", "_aura/p/../3ds/1234abcd/main",
                   "_aura/p/guest001/3ds/1234abcd.meta.json/data", "_aura/p/guest001/3ds/.quarantine/path",
                   "roms/file.nds", "roms/../../test.sav", "boot.firm", "Nintendo 3DS/private.sav",
                   "3ds/Checkpoint/saves/abc/save/../other", "3ds/Checkpoint/saves/test/a/evil\\x",
                   "3ds/Checkpoint/saves/test/a/evil:/x", "3ds/Checkpoint/saves/test/a/a//b"})
        assert(!AllowBackupLink(s,false));
}
