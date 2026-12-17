#include "aura3ds/homebrew_link.hpp"
#include <cassert>
int main() {
    using aura3ds::AllowHomebrewLink;
    for (auto s : {"3ds/demo/demo.3dsx", "3ds/My-App.3dsx", "Homebrew/item.nds",
                   "Homebrew/item/item.nds", "cias/demo-1.cia"}) {
        assert(AllowHomebrewLink(s,false,true));
        assert(AllowHomebrewLink(s,false,false));
        assert(!AllowHomebrewLink(s,true,true));
    }
    for (auto s : {"boot.3dsx","3ds/App/other.3dsx","3ds/BOOT.3dsx","3ds/Aura/Aura.3dsx",
                   "cias/../a.cia","3ds/../../boot.firm","3ds/ABCD~1.3dsx","3ds/.. /a.3dsx",
                   "3ds/.demo.3dsx","3ds//demo.3dsx","_aura/saves/p.nds","Homebrew/test.sav",
                   "3ds/a.3dsx.lens-part","3ds/demo\\dir.3dsx","/3ds/test.3dsx","Nintendo 3DS/Anything"}) {
        assert(!AllowHomebrewLink(s,false,true));
    }
    assert(AllowHomebrewLink("boot.3dsx",false,false));
    assert(AllowHomebrewLink("Nintendo 3DS/0123456789abcdef0123456789abcdef/0123456789abcdef0123456789abcdef/title/00040000/1234abcd/content",true,false));
    assert(!AllowHomebrewLink("Nintendo 3DS/0123456789abcdef0123456789abcdef/0123456789abcdef0123456789abcdef/title/00040000/1234abcd/data",true,false));
    assert(!AllowHomebrewLink("Nintendo 3DS/0123456789abcdef0123456789abcdef",false,false));
}
