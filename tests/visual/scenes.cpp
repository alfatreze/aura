// SPDX-License-Identifier: Apache-2.0
// Keep all shared state and controller headers in host mode. Only the renderer
// translation unit uses the handheld implementation with a test graphics driver.
#include "aura3ds/state.hpp"
#include "aura3ds/logger.hpp"
#define __3DS__ 1
#include "../../source/renderer.cpp"
#undef __3DS__

namespace aura3ds {
// Deterministic cache misses exercise the production monogram/portrait fallbacks.
void GpuIconCache::SetMaxEntries(size_t) {}
void GpuIconCache::FlushPendingDeletes() {}
void GpuIconCache::Clear() {}
void GpuIconCache::InvalidateCoverMisses() {}
bool GpuIconCache::GetOrUpload(uint64_t,const std::vector<uint8_t>&,C2D_Image&) { return false; }
bool GpuIconCache::GetOrUploadRgb565_32(uint64_t,const uint16_t*,C2D_Image&) { return false; }
bool GpuIconCache::GetOrUploadRgb565_128(uint64_t,const uint16_t*,int,int,C2D_Image&) { return false; }
bool GpuIconCache::GetOrUploadSprite64(uint64_t,const uint16_t*,int,int,C2D_Image&) { return false; }
bool GpuIconCache::GetOrLoadSdCover(uint64_t,const std::string&,uint64_t,C2D_Image&) { return false; }
}

namespace {
using namespace aura3ds;
void expect(bool pass, const char* message) {
    if (!pass) throw std::runtime_error(message);
}
void snapshot(const char* label, AuraRenderer& r, AuraController& c) {
    std::printf("scene %s\n", label);
    r.RenderFrame(c);
}
void run() {
    AuraRenderer r;
    expect(r.Init(),"renderer initialization");
    AuraController c;
    auto& st = c.State();
    st.slider3d = 0;
    st.floatTimeSec = 1.25f;
    st.clockHour = 14;
    st.clockMin = 52;
    c.SetLibrary({});
    snapshot("empty",r,c);
    r.HandleBottomTap(c,283,217);
    expect(st.view == AppView::HomeGrid && !st.pendingLaunch,"empty drawer should be disabled");

    std::vector<TitleEntry> titles(351);
    for (size_t i=0; i<titles.size(); ++i) {
        auto& t = titles[i];
        t.titleId = 0x0004000000000000ULL+i;
        t.name = std::string(1,'A'+(i%26)) + " · Test " + std::to_string(i+1);
        t.publisher = "Paper Sky Studio";
        t.coverAccent = aura::ProfileAvatarPresetColor(i%12);
    }
    titles.back().name = "Étoiles & marées · The extraordinarily long mountain expedition";
    titles.back().favorite = true;
    titles.back().playCount = 17;
    c.SetLibrary(std::move(titles));
    c.MoveSelection(-1);
    expect(st.selectedFilteredIdx == 350,"last game");
    snapshot("long-library",r,c);
    r.HandleBottomTap(c,262,172);
    expect(st.selectedFilteredIdx == 350 && !st.pendingLaunch,"empty final cell must ignore taps");
    r.HandleBottomTap(c,46,172);
    expect(st.selectedFilteredIdx == 348 && !st.pendingLaunch,"last-row hit testing");
    c.SetSearchQuery("missing");
    snapshot("no-matches",r,c);
    r.HandleBottomTap(c,68,218);
    expect(st.searchQuery.empty() && c.SelectedTitle() && !st.pendingLaunch,"show all instead of launching");

    // Let transient search feedback expire before the next scene.
    st.toastText.clear();
    st.toastFrames = 0;
    auto people = st.profilesManifest;
    for (size_t i=1; i<8; ++i) {
        auto player = aura::DefaultOwnerProfile();
        player.isOwner = false;
        player.uid8 = "player0"+std::to_string(i);
        player.displayName = i==7 ? "Étoile-Watercolour" : "Pilot "+std::to_string(i);
        if (i==7) player.pinCombo = "ABXY";
        player.accentColor = aura::ProfileAvatarPresetColor(i);
        people.profiles.push_back(player);
    }
    c.LoadProfiles(people);
    r.HandleBottomTap(c,42,15);
    expect(st.view == AppView::ProfilePicker,"open player picker");
    st.profilePickerCursor = 7;
    st.settings.highContrast = true;
    snapshot("profiles",r,c);
    r.HandleBottomTap(c,224,171);
    expect(st.pinPromptOpen && st.pendingPinUid8 == "player07","open PIN for selected player");
    r.HandleBottomTap(c,176,149);
    r.HandleBottomTap(c,208,149);
    expect(st.pinEntryBuffer == "AB","touch PIN order");
    snapshot("pin",r,c);
    r.HandleBottomTap(c,15,12);
    expect(st.pinPromptOpen && st.pinEntryBuffer=="AB","PIN consumes background touches");
    r.HandleBottomTap(c,94,186);
    expect(st.pinPromptOpen && st.pinEntryBuffer.empty(),"clear PIN");
    r.HandleBottomTap(c,226,186);
    expect(!st.pinPromptOpen && st.profilesManifest.activeUid == "owner001","cancel PIN without changing player");

    st.settings.highContrast = false;
    c.OpenView(AppView::QuarantinePicker);
    st.quarantinedSaves.push_back({"","0004000000000000",st.library[0].titleId,"2026-12-01"});
    r.HandleBottomTap(c,239,52);
    expect(st.quarantineProfileCursor==1 && !st.requestResolveQuarantine,
           "selecting a recipient must not write a save");
    snapshot("save-recovery",r,c);
    r.HandleBottomTap(c,13,215);
    r.HandleBottomTap(c,306,215);
    r.HandleBottomTap(c,160,230);
    expect(!st.requestResolveQuarantine,"touch outside assign button");
    r.HandleBottomTap(c,160,215);
    expect(st.requestResolveQuarantine && st.resolveQuarantineUid=="player01","assign to chosen player");

    AuraController installer;
    installer.State().slider3d = 0;
    installer.OpenView(AppView::AuraInstaller);
    installer.State().pendingRecoveryTitles = {123,456};
    snapshot("install-recovery",r,installer);
    for (auto [x,y] : {std::pair{11,45},{308,45},{160,33},{160,56}}) {
        r.HandleBottomTap(installer,x,y);
        expect(!installer.State().requestClearPendingRecovery,"tap outside interrupted import banner");
    }
    r.HandleBottomTap(installer,160,45);
    expect(installer.State().requestClearPendingRecovery,"clear within interrupted import banner");

    std::puts("scene update-review");
    r.RenderBootSplash("DEV 4 -> DEV 5","Review this signed update. Keep your console connected to power.");
}
}
int main() {
    try { run(); }
    catch (const std::exception& e) { std::fprintf(stderr,"Visual fixture failed: %s\n",e.what()); return 1; }
    return 0;
}
