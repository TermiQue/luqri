#include "image_translation_window.hpp"

#include <windowsx.h>

namespace luqri {

namespace {

constexpr wchar_t kImgTransWndClass[] = L"Luqri.ImageTranslationWindow";

constexpr UINT WM_APP_IMG_DESTROY_SELF = WM_APP + 71;
constexpr UINT_PTR kTimerAnim = 1;
constexpr UINT_PTR kTimerCopyReset = 2;

constexpr float kOuterPadDip    = 12.0f;
constexpr float kHeaderHeightDip = 36.0f;
constexpr float kPaneGapDip     = 10.0f;
constexpr float kCardRadiusDip  = 9.0f;
constexpr float kCardPadDip     = 8.0f;
constexpr float kPaneLabelHDip  = 20.0f;
constexpr float kMinWinWDip     = 340.0f;
constexpr float kMinWinHDip     = 260.0f;
constexpr float kBtnSizeDip     = 26.0f;
constexpr float kBtnGapDip      = 4.0f;

D2D1_RECT_F FitAspectRect(const D2D1_RECT_F& viewport, int imgW, int imgH) noexcept {
    float vw = std::max(1.0f, viewport.right - viewport.left);
    float vh = std::max(1.0f, viewport.bottom - viewport.top);
    if (imgW <= 0 || imgH <= 0) return viewport;
    float scale = std::min(vw / static_cast<float>(imgW), vh / static_cast<float>(imgH));
    float dw = static_cast<float>(imgW) * scale;
    float dh = static_cast<float>(imgH) * scale;
    float x = viewport.left + (vw - dw) * 0.5f;
    float y = viewport.top + (vh - dh) * 0.5f;
    return D2D1::RectF(x, y, x + dw, y + dh);
}

ComPtr<ID2D1Bitmap> UploadBgraBitmap(ID2D1RenderTarget* rt, const RawBitmap& raw) {
    if (!rt || raw.Empty()) return nullptr;
    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        96.0f, 96.0f);
    ComPtr<ID2D1Bitmap> bmp;
    HRESULT hr = rt->CreateBitmap(
        D2D1::SizeU(static_cast<UINT32>(raw.width), static_cast<UINT32>(raw.height)),
        raw.bgra.data(),
        static_cast<UINT32>(raw.width * 4),
        props,
        &bmp);
    return SUCCEEDED(hr) ? bmp : nullptr;
}

} // namespace

ImageTranslationWindow::ImageTranslationWindow(std::function<Preferences()> getPreferences,
                                               std::function<void()> onOpenSettings,
                                               std::function<void()> onHideAllWindows,
                                               std::function<void()> onQuitApp,
                                               std::function<void()> onCancelWork,
                                               std::function<void()> onRetry)
    : getPreferences_(std::move(getPreferences)),
      onOpenSettings_(std::move(onOpenSettings)),
      onHideAllWindows_(std::move(onHideAllWindows)),
      onQuitApp_(std::move(onQuitApp)),
      onCancelWork_(std::move(onCancelWork)),
      onRetry_(std::move(onRetry)) {
    palette_ = ThemePalette::Detect();
}

ImageTranslationWindow::~ImageTranslationWindow() {
    Destroy();
}

bool ImageTranslationWindow::IsVisible() const noexcept {
    return hwnd_ != nullptr && IsWindow(hwnd_) && IsWindowVisible(hwnd_);
}

bool ImageTranslationWindow::EnsureWindow() {
    if (hwnd_ && IsWindow(hwnd_)) return true;

    static bool registered = false;
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        if (!IsWindows11OrGreater()) {
            wc.style |= CS_DROPSHADOW;
        }
        wc.lpfnWndProc = &ImageTranslationWindow::WndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_LUQRI_APP));
        wc.hIconSm = wc.hIcon;
        wc.lpszClassName = kImgTransWndClass;
        RegisterClassExW(&wc);
        registered = true;
    }

    palette_ = ThemePalette::Detect();
    hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kImgTransWndClass,
        L"Luqri 图片翻译",
        WS_POPUP | WS_THICKFRAME | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
        0, 0, 560, 420,
        nullptr, nullptr, hInst, this);
    if (!hwnd_) return false;

    SetWindowCloaked(hwnd_, true);
    ApplyDwmWindowFrame(hwnd_, palette_.dark, true);
    renderer_.Attach(hwnd_, false);
    tooltip_.Init(hwnd_);
    ApplyTheme();
    SetPinned(pinned_);
    return true;
}

