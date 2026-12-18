#pragma once

#include "aura/gift_unwrap.hpp"
#include "aura/i18n.hpp"
#include "aura/metadata.hpp"
#include "aura/physics.hpp"
#include "aura/profiles.hpp"
#include "aura/shelves.hpp"
#include "aura/theme.hpp"
#include "aura3ds/backdrop_fx_loader.hpp"
#include "aura3ds/cia_installer.hpp"
#include "aura3ds/memories.hpp"
#include "aura3ds/net_receiver.hpp"
#include "aura3ds/qr_scanner.hpp"
#include "aura3ds/portrait_cache.hpp"
#include "aura3ds/save_manager.hpp"
#include "aura3ds/save_profile_swap.hpp"
#include "aura3ds/types.hpp"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace aura3ds {

// The grid, touch targets and D-pad must all advance by the same number of pixels.
struct LibraryGrid {
    static constexpr size_t columns = 4;
    static constexpr size_t rows = 3;
    static constexpr float pitch = 56.0f;
    static constexpr float TileY(size_t index, float offset) {
        return 36.0f + static_cast<float>(index / columns) * pitch - offset;
    }
    static constexpr bool Visible(float y) { return y >= 31.0f && y <= 153.0f; }
};

enum class ActiveModalKind : uint8_t {
    None = 0,
    CiaConfirm,
    RestoreConfirm,
    UninstallConfirm,
    DsChoice,
    SharedLaunchConsent,
    FreshSaveConfirm,
    ExternalImportConfirm,
    CartSpotlight,
    PushConfirm,
    QrConfirm,
};

struct DsChoice {
    TitleEntry game, card;
    bool preferCard;
};

struct PendingFreshSaveConfirm {
    TitleEntry target;
    std::string profileDisplay;
    bool isDrawerSwap = false;
};

struct PendingExternalImportConfirm {
    TitleEntry target;
    std::string sourceDir;
};

struct PendingUninstallTarget {
    uint64_t titleId = 0;
    uint8_t mediaType = 0;
    PlatformKind platform = PlatformKind::Ctr3ds;
    std::string name;
    std::string ndsPath;
};

struct PendingSharedLaunchConsent {
    TitleEntry target;
    std::string ownerDisplay;
    std::string reason;
};

struct PendingCiaConfirm {
    std::string path;
    std::string filename;
    std::string sourceLabel;
    std::string effectiveOrigin;
    uint64_t declaredTitleId = 0;
    uint64_t actualTitleId = 0;
    uint16_t titleVersion = 0;
    uint64_t fileSize = 0;
    std::string sha256Hex;
    bool titleIdMismatch = false;
    bool deleteAfterInstall = false;
};

struct AuraAppState {
    aura::AuraSettings settings;
    aura::AuraTheme theme = aura::CanonicalThemes()[0];
    aura::InertialScroller scroller;
    aura::GiftUnwrapSequence giftSeq;

    std::vector<TitleEntry> library;
    std::vector<size_t> filteredIndices;
    size_t selectedFilteredIdx = 0;

    AppView view = AppView::HomeGrid;
    AppView returnView = AppView::HomeGrid;
    FilterMode filter = FilterMode::All;
    bool drawerDetailsOpen = false;
    InstallerTab installerTab = InstallerTab::SdCia;
    LibraryTab libraryTab = LibraryTab::Titles;
    StudioTab studioTab = StudioTab::Themes;
    size_t studioThemePage = 0;
    size_t studioFxPage = 0;
    size_t libraryManagerPage = 0;
    size_t sdCiaPage = 0;
    std::vector<LoadedBackdropEffect> backdropEffects = []() { return ScanBackdropEffects("", ""); }();
    float switchGustVel = 0.0f;
    bool requestReloadEffects = false;
    bool showTechIds = false;

    // 8-page Dot-Grid Game Notes state
    std::array<std::vector<NoteStroke>, 8> notePages{};
    uint8_t activeNotePage = 0;
    uint8_t activePenColor = 0;

