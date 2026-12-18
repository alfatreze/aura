#include "aura3ds/ds_launch.hpp"
#include "aura3ds/title_scanner.hpp"
#include "aura3ds/state.hpp"
#include "aura/aura_atomic_fs.h"
#include "aura/aura_resolve_save.h"
#include "aura/nds_bootstrap_tx.hpp"
#include "aura3ds/profile_store.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <cstdio>
#include <sstream>
#include <sys/stat.h>

namespace aura3ds {

AuraController::AuraController() {
    if (_state.profilesManifest.profiles.empty()) {
        _state.profilesManifest.profiles.push_back(aura::DefaultOwnerProfile());
    }
    if (_state.profilesManifest.activeUid.empty()) {
        _state.profilesManifest.activeUid = _state.profilesManifest.profiles[0].uid8;
    }
}

void AuraController::LoadProfiles(const aura::ProfilesManifest& manifest) {
    _state.profilesManifest = manifest;
    _state.profilesManifest.schemaVersion = aura::ProfilesManifest::kSchemaVersion;
    if (_state.profilesManifest.profiles.empty()) {
        _state.profilesManifest.profiles.push_back(aura::DefaultOwnerProfile());
    }
    for (auto& p : _state.profilesManifest.profiles) {
        aura::ClampUserProfile(p);
    }

    size_t activeIdx = 0;
    bool found = false;
    std::string cleanActive = aura::SanitizeProfileUid8(_state.profilesManifest.activeUid);
    for (size_t i = 0; i < _state.profilesManifest.profiles.size(); ++i) {
        if (_state.profilesManifest.profiles[i].uid8 == cleanActive) {
            activeIdx = i;
            found = true;
            break;
        }
    }
    if (!found) {
        _state.profilesManifest.activeUid = _state.profilesManifest.profiles[0].uid8;
    } else {
        _state.profilesManifest.activeUid = cleanActive;
    }
    _state.profilePickerCursor = activeIdx;

    const aura::UserProfile& active = ActiveProfile();
    _state.settings.themeId = active.themeId;
    _state.settings.backdropFxId = active.backdropFxId;
    if (auto th = aura::FindCanonicalTheme(active.themeId)) {
        _state.theme = *th;
        _state.settings.darkModeOverride = 0;
    }
}

bool AuraController::ApplyBootProfilePolicy() {
    if (_state.profilesManifest.profiles.size() > 1 && _state.profilesManifest.showBootPicker) {
        OpenView(AppView::ProfilePicker);
        return true;
    }
    return false;
}

const aura::UserProfile& AuraController::ActiveProfile() const {
    for (const auto& p : _state.profilesManifest.profiles) {
        if (p.uid8 == _state.profilesManifest.activeUid) {
            return p;
        }
    }
    return _state.profilesManifest.profiles[0];
}

aura::UserProfile& AuraController::ActiveProfileMutable() {
    if (_state.profilesManifest.profiles.empty()) {
        _state.profilesManifest.profiles.push_back(aura::DefaultOwnerProfile());
        _state.profilesManifest.activeUid = _state.profilesManifest.profiles[0].uid8;
    }
    for (auto& p : _state.profilesManifest.profiles) {
        if (p.uid8 == _state.profilesManifest.activeUid) {
            return p;
        }
    }
    _state.profilesManifest.activeUid = _state.profilesManifest.profiles[0].uid8;
    return _state.profilesManifest.profiles[0];
}

const aura::UserProfile* AuraController::FindProfile(const std::string& uid8) const {
    for (const auto& p : _state.profilesManifest.profiles) {
        if (p.uid8 == uid8) return &p;
    }
    std::string clean = aura::SanitizeProfileUid8(uid8);
    for (const auto& p : _state.profilesManifest.profiles) {
        if (p.uid8 == clean) return &p;
    }
    return nullptr;
}

std::string AuraController::NextProfileUid8() const {
    if (_state.profilesManifest.profiles.size() < 2) return {};
    const std::string& activeUid = ActiveProfile().uid8;
    size_t idx = 0;
    for (size_t i = 0; i < _state.profilesManifest.profiles.size(); ++i) {
        if (_state.profilesManifest.profiles[i].uid8 == activeUid) {
            idx = i;
            break;
        }
    }
    size_t nextIdx = (idx + 1) % _state.profilesManifest.profiles.size();
    return _state.profilesManifest.profiles[nextIdx].uid8;
}

bool AuraController::SwitchActiveProfile(const std::string& uid8, const std::string& pinAttempt) {
    if (_state.profilesManifestCorrupt) {
        ShowToast("profiles.json corrupt — profile switching & writes disabled");
        return false;
    }
    const aura::UserProfile* targetPtr = FindProfile(uid8);
    if (!targetPtr) {
        ShowToast("Profile not found");
        return false;
    }
    const aura::UserProfile target = *targetPtr;

    if (!aura::VerifyKidLockPin(target, pinAttempt)) {
        _state.pinEntryBuffer.clear();
        ShowToast("Incorrect Kid-Lock PIN (convenience control — clearable locally)");
        return false;
    }

    const aura::UserProfile oldActive = ActiveProfile();
    const bool changingUser = (oldActive.uid8 != target.uid8);

    if (changingUser && !_state.profileSdRoot.empty() && !_state.libraryIsDemo && !_state.libraryScanFailed) {
        if ((_state.favoritesOverlayLoaded && !SaveProfileFavorites(
                _state.profileSdRoot, oldActive.uid8, oldActive.isOwner, _state.library)) ||
            (_state.playtimeOverlayLoaded && !SaveProfilePlaytime(
                _state.profileSdRoot, oldActive.uid8, _state.library))) {
            ShowToast("Could not save your profile. Check the SD card.");
            return false;
        }
    }

    // Commit the active player before switching the visible theme, library and save destination.
    // On a failed write the previous profile remains fully active and the PIN can be retried.
    if (changingUser && !_state.profileSdRoot.empty()) {
        auto updated = _state.profilesManifest;
        updated.activeUid = target.uid8;
        if (!SaveProfilesManifest(_state.profileSdRoot, updated)) {
            ShowToast("Could not switch profiles. Check your SD card.");
            return false;
        }
        _state.requestSaveProfiles = false;
    }
    _state.profilesManifest.activeUid = target.uid8;
    for (size_t i = 0; i < _state.profilesManifest.profiles.size(); ++i) {
        if (_state.profilesManifest.profiles[i].uid8 == target.uid8) {
            _state.profilePickerCursor = i;
            break;
        }
    }

    _state.settings.themeId = target.themeId;
    _state.settings.backdropFxId = target.backdropFxId;
    if (auto th = aura::FindCanonicalTheme(target.themeId)) {
        _state.theme = *th;
        _state.settings.darkModeOverride = 0;
    }

    if (changingUser && !_state.profileSdRoot.empty()) {
        _state.favoritesOverlayLoaded = LoadProfileFavorites(_state.profileSdRoot, target.uid8, target.isOwner, _state.library);
        if (!_state.favoritesOverlayLoaded) {
            for (auto& t : _state.library) t.favorite = false;
        }
        _state.playtimeOverlayLoaded = LoadProfilePlaytime(_state.profileSdRoot, target.uid8, _state.library);
        if (!_state.playtimeOverlayLoaded) {
            for (auto& t : _state.library) {
                t.playCount = 0;
                t.playMinutes = 0;
            }
        }
        RebuildFilter();
    }

    _state.pinPromptOpen = false;
    _state.pinSetupMode = false;
    _state.pendingPinUid8.clear();
    _state.pinEntryBuffer.clear();
    if (changingUser && _state.profileSdRoot.empty()) _state.requestSaveProfiles = true;
    _state.requestRefreshCtrSaveInfo = true;
    if (!_state.favoritesOverlayLoaded || !_state.playtimeOverlayLoaded)
        ShowToast("Switched to " + target.displayName + ". Some profile data could not be read.");
    else ShowToast("Switched to " + target.displayName);
    return true;
}

bool AuraController::BeginSwitchOrPinPrompt(const std::string& uid8) {
    const aura::UserProfile* target = FindProfile(uid8);
    if (!target) return false;
    if (target->pinCombo.empty()) {
        bool ok = SwitchActiveProfile(target->uid8);
        if (ok && _state.view == AppView::ProfilePicker) {
            _state.view = _state.returnView;
        }
        return ok;
    }
    _state.pendingPinUid8 = target->uid8;
    _state.pinEntryBuffer.clear();
    _state.pinSetupMode = false;
    _state.pinPromptOpen = true;
    return true;
}

bool AuraController::BeginSetPinPrompt(const std::string& uid8) {
    const aura::UserProfile* target = FindProfile(uid8);
    if (!target) return false;
    _state.pendingPinUid8 = target->uid8;
    _state.pinEntryBuffer.clear();
    _state.pinSetupMode = true;
    _state.pinPromptOpen = true;
    ShowToast("Set Kid-Lock PIN (convenience only — clearable locally)");
    return true;
}

bool AuraController::ClearProfilePin(const std::string& uid8) {
    if (_state.profilesManifestCorrupt) {
        ShowToast("profiles.json corrupt — cannot modify profile");
        return false;
    }
    for (auto& p : _state.profilesManifest.profiles) {
        if (p.uid8 == uid8) {
            if (p.pinCombo.empty()) return false;
            p.pinCombo.clear();
            _state.requestSaveProfiles = true;
            ShowToast("Cleared Kid-Lock PIN (local convenience control)");
            return true;
        }
    }
    return false;
}

bool AuraController::PushPinInput(char keyChar) {
    if (!_state.pinPromptOpen) return false;
    char up = static_cast<char>(std::toupper(static_cast<unsigned char>(keyChar)));
    if (up != 'U' && up != 'D' && up != 'L' && up != 'R' &&
        up != 'A' && up != 'B' && up != 'X' && up != 'Y') {
        return false;
    }
    if (_state.pinEntryBuffer.size() >= 4) return false;
    _state.pinEntryBuffer.push_back(up);
    if (_state.pinEntryBuffer.size() < 4) return false;

    if (_state.pinSetupMode) {
        if (_state.profilesManifestCorrupt) {
            CancelPinPrompt();
            ShowToast("profiles.json corrupt — cannot modify profile");
            return false;
        }
        std::string targetUid = _state.pendingPinUid8;
        std::string newPin = _state.pinEntryBuffer;
        for (auto& p : _state.profilesManifest.profiles) {
            if (p.uid8 == targetUid) {
                p.pinCombo = newPin;
                _state.requestSaveProfiles = true;
                ShowToast("Set Kid-Lock PIN for " + p.displayName + " (convenience only — clearable locally)");
                break;
            }
        }
        CancelPinPrompt();
        return true;
    }

    std::string targetUid = _state.pendingPinUid8;
    std::string attempt = _state.pinEntryBuffer;
    _state.pinEntryBuffer.clear(); // A failed SD write should also allow a fresh attempt.
    if (SwitchActiveProfile(targetUid, attempt)) {
        if (_state.view == AppView::ProfilePicker) {
            _state.view = _state.returnView;
        }
        return true;
    }
    return false;
}

void AuraController::CancelPinPrompt() {
    _state.pinPromptOpen = false;
    _state.pinSetupMode = false;
    _state.pendingPinUid8.clear();
    _state.pinEntryBuffer.clear();
}

bool AuraController::CreateProfile(
    const std::string& displayName,
    uint8_t avatarId,
    const std::string& pinCombo) {

    if (_state.profilesManifestCorrupt) {
        ShowToast("profiles.json corrupt — cannot create profile");
        return false;
    }
    if (_state.profilesManifest.profiles.size() >= 8) {
        ShowToast("Max 8 profiles reached");
        return false;
    }

    std::string cleanName = displayName.empty() ? "Player" : displayName;
    uint32_t salt = static_cast<uint32_t>(_state.profilesManifest.profiles.size() * 131u + 7u);
    std::string uid = aura::GenerateProfileUid8(cleanName, salt);
    while (FindProfile(uid) != nullptr) {
        ++salt;
        uid = aura::GenerateProfileUid8(cleanName, salt);
    }

    aura::UserProfile p;
    p.uid8 = uid;
    p.displayName = cleanName;
    p.avatarId = static_cast<uint8_t>(avatarId % 12);
    p.accentColor = aura::ProfileAvatarPresetColor(p.avatarId);
    p.pinCombo = aura::IsValidKidLockPin(pinCombo) ? pinCombo : "";
    p.themeId = "sakura";
    p.backdropFxId = "prism-rays";
    p.isOwner = false;
    aura::ClampUserProfile(p);

    _state.profilesManifest.profiles.push_back(p);
    _state.profilePickerCursor = _state.profilesManifest.profiles.size() - 1;
    _state.requestSaveProfiles = true;
    ShowToast("Created profile: " + p.displayName);
    return true;
}

bool AuraController::CopyOrMoveDsSaveBetweenProfiles(
    const TitleEntry& title,
    const std::string& fromUid,
    const std::string& toUid,
    bool moveFile,
    std::string& outError) {

    if (_state.profilesManifestCorrupt) {
        outError = "profiles.json corrupt — save transfer disabled";
        return false;
    }
    if (title.platform != PlatformKind::NdsSd || title.ndsPath.empty()) {
        outError = "Only DS SD ROM saves can be copied/moved";
        return false;
    }
    const aura::UserProfile* fromProf = FindProfile(fromUid);
    const aura::UserProfile* toProf = FindProfile(toUid);
    if (!fromProf || !toProf) {
        outError = "Source or target profile not found";
        return false;
    }
    if (fromProf->uid8 == toProf->uid8) {
        outError = "Source and destination profiles are identical";
        return false;
    }
    if (_state.profileSdRoot.empty()) {
        outError = "No SD root configured for save transfer";
        return false;
    }

    char srcRel[AURA_MAX_SAVE_PATH]{};
    char dstRel[AURA_MAX_SAVE_PATH]{};
    if (!aura_resolve_ds_slot_save_path(
            fromProf->isOwner,
            fromProf->uid8.c_str(),
            title.productCode.c_str(),
            title.ndsPath.c_str(),
            title.saveSlot,
            srcRel,
            sizeof(srcRel))) {
        outError = "Failed resolving source DS save path";
        return false;
    }
    if (!aura_resolve_ds_slot_save_path(
            toProf->isOwner,
            toProf->uid8.c_str(),
            title.productCode.c_str(),
            title.ndsPath.c_str(),
            title.saveSlot,
            dstRel,
            sizeof(dstRel))) {
        outError = "Failed resolving target DS save path";
        return false;
    }

    std::string srcFull = JoinProfileSdPath(_state.profileSdRoot, srcRel);
    std::string dstFull = JoinProfileSdPath(_state.profileSdRoot, dstRel);
    const AuraProbeStatus srcProbe = aura_fs_probe_file(srcFull.c_str());
    if (srcProbe == AURA_PROBE_ERROR) {
        outError = "Failed probing source DS .sav";
        return false;
    }
    if (srcProbe == AURA_PROBE_ABSENT && !fromProf->isOwner && title.saveSlot == 0) {
        char candidates[4][AURA_MAX_SAVE_PATH]{};
        size_t candCount = 0;
        if (aura_enumerate_legacy_crc8_saves(
                fromProf->uid8.c_str(),
                title.productCode.c_str(),
                title.ndsPath.c_str(),
                candidates,
                4,
                &candCount)) {
            std::vector<std::string> foundLegacy;
            for (size_t ci = 0; ci < candCount; ++ci) {
                std::string legacyFull = JoinProfileSdPath(_state.profileSdRoot, candidates[ci]);
                const AuraProbeStatus p = aura_fs_probe_file(legacyFull.c_str());
                if (p == AURA_PROBE_ERROR) {
                    outError = "Failed probing legacy CRC-8 DS .sav";
                    return false;
                }
                if (p == AURA_PROBE_REGULAR) {
                    foundLegacy.push_back(std::move(legacyFull));
                }
            }
            if (foundLegacy.size() > 1) {
                outError = "Conflicting legacy CRC-8 DS saves found";
                return false;
            }
            if (foundLegacy.size() == 1) {
                srcFull = std::move(foundLegacy[0]);
            }
        }
    }
    if (aura_fs_probe_file(srcFull.c_str()) != AURA_PROBE_REGULAR) {
        outError = "Source DS .sav file does not exist";
        return false;
    }
    if (!fromProf->isOwner) {
        const AuraSaveBindResult srcBind =
            aura_check_or_bind_ds_save_rom(srcFull.c_str(), title.ndsPath.c_str(), false);
        if (srcBind == AURA_BIND_COLLISION) {
            outError = "Source DS save path collision with another ROM";
            return false;
        }
        if (srcBind == AURA_BIND_ERROR) {
            outError = "Failed verifying source DS save ROM binding";
            return false;
        }
    }
    if (!toProf->isOwner) {
        const AuraSaveBindResult dstBind =
            aura_check_or_bind_ds_save_rom(dstFull.c_str(), title.ndsPath.c_str(), false);
        if (dstBind == AURA_BIND_COLLISION) {
            outError = "Target DS save path collision with another ROM";
            return false;
        }
        if (dstBind == AURA_BIND_ERROR) {
            outError = "Failed verifying target DS save ROM binding";
            return false;
        }
    }

    std::string srcSha;
    if (!aura::ComputeFileSha256Hex(srcFull, srcSha)) {
        outError = "Failed hashing source DS .sav";
        return false;
    }

    size_t slash = dstFull.find_last_of('/');
    if (slash != std::string::npos) {
        EnsureDirRecursive(dstFull.substr(0, slash));
    }

    if (aura_fs_file_exists(dstFull.c_str())) {
        std::string dstSha;
        const bool haveDstSha = aura::ComputeFileSha256Hex(dstFull, dstSha);
        if (!haveDstSha) {
            outError = "Cannot verify the existing destination save";
            return false;
        }
        if (dstSha != srcSha) {
            const auto stem = dstFull.ends_with(".sav") ? dstFull.substr(0, dstFull.size() - 4) : dstFull;
            const auto base = stem + ".prev_" + std::to_string(std::time(nullptr));
            std::string prevPath;
            for (unsigned attempt = 0; attempt < 1024; ++attempt) {
                const auto next = base + (attempt ? "_" + std::to_string(attempt) : "") + ".sav";
                if (aura_fs_probe_file(next.c_str()) == AURA_PROBE_ABSENT &&
                    aura_fs_probe_file((next + ".part").c_str()) == AURA_PROBE_ABSENT &&
                    aura_fs_probe_file((next + ".bak").c_str()) == AURA_PROBE_ABSENT) {
                    prevPath = next;
                    break;
                }
            }
            if (prevPath.empty() || !aura_atomic_copy_file(dstFull.c_str(), prevPath.c_str())) {
                outError = "Failed archiving existing destination save";
                return false;
            }
            std::string prevSha;
            if (!aura::ComputeFileSha256Hex(prevPath, prevSha) || prevSha != dstSha) {
                outError = "Archived .prev.sav verification mismatch";
                return false;
            }
        }
    }

    if (!aura_atomic_copy_file(srcFull.c_str(), dstFull.c_str())) {
        outError = "Atomic copy failed committing target .sav";
        return false;
    }

    std::string verifiedDstSha;
    if (!aura::ComputeFileSha256Hex(dstFull, verifiedDstSha) || verifiedDstSha != srcSha) {
        outError = "Target .sav verification mismatch after copy; source kept intact";
        return false;
    }

    if (!toProf->isOwner &&
        aura_check_or_bind_ds_save_rom(dstFull.c_str(), title.ndsPath.c_str(), true) == AURA_BIND_ERROR) {
        outError = "Copied save, but failed writing target DS ROM binding";
        return false;
    }

    if (moveFile) {
        if (std::remove(srcFull.c_str()) != 0) {
            outError = "Copied save, but failed removing source .sav";
            return false;
        }
        if (!fromProf->isOwner) {
            const auto meta = srcFull + ".meta";
            if (aura_fs_file_exists(meta.c_str()) && std::remove(meta.c_str()) != 0) {
                outError = "Save moved. The old ROM binding could not be removed.";
                return false;
            }
        }
    }

    outError.clear();
    return true;
}

bool AuraController::TransferSelectedDsSaveToNextProfile(bool moveFile) {
    const TitleEntry* sel = SelectedTitle();
    if (!sel) return false;
    std::string targetUid = NextProfileUid8();
    if (targetUid.empty()) {
        ShowToast("Create a 2nd profile first");
        return false;
    }
    const aura::UserProfile* targetProf = FindProfile(targetUid);
    std::string err;
    if (CopyOrMoveDsSaveBetweenProfiles(*sel, ActiveProfile().uid8, targetUid, moveFile, err)) {
        ShowToast(std::string(moveFile ? "Moved" : "Copied") + " DS save -> " +
                  (targetProf ? targetProf->displayName : targetUid));
        return true;
    }
    ShowToast(err.empty() ? "Save transfer failed" : err);
    return false;
}

bool AuraController::IsSharedSaveTitle(const TitleEntry& entry) {
    return aura::IsSharedSaveNoticeRequired(
        entry.mediaType == 0,
        entry.platform == PlatformKind::Homebrew,
        entry.platform == PlatformKind::Slot1Cart,
        entry.platform == PlatformKind::Ctr3ds && entry.mediaType == 0);
}

void AuraController::InitDefaultDemoLibrary() {
    std::vector<TitleEntry> demo = {
        {0x00040000000EC300ULL, 1, "A Link Between Worlds", "Nintendo · 3DS", "", "CTR-P-BZLE", PlatformKind::Ctr3ds, 684ULL * 1024 * 1024, 31, 1450, 0, true,  true,  false, aura::Rgb8(255, 197, 107), {}, "", {}, aura::BacklogRibbon::Beaten},
        {0x0004000000086300ULL, 1, "Animal Crossing: NL",   "Nintendo · 3DS", "", "CTR-P-EGDE", PlatformKind::Ctr3ds, 812ULL * 1024 * 1024, 94, 4120, 0, true,  false, false, aura::Rgb8(110, 227, 174), {}, "", {}, aura::BacklogRibbon::Playing},
        {0x0004000000030800ULL, 1, "Mario Kart 7",          "Nintendo · 3DS", "", "CTR-P-AMKE", PlatformKind::Ctr3ds, 640ULL * 1024 * 1024, 27, 1145, 0, false, true,  false, aura::Rgb8(255, 123, 142), {}, "", {}, aura::BacklogRibbon::Completed100},
        {0x00040000000A0500ULL, 1, "Fire Emblem Awakening", "Intelligent Sys · 3DS", "", "CTR-P-AFEE", PlatformKind::Ctr3ds, 1140ULL * 1024 * 1024, 22, 2475, 1, true, true, false, aura::Rgb8(108, 184, 255), {}, "", {}, aura::BacklogRibbon::Playing},
        {0ULL, 1, "Electroplankton", "Nintendo · nds-bootstrap", "/roms/nds/Electroplankton.nds", "NTR-AENE", PlatformKind::NdsSd, 16ULL * 1024 * 1024, 18, 390, 0, false, true, false, aura::Rgb8(99, 220, 232), {}, "", {}, aura::BacklogRibbon::None},
        {0ULL, 1, "Chrono Trigger DS", "Square Enix · nds-bootstrap", "/roms/nds/Chrono Trigger.nds", "NTR-YQUE", PlatformKind::NdsSd, 128ULL * 1024 * 1024, 11, 860, 0, false, false, false, aura::Rgb8(255, 142, 184), {}, "", {}, aura::BacklogRibbon::Backlog},
        {0x000400000F701200ULL, 1, "The Minish Cap",        "Capcom · GBA VC", "", "CTR-P-AGBE", PlatformKind::VirtualConsole, 16ULL * 1024 * 1024, 8, 585, 0, false, false, false, aura::Rgb8(155, 229, 100), {}, "", {}, aura::BacklogRibbon::Beaten},
        {0x00040000001BFB00ULL, 1, "Metroid: Samus Returns","MercurySteam · 3DS", "", "CTR-P-A9AE", PlatformKind::Ctr3ds, 710ULL * 1024 * 1024, 0, 0, 0, false, false, true, aura::Rgb8(255, 165, 99), {}, "", {}, aura::BacklogRibbon::Backlog},
        {0x0004000000030100ULL, 1, "Kid Icarus: Uprising",  "Project Sora · 3DS", "", "CTR-P-AKDE", PlatformKind::Ctr3ds, 1580ULL * 1024 * 1024, 15, 770, 0, false, false, false, aura::Rgb8(184, 146, 255), {}, "", {}, aura::BacklogRibbon::None},
        {0x000400000018A400ULL, 1, "Rhythm Heaven Megamix", "Nintendo · 3DS", "", "CTR-P-BRHE", PlatformKind::Ctr3ds, 390ULL * 1024 * 1024, 14, 490, 0, true, false, false, aura::Rgb8(255, 158, 138), {}, "", {}, aura::BacklogRibbon::Completed100},
        {0ULL, 2, "Lumen Multi-Switcher", "Slot-1 Flashcart", "/LUMEN_SWITCHER.nds", "SLOT-LUMN", PlatformKind::Slot1Cart, 224ULL * 1024, 9, 95, 0, false, false, false, aura::Rgb8(184, 146, 255), {}, "", {}, aura::BacklogRibbon::None},
        {0x000400000EC10000ULL, 1, "Checkpoint Saves",      "Homebrew · 3DS", "", "CTR-P-CHKP", PlatformKind::Homebrew, 4ULL * 1024 * 1024, 6, 40, 0, false, false, false, aura::Rgb8(124, 227, 216), {}, "/3ds/Checkpoint/Checkpoint.3dsx", {}, aura::BacklogRibbon::None},
    };
    if (_state.shelves.empty()) {
        _state.shelves = {
            {"cozy", "Cozy", aura::PickShelfAccent(0), {"0004000000086300", "000400000018A400", "/roms/nds/Electroplankton.nds"}},
            {"zelda", "Zelda & Action", aura::PickShelfAccent(3), {"00040000000EC300", "000400000F701200", "00040000001BFB00"}},
        };
    }
    SetLibrary(std::move(demo));

    _state.storage.totalBytes = 128ULL * 1024 * 1024 * 1024;
    _state.storage.freeBytes = 48ULL * 1024 * 1024 * 1024;
    _state.storage.ctr3dsBytes = 54ULL * 1024 * 1024 * 1024;
    _state.storage.ndsBytes = 18ULL * 1024 * 1024 * 1024;
    _state.storage.savesBytes = 8ULL * 1024 * 1024 * 1024;
    _state.storage.installedCount = static_cast<uint32_t>(_state.library.size());
    _state.storage.ticketCount = 14;

    if (_state.ciaFiles.empty()) {
        _state.ciaFiles = {
            {"sdmc:/cias/Metroid_Samus_Returns.cia", "Metroid_Samus_Returns.cia", "Metroid: Samus Returns", 710ULL * 1024 * 1024},
            {"sdmc:/cias/Kirby_Planet_Robobot.cia",  "Kirby_Planet_Robobot.cia",  "Kirby: Planet Robobot",  654ULL * 1024 * 1024},
            {"sdmc:/cias/Lumen_Slot1_Forwarder.cia", "Lumen_Slot1_Forwarder.cia", "Lumen Forwarder",        2457600ULL},
        };
    }
}

void AuraController::SetLibrary(std::vector<TitleEntry> entries) {
    const auto* previous = SelectedTitle();
    _state.pendingRestoreConfirm.reset();
    _state.pendingUninstallConfirm.reset();
    _state.library.swap(entries); // entries keeps the previous selection alive until filtering finishes.
    _state.libraryManagerPage = 0;
    _state.storage.installedCount = static_cast<uint32_t>(_state.library.size());
    RebuildFilterPreserving(previous);
}

void AuraController::SetCiaFiles(std::vector<CiaFileEntry> files) {
    _state.ciaFiles = std::move(files);
    _state.sdCiaPage = 0;
    if (_state.selectedCiaIdx >= _state.ciaFiles.size()) {
        _state.selectedCiaIdx = _state.ciaFiles.empty() ? 0 : (_state.ciaFiles.size() - 1);
    }
}

void AuraController::RebuildFilter() {
    RebuildFilterPreserving(SelectedTitle());
}

void AuraController::RebuildFilterPreserving(const TitleEntry* previous) {
    auto containsInsensitive = [](const std::string& hay, const std::string& needle) -> bool {
        if (needle.empty()) return true;
        auto it = std::search(hay.begin(), hay.end(), needle.begin(), needle.end(), [](char a, char b) {
            return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
        });
        return it != hay.end();
    };

    const aura::CustomShelf* activeShelf =
        (_state.activeShelfIndex >= 0 && static_cast<size_t>(_state.activeShelfIndex) < _state.shelves.size())
            ? &_state.shelves[static_cast<size_t>(_state.activeShelfIndex)]
            : nullptr;

    _state.filteredIndices.clear();
    for (size_t i = 0; i < _state.library.size(); ++i) {
        const auto& t = _state.library[i];
        bool match = false;
        switch (_state.filter) {
            case FilterMode::All:
                match = true;
                break;
            case FilterMode::Only3ds:
                match = t.platform == PlatformKind::Ctr3ds || t.platform == PlatformKind::VirtualConsole ||
                        t.platform == PlatformKind::Homebrew ||
                        (t.platform == PlatformKind::Slot1Cart && !IsDsCartridge(t));
                break;
            case FilterMode::OnlyDs:
                match = t.platform == PlatformKind::NdsSd || IsDsCartridge(t);
                break;
            case FilterMode::Favorites:
                match = t.favorite;
                break;
            case FilterMode::Playing:
                match = (t.ribbon == aura::BacklogRibbon::Playing);
                break;
            case FilterMode::Backlog:
                match = (t.ribbon == aura::BacklogRibbon::Backlog);
                break;
        }
        if (match && activeShelf) {
            std::string key = TitlePersistenceKey(t);
            match = aura::ShelfContainsItem(*activeShelf, key);
        }
        if (match && !_state.searchQuery.empty()) {
            match = containsInsensitive(t.name, _state.searchQuery) ||
                    containsInsensitive(t.publisher, _state.searchQuery) ||
                    containsInsensitive(t.productCode, _state.searchQuery);
        }
        if (match) {
            _state.filteredIndices.push_back(i);
        }
    }

    _state.selectedFilteredIdx = 0;
    bool retained = false;
    if (previous) {
        for (size_t j = 0; j < _state.filteredIndices.size(); ++j) {
            const auto& cand = _state.library[_state.filteredIndices[j]];
            if (cand.titleId == previous->titleId && cand.mediaType == previous->mediaType &&
                cand.platform == previous->platform && cand.ndsPath == previous->ndsPath &&
                cand.homebrewPath == previous->homebrewPath &&
                (cand.platform != PlatformKind::Slot1Cart || cand.productCode == previous->productCode)) {
                _state.selectedFilteredIdx = j;
                retained = true;
                break;
            }
        }
    }
    ClampSelection();
    SyncScrollerBounds();
    if (_state.view == AppView::GameDrawer && !retained) {
        _state.drawerDetailsOpen = false;
        _state.pendingRestoreConfirm.reset();
        _state.pendingUninstallConfirm.reset();
        _state.view = _state.returnView;
    }
}

const TitleEntry* AuraController::SelectedTitle() const {
    if (_state.selectedFilteredIdx >= _state.filteredIndices.size()) {
        return nullptr;
    }
    const size_t libIdx = _state.filteredIndices[_state.selectedFilteredIdx];
    if (libIdx >= _state.library.size()) {
        return nullptr;
    }
    return &_state.library[libIdx];
}

TitleEntry* AuraController::SelectedTitleMutable() {
    if (_state.selectedFilteredIdx >= _state.filteredIndices.size()) {
        return nullptr;
    }
    const size_t libIdx = _state.filteredIndices[_state.selectedFilteredIdx];
    if (libIdx >= _state.library.size()) {
        return nullptr;
    }
    return &_state.library[libIdx];
}

void AuraController::SetFilter(FilterMode mode) {
    _state.pendingRestoreConfirm.reset();
    _state.pendingUninstallConfirm.reset();
    _state.filter = mode;
    RebuildFilter();
}

void AuraController::CycleFilter() {
    int next = (static_cast<int>(_state.filter) + 1) % 6;
    SetFilter(static_cast<FilterMode>(next));
}

void AuraController::ClampSelection() {
    if (_state.filteredIndices.empty()) {
        _state.selectedFilteredIdx = 0;
    } else if (_state.selectedFilteredIdx >= _state.filteredIndices.size()) {
        _state.selectedFilteredIdx = _state.filteredIndices.size() - 1;
    }
}

void AuraController::SyncScrollerBounds() {
    const size_t count = _state.filteredIndices.size();
    const auto rows = (count + LibraryGrid::columns - 1) / LibraryGrid::columns;
    const auto maxRow = rows > LibraryGrid::rows ? rows - LibraryGrid::rows : 0;
    _state.scroller.SetBounds(0.0f, maxRow * LibraryGrid::pitch);
    const auto row = _state.selectedFilteredIdx / LibraryGrid::columns;
    const auto minStart = row >= LibraryGrid::rows ? row + 1 - LibraryGrid::rows : 0;
    const auto start = std::round(_state.scroller.Offset() / LibraryGrid::pitch);
    _state.scroller.JumpTo(std::clamp(start, static_cast<float>(minStart), static_cast<float>(row)) *
                           LibraryGrid::pitch);
}

void AuraController::MoveSelection(int delta) {
    _state.pendingRestoreConfirm.reset();
    _state.pendingUninstallConfirm.reset();
    if (_state.filteredIndices.empty()) return;
    int n = static_cast<int>(_state.filteredIndices.size());
    int next = (static_cast<int>(_state.selectedFilteredIdx) + delta) % n;
    if (next < 0) next += n;
    _state.selectedFilteredIdx = static_cast<size_t>(next);

    // Gentle breeze impulse on selection switch (for Sakura Drift / Particle gusts).
    _state.switchGustVel = std::clamp(
        _state.switchGustVel + (delta >= 0 ? -1.4f : 1.4f),
        -2.4f, 2.4f);

    SyncScrollerBounds();
    if (_state.view == AppView::GameDrawer) {
        _state.requestRefreshCtrSaveInfo = true;
    }
}

void AuraController::SelectFilteredIndex(size_t idx) {
    _state.pendingRestoreConfirm.reset();
    _state.pendingUninstallConfirm.reset();
    if (idx < _state.filteredIndices.size()) {
        _state.selectedFilteredIdx = idx;
        SyncScrollerBounds();
        if (_state.view == AppView::GameDrawer) {
            _state.requestRefreshCtrSaveInfo = true;
        }
    }
}

void AuraController::OpenView(AppView v) {
    if (v == AppView::GameDrawer && !SelectedTitle()) return;
    if (_state.settings.kioskMode && (v == AppView::AuraInstaller || v == AppView::DisplayStudio)) {
        ShowToast("Guest Lock active (convenience only) — unlock locally in System Sheet");
        return;
    }
    if (_state.view == AppView::HomeGrid || _state.view == AppView::CoverFlow || _state.view == AppView::BannerList) {
        _state.returnView = _state.view;
    }
    if (_state.qrCameraActive && v != AppView::AuraInstaller) {
        _state.requestStopQr = true;
    }
    _state.view = v;
    _state.drawerDetailsOpen = false;
    _state.pendingUninstallConfirm.reset();
    _state.pendingRestoreConfirm.reset();
    if (v == AppView::GameDrawer) {
        _state.requestRefreshCtrSaveInfo = true;
    }
    if (v == AppView::GiftUnwrap) {
        _state.giftSeq.Reset();
    }
}

void AuraController::CycleMainLayout() {
    if (_state.view == AppView::HomeGrid) {
        OpenView(AppView::CoverFlow);
        ShowToast("Layout: CoverFlow");
    } else if (_state.view == AppView::CoverFlow) {
        OpenView(AppView::BannerList);
        ShowToast("Layout: Banner List");
    } else {
        OpenView(AppView::HomeGrid);
        ShowToast("Layout: Unified Grid");
    }
}

void AuraController::GoBack() {
    if (_state.qrCameraActive) {
        _state.requestStopQr = true;
        return;
    }
    if (_state.view == AppView::ProfilePicker && _state.pinPromptOpen) {
        CancelPinPrompt();
        return;
    }
    switch (_state.TopActiveModal()) {
        case ActiveModalKind::CiaConfirm:
            DeclinePendingCiaInstall();
            return;
        case ActiveModalKind::RestoreConfirm:
            _state.pendingRestoreConfirm.reset();
            return;
        case ActiveModalKind::UninstallConfirm:
            _state.pendingUninstallConfirm.reset();
            return;
        case ActiveModalKind::DsChoice:
            _state.dsChoice.reset();
            return;
        case ActiveModalKind::SharedLaunchConsent:
            _state.pendingSharedLaunchConsent.reset();
            _state.sharedLaunchConsented = false;
            return;
        case ActiveModalKind::FreshSaveConfirm:
            _state.pendingFreshSaveConfirm.reset();
            _state.freshSaveConsented = false;
            return;
        case ActiveModalKind::ExternalImportConfirm:
            _state.pendingExternalImportConfirm.reset();
            return;
        case ActiveModalKind::CartSpotlight:
            _state.cartSpotlight.reset();
            return;
        case ActiveModalKind::PushConfirm:
            _state.requestDeclinePush = true;
            return;
        case ActiveModalKind::QrConfirm:
            _state.pendingQrConfirm.reset();
            return;
        case ActiveModalKind::None:
            break;
    }
    if (_state.view == AppView::GameDrawer && _state.drawerDetailsOpen) {
        _state.drawerDetailsOpen = false;
        _state.pendingUninstallConfirm.reset();
        _state.pendingRestoreConfirm.reset();
        return;
    }
    _state.pendingUninstallConfirm.reset();
    _state.pendingRestoreConfirm.reset();
    if (_state.view != AppView::HomeGrid && _state.view != AppView::CoverFlow && _state.view != AppView::BannerList) {
        _state.view = _state.returnView;
    } else if (_state.filter != FilterMode::All) {
        SetFilter(FilterMode::All);
    }
}

bool AuraController::ToggleFavorite() {
    TitleEntry* t = SelectedTitleMutable();
    if (!t) return false;
    if (_state.profilesManifestCorrupt || _state.libraryIsDemo || _state.libraryScanFailed ||
        !_state.favoritesOverlayLoaded) {
        ShowToast("Favorites unavailable. Check your profile and SD card.");
        return t->favorite;
    }
    t->favorite = !t->favorite;
    const auto& active = ActiveProfile();
    if (!_state.profileSdRoot.empty() &&
        !SaveProfileFavorites(_state.profileSdRoot, active.uid8, active.isOwner, _state.library)) {
        t->favorite = !t->favorite;
        ShowToast("Could not save favorites. Check your SD card.");
        return t->favorite;
    }
    ShowToast(t->favorite ? ("Pinned " + t->name + " to Favorites") : ("Removed Favorite"));
    if (_state.filter == FilterMode::Favorites && !t->favorite) {
        RebuildFilter();
    }
    return t->favorite;
}

uint8_t AuraController::CycleSaveSlot() {
    TitleEntry* t = SelectedTitleMutable();
    if (!t) return 0;
    t->saveSlot = static_cast<uint8_t>((t->saveSlot + 1) % 4);
    ShowToast(t->saveSlot == 0
        ? "Active Save Slot 0 (.sav)"
        : ("Active Save Slot " + std::to_string(t->saveSlot) + " (.sav" + std::to_string(t->saveSlot) + ")"));
    return t->saveSlot;
}

aura::BacklogRibbon AuraController::CycleRibbon() {
    TitleEntry* t = SelectedTitleMutable();
    if (!t) return aura::BacklogRibbon::None;
    if (_state.libraryIsDemo || _state.libraryScanFailed || !_state.backlogOverlayLoaded) {
        ShowToast("Ribbons unavailable. Check your SD card.");
        return t->ribbon;
    }
    const auto before = t->ribbon;
    t->ribbon = aura::NextBacklogRibbon(before);
    if (!_state.profileSdRoot.empty() &&
        !SaveBacklogRibbons(_state.library, JoinProfileSdPath(_state.profileSdRoot, "/_aura/backlog.json").c_str())) {
        t->ribbon = before;
        ShowToast("Could not save the ribbon. Check your SD card.");
        return before;
    }
    ShowToast(std::string("Ribbon: ") + aura::BacklogRibbonLabel(t->ribbon));
    if ((_state.filter == FilterMode::Playing && t->ribbon != aura::BacklogRibbon::Playing) ||
        (_state.filter == FilterMode::Backlog && t->ribbon != aura::BacklogRibbon::Backlog)) {
        RebuildFilter();
    }
    return t->ribbon;
}

bool AuraController::ToggleGuestLock() {
    _state.settings.kioskMode = !_state.settings.kioskMode;
    ShowToast(_state.settings.kioskMode
        ? "Guest Lock ON (convenience only — unlockable locally)"
        : "Guest Lock OFF (local convenience mode)");
    return _state.settings.kioskMode;
}

bool AuraController::CanAccessAdminAction(std::string& outReason) const {
    if (_state.settings.kioskMode) {
        outReason = "Guest Lock active (convenience only) — unlock locally in System Sheet";
        return false;
    }
    outReason.clear();
    return true;
}

void AuraController::CreateShelf(const std::string& name, bool addSelected) {
    if (name.empty()) return;
    aura::CustomShelf sh;
    sh.id = aura::SlugifyShelfId(name);
    sh.name = name;
    sh.accent = aura::PickShelfAccent(_state.shelves.size());
    if (addSelected) {
        if (const auto* sel = SelectedTitle()) {
            std::string key = TitlePersistenceKey(*sel);
            aura::ToggleShelfItem(sh, key);
        }
    }
    _state.shelves.push_back(std::move(sh));
    _state.activeShelfIndex = static_cast<int>(_state.shelves.size()) - 1;
    RebuildFilter();
    ShowToast("Created shelf: " + name);
}

void AuraController::CycleActiveShelf() {
    if (_state.shelves.empty()) {
        _state.activeShelfIndex = -1;
        ShowToast("No custom shelves yet");
        return;
    }
    if (_state.activeShelfIndex < 0) {
        _state.activeShelfIndex = 0;
    } else if (static_cast<size_t>(_state.activeShelfIndex + 1) < _state.shelves.size()) {
        _state.activeShelfIndex += 1;
    } else {
        _state.activeShelfIndex = -1;
    }
    RebuildFilter();
    if (_state.activeShelfIndex >= 0) {
        ShowToast("Shelf: " + _state.shelves[static_cast<size_t>(_state.activeShelfIndex)].name);
    } else {
        ShowToast("All Shelves");
    }
}

bool AuraController::ToggleSelectedInActiveShelf() {
    const TitleEntry* sel = SelectedTitle();
    if (!sel) return false;
    if (_state.shelves.empty()) {
        CreateShelf("Cozy");
    }
    size_t idx = (_state.activeShelfIndex >= 0 && static_cast<size_t>(_state.activeShelfIndex) < _state.shelves.size())
        ? static_cast<size_t>(_state.activeShelfIndex)
        : 0;
    std::string key = TitlePersistenceKey(*sel);
    bool added = aura::ToggleShelfItem(_state.shelves[idx], key);
    ShowToast((added ? "Added to " : "Removed from ") + _state.shelves[idx].name);
    if (_state.activeShelfIndex >= 0 && !added) {
        RebuildFilter();
    }
    return added;
}

std::string AuraController::SelectedShelfLabel() const {
    if (_state.shelves.empty()) return "None";
    size_t idx = (_state.activeShelfIndex >= 0 && static_cast<size_t>(_state.activeShelfIndex) < _state.shelves.size())
        ? static_cast<size_t>(_state.activeShelfIndex)
        : 0;
    const auto& sh = _state.shelves[idx];
    if (const auto* sel = SelectedTitle()) {
        std::string key = TitlePersistenceKey(*sel);
        return sh.name + (aura::ShelfContainsItem(sh, key) ? " [In]" : " [Add]");
    }
    return sh.name;
}

void AuraController::SetSearchQuery(const std::string& query) {
    _state.pendingRestoreConfirm.reset();
    _state.pendingUninstallConfirm.reset();
    _state.searchQuery = query;
    RebuildFilter();
    if (_state.searchQuery.empty()) {
        ShowToast("Cleared Search");
    } else {
        ShowToast("Search: " + _state.searchQuery + " (" + std::to_string(_state.filteredIndices.size()) + ")");
    }
}

void AuraController::OnCartSlotTransition(bool prevInserted, bool nowInserted, const TitleEntry* cartEntry) {
    // The slot sensor may fire before the header is readable. Leave it pending for the next poll.
    if (!prevInserted && nowInserted && !cartEntry) return;
    _state.lastCartInserted = nowInserted;
    if (prevInserted == nowInserted) return;
    std::optional<TitleEntry> previous;
    if (const auto* selected = SelectedTitle()) previous = *selected;
    if (nowInserted) {
        std::vector<TitleEntry> incoming{*cartEntry};
        if (!_state.profileSdRoot.empty() && !_state.libraryIsDemo && !_state.libraryScanFailed) {
            // Loading only the new entry keeps unsaved changes for existing titles intact.
            const auto& active = ActiveProfile();
            const auto& root = _state.profileSdRoot;
            if (_state.favoritesOverlayLoaded)
                _state.favoritesOverlayLoaded = LoadProfileFavorites(root, active.uid8, active.isOwner, incoming);
            if (_state.playtimeOverlayLoaded)
                _state.playtimeOverlayLoaded = LoadProfilePlaytime(root, active.uid8, incoming);
            if (_state.backlogOverlayLoaded)
                _state.backlogOverlayLoaded = LoadBacklogRibbons(incoming,
                    JoinProfileSdPath(root, "/_aura/backlog.json").c_str());
        }
        _state.cartSpotlight = incoming.front();
        auto existing = std::find_if(_state.library.begin(), _state.library.end(),
            [](const auto& e) { return e.platform == PlatformKind::Slot1Cart; });
        if (existing == _state.library.end()) _state.library.insert(_state.library.begin(), std::move(incoming.front()));
        else *existing = std::move(incoming.front());
        ShowToast("Cartridge clicked in: " + _state.cartSpotlight->name);
    } else {
        _state.dsChoice.reset();
        _state.cartSpotlight.reset();
        if (_state.pendingLaunch && _state.pendingLaunch->platform == PlatformKind::Slot1Cart)
            _state.pendingLaunch.reset();
        if (_state.pendingSharedLaunchConsent && _state.pendingSharedLaunchConsent->target.platform == PlatformKind::Slot1Cart)
            _state.pendingSharedLaunchConsent.reset();
        _state.sharedLaunchConsented = false;
        _state.freshSaveConsented = false;
        std::erase_if(_state.library, [](const auto& e) { return e.platform == PlatformKind::Slot1Cart; });
        ShowToast("Cartridge ejected");
    }
    _state.storage.installedCount = static_cast<uint32_t>(_state.library.size());
    RebuildFilterPreserving(previous ? &*previous : nullptr);
}

void AuraController::ToggleAutoDayNight() {
    _state.settings.autoDayNight = !_state.settings.autoDayNight;
    if (_state.settings.autoDayNight) {
        ApplyAutoDayNightForHour(_state.clockHour);
        ShowToast("Auto Day/Night: ON (" + _state.theme.name + ")");
    } else {
        ShowToast("Auto Day/Night: OFF");
    }
}

void AuraController::CycleDayTheme() {
    const auto& themes = aura::CanonicalThemes();
    size_t cur = 0;
    for (size_t i = 0; i < themes.size(); ++i) {
        if (themes[i].id == _state.settings.dayThemeId) { cur = i; break; }
    }
    for (size_t step = 1; step <= themes.size(); ++step) {
        const auto& cand = themes[(cur + step) % themes.size()];
        if (!cand.darkTheme) {
            _state.settings.dayThemeId = cand.id;
            ShowToast("Day Theme: " + cand.name);
            ApplyAutoDayNightForHour(_state.clockHour);
            return;
        }
    }
}

void AuraController::CycleNightTheme() {
    const auto& themes = aura::CanonicalThemes();
    size_t cur = 0;
    for (size_t i = 0; i < themes.size(); ++i) {
        if (themes[i].id == _state.settings.nightThemeId) { cur = i; break; }
    }
    for (size_t step = 1; step <= themes.size(); ++step) {
        const auto& cand = themes[(cur + step) % themes.size()];
        if (cand.darkTheme) {
            _state.settings.nightThemeId = cand.id;
            ShowToast("Night Theme: " + cand.name);
            ApplyAutoDayNightForHour(_state.clockHour);
            return;
        }
    }
}

bool AuraController::ApplyAutoDayNightForHour(int hour24) {
    if (!_state.settings.autoDayNight) return false;
    std::string targetId = aura::ResolveDayNightThemeId(_state.settings, hour24);
    if (targetId == _state.theme.id) return false;
    if (auto th = aura::FindCanonicalTheme(targetId)) {
        _state.theme = *th;
        _state.settings.themeId = th->id;
        _state.settings.darkModeOverride = 0;
        return true;
    }
    return false;
}

void AuraController::ToggleAudioMute() {
    _state.settings.audioMuted = !_state.settings.audioMuted;
    _state.requestMuteToggle = true;
    ShowToast(_state.settings.audioMuted ? "Audio Muted" : "Audio Unmuted");
}

void AuraController::ToggleDrawerDetails() {
    _state.drawerDetailsOpen = !_state.drawerDetailsOpen;
}

void AuraController::TriggerGiftUnwrap() {
    if (_state.giftSeq.Beat() == aura::GiftBeat::Done) {
        _state.giftSeq.Reset();
        return;
    }
    if (_state.giftSeq.Beat() == aura::GiftBeat::Idle) {
        _state.giftSeq.Start();
        if (TitleEntry* t = SelectedTitleMutable()) {
            t->giftWrapped = false;
        }
    }
}

void AuraController::SelectThemeByIndex(size_t idx) {
    const auto& themes = aura::CanonicalThemes();
    if (idx < themes.size()) {
        _state.theme = themes[idx];
        _state.settings.themeId = _state.theme.id;
        _state.settings.darkModeOverride = 0;
        if (!_state.profilesManifestCorrupt) {
            ActiveProfileMutable().themeId = _state.theme.id;
            _state.requestSaveProfiles = true;
        }
        ShowToast("Theme: " + _state.theme.name);
    }
}

void AuraController::CycleTheme() {
    const auto& themes = aura::CanonicalThemes();
    size_t cur = 0;
    for (size_t i = 0; i < themes.size(); ++i) {
        if (themes[i].id == _state.theme.id) {
            cur = i;
            break;
        }
    }
    SelectThemeByIndex((cur + 1) % themes.size());
}

void AuraController::StepStudioThemePage(int delta) {
    size_t total = aura::CanonicalThemes().size();
    size_t maxPage = (total + 3) / 4;
    if (maxPage == 0) return;
    int next = (static_cast<int>(_state.studioThemePage) + delta) % static_cast<int>(maxPage);
    if (next < 0) next += static_cast<int>(maxPage);
    _state.studioThemePage = static_cast<size_t>(next);
}

void AuraController::SetBackdropEffects(std::vector<LoadedBackdropEffect> effects) {
    _state.backdropEffects = std::move(effects);
    if (_state.backdropEffects.empty()) {
        _state.backdropEffects = ScanBackdropEffects("", "");
    }
    size_t maxPage = (_state.backdropEffects.size() + 3) / 4;
    if (maxPage > 0 && _state.studioFxPage >= maxPage) {
        _state.studioFxPage = maxPage - 1;
    }
}

const LoadedBackdropEffect* AuraController::ActiveBackdropEffect() const {
    if (_state.backdropEffects.empty()) return nullptr;
    std::vector<aura::BackdropEffectSpec> specs;
    specs.reserve(_state.backdropEffects.size());
    for (const auto& fx : _state.backdropEffects) {
        specs.push_back(fx.spec);
    }
    const aura::FxTarget target = _state.hw.isNew3ds ? aura::FxTarget::N3ds : aura::FxTarget::O3ds;
    const aura::BackdropEffectSpec* resolved = aura::ResolveEffectForTarget(
        specs, _state.settings.backdropFxId, target, _state.settings.reducedMotion);
    if (!resolved) return &_state.backdropEffects[0];
    for (const auto& fx : _state.backdropEffects) {
        if (fx.spec.id == resolved->id) return &fx;
    }
    return &_state.backdropEffects[0];
}

bool AuraController::SelectBackdropEffectByIndex(size_t idx) {
    if (idx >= _state.backdropEffects.size()) return false;
    _state.settings.backdropFxId = _state.backdropEffects[idx].spec.id;
    if (!_state.profilesManifestCorrupt) {
        ActiveProfileMutable().backdropFxId = _state.settings.backdropFxId;
        _state.requestSaveProfiles = true;
    }
    ShowToast("Backdrop FX: " + _state.backdropEffects[idx].spec.name);
    return true;
}

void AuraController::StepStudioFxPage(int delta) {
    size_t total = _state.backdropEffects.size();
    size_t maxPage = (total + 3) / 4;
    if (maxPage == 0) return;
    int next = (static_cast<int>(_state.studioFxPage) + delta) % static_cast<int>(maxPage);
    if (next < 0) next += static_cast<int>(maxPage);
    _state.studioFxPage = static_cast<size_t>(next);
}

void AuraController::ToggleHighContrast() {
    _state.settings.highContrast = !_state.settings.highContrast;
    ShowToast(_state.settings.highContrast ? "High Contrast: ON" : "High Contrast: OFF");
}

void AuraController::ToggleReducedMotion() {
    _state.settings.reducedMotion = !_state.settings.reducedMotion;
    ShowToast(_state.settings.reducedMotion ? "Reduced Motion: ON" : "Reduced Motion: OFF");
}

void AuraController::CycleLocale() {
    aura::Locale next = aura::NextLocale(CurrentLocale());
    _state.settings.locale = aura::LocaleCode(next);
    ShowToast(std::string("Language: ") + aura::LocaleDisplayName(next));
}

aura::Locale AuraController::CurrentLocale() const {
    return aura::LocaleFromCode(_state.settings.locale);
}

void AuraController::BeginNoteStroke(int16_t x, int16_t y) {
    if (_state.activeNotePage >= _state.notePages.size()) return;
    NoteStroke s;
    s.colorIdx = _state.activePenColor;
    s.pts.emplace_back(x, y);
    _state.notePages[_state.activeNotePage].push_back(std::move(s));
}

void AuraController::AppendNotePoint(int16_t x, int16_t y) {
    if (_state.activeNotePage >= _state.notePages.size()) return;
    auto& page = _state.notePages[_state.activeNotePage];
    if (page.empty()) {
        BeginNoteStroke(x, y);
        return;
    }
    auto& pts = page.back().pts;
    if (pts.empty() || pts.back().first != x || pts.back().second != y) {
        if (pts.size() < 512) pts.emplace_back(x, y);
    }
}

void AuraController::UndoNoteStroke() {
    if (_state.activeNotePage >= _state.notePages.size()) return;
    auto& page = _state.notePages[_state.activeNotePage];
    if (!page.empty()) {
        page.pop_back();
        ShowToast("Undid stroke");
    }
}

void AuraController::ClearNotePage() {
    if (_state.activeNotePage >= _state.notePages.size()) return;
    _state.notePages[_state.activeNotePage].clear();
    ShowToast("Cleared page " + std::to_string(_state.activeNotePage + 1));
}

void AuraController::SetNotePage(uint8_t page) {
    if (page < _state.notePages.size()) {
        _state.activeNotePage = page;
    }
}

void AuraController::SetPenColor(uint8_t colorIdx) {
    _state.activePenColor = static_cast<uint8_t>(colorIdx % 5);
}

std::vector<size_t> AuraController::GetRankedTitles() const {
    std::vector<size_t> indices;
    if (!_state.playtimeOverlayLoaded || _state.libraryIsDemo) return indices;
    for (size_t i = 0; i < _state.library.size(); ++i)
        if (_state.library[i].playCount || _state.library[i].playMinutes) indices.push_back(i);
    std::sort(indices.begin(), indices.end(), [&](size_t a, size_t b) {
        const auto& ta = _state.library[a];
        const auto& tb = _state.library[b];
        if (ta.playMinutes != tb.playMinutes) return ta.playMinutes > tb.playMinutes;
        return ta.playCount > tb.playCount;
    });
    return indices;
}

bool AuraController::SaveNotesToSd() const {
#ifdef __3DS__
    mkdir("sdmc:/_aura", 0777);
    mkdir("sdmc:/_aura/notes", 0777);
    const char* part = "sdmc:/_aura/notes/notes.txt.part";
    const char* dest = "sdmc:/_aura/notes/notes.txt";
    FILE* f = std::fopen(part, "wb");
    if (!f) return false;
    for (size_t p = 0; p < _state.notePages.size(); ++p) {
        for (const auto& st : _state.notePages[p]) {
            if (st.pts.empty()) continue;
            std::fprintf(f, "%zu %u", p, static_cast<unsigned>(st.colorIdx));
            for (const auto& pt : st.pts) {
                std::fprintf(f, " %d,%d", static_cast<int>(pt.first), static_cast<int>(pt.second));
            }
            std::fprintf(f, "\n");
        }
    }
    std::fclose(f);
    if (!aura_atomic_replace_file(part, dest)) {
        std::remove(part);
        return false;
    }
    return true;
#else
    return false;
#endif
}

void AuraController::LoadNotesFromSd() {
#ifdef __3DS__
    FILE* f = std::fopen("sdmc:/_aura/notes/notes.txt", "rb");
    if (!f) return;
    char line[4096];
    while (std::fgets(line, sizeof(line), f)) {
        std::istringstream iss(line);
        size_t pageIdx = 0;
        unsigned col = 0;
        if (!(iss >> pageIdx >> col) || pageIdx >= _state.notePages.size()) continue;
        NoteStroke st;
        st.colorIdx = static_cast<uint8_t>(col % 5);
        std::string token;
        while (iss >> token) {
            size_t comma = token.find(',');
            if (comma == std::string::npos) continue;
            int x = std::atoi(token.substr(0, comma).c_str());
            int y = std::atoi(token.substr(comma + 1).c_str());
            st.pts.emplace_back(static_cast<int16_t>(x), static_cast<int16_t>(y));
        }
        if (!st.pts.empty()) _state.notePages[pageIdx].push_back(std::move(st));
    }
    std::fclose(f);
#endif
}

void AuraController::ToggleDarkMode() {
    bool curLight = IsLightTheme();
    _state.settings.darkModeOverride = curLight ? 1 : 2;
    ShowToast(IsLightTheme() ? "Mode: Light" : "Mode: Dark");
}

void AuraController::StepDepth3D(int deltaPct) {
    int next = static_cast<int>(_state.settings.depth3dPercent) + deltaPct;
    _state.settings.depth3dPercent = static_cast<uint8_t>(std::clamp(next, 0, 100));
    ShowToast("3D Depth: " + std::to_string(_state.settings.depth3dPercent) + "%");
}

const TitleEntry* AuraController::SurpriseMe(uint32_t seedOverride) {
    if (_state.filteredIndices.empty()) return nullptr;
    if (seedOverride != 0) _rngState = seedOverride;
    _rngState = _rngState * 1664525u + 1013904223u;
    size_t pick = static_cast<size_t>(_rngState) % _state.filteredIndices.size();
    _state.selectedFilteredIdx = pick;
    const TitleEntry* t = SelectedTitle();
    if (t) {
        ShowToast("Surprise pick: " + t->name);
    }
    return t;
}

void AuraController::ChooseDsRoute(bool card) {
    if (!_state.dsChoice) return;
    _state.pendingLaunch = card ? _state.dsChoice->card : _state.dsChoice->game;
    _state.dsChoice.reset();
}

bool AuraController::RequestLaunchSelected() {
    if (_state.HasBlockingModal()) return false;
    if (_state.profilesManifestCorrupt) {
        ShowToast("profiles.json corrupt — launches disabled to protect saves");
        return false;
    }
    TitleEntry* t = SelectedTitleMutable();
    if (!t) return false;
    if (t->giftWrapped && _state.view != AppView::GiftUnwrap) {
        OpenView(AppView::GiftUnwrap);
        TriggerGiftUnwrap();
        return false;
    }
    _state.sharedLaunchConsented = false;
    _state.freshSaveConsented = false;
    if (t->platform == PlatformKind::NdsSd) {
        auto route = ReadDsRoute(_state.profileSdRoot);
        TitleEntry card;
        if (route != DsRoute::Aura && TryScanInsertedCart(card) && card.productCode.starts_with("NTR-SLOT1-")) {
            _state.dsChoice = DsChoice{*t, card, route == DsRoute::Card};
            return true;
        }
    }
    _state.pendingLaunch = *t;
    ShowToast("Launching " + t->name + "...");
    return true;
}

void AuraController::RecordPreparedLaunch(const TitleEntry& target) {
    for (auto& game : _state.library) {
        if (game.platform == target.platform && game.mediaType == target.mediaType &&
            game.titleId == target.titleId && game.ndsPath == target.ndsPath &&
            game.homebrewPath == target.homebrewPath && game.productCode == target.productCode) {
            if (game.playCount < UINT32_MAX) ++game.playCount;
            return;
        }
    }
}

void AuraController::RequestInstallSelectedCia(bool deleteAfter) {
    if (_state.ciaFiles.empty() || _state.selectedCiaIdx >= _state.ciaFiles.size()) {
        ShowToast("No .cia file selected");
        return;
    }
    _state.deleteCiaAfterInstall = deleteAfter;
    _state.pendingCiaInstallPath = _state.ciaFiles[_state.selectedCiaIdx].path;
}

bool AuraController::StageReceivedCiaForConfirmation(
    const std::string& savedPath,
    const std::string& filename,
    const std::string& sourceLabel,
    const std::string& effectiveOrigin,
    uint64_t declaredTitleId,
    const std::string& sha256Hex,
    bool deleteAfterInstall,
    std::string& outError) {

    if (_state.pendingCiaConfirm.has_value()) {
        outError = "Another CIA confirmation is already active";
        return false;
    }

    std::array<uint8_t, 32> parsedSha{};
    if (!ParseHexSha256(sha256Hex, parsedSha)) {
        outError = "Missing or invalid CIA SHA-256 digest";
        ShowToast(outError, 180);
        return false;
    }

    CiaMetadata meta{};
    if (!InspectCiaFileMetadata(savedPath, meta, outError)) {
        if (outError.empty()) outError = "Corrupt or invalid CIA metadata";
        ShowToast(outError, 180);
        return false;
    }

    PendingCiaConfirm confirm;
    confirm.path = savedPath;
    confirm.filename = filename;
    confirm.sourceLabel = sourceLabel;
    confirm.effectiveOrigin = effectiveOrigin;
    confirm.declaredTitleId = declaredTitleId;
    confirm.actualTitleId = meta.titleId;
    confirm.titleVersion = meta.titleVersion;
    confirm.fileSize = meta.fileSize;
    confirm.sha256Hex = Sha256ToHex(parsedSha);
    confirm.titleIdMismatch = (declaredTitleId != 0 && meta.titleId != declaredTitleId);
    confirm.deleteAfterInstall = deleteAfterInstall;
    _state.pendingCiaConfirm = std::move(confirm);
    _state.requestApproveCiaInstall = false;
    _state.requestDeclineCiaInstall = false;
    return true;
}

bool AuraController::ApprovePendingCiaInstall() {
    if (!_state.pendingCiaConfirm.has_value()) return false;
    const auto& c = *_state.pendingCiaConfirm;
    _state.deleteCiaAfterInstall = c.deleteAfterInstall;
    _state.pendingCiaInstallPath = c.path;
    _state.pendingApprovedCiaInstall = ApprovedCiaInstall{
        c.path,
        c.sha256Hex,
        c.actualTitleId,
        c.titleVersion,
        c.fileSize,
        c.deleteAfterInstall,
    };
    _state.pendingCiaConfirm.reset();
    _state.requestApproveCiaInstall = false;
    _state.requestDeclineCiaInstall = false;
    return true;
}

void AuraController::DeclinePendingCiaInstall() {
    if (!_state.pendingCiaConfirm.has_value()) return;
    _state.pendingCiaConfirm.reset();
    _state.requestApproveCiaInstall = false;
    _state.requestDeclineCiaInstall = false;
    ShowToast("CIA saved in sdmc:/cias (install deferred)");
}

void AuraController::ShowToast(const std::string& msg, int frames) {
    _state.toastText = msg;
    _state.toastFrames = frames;
}

void AuraController::UpdateFrame(float dtSec) {
    _state.floatTimeSec += dtSec;
    _state.scroller.UpdateFrame();
    _state.giftSeq.Advance(dtSec);
    if (std::fabs(_state.switchGustVel) > 0.005f) {
        _state.switchGustVel *= std::exp(-3.2f * dtSec);
        if (std::fabs(_state.switchGustVel) < 0.01f) {
            _state.switchGustVel = 0.0f;
        }
    }
    if (_state.toastFrames > 0) {
        --_state.toastFrames;
        if (_state.toastFrames == 0) {
            _state.toastText.clear();
        }
    }
}

bool AuraController::IsLightTheme() const {
    if (_state.settings.darkModeOverride == 1) return false;
    if (_state.settings.darkModeOverride == 2) return true;
    return !_state.theme.darkTheme;
}

aura::Rgb8 AuraController::EffectiveAccent() const {
    if (const auto* sel = SelectedTitle()) {
        return sel->coverAccent;
    }
    return _state.theme.primaryColor;
}

aura::Rgb8 AuraController::EffectiveAccentInk() const {
    if (_state.activeShelfIndex >= 0 && static_cast<size_t>(_state.activeShelfIndex) < _state.shelves.size()) {
        return aura::ContrastAccentInk(_state.shelves[static_cast<size_t>(_state.activeShelfIndex)].accent, IsLightTheme());
    }
    return aura::ContrastAccentInk(_state.theme.primaryColor, IsLightTheme());
}

std::string AuraController::BuildNdsBootstrapIniWithSavePath(
    const TitleEntry& entry,
    bool widescreen,
    const std::string& resolvedSavePath) {

    if (entry.ndsPath.empty() || resolvedSavePath.empty()) return {};
    for (const auto* path : {&entry.ndsPath, &resolvedSavePath})
        for (unsigned char ch : *path)
            if (ch < 32 || ch == 127) return {};

    char canonRom[AURA_MAX_SAVE_PATH]{};
    if (!aura_canonicalize_rom_path(entry.ndsPath.c_str(), canonRom, sizeof(canonRom))) {
        return {};
    }
    std::string ndsRel(canonRom);
    for (char& c : ndsRel) {
        if (c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            return {};
        }
    }

    char canonSav[AURA_MAX_SAVE_PATH]{};
    if (!aura_canonicalize_rom_path(resolvedSavePath.c_str(), canonSav, sizeof(canonSav))) {
        return {};
    }
    std::string cleanSav(canonSav);
    for (char& c : cleanSav) {
        if (c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            return {};
        }
    }

    std::ostringstream oss;
    oss << "[NDS-BOOTSTRAP]\n"
        << "NDS_PATH = sd:" << ndsRel << "\n"
        << "SAV_PATH = sd:" << cleanSav << "\n"
        << "LANGUAGE = -1\n"
        << "CONSOLE_MODEL = 2\n"
        << "DSI_MODE = 0\n"
        << "BOOST_CPU = -1\n"
        << "BOOST_VRAM = 0\n";
    (void)widescreen; // Preserved for older callers, unsupported without patch files.
    return oss.str();
}

std::string AuraController::BuildNdsBootstrapIni(
    const TitleEntry& entry,
    bool widescreen,
    bool isOwner,
    const std::string& uid8) {

    if (entry.ndsPath.empty()) return {};
    char canonRom[AURA_MAX_SAVE_PATH]{};
    if (!aura_canonicalize_rom_path(entry.ndsPath.c_str(), canonRom, sizeof(canonRom))) {
        return {};
    }

    char resolvedSav[AURA_MAX_SAVE_PATH]{};
    if (!aura_resolve_ds_slot_save_path(
            isOwner,
            uid8.c_str(),
            entry.productCode.c_str(),
            canonRom,
            entry.saveSlot,
            resolvedSav,
            sizeof(resolvedSav))) {
        return {};
    }

    return BuildNdsBootstrapIniWithSavePath(entry, widescreen, resolvedSav);
}

std::string AuraController::FormatBytesHuman(uint64_t bytes) {
    char buf[32];
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
        double gb = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
        std::snprintf(buf, sizeof(buf), "%.2f GB", gb);
    } else if (bytes >= 1024ULL * 1024ULL) {
        double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
        std::snprintf(buf, sizeof(buf), "%.0f MB", mb);
    } else {
        double kb = static_cast<double>(bytes) / 1024.0;
        std::snprintf(buf, sizeof(buf), "%.0f KB", kb);
    }
    return std::string(buf);
}

std::string AuraController::FormatPlayHours(uint32_t minutes) {
    if (!minutes) return "Time unavailable";
    if (minutes < 60) return std::to_string(minutes) + "m";
    char buf[32];
    uint32_t h = minutes / 60;
    uint32_t m = minutes % 60;
    std::snprintf(buf, sizeof(buf), "%uh %02um", static_cast<unsigned>(h), static_cast<unsigned>(m));
    return std::string(buf);
}

}  // namespace aura3ds