void ImageTranslationWindow::ApplyTheme() {
    if (!hwnd_) return;
    ApplyDwmWindowFrame(hwnd_, palette_.dark, true);
    hasDwmBorder_ = SetDwmWindowBorderColor(hwnd_, palette_.translationOutline);
}

void ImageTranslationWindow::SetPinned(bool pinned) {
    pinned_ = pinned;
    if (hwnd_ && IsWindow(hwnd_)) {
        SetWindowPos(hwnd_, pinned_ ? HWND_TOPMOST : HWND_NOTOPMOST,
                     0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void ImageTranslationWindow::ComputeInitialSizeAndPosition(std::optional<POINT> anchorPt) {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    POINT pt{};
    if (anchorPt.has_value()) {
        pt = *anchorPt;
    } else {
        GetCursorPos(&pt);
    }
    RECT work = GetMonitorWorkArea(pt);
    // Temporarily move near target monitor to query its exact DPI scale.
    SetWindowPos(hwnd_, nullptr,
                 work.left + (work.right - work.left) / 2,
                 work.top + (work.bottom - work.top) / 2,
                 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    float scale = GetWindowDpiScale(hwnd_);
    float workWDip = static_cast<float>(work.right - work.left) / scale;
    float workHDip = static_cast<float>(work.bottom - work.top) / scale;
    float maxWDip = std::max(kMinWinWDip, workWDip * 0.84f);
    float maxHDip = std::max(kMinWinHDip, workHDip * 0.84f);

    // Choose horizontal (side-by-side) for portrait/tall images, vertical (stacked) for landscape/square images.
    sideBySide_ = (source_.height > source_.width);

    float natImgWDip = std::max(120.0f, static_cast<float>(source_.width) / scale);
    float natImgHDip = std::max(80.0f, static_cast<float>(source_.height) / scale);

    float chromeWDip = kOuterPadDip * 2.0f + (sideBySide_ ? (kPaneGapDip + kCardPadDip * 4.0f) : (kCardPadDip * 2.0f));
    float chromeHDip = kOuterPadDip * 2.0f + kHeaderHeightDip +
                       (sideBySide_ ? (kCardPadDip * 2.0f + kPaneLabelHDip)
                                    : (kPaneGapDip + kCardPadDip * 4.0f + kPaneLabelHDip * 2.0f));

    float availPaneWDip = sideBySide_ ? std::max(120.0f, (maxWDip - chromeWDip) * 0.5f)
                                      : std::max(160.0f, maxWDip - chromeWDip);
    float availPaneHDip = sideBySide_ ? std::max(120.0f, maxHDip - chromeHDip)
                                      : std::max(90.0f, (maxHDip - chromeHDip) * 0.5f);

    float fitScale = std::min({1.0f, availPaneWDip / natImgWDip, availPaneHDip / natImgHDip});
    float paneImgW = std::max(sideBySide_ ? 150.0f : 260.0f, natImgWDip * fitScale);
    float paneImgH = std::max(sideBySide_ ? 160.0f : 100.0f, natImgHDip * fitScale);

    winWidthDip_ = std::clamp(
        chromeWDip + (sideBySide_ ? paneImgW * 2.0f : paneImgW),
        kMinWinWDip, maxWDip);
    winHeightDip_ = std::clamp(
        chromeHDip + (sideBySide_ ? paneImgH : paneImgH * 2.0f),
        kMinWinHDip, maxHDip);

    int pxW = static_cast<int>(std::lround(winWidthDip_ * scale));
    int pxH = static_cast<int>(std::lround(winHeightDip_ * scale));

    int x = pt.x - pxW / 2;
    int y = pt.y + static_cast<int>(std::lround(14.0f * scale));
    if (y + pxH > work.bottom - 12) {
        y = pt.y - pxH - static_cast<int>(std::lround(14.0f * scale));
    }
    x = std::clamp(x, static_cast<int>(work.left) + 12, std::max(static_cast<int>(work.left) + 12, static_cast<int>(work.right) - pxW - 12));
    y = std::clamp(y, static_cast<int>(work.top) + 12, std::max(static_cast<int>(work.top) + 12, static_cast<int>(work.bottom) - pxH - 12));

    SetWindowPos(hwnd_, pinned_ ? HWND_TOPMOST : HWND_NOTOPMOST,
                 x, y, pxW, pxH, SWP_NOACTIVATE);
    renderer_.Resize(static_cast<UINT>(std::max(1, pxW)),
                     static_cast<UINT>(std::max(1, pxH)),
                     scale * 96.0f);
    RecalculateLayout();
}

void ImageTranslationWindow::RecalculateLayout() {
    headerBounds_ = D2D1::RectF(0.0f, 0.0f, winWidthDip_, kHeaderHeightDip);

    float btnY = (kHeaderHeightDip - kBtnSizeDip) * 0.5f;
    float rx = winWidthDip_ - kOuterPadDip;
    closeBtnBounds_ = D2D1::RectF(rx - kBtnSizeDip, btnY, rx, btnY + kBtnSizeDip);
    rx -= kBtnSizeDip + kBtnGapDip;
    settingsBtnBounds_ = D2D1::RectF(rx - kBtnSizeDip, btnY, rx, btnY + kBtnSizeDip);
    rx -= kBtnSizeDip + kBtnGapDip;
    pinBtnBounds_ = D2D1::RectF(rx - kBtnSizeDip, btnY, rx, btnY + kBtnSizeDip);
    rx -= kBtnSizeDip + kBtnGapDip;
    copyBtnBounds_ = D2D1::RectF(rx - kBtnSizeDip, btnY, rx, btnY + kBtnSizeDip);

    float bodyTop = kHeaderHeightDip + 2.0f;
    float bodyLeft = kOuterPadDip;
    float bodyRight = std::max(bodyLeft + 100.0f, winWidthDip_ - kOuterPadDip);
    float bodyBottom = std::max(bodyTop + 100.0f, winHeightDip_ - kOuterPadDip);
    float bodyW = bodyRight - bodyLeft;
    float bodyH = bodyBottom - bodyTop;

    if (sideBySide_) {
        float halfW = std::max(60.0f, (bodyW - kPaneGapDip) * 0.5f);
        sourceCardBounds_ = D2D1::RectF(bodyLeft, bodyTop, bodyLeft + halfW, bodyBottom);
        resultCardBounds_ = D2D1::RectF(sourceCardBounds_.right + kPaneGapDip, bodyTop, bodyRight, bodyBottom);
    } else {
        float halfH = std::max(60.0f, (bodyH - kPaneGapDip) * 0.5f);
        sourceCardBounds_ = D2D1::RectF(bodyLeft, bodyTop, bodyRight, bodyTop + halfH);
        resultCardBounds_ = D2D1::RectF(bodyLeft, sourceCardBounds_.bottom + kPaneGapDip, bodyRight, bodyBottom);
    }

    sourceImgViewport_ = D2D1::RectF(
        sourceCardBounds_.left + kCardPadDip,
        sourceCardBounds_.top + kCardPadDip + kPaneLabelHDip,
        sourceCardBounds_.right - kCardPadDip,
        sourceCardBounds_.bottom - kCardPadDip);
    resultImgViewport_ = D2D1::RectF(
        resultCardBounds_.left + kCardPadDip,
        resultCardBounds_.top + kCardPadDip + kPaneLabelHDip,
        resultCardBounds_.right - kCardPadDip,
        resultCardBounds_.bottom - kCardPadDip);

    float rcx = (resultImgViewport_.left + resultImgViewport_.right) * 0.5f;
    float rcy = (resultImgViewport_.top + resultImgViewport_.bottom) * 0.5f;
    retryBtnBounds_ = D2D1::RectF(rcx - 36.0f, rcy + 18.0f, rcx + 36.0f, rcy + 44.0f);
}

void ImageTranslationWindow::RebuildBitmaps() {
    sourceBmp_.Reset();
    translatedBmp_.Reset();
    ID2D1RenderTarget* rt = renderer_.Target();
    if (rt) {
        if (!source_.Empty()) sourceBmp_ = UploadBgraBitmap(rt, source_);
        if (!translated_.Empty()) translatedBmp_ = UploadBgraBitmap(rt, translated_);
    }
    bitmapsDirty_ = false;
}

void ImageTranslationWindow::UpdateAnimationTimer() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    bool need = (state_ == State::Loading) && IsVisible() && IsClientAnimationEnabled();
    if (need && !timerRunning_) {
        SetTimer(hwnd_, kTimerAnim, 16, nullptr);
        timerRunning_ = true;
    } else if (!need && timerRunning_) {
        KillTimer(hwnd_, kTimerAnim);
        timerRunning_ = false;
    }
}

int ImageTranslationWindow::BeginTranslation(const RawBitmap& sourceImage,
                                             std::string_view subtitle,
                                             std::optional<POINT> anchorPt) {
    bool wasVisible = IsVisible();
    if (!EnsureWindow()) return 0;

    ThemePalette latest = ThemePalette::Detect();
    if (latest.dark != palette_.dark) {
        palette_ = latest;
        ApplyTheme();
    }

    ++sequence_;
    state_ = State::Loading;
    subtitle_ = ToWide(subtitle);
    statusText_ = L"正在翻译图片…";
    errorText_.clear();
    copiedFlash_ = false;
    source_ = sourceImage;
    translated_ = RawBitmap{};
    sourceBmp_.Reset();
    translatedBmp_.Reset();
    bitmapsDirty_ = true;
    lastAnchor_ = anchorPt;
    hoveredZone_ = HitZone::None;
    pressedZone_ = HitZone::None;

    ComputeInitialSizeAndPosition(anchorPt);

    if (!wasVisible || IsWindowCloaked(hwnd_)) {
        SetWindowCloaked(hwnd_, true);
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        Render();
        ValidateRect(hwnd_, nullptr);
        GdiFlush();
        SetWindowCloaked(hwnd_, false);
    }
    SetForegroundWindow(hwnd_);
    Render();
    UpdateAnimationTimer();
    return sequence_;
}

void ImageTranslationWindow::UpdateStatus(int sequence, std::string_view statusText) {
    if (sequence != sequence_ || state_ != State::Loading) return;
    statusText_ = ToWide(statusText);
    if (hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
}

void ImageTranslationWindow::CompleteTranslation(int sequence, const RawBitmap& translatedImage) {
    if (sequence != sequence_) return;
    state_ = State::Ready;
    translated_ = translatedImage;
    errorText_.clear();
    bitmapsDirty_ = true;
    UpdateAnimationTimer();
    if (hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
}

void ImageTranslationWindow::FailTranslation(int sequence, std::string_view errorText) {
    if (sequence != sequence_) return;
    state_ = State::Failed;
    errorText_ = ToWide(errorText);
    translated_ = RawBitmap{};
    translatedBmp_.Reset();
    UpdateAnimationTimer();
    if (hwnd_ && IsWindow(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
}

void ImageTranslationWindow::Dismiss() {
    if (state_ == State::Loading && onCancelWork_) {
        onCancelWork_();
    }
    PopupMenu::DismissActive();
    tooltip_.Hide();
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    if (timerRunning_) {
        KillTimer(hwnd_, kTimerAnim);
        timerRunning_ = false;
    }
    KillTimer(hwnd_, kTimerCopyReset);
    ShowWindow(hwnd_, SW_HIDE);
    if (getPreferences_ && getPreferences_().lightweightMode) {
        PostMessageW(hwnd_, WM_APP_IMG_DESTROY_SELF, 0, 0);
    }
}

void ImageTranslationWindow::Destroy() noexcept {
    if (hwnd_ && IsWindow(hwnd_)) {
        if (timerRunning_) {
            KillTimer(hwnd_, kTimerAnim);
            timerRunning_ = false;
        }
        KillTimer(hwnd_, kTimerCopyReset);
    }
    sourceBmp_.Reset();
    translatedBmp_.Reset();
    renderer_.Detach();
    if (hwnd_ && IsWindow(hwnd_)) {
        DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
    source_ = RawBitmap{};
    translated_ = RawBitmap{};
}

void ImageTranslationWindow::RefreshPreferences() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    ThemePalette latest = ThemePalette::Detect();
    if (latest.dark != palette_.dark) {
        palette_ = latest;
        ApplyTheme();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void ImageTranslationWindow::CopyResultImage() {
    if (state_ != State::Ready || translated_.Empty()) return;
    if (WriteClipboardImage(hwnd_, translated_.width, translated_.height, translated_.bgra.data())) {
        copiedFlash_ = true;
        copiedUntilTick_ = TickMs() + 1400;
        if (hwnd_) {
            SetTimer(hwnd_, kTimerCopyReset, 1450, nullptr);
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}

void ImageTranslationWindow::CopySourceImage() {
    if (source_.Empty()) return;
    WriteClipboardImage(hwnd_, source_.width, source_.height, source_.bgra.data());
}

void ImageTranslationWindow::ShowPaneContextMenu(float dipX, float dipY) {
    if (!hwnd_) return;
    std::vector<PopupMenuItem> items;
    PopupMenuItem copyRes;
    copyRes.id = 1;
    copyRes.title = L"复制译图";
    copyRes.iconResId = IDR_SVG_COPY;
    copyRes.accentIcon = false;
    copyRes.enabled = (state_ == State::Ready && !translated_.Empty());
    items.push_back(std::move(copyRes));

    PopupMenuItem copySrc;
    copySrc.id = 2;
    copySrc.title = L"复制原图";
    copySrc.iconResId = IDR_SVG_IMAGE;
    copySrc.accentIcon = false;
    copySrc.enabled = !source_.Empty();
    items.push_back(std::move(copySrc));

    float scale = GetWindowDpiScale(hwnd_);
    POINT pt{static_cast<int>(std::lround(dipX * scale)), static_cast<int>(std::lround(dipY * scale))};
    ClientToScreen(hwnd_, &pt);

    PopupMenu::Show(hwnd_, pt, 132.0f, std::move(items), palette_,
        [this](int id) {
            if (id == 1) CopyResultImage();
            else if (id == 2) CopySourceImage();
        });
}

void ImageTranslationWindow::Render() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    if (!renderer_.BeginDraw()) {
        renderer_.Attach(hwnd_, false);
        bitmapsDirty_ = true;
        if (!renderer_.BeginDraw()) return;
    }
    if (bitmapsDirty_) {
        RebuildBitmaps();
    }

    renderer_.Clear(palette_.translationSurface);
    renderer_.SetClearTypeText(true);

    // Header
    float midY = kHeaderHeightDip * 0.5f;
    D2D1_RECT_F iconRc = D2D1::RectF(kOuterPadDip, midY - 7.5f, kOuterPadDip + 15.0f, midY + 7.5f);
    renderer_.DrawSvg(IDR_SVG_IMAGE, iconRc, palette_.translationAccent, 1.40f);

    std::wstring title = L"图片翻译";
    D2D1_SIZE_F titleSz = renderer_.MeasureText(title, 120.0f, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, false);
    renderer_.DrawTextStr(title,
                          D2D1::RectF(iconRc.right + 7.0f, 0.0f, iconRc.right + 7.0f + titleSz.width + 4.0f, kHeaderHeightDip),
                          13.0f, palette_.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);

    if (!subtitle_.empty()) {
        float subLeft = iconRc.right + 16.0f + std::ceil(titleSz.width);
        float subRight = copyBtnBounds_.left - 8.0f;
        if (subRight > subLeft + 30.0f) {
            renderer_.DrawTextStr(subtitle_,
                                  D2D1::RectF(subLeft, 0.0f, subRight, kHeaderHeightDip),
                                  11.5f, palette_.muted, DWRITE_FONT_WEIGHT_NORMAL,
                                  DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
        }
    }

    auto drawHeaderBtn = [&](const D2D1_RECT_F& rc, HitZone zone, int svgId, bool active, bool enabled, bool dangerHover = false) {
        bool hov = enabled && (hoveredZone_ == zone);
        bool prs = enabled && (pressedZone_ == zone);
        if (hov || active) {
            D2D1_COLOR_F bg = dangerHover && hov
                ? WithAlpha(palette_.danger, prs ? 0.28f : 0.16f)
                : (active ? WithAlpha(palette_.translationAccent, palette_.dark ? 0.22f : 0.12f)
                          : (prs ? palette_.controlPillHover : palette_.controlPill));
            renderer_.FillRounded(rc, 6.0f, bg);
        }
        D2D1_COLOR_F col = !enabled ? WithAlpha(palette_.muted, 0.35f)
            : (dangerHover && hov ? palette_.danger
               : (active ? palette_.translationAccent : (hov ? palette_.ink : palette_.muted)));
        float cx = (rc.left + rc.right) * 0.5f;
        float cy = (rc.top + rc.bottom) * 0.5f;
        renderer_.DrawSvg(svgId, D2D1::RectF(cx - 6.8f, cy - 6.8f, cx + 6.8f, cy + 6.8f), col, 1.40f);
    };

    bool canCopy = (state_ == State::Ready && !translated_.Empty());
    drawHeaderBtn(copyBtnBounds_, HitZone::CopyBtn, copiedFlash_ ? IDR_SVG_CHECK : IDR_SVG_COPY, copiedFlash_, canCopy);
    drawHeaderBtn(pinBtnBounds_, HitZone::PinBtn, IDR_SVG_PIN, pinned_, true);
    drawHeaderBtn(settingsBtnBounds_, HitZone::SettingsBtn, IDR_SVG_SETTINGS_2, false, true);
    drawHeaderBtn(closeBtnBounds_, HitZone::CloseBtn, IDR_SVG_X, false, true, true);

    // Cards
    auto drawPaneCard = [&](const D2D1_RECT_F& cardRc, const wchar_t* label) {
        renderer_.FillRounded(cardRc, kCardRadiusDip, palette_.translationCard);
        renderer_.StrokeRounded(cardRc, kCardRadiusDip, palette_.translationOutline, 1.0f);
        renderer_.DrawTextStr(label,
                              D2D1::RectF(cardRc.left + kCardPadDip + 2.0f, cardRc.top + 5.0f,
                                          cardRc.right - kCardPadDip, cardRc.top + kCardPadDip + kPaneLabelHDip - 2.0f),
                              11.5f, palette_.muted, DWRITE_FONT_WEIGHT_MEDIUM);
    };

    drawPaneCard(sourceCardBounds_, L"原图");
    drawPaneCard(resultCardBounds_, L"译图");

    ID2D1RenderTarget* rt = renderer_.Target();
    if (rt && sourceBmp_) {
        D2D1_RECT_F dst = FitAspectRect(sourceImgViewport_, source_.width, source_.height);
        rt->DrawBitmap(sourceBmp_.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }

    if (state_ == State::Ready && rt && translatedBmp_) {
        D2D1_RECT_F dst = FitAspectRect(resultImgViewport_, translated_.width, translated_.height);
        rt->DrawBitmap(translatedBmp_.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    } else if (state_ == State::Loading) {
        float phase = static_cast<float>(std::fmod(HighResTimeSeconds() * 0.65, 1.0));
        renderer_.DrawSweepText(statusText_.empty() ? L"正在翻译图片…" : statusText_,
                                resultImgViewport_, 13.5f,
                                palette_.muted, palette_.ink, phase);
    } else if (state_ == State::Failed) {
        D2D1_RECT_F errRc = D2D1::RectF(resultImgViewport_.left + 12.0f, resultImgViewport_.top + 8.0f,
                                        resultImgViewport_.right - 12.0f, retryBtnBounds_.top - 8.0f);
        renderer_.DrawTextStr(errorText_.empty() ? L"图片翻译失败。" : errorText_,
                              errRc, 12.5f, palette_.danger, DWRITE_FONT_WEIGHT_NORMAL,
                              DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                              true, true);
        if (onRetry_) {
            bool hov = (hoveredZone_ == HitZone::RetryBtn);
            bool prs = (pressedZone_ == HitZone::RetryBtn);
            renderer_.FillRounded(retryBtnBounds_, 6.0f,
                                  prs ? palette_.controlPillHover : (hov ? palette_.hover : palette_.buttonFill));
            renderer_.StrokeRounded(retryBtnBounds_, 6.0f, palette_.line, 1.0f);
            renderer_.DrawTextStr(L"重试", retryBtnBounds_, 12.5f, palette_.ink,
                                  DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_TEXT_ALIGNMENT_CENTER,
                                  DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    }

    if (!hasDwmBorder_) {
        renderer_.StrokeRounded(D2D1::RectF(0.5f, 0.5f, winWidthDip_ - 0.5f, winHeightDip_ - 0.5f),
                                0.0f, palette_.translationOutline, 1.0f);
    }

    if (!renderer_.EndDraw()) {
        renderer_.Detach();
        sourceBmp_.Reset();
        translatedBmp_.Reset();
        bitmapsDirty_ = true;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void ImageTranslationWindow::UpdateHover(float dipX, float dipY) {
    HitZone next = HitZone::None;
    std::wstring tip;
    if (ContainsPoint(closeBtnBounds_, dipX, dipY)) {
        next = HitZone::CloseBtn;
        tip = L"关闭 (Esc)";
    } else if (ContainsPoint(settingsBtnBounds_, dipX, dipY)) {
        next = HitZone::SettingsBtn;
        tip = L"设置";
    } else if (ContainsPoint(pinBtnBounds_, dipX, dipY)) {
        next = HitZone::PinBtn;
        tip = pinned_ ? L"取消置顶" : L"置顶窗口";
    } else if (ContainsPoint(copyBtnBounds_, dipX, dipY)) {
        next = HitZone::CopyBtn;
        tip = copiedFlash_ ? L"已复制译图" : L"复制译图 (Ctrl+C)";
    } else if (state_ == State::Failed && onRetry_ && ContainsPoint(retryBtnBounds_, dipX, dipY)) {
        next = HitZone::RetryBtn;
    } else if (ContainsPoint(sourceCardBounds_, dipX, dipY)) {
        next = HitZone::SourcePane;
    } else if (ContainsPoint(resultCardBounds_, dipX, dipY)) {
        next = HitZone::ResultPane;
    } else if (ContainsPoint(headerBounds_, dipX, dipY)) {
        next = HitZone::HeaderDrag;
    }

    if (next != hoveredZone_) {
        hoveredZone_ = next;
        tooltip_.UpdateText(hwnd_, tip);
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void ImageTranslationWindow::OnLeftButtonDown(float dipX, float dipY) {
    UpdateHover(dipX, dipY);
    if (hoveredZone_ == HitZone::HeaderDrag) {
        ReleaseCapture();
        SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        return;
    }
    pressedZone_ = hoveredZone_;
    if (hwnd_) {
        SetCapture(hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void ImageTranslationWindow::OnLeftButtonUp(float dipX, float dipY) {
    HitZone wasPressed = pressedZone_;
    pressedZone_ = HitZone::None;
    if (GetCapture() == hwnd_) ReleaseCapture();
    UpdateHover(dipX, dipY);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);

    if (wasPressed != hoveredZone_) return;
    switch (wasPressed) {
        case HitZone::CopyBtn:
            CopyResultImage();
            break;
        case HitZone::PinBtn:
            SetPinned(!pinned_);
            break;
        case HitZone::SettingsBtn:
            if (onOpenSettings_) onOpenSettings_();
            if (!pinned_) Dismiss();
            break;
        case HitZone::CloseBtn:
            Dismiss();
            break;
        case HitZone::RetryBtn:
            if (state_ == State::Failed && onRetry_) onRetry_();
            break;
        default:
            break;
    }
}

LRESULT CALLBACK ImageTranslationWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ImageTranslationWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<ImageTranslationWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<ImageTranslationWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_NCCALCSIZE:
            if (wParam == TRUE) return 0;
            break;

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            float scale = GetWindowDpiScale(hwnd);
            mmi->ptMinTrackSize.x = static_cast<LONG>(std::lround(kMinWinWDip * scale));
            mmi->ptMinTrackSize.y = static_cast<LONG>(std::lround(kMinWinHDip * scale));
            return 0;
        }

        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            RECT rc{};
            GetWindowRect(hwnd, &rc);
            float scale = GetWindowDpiScale(hwnd);
            int border = static_cast<int>(std::lround(6.0f * scale));
            bool left = pt.x < rc.left + border;
            bool right = pt.x >= rc.right - border;
            bool top = pt.y < rc.top + border;
            bool bottom = pt.y >= rc.bottom - border;
            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
            return HTCLIENT;
        }

        case WM_SIZE: {
            UINT w = LOWORD(lParam);
            UINT h = HIWORD(lParam);
            if (w > 0 && h > 0) {
                float scale = GetWindowDpiScale(hwnd);
                self->winWidthDip_ = static_cast<float>(w) / scale;
                self->winHeightDip_ = static_cast<float>(h) / scale;
                self->renderer_.Resize(w, h, scale * 96.0f);
                self->RecalculateLayout();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }

        case WM_DPICHANGED: {
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested) {
                SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                             suggested->right - suggested->left, suggested->bottom - suggested->top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
            }
            self->ApplyTheme();
            return 0;
        }

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            self->Render();
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_MOUSEMOVE: {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            float scale = GetWindowDpiScale(hwnd);
            self->UpdateHover(GET_X_LPARAM(lParam) / scale, GET_Y_LPARAM(lParam) / scale);
            return 0;
        }

        case WM_MOUSELEAVE:
            self->hoveredZone_ = HitZone::None;
            self->tooltip_.Hide();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_LBUTTONDOWN: {
            float scale = GetWindowDpiScale(hwnd);
            self->OnLeftButtonDown(GET_X_LPARAM(lParam) / scale, GET_Y_LPARAM(lParam) / scale);
            return 0;
        }

        case WM_LBUTTONUP: {
            float scale = GetWindowDpiScale(hwnd);
            self->OnLeftButtonUp(GET_X_LPARAM(lParam) / scale, GET_Y_LPARAM(lParam) / scale);
            return 0;
        }

        case WM_RBUTTONUP: {
            float scale = GetWindowDpiScale(hwnd);
            self->ShowPaneContextMenu(GET_X_LPARAM(lParam) / scale, GET_Y_LPARAM(lParam) / scale);
            return 0;
        }

        case WM_KEYDOWN: {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (wParam == VK_ESCAPE) {
                self->Dismiss();
                return 0;
            }
            if (ctrl && (wParam == 'W' || wParam == 'w')) {
                self->Dismiss();
                return 0;
            }
            if (ctrl && (wParam == 'C' || wParam == 'c')) {
                self->CopyResultImage();
                return 0;
            }
            if (ctrl && (wParam == 'Q' || wParam == 'q')) {
                if (self->onQuitApp_) self->onQuitApp_();
                return 0;
            }
            break;
        }

        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE && !self->pinned_ && !PopupMenu::IsOpen()) {
                self->Dismiss();
            }
            return 0;

        case WM_TIMER:
            if (wParam == kTimerAnim) {
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wParam == kTimerCopyReset) {
                KillTimer(hwnd, kTimerCopyReset);
                self->copiedFlash_ = false;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;

        case WM_APP_IMG_DESTROY_SELF:
            self->Destroy();
            return 0;

        case WM_CLOSE:
            self->Dismiss();
            return 0;

        case WM_NCDESTROY:
            self->hwnd_ = nullptr;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;

        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace luqri