    std::vector<CiaFileEntry> ciaFiles;
    size_t selectedCiaIdx = 0;
    InstallProgress installProgress;
    bool deleteCiaAfterInstall = false;
    std::string pendingCiaInstallPath;
    std::optional<ApprovedCiaInstall> pendingApprovedCiaInstall;

    // Air Sync and QR confirmation sheets
    std::string airMessage;
    bool requestSecureAir = false;
    std::string secureKey;
    bool receiverDeleteCiaAfterInstall = false;
    std::optional<PendingIncomingPush> pendingPushConfirm;
    bool requestApprovePush = false;
    bool requestDeclinePush = false;

    std::optional<QrInstallRequest> pendingQrConfirm;
    std::optional<QrInstallRequest> approvedQrDownload;
    std::optional<PendingCiaConfirm> pendingCiaConfirm;
    bool requestApproveCiaInstall = false;
    bool requestDeclineCiaInstall = false;

    // Custom Shelves, Search, Cart Spotlight & Rosalina Memories
    std::vector<aura::CustomShelf> shelves;
    int activeShelfIndex = -1;
    std::string searchQuery;
    bool lastCartInserted = false;
    std::optional<TitleEntry> cartSpotlight;
    std::vector<MemoryPair> memories;
    size_t memoryIndex = 0;
    std::vector<uint16_t> memoryTopRgb565;
    std::vector<uint16_t> memoryBotRgb565;

    // Interactive hardware / service action requests
    bool requestStartQr = false;
    bool requestStopQr = false;
    bool qrCameraActive = false;
    bool requestInspectOrphans = false;
    OrphanTicketReport lastOrphanReport;
    bool requestBackupSave = false;
    std::string customBackupLabel;
    bool requestCustomBackupLabel = false;
    bool requestSearchKeyboard = false;
    bool requestNewShelfKeyboard = false;
    bool requestMinutesKeyboard = false;
    bool requestOpenMemories = false;
    int requestStepMemory = 0;
    bool requestMuteToggle = false;
    using PendingUninstallTarget = aura3ds::PendingUninstallTarget;
    using PendingSharedLaunchConsent = aura3ds::PendingSharedLaunchConsent;

    bool requestPrepareRestore = false;
    std::optional<RestorePreview> pendingRestoreConfirm;
    bool requestConfirmRestore = false;
    std::optional<PendingUninstallTarget> pendingUninstallConfirm;
    bool requestUninstallSelected = false;
    std::optional<DsChoice> dsChoice;
    std::optional<PendingSharedLaunchConsent> pendingSharedLaunchConsent;
    bool sharedLaunchConsented = false;
    std::optional<PendingFreshSaveConfirm> pendingFreshSaveConfirm;
    bool freshSaveConsented = false;
    std::optional<PendingExternalImportConfirm> pendingExternalImportConfirm;
    std::vector<uint64_t> pendingRecoveryTitles;
    bool requestClearPendingRecovery = false;
    std::string pendingRecoveryError;

    StorageSummary storage;
    std::string toastText;
    int toastFrames = 0;
    bool shouldExit = false;
    std::optional<TitleEntry> pendingLaunch;

    // Live hardware telemetry & Old/New 3DS scaling profile
    HardwareProfile hw = HardwareProfile::ForHardware(false);
    bool hasHbldr = false;
    uint32_t sdClusterSize = 0;
    bool requestReloadLibrary = false;
    bool requestSoftwareUpdate = false;
    bool reviewAirUpdate = false;
    float slider3d = 0.8f;
    uint8_t batteryLevel = 4;
    bool isCharging = false;
    bool wifiConnected = true;
    int clockHour = 12;
    int clockMin = 0;
    float floatTimeSec = 0.0f;
    float tiltX = 0.0f;
    float tiltY = 0.0f;
    std::string localIp = "192.168.1.42";

