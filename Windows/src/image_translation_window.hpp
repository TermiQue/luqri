#pragma once

#include "d2d_ui.hpp"
#include "ocr_image.hpp"
#include "preferences.hpp"

namespace luqri {

class ImageTranslationWindow {
public:
    ImageTranslationWindow(std::function<Preferences()> getPreferences,
                           std::function<void()> onOpenSettings,
                           std::function<void()> onHideAllWindows,
                           std::function<void()> onQuitApp,
                           std::function<void()> onCancelWork = nullptr,
                           std::function<void()> onRetry = nullptr,
                           std::function<void(bool)> onShowOriginalChanged = nullptr);
    ~ImageTranslationWindow();

    ImageTranslationWindow(const ImageTranslationWindow&) = delete;
    ImageTranslationWindow& operator=(const ImageTranslationWindow&) = delete;

    // Show source screenshot immediately in loading state; returns a sequence ID for status/result updates.
    int BeginTranslation(const RawBitmap& sourceImage,
                         std::string_view subtitle,
                         std::optional<POINT> monitorPt = std::nullopt);

    void UpdateStatus(int sequence, std::string_view statusText);
    void CompleteTranslation(int sequence, const RawBitmap& translatedImage);
    void FailTranslation(int sequence, std::string_view errorText);

    void Dismiss();
    void Destroy() noexcept;
    void RefreshPreferences();

    [[nodiscard]] bool IsVisible() const noexcept;
    [[nodiscard]] bool IsPinned() const noexcept { return pinned_; }
    [[nodiscard]] HWND Handle() const noexcept { return hwnd_; }
    [[nodiscard]] const RawBitmap& SourceImage() const noexcept { return source_; }

private:
    enum class State : int {
        Idle = 0,
        Loading = 1,
        Ready = 2,
        Failed = 3
    };

    enum class HitZone : int {
        None = 0,
        HeaderDrag,
        ToggleOrigBtn,
        CopyBtn,
        PinBtn,
        SettingsBtn,
        CloseBtn,
        RetryBtn,
        SourcePane,
        ResultPane
    };

    bool EnsureWindow();
    void ApplyTheme();
    void SetPinned(bool pinned);
    void SetShowOriginal(bool show, bool notify);
    void CenterAndResize(std::optional<POINT> monitorPt);
    void RecalculateLayout();
    void RebuildBitmaps();
    void UpdateAnimationTimer();
    void Render();

    void CopyResultImage();
    void CopySourceImage();
    void ShowPaneContextMenu(float dipX, float dipY);

    void UpdateHover(float dipX, float dipY);
    void OnLeftButtonDown(float dipX, float dipY);
    void OnLeftButtonUp(float dipX, float dipY);

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    std::function<Preferences()> getPreferences_;
    std::function<void()> onOpenSettings_;
    std::function<void()> onHideAllWindows_;
    std::function<void()> onQuitApp_;
    std::function<void()> onCancelWork_;
    std::function<void()> onRetry_;
    std::function<void(bool)> onShowOriginalChanged_;

    HWND hwnd_ = nullptr;
    D2DRenderer renderer_;
    NativeTooltip tooltip_;
    ThemePalette palette_;
    bool hasDwmBorder_ = false;
    bool pinned_ = false;
    bool showOriginal_ = true;
    bool timerRunning_ = false;

    float winWidthDip_ = 480.0f;
    float winHeightDip_ = 360.0f;
    bool sideBySide_ = false; // true when source image is portrait (height > width)

    int sequence_ = 0;
    State state_ = State::Idle;
    std::wstring subtitle_;
    std::wstring statusText_;
    std::wstring errorText_;
    bool copiedFlash_ = false;

    RawBitmap source_;
    RawBitmap translated_;
    ComPtr<ID2D1Bitmap> sourceBmp_;
    ComPtr<ID2D1Bitmap> translatedBmp_;
    bool bitmapsDirty_ = false;

    D2D1_RECT_F headerBounds_{};
    D2D1_RECT_F toggleOrigBtnBounds_{};
    D2D1_RECT_F copyBtnBounds_{};
    D2D1_RECT_F pinBtnBounds_{};
    D2D1_RECT_F settingsBtnBounds_{};
    D2D1_RECT_F closeBtnBounds_{};
    D2D1_RECT_F sourceCardBounds_{};
    D2D1_RECT_F resultCardBounds_{};
    D2D1_RECT_F sourceHeaderBounds_{};
    D2D1_RECT_F resultHeaderBounds_{};
    D2D1_RECT_F sourceImgViewport_{};
    D2D1_RECT_F resultImgViewport_{};
    D2D1_RECT_F retryBtnBounds_{};

    HitZone hoveredZone_ = HitZone::None;
    HitZone pressedZone_ = HitZone::None;
    std::optional<POINT> lastMonitorPt_;
};

} // namespace luqri
