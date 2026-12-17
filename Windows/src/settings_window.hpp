#pragma once

#include "d2d_ui.hpp"
#include "ipc.hpp"
#include "preferences.hpp"
#include "updater.hpp"

namespace luqri {

class SettingsWindow {
public:
    enum class Section : int {
        Translation      = 0,
        Ocr              = 1,
        ImageTranslation = 2,
        Suppliers        = 3,
        Shortcuts        = 4,
        Permissions      = 5,
        RunningMode      = 6,
        About            = 7,
        Count            = 8
    };

    SettingsWindow(std::shared_ptr<WindowSession> session,
                   Preferences initialPreferences,
                   std::vector<Command> initialUnavailable,
                   std::function<void(const Preferences&)> onPreferencesChanged,
                   std::function<void()> onHideAllWindows = nullptr,
                   std::function<void()> onQuitApp = nullptr);
    ~SettingsWindow();

    SettingsWindow(const SettingsWindow&) = delete;
    SettingsWindow& operator=(const SettingsWindow&) = delete;

    void Present(std::optional<Section> jumpTo = std::nullopt);
    void Dismiss();
    void Destroy() noexcept;

    void UpdateUnavailableShortcuts(std::vector<Command> unavailable);
    void UpdateAutoUpdateStatus(UpdateStatusSnapshot status);
    void ReloadPreferences();

    [[nodiscard]] bool IsVisible() const noexcept;
    [[nodiscard]] HWND Handle() const noexcept { return hwnd_; }
    [[nodiscard]] const Preferences& CurrentPreferences() const noexcept { return preferences_; }

private:
    enum class ControlKind : int {
        None = 0,
        NavPill,
        SidebarUpgradeBtn,
        WinMinimize,
        WinMaximize,
        WinClose,
        SourceLangCombo,
        TargetLangCombo,
        TransSupplierToggle,
        UsageRingHover,
        JumpToSuppliers,
        OcrProviderCombo,
        ImageModeCombo,
        ImageProviderCombo,
        ImageStitchOcrCombo,
        ImageStitchTransCombo,
        ImageShowOriginalToggle,
        SupplierRowHeader,
        SupplierCapIcon,
        EditorCapStatusIcon,
        EditorCheckCapsBtn,
        AddSupplierBtn,
        EditorTextField,
        EditorAllowKeyless,
        EditorFieldCopy,
        EditorFieldPaste,
        EditorSaveBtn,
        EditorClearKeyBtn,
        EditorDeleteBtn,
        UrlLink,
        ShortcutRecordBtn,
        RestoreShortcutsBtn,
        StartupToggle,
        LightweightToggle,
        CheckUpdateBtn,
        ApplyUpdateBtn,
        CancelUpdateBtn,
        AutoCheckUpdateToggle
    };

    struct HitRegion {
        ControlKind kind = ControlKind::None;
        D2D1_RECT_F rect{};
        bool scrollable = true;
        bool enabled = true;
        int index = 0;
        std::string strId;
        std::wstring url;
        std::wstring tooltip;
    };

    struct SupplierDraft {
        std::array<std::wstring, 5> fields{};
        bool allowKeyless = false;
    };

    struct UsageSlotState {
        bool querying = false;
        bool liveAttempted = false;
        uint64_t version = 0;
        double limit = 1.0;
        std::optional<double> used;
        std::wstring status;
    };

    struct AsyncUsagePayload {
        int slotIndex = 0;
        uint64_t version = 0;
        bool liveAttempt = false;
        std::optional<double> used;
        std::wstring status;
    };

    struct AsyncCapabilitiesPayload {
        CloudProvider provider = CloudProvider::Volcengine;
        uint64_t version = 0;
        bool userInitiated = false;
        bool autoEnableOnFirstConfig = false;
        std::optional<ProviderCapabilities> caps;
        std::string error;
    };

    struct AsyncShortcutPayload {
        uint64_t seq = 0;
        bool isRestore = false;
        Command command = Command::Translate;
        Shortcut shortcut{};
        std::string error;
        std::vector<Command> unavailable;
    };

    bool EnsureWindow();
    void ApplyThemeAndBackdrop();
    void SaveAndNotify();
    void ReadStartupSetting();

    // Layout & rendering
    void BuildLayout();
    void LayoutOrPaint(bool paint);
    void Render();
    void UpdateAnimationTimer();

    // Navigation & smooth scroll
    void ScrollToSection(Section sec, bool animate = true);
    void ScrollToOffset(float targetY, bool animate = true);
    void UpdateActiveSectionFromScroll() noexcept;

    // Supplier inline editor
    void SyncCurrentDraft();
    void CommitOrSyncExpandedDraft();
    void ToggleExpandSupplier(const std::string& supplierId);
    void LoadEditorForSupplier(const SupplierConfig& sup);
    bool CanSaveExpandedSupplier(const SupplierConfig& sup) const;
    void SaveExpandedSupplier();
    void ClearExpandedSupplierSecrets();
    void DeleteSupplier(const std::string& supplierId);
    void OpenAddSupplierMenu(D2D1_RECT_F anchorContentRect);