    // Multi-Profile ("Who's playing?") & Kid-Lock PIN state
    aura::ProfilesManifest profilesManifest = []() {
        aura::ProfilesManifest m;
        m.profiles.push_back(aura::DefaultOwnerProfile());
        return m;
    }();
    PortraitCache portraits;
    size_t profilePickerCursor = 0;
    std::string pendingPinUid8;
    std::string pinEntryBuffer;
    bool pinPromptOpen = false;
    bool pinSetupMode = false;
    bool requestOpenProfilePicker = false;
    bool requestSaveProfiles = false;
    bool requestCreateProfileKeyboard = false;
    std::string profileSaveTransferTargetUid;
    std::vector<QuarantinedSaveEntry> quarantinedSaves;
    size_t quarantineProfileCursor = 0;
    bool requestResolveQuarantine = false;
    std::string resolveQuarantineUid;
    SelectedCtrSaveInfo selectedCtrSaveInfo;
    bool requestSwapCtrSave = false;
    bool requestRefreshCtrSaveInfo = false;
    bool swapRecoveryBlocked = false;
    std::string swapRecoveryError;
    bool profilesManifestCorrupt = false;
    bool libraryIsDemo = false;
    bool libraryScanFailed = false;
    bool favoritesOverlayLoaded = true;
    bool playtimeOverlayLoaded = true;
    bool backlogOverlayLoaded = true;
#ifdef __3DS__
    std::string profileSdRoot = "sdmc:";
#else
    std::string profileSdRoot;
#endif

    ActiveModalKind TopActiveModal() const {
        if (pendingCiaConfirm.has_value()) return ActiveModalKind::CiaConfirm;
        if (pendingRestoreConfirm.has_value()) return ActiveModalKind::RestoreConfirm;
        if (pendingUninstallConfirm.has_value()) return ActiveModalKind::UninstallConfirm;
        if (dsChoice) return ActiveModalKind::DsChoice;
        if (pendingSharedLaunchConsent.has_value()) return ActiveModalKind::SharedLaunchConsent;
        if (pendingFreshSaveConfirm.has_value()) return ActiveModalKind::FreshSaveConfirm;
        if (pendingExternalImportConfirm.has_value()) return ActiveModalKind::ExternalImportConfirm;
        if (cartSpotlight.has_value()) return ActiveModalKind::CartSpotlight;
        if (pendingPushConfirm.has_value()) return ActiveModalKind::PushConfirm;
        if (pendingQrConfirm.has_value()) return ActiveModalKind::QrConfirm;
        return ActiveModalKind::None;
    }

    bool HasBlockingModal() const {
        return TopActiveModal() != ActiveModalKind::None;
    }
};

/// @brief Pure platform-independent controller driving all views, filters, settings, and launch state.
class AuraController {
public:
    AuraController();
    AuraAppState& State() { return _state; }
    const AuraAppState& State() const { return _state; }

    void LoadProfiles(const aura::ProfilesManifest& manifest);
    bool ApplyBootProfilePolicy();
    const aura::UserProfile& ActiveProfile() const;
    aura::UserProfile& ActiveProfileMutable();
    const aura::UserProfile* FindProfile(const std::string& uid8) const;
    std::string NextProfileUid8() const;
    bool SwitchActiveProfile(const std::string& uid8, const std::string& pinAttempt = "");
    bool BeginSwitchOrPinPrompt(const std::string& uid8);
    bool BeginSetPinPrompt(const std::string& uid8);
    bool ClearProfilePin(const std::string& uid8);
    bool PushPinInput(char keyChar);
    void CancelPinPrompt();
    bool CreateProfile(
        const std::string& displayName,
        uint8_t avatarId,
        const std::string& pinCombo = "");
    bool CopyOrMoveDsSaveBetweenProfiles(
        const TitleEntry& title,
        const std::string& fromUid,
        const std::string& toUid,
        bool moveFile,
        std::string& outError);
    bool TransferSelectedDsSaveToNextProfile(bool moveFile);
    static bool IsSharedSaveTitle(const TitleEntry& entry);

    void InitDefaultDemoLibrary();
    void SetLibrary(std::vector<TitleEntry> entries);
    void SetCiaFiles(std::vector<CiaFileEntry> files);
    void RebuildFilter();

