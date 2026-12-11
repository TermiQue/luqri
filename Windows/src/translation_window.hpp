#pragma once

#include "d2d_ui.hpp"
#include "ipc.hpp"
#include "preferences.hpp"

#include <sapi.h>

namespace luqri {

class TranslationWindow {
public:
    TranslationWindow(std::shared_ptr<WindowSession> session,
                      std::function<Preferences()> getPreferences,
                      std::function<void()> onOpenSettings,
                      std::function<void()> onQuitApp);
    ~TranslationWindow();

    TranslationWindow(const TranslationWindow&) = delete;
    TranslationWindow& operator=(const TranslationWindow&) = delete;

    // Show floating window near cursor/saved position.
    // - If initialText has non-whitespace text: populate source editor; if autoTranslate is true, start translating.
    // - If initialText is empty and checkClipboardFallback is true: try clipboard; if non-empty, populate & translate;
    //   if clipboard is empty too, show empty-clipboard hint card.
    void PresentText(std::string_view initialText, bool autoTranslate, bool checkClipboardFallback,
                     std::optional<POINT> anchorPt = std::nullopt);

    // Show floating window in "正在识别文字" sweep state while async OCR runs.
    int BeginLoadingInput(std::optional<POINT> anchorPt = std::nullopt);

    // Deliver async OCR result matching sequence returned by BeginLoadingInput.
    void CompleteLoadingInput(int sequence, std::string_view recognizedText, bool autoTranslate,
                              std::string_view errorText = {});

    void Dismiss();
    void Destroy() noexcept;
    void RefreshPreferences();

    [[nodiscard]] bool IsVisible() const noexcept;
    [[nodiscard]] HWND Handle() const noexcept { return hwnd_; }

private:
    struct ResultCard {
        SupplierConfig supplier;
        bool expanded = true;
        bool loading = false;
        std::wstring translatedText;
        std::wstring errorText;
        std::string targetLangCode;

        D2D1_RECT_F cardBounds{};
        D2D1_RECT_F headerBounds{};
        D2D1_RECT_F textBounds{};
        D2D1_RECT_F speakBtnBounds{};
        D2D1_RECT_F copyBtnBounds{};

        ComPtr<IDWriteTextLayout> textLayout;
        float textHeightDip = 0.0f;
        size_t selAnchor = 0;
        size_t selCaret = 0;
        uint64_t copiedUntilTick = 0;
    };

    struct AsyncResultPayload {
        uint64_t generation = 0;
        std::string supplierId;
        std::wstring translatedText;
        std::wstring errorText;
        std::string targetLangCode;
    };

    bool EnsureWindow();
    void EnsureRichEdit();
    void ApplyThemeAndFonts();
    void UpdateRichEditBounds();
    void RecalculateLayoutAndResize(bool allowShrink = true);
    void PositionForShow(std::optional<POINT> anchorPt);
    void KeepOnScreen();

    std::wstring GetSourceWideText() const;
    void SetSourceWideText(std::wstring_view text, bool selectAll = false);
    void MeasureRichEditDesiredHeight();

    void CancelActiveRequests();
    void SubmitTranslation();
    void PasteAndTranslate();
    void SetPinned(bool pinned);
    void ShowNotice(std::wstring message, uint64_t durationMs = 3500);

    // Offline SAPI5 TTS
    void SpeakText(std::string_view slotId, std::wstring_view text, std::string_view langHint);
    void StopSpeech() noexcept;
    bool EnsureVoiceForLanguage(bool chinese);
    void OnSpeechEvent() noexcept;

    // Rendering & interaction
    void Render();
    void UpdateAnimationTimer();
    void UpdateHover(float dipX, float dipY);
    void OnLeftButtonDown(float dipX, float dipY, bool shiftHeld, bool doubleClick);
    void OnMouseMove(float dipX, float dipY, bool leftDown);
    void OnLeftButtonUp(float dipX, float dipY);
    void OnMouseWheel(int delta, float dipX, float dipY);
    bool HandleKeyShortcut(UINT vk, bool ctrl, bool shift);

    size_t HitTestCardText(const ResultCard& card, float dipX, float dipY) const;
    bool CopySelectedResultText() const;

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK RichEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                                 UINT_PTR subclassId, DWORD_PTR refData);

    std::shared_ptr<WindowSession> session_;
    std::function<Preferences()> getPreferences_;
    std::function<void()> onOpenSettings_;
    std::function<void()> onQuitApp_;

    HWND hwnd_ = nullptr;
    HWND richEdit_ = nullptr;
    HFONT richFont_ = nullptr;
    D2DRenderer renderer_;
    NativeTooltip tooltip_;
    ThemePalette palette_;

    bool pinned_ = false;
    bool hasPlacedOnce_ = false;
    bool richEditFocused_ = false;
    bool suppressRichNotify_ = false;
    bool imeComposing_ = false;
    bool loadingInput_ = false;
    int inputSequence_ = 0;

    bool emptyClipboardHint_ = false;
    bool missingSuppliersHint_ = false;
    std::wstring inlineNotice_;
    uint64_t noticeUntilTick_ = 0;

    uint64_t sourceCopiedUntilTick_ = 0;
    float richDesiredHeightDip_ = 64.0f;

    uint64_t requestGeneration_ = 0;
    std::shared_ptr<CancellationSource> activeCancel_;
    std::vector<std::string> activeRequestIds_;
    std::vector<ResultCard> cards_;

    // Layout rects (in DIPs)
    D2D1_RECT_F headerBounds_{};
    D2D1_RECT_F pinBtnBounds_{};
    D2D1_RECT_F settingsBtnBounds_{};
    D2D1_RECT_F closeBtnBounds_{};

    D2D1_RECT_F sourceCardBounds_{};
    D2D1_RECT_F editorBounds_{};
    D2D1_RECT_F srcSpeakBtnBounds_{};
    D2D1_RECT_F srcCopyBtnBounds_{};
    D2D1_RECT_F srcPasteBtnBounds_{};
    D2D1_RECT_F translateBtnBounds_{};

    D2D1_RECT_F hintCardBounds_{};
    D2D1_RECT_F openSettingsBtnBounds_{};
    D2D1_RECT_F resultsViewport_{};
    float resultsContentHeight_ = 0.0f;
    float resultsScrollY_ = 0.0f;
    uint64_t scrollbarVisibleUntilTick_ = 0;

    enum class HitZone : int {
        None = 0,
        HeaderDrag,
        PinBtn,
        SettingsBtn,
        CloseBtn,
        SrcSpeakBtn,
        SrcCopyBtn,
        SrcPasteBtn,
        TranslateBtn,
        OpenSettingsCta,
        CardHeader,
        CardText,
        CardSpeakBtn,
        CardCopyBtn
    };

    HitZone hoveredZone_ = HitZone::None;
    int hoveredCardIndex_ = -1;
    HitZone pressedZone_ = HitZone::None;
    int pressedCardIndex_ = -1;
    int selectingCardIndex_ = -1;
    bool timerRunning_ = false;

    // Offline SAPI5 voice state
    ComPtr<ISpVoice> voice_;
    std::string activeSpeechSlot_;
};

} // namespace luqri