    // Language, OCR & Image Translation dropdowns
    void OpenSourceLanguageMenu(D2D1_RECT_F anchorContentRect);
    void OpenTargetLanguageMenu(D2D1_RECT_F anchorContentRect);
    void OpenOcrProviderMenu(D2D1_RECT_F anchorContentRect);
    void OpenImageModeMenu(D2D1_RECT_F anchorContentRect);
    void OpenImageProviderMenu(D2D1_RECT_F anchorContentRect);
    void OpenImageStitchOcrMenu(D2D1_RECT_F anchorContentRect);
    void OpenImageStitchTransMenu(D2D1_RECT_F anchorContentRect);

    // Async cloud quota & capability querying
    static constexpr int kUsageSlotCount = 6;
    static int UsageSlotIndex(CloudProvider provider, UsageKind kind) noexcept;
    static std::pair<CloudProvider, UsageKind> SlotToProviderAndKind(int slot) noexcept;
    void RefreshVisibleUsageRings();
    void RequestUsage(CloudProvider provider, UsageKind kind, bool requested);
    void InvalidateProviderUsage(CloudProvider provider);
    void RequestCapabilityCheck(CloudProvider provider, bool userInitiated, bool autoEnableOnFirstConfig = false);
    void OnCapabilitiesChecked(const AsyncCapabilitiesPayload& payload);
    bool IsCheckingCapabilities(CloudProvider provider) const noexcept;
    std::wstring FormatUsagePopoverText(int slot) const;

    // Shortcut recorder
    void BeginShortcutRecording(Command cmd);
    void CancelShortcutRecording(bool resumeHooks = true);
    void CommitRecordedShortcut(Command cmd, const Shortcut& shortcut);
    void RestoreDefaultShortcuts();
    bool HandleRecorderKey(UINT msg, uint32_t rawVk, LPARAM lParam);
    bool HandleRecorderMouse(MouseShortcutButton button);
    static uint32_t CurrentHeldModifiers() noexcept;

    // Mouse / Keyboard handlers
    int HitTestRegion(float dipX, float dipY) const;
    void UpdateHover(float dipX, float dipY);
    void RefreshHoverAtCursor();
    void OnLeftButtonDown(float dipX, float dipY, bool shiftHeld, bool doubleClick);
    void OnMouseMove(float dipX, float dipY, bool leftDown);
    void OnLeftButtonUp(float dipX, float dipY);
    void OnMouseWheel(int delta);

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    std::shared_ptr<WindowSession> session_;
    Preferences preferences_;
    std::vector<Command> unavailableCommands_;
    std::function<void(const Preferences&)> onPreferencesChanged_;
    std::function<void()> onHideAllWindows_;
    std::function<void()> onQuitApp_;

    HWND hwnd_ = nullptr;
    D2DRenderer renderer_;
    NativeTooltip tooltip_;
    ThemePalette palette_;
    bool frostedActive_ = false;
    bool startupEnabled_ = false;
    std::wstring startupStatus_;

    float winWidthDip_ = 780.0f;
    float winHeightDip_ = 590.0f;

    // Scroll & section spy state
    Section activeSection_ = Section::Translation;
    std::array<float, static_cast<size_t>(Section::Count)> sectionTopY_{};
    float contentHeight_ = 0.0f;
    float scrollOffset_ = 0.0f;
    SmoothScroller scroller_;
    uint64_t scrollbarVisibleUntilTick_ = 0;
    bool draggingScrollbar_ = false;
    float scrollbarDragGrabY_ = 0.0f;
    float scrollbarDragStartOffset_ = 0.0f;

    // Inline supplier editor state
    std::string expandedSupplierId_;
    std::array<D2DTextField, 5> editorFields_{};
    int editorFieldCount_ = 0;
    int focusedField_ = -1;
    bool draggingFieldText_ = false;
    bool editorAllowKeyless_ = false;
    bool editorDirty_ = false;
    std::unordered_map<std::string, SupplierDraft> drafts_;
    std::wstring editorFeedback_;
    bool editorFeedbackIsError_ = false;
    uint64_t caretBlinkResetTick_ = 0;

    // Quota usage slots: 0=VolcTrans, 1=AliTrans, 2=VolcOcr, 3=AliOcr, 4=VolcImg, 5=AliImg
    std::string billingMonth_;
    std::array<UsageSlotState, kUsageSlotCount> usageSlots_{};

    // Capability check state: 0=Volcengine, 1=Aliyun
    std::array<bool, 2> capChecking_{false, false};
    std::array<uint64_t, 2> capCheckVersion_{0, 0};

    // Shortcut recorder state
    std::optional<Command> recordingCommand_;
    bool changingShortcuts_ = false;
    uint32_t recPeakMods_ = 0;
    bool recSawNonModifier_ = false;
    std::optional<Shortcut> recPendingShortcut_;
    uint64_t recLastReleaseTick_ = 0;
    std::wstring recPromptOverride_;
    std::wstring shortcutStatus_;
    bool shortcutStatusIsError_ = false;
    uint64_t shortcutReqSeq_ = 0;

    // Auto-update UI state
    UpdateStatusSnapshot updateStatus_{};

    // Hit regions & interaction state
    std::vector<HitRegion> hitRegions_;
    int hoveredHit_ = -1;
    int pressedHit_ = -1;
    bool timerRunning_ = false;
    UINT timerIntervalMs_ = 0;
};

} // namespace luqri