    const TitleEntry* SelectedTitle() const;
    TitleEntry* SelectedTitleMutable();

    void SetFilter(FilterMode mode);
    void CycleFilter();
    void MoveSelection(int delta);
    void SelectFilteredIndex(size_t idx);

    void OpenView(AppView v);
    void CycleMainLayout();
    void GoBack();

    bool ToggleFavorite();
    uint8_t CycleSaveSlot();
    aura::BacklogRibbon CycleRibbon();
    void ToggleDrawerDetails();
    bool ToggleGuestLock();
    bool CanAccessAdminAction(std::string& outReason) const;

    // Custom Shelves, Search, Cart Spotlight & Auto Day/Night
    void CreateShelf(const std::string& name, bool addSelected = true);
    void CycleActiveShelf();
    bool ToggleSelectedInActiveShelf();
    std::string SelectedShelfLabel() const;
    void SetSearchQuery(const std::string& query);
    void OnCartSlotTransition(bool prevInserted, bool nowInserted, const TitleEntry* cartEntry);
    void ToggleAutoDayNight();
    void CycleDayTheme();
    void CycleNightTheme();
    bool ApplyAutoDayNightForHour(int hour24);
    void ToggleAudioMute();

    void TriggerGiftUnwrap();
    void SelectThemeByIndex(size_t idx);
    void CycleTheme();
    void StepStudioThemePage(int delta);
    void SetBackdropEffects(std::vector<LoadedBackdropEffect> effects);
    const LoadedBackdropEffect* ActiveBackdropEffect() const;
    bool SelectBackdropEffectByIndex(size_t idx);
    void StepStudioFxPage(int delta);
    void ToggleDarkMode();
    void StepDepth3D(int deltaPct);
    void ToggleHighContrast();
    void ToggleReducedMotion();
    void CycleLocale();
    aura::Locale CurrentLocale() const;
    const TitleEntry* SurpriseMe(uint32_t seedOverride = 0);

    // Game Notes & Activity Log
    void BeginNoteStroke(int16_t x, int16_t y);
    void AppendNotePoint(int16_t x, int16_t y);
    void UndoNoteStroke();
    void ClearNotePage();
    void SetNotePage(uint8_t page);
    void SetPenColor(uint8_t colorIdx);
    std::vector<size_t> GetRankedTitles() const;
    bool SaveNotesToSd() const;
    void LoadNotesFromSd();

    void ChooseDsRoute(bool card);
    bool RequestLaunchSelected();
    void RecordPreparedLaunch(const TitleEntry& target);
    void RequestInstallSelectedCia(bool deleteAfter);
    bool StageReceivedCiaForConfirmation(
        const std::string& savedPath,
        const std::string& filename,
        const std::string& sourceLabel,
        const std::string& effectiveOrigin,
        uint64_t declaredTitleId,
        const std::string& sha256Hex,
        bool deleteAfterInstall,
        std::string& outError);
    bool ApprovePendingCiaInstall();
    void DeclinePendingCiaInstall();
    void ShowToast(const std::string& msg, int frames = 110);
    void UpdateFrame(float dtSec);

    aura::Rgb8 EffectiveAccent() const;
    aura::Rgb8 EffectiveAccentInk() const;
    bool IsLightTheme() const;

    static std::string BuildNdsBootstrapIniWithSavePath(
        const TitleEntry& entry,
        bool widescreen,
        const std::string& resolvedSavePath);
    static std::string BuildNdsBootstrapIni(
        const TitleEntry& entry,
        bool widescreen,
        bool isOwner = true,
        const std::string& uid8 = "owner001");
    static std::string FormatBytesHuman(uint64_t bytes);
    static std::string FormatPlayHours(uint32_t minutes);

private:
    void RebuildFilterPreserving(const TitleEntry* previous);
    AuraAppState _state;
    uint32_t _rngState = 0x5A3F19C1u;

    void ClampSelection();
    void SyncScrollerBounds();
};

}  // namespace aura3ds
