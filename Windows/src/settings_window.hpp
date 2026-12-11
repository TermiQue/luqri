#pragma once

#include "d2d_ui.hpp"
#include "ipc.hpp"
#include "preferences.hpp"

namespace luqri {

class SettingsWindow {
public:
    enum class Section : int {
        Translation = 0,
        Ocr         = 1,
        Suppliers   = 2,
        Shortcuts   = 3,
        Permissions = 4,
        About       = 5,
        Count       = 6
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

    [[nodiscard]] bool IsVisible() const noexcept;
    [[nodiscard]] HWND Handle() const noexcept { return hwnd_; }
    [[nodiscard]] const Preferences& CurrentPreferences() const noexcept { return preferences_; }

private:
    enum class ControlKind : int {
        None = 0,
        NavPill,
        WinMinimize,
        WinMaximize,
        WinClose,
        SourceLangCombo,
        TargetLangCombo,
        TransSupplierToggle,
        UsageRingHover,
        JumpToSuppliers,
        OcrProviderCombo,
        SupplierRowHeader,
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
        LightweightToggle
    };

    struct HitRegion {
        ControlKind kind = ControlKind::None;
        D2D1_RECT_F rect{};
        bool scrollable = true;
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
        uint64_t version = 0;
        bool loading = false;
        bool loaded = false;
        bool liveAttempted = false;
        std::optional<double> used;
        double limit = 1.0;
        std::optional<int64_t> checkedAt;
        std::string note;
        std::string error;
    };

    struct AsyncUsagePayload {
        int slotIndex = 0;
        uint64_t version = 0;
        bool liveAttempted = false;
        std::optional<double> used;
        std::optional<int64_t> checkedAt;
        std::string note;
        std::string error;
    };

    struct AsyncShortcutPayload {
        uint64_t seq = 0;
        bool isRestore = false;
        Command command = Command::Translate;
        Shortcut binding{};
        std::vector<Command> unavailable;
        std::string error;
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
    void ToggleExpandSupplier(const std::string& supplierId);
    void LoadEditorForSupplier(const SupplierConfig& sup);
    void SaveExpandedSupplier();
    void ClearExpandedSupplierSecrets();
    void DeleteSupplier(const std::string& supplierId);
    void OpenAddSupplierMenu(D2D1_RECT_F anchorContentRect);

    // Language & OCR dropdowns
    void OpenSourceLanguageMenu(D2D1_RECT_F anchorContentRect);
    void OpenTargetLanguageMenu(D2D1_RECT_F anchorContentRect);
    void OpenOcrProviderMenu(D2D1_RECT_F anchorContentRect);

    // Async cloud quota querying
    static int UsageSlotIndex(CloudProvider provider, bool ocr) noexcept;
    static std::pair<CloudProvider, bool> UsageSlotProvider(int slot) noexcept;
    bool IsUsageSlotVisible(CloudProvider provider, bool ocr) const noexcept;
    void InvalidateUsageSlot(CloudProvider provider, bool ocr) noexcept;
    void RefreshVisibleUsageRings();
    void StartUsageQuery(CloudProvider provider, bool ocr, bool restart, bool requested);
    std::wstring FormatUsageTooltip(CloudProvider provider, bool ocr) const;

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
    float lastMouseDipX_ = -1.0f;
    float lastMouseDipY_ = -1.0f;

    // Scroll & section spy state
    Section activeSection_ = Section::Translation;
    std::array<float, static_cast<size_t>(Section::Count)> sectionTopY_{};
    float contentHeight_ = 0.0f;
    float scrollOffset_ = 0.0f;
    bool scrollAnimating_ = false;
    float scrollAnimStart_ = 0.0f;
    float scrollAnimTarget_ = 0.0f;
    uint64_t scrollAnimBeginTick_ = 0;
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
    uint64_t editorFeedbackUntilTick_ = 0;
    uint64_t caretBlinkResetTick_ = 0;

    // Quota usage slots: 0=VolcTrans, 1=AliTrans, 2=VolcOcr, 3=AliOcr
    std::array<UsageSlotState, 4> usageSlots_{};
    std::string billingMonth_;

    // Shortcut recorder state
    std::optional<Command> recordingCommand_;
    bool changingShortcut_ = false;
    uint32_t recPeakMods_ = 0;
    bool recSawNonModifier_ = false;
    std::optional<Shortcut> recPendingShortcut_;
    uint64_t recLastReleaseTick_ = 0;
    std::wstring recPromptOverride_;
    std::wstring shortcutStatus_;
    bool shortcutStatusIsError_ = false;
    uint64_t shortcutReqSeq_ = 0;

    // Hit regions & interaction state
    std::vector<HitRegion> hitRegions_;
    int hoveredHit_ = -1;
    int pressedHit_ = -1;
    bool timerRunning_ = false;
};

} // namespace luqri
