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
                      std::function<void()> onHideAllWindows,
                      std::function<void()> onQuitApp,
                      std::function<void()> onCancelExternalWork = nullptr);
    ~TranslationWindow();

    TranslationWindow(const TranslationWindow&) = delete;
    TranslationWindow& operator=(const TranslationWindow&) = delete;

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
        bool copied = false;
        std::wstring translatedText;
        std::wstring errorText;
        std::string targetLangCode;

        D2D1_RECT_F cardBounds{};
        D2D1_RECT_F headerBounds{};
        D2D1_RECT_F textViewportBounds{};
        D2D1_RECT_F speakBtnBounds{};
        D2D1_RECT_F copyBtnBounds{};

        ComPtr<IDWriteTextLayout> textLayout;
        float textHeightDip = 0.0f;
        float innerScrollY = 0.0f;
        uint64_t innerScrollbarUntilTick = 0;
        size_t selAnchor = 0;
        size_t selCaret = 0;

        [[nodiscard]] const std::wstring& SelectableText() const noexcept {
            return !translatedText.empty() ? translatedText : errorText;
        }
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
    void SyncTargetMonitorDpi(std::optional<POINT> anchorPt);
    void UpdateRichEditBounds();
    void RecalculateLayoutAndResize(bool allowShrink = true);
    void PositionForShow(std::optional<POINT> anchorPt);
    void KeepOnScreen();

    std::wstring GetSourceWideText() const;
    void SetSourceWideText(std::wstring_view text, bool selectAll = false);
    void RequestRichEditResize();
    void SyncSupplierCards(bool resetExpansion);
    void ClearCardResults(bool resetExpansion);
    void OnSourceEdited();
    void OpenSettingsAndDismiss();

    void CancelActiveRequests();
    void OnTranslateTriggered();
    void SubmitTranslation();
    void PasteAndTranslate();
    void SetPinned(bool pinned);
    void SetNotice(std::wstring message);

    // Offline SAPI5 TTS
    void SpeakText(std::string_view slotId, std::wstring_view text, std::string_view langHint);
    void StopSpeech() noexcept;
    bool EnsureVoiceForLanguage(const TranslationLanguage& lang);
    void OnSpeechEvent() noexcept;

    // Rendering & interaction
    void Render();
    void UpdateAnimationTimer();
    void UpdateHover(float dipX, float dipY);
    void OnLeftButtonDown(float dipX, float dipY, bool shiftHeld, bool doubleClick);
    void OnMouseMove(float dipX, float dipY, bool leftDown);
    void OnLeftButtonUp(float dipX, float dipY);
    bool OnMouseWheel(int delta, float dipX, float dipY);
    bool HandleKeyShortcut(UINT vk, bool ctrl, bool shift, bool alt);

    size_t HitTestCardText(const ResultCard& card, float dipX, float dipY) const;
    bool CopySelectedResultText() const;

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK RichEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                                 UINT_PTR subclassId, DWORD_PTR refData);

    std::shared_ptr<WindowSession> session_;
    std::function<Preferences()> getPreferences_;
    std::function<void()> onOpenSettings_;
    std::function<void()> onHideAllWindows_;
    std::function<void()> onQuitApp_;
    std::function<void()> onCancelExternalWork_;

    HWND hwnd_ = nullptr;
    HWND richEdit_ = nullptr;
    HFONT richFont_ = nullptr;
    D2DRenderer renderer_;
    NativeTooltip tooltip_;
    ThemePalette palette_;

    bool pinned_ = false;
    bool tookFocus_ = false;
    uint64_t presentSeq_ = 0;
    bool richEditFocused_ = false;
    bool suppressRichNotify_ = false;
    bool swallowNextReturnChar_ = false;
    bool imeComposing_ = false;
    bool loadingInput_ = false;
    bool isTranslating_ = false;
    int inputSequence_ = 0;

    std::wstring inputError_;
    bool emptyClipboardHint_ = false;
    bool missingSuppliersHint_ = false;
    std::wstring inlineNotice_;

    bool sourceCopied_ = false;
    float richContentHeightDip_ = 72.0f;
    float currentTotalHeightDip_ = 200.0f;

    uint64_t requestGeneration_ = 0;
    std::shared_ptr<CancellationSource> activeCancel_;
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

    D2D1_RECT_F noticeBounds_{};
    D2D1_RECT_F clipboardHintBounds_{};
    D2D1_RECT_F disabledCardBounds_{};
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
    bool speechPollTimerRunning_ = false;

    // Offline SAPI5 voice state
    ComPtr<ISpVoice> voice_;
    std::string activeSpeechSlot_;
};

} // namespace luqri
