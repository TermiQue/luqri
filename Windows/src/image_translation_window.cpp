#include "image_translation_window.hpp"

#include <dwmapi.h>
#include <windowsx.h>

namespace luqri {

namespace {

constexpr wchar_t kImgTransWndClass[] = L"Luqri.ImageTranslationWindow";

constexpr UINT WM_APP_IMG_DESTROY_SELF     = WM_APP + 71;
constexpr UINT WM_APP_IMG_CHECK_DEACTIVATE = WM_APP + 72;
constexpr UINT_PTR kTimerAnim              = 1;
constexpr UINT_PTR kTimerCopyReset         = 2;

// Exact visual metrics shared with TranslationWindow for cohesive UI, feel, and proportions.
constexpr float kOuterPadDip        = 11.0f;
constexpr float kHeaderRowHeightDip = 26.0f;
constexpr float kSectionGapDip      = 8.0f;
constexpr float kArrowGapDip        = 28.0f;
constexpr float kBtnRadiusDip       = 4.5f;
constexpr float kBtnSizeDip         = 26.0f;
constexpr float kBtnGapDip          = 4.0f;
constexpr float kMinWinWDip         = 280.0f;
constexpr float kMinWinHDip         = 200.0f;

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
                                               std::function<void()> onRetry,
                                               std::function<void(bool)> onShowOriginalChanged)
    : getPreferences_(std::move(getPreferences)),
      onOpenSettings_(std::move(onOpenSettings)),
      onHideAllWindows_(std::move(onHideAllWindows)),
      onQuitApp_(std::move(onQuitApp)),
      onCancelWork_(std::move(onCancelWork)),
      onRetry_(std::move(onRetry)),
      onShowOriginalChanged_(std::move(onShowOriginalChanged)) {
    palette_ = ThemePalette::Detect();
    if (getPreferences_) {
        showOriginal_ = getPreferences_().imageTranslateShowOriginal;
    }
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
        wc.style = CS_DBLCLKS;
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
        0, 0, 480, 360,
        nullptr, nullptr, hInst, this);
    if (!hwnd_) return false;

    SetWindowCloaked(hwnd_, true);
    ApplyDwmWindowFrame(hwnd_, palette_.dark, true);
    renderer_.Attach(hwnd_, false, true);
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

void ImageTranslationWindow::SetShowOriginal(bool show, bool notify) {
    if (showOriginal_ == show) return;
    showOriginal_ = show;
    if (notify && onShowOriginalChanged_) {
        onShowOriginalChanged_(showOriginal_);
    }
    if (hwnd_ && IsWindow(hwnd_)) {
        CenterAndResize(std::nullopt);
        Render();
    }
}

void ImageTranslationWindow::CenterAndResize(std::optional<POINT> monitorPt) {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    zoomActive_ = false;
    zoomAnimating_ = false;

    POINT pt{};
    if (monitorPt.has_value()) {
        pt = *monitorPt;
        lastMonitorPt_ = pt;
    } else if (IsVisible()) {
        RECT rc{};
        GetWindowRect(hwnd_, &rc);
        pt.x = (rc.left + rc.right) / 2;
        pt.y = (rc.top + rc.bottom) / 2;
    } else if (lastMonitorPt_.has_value()) {
        pt = *lastMonitorPt_;
    } else {
        GetCursorPos(&pt);
    }

    RECT work = GetMonitorWorkArea(pt);
    int cx = work.left + (work.right - work.left) / 2;
    int cy = work.top + (work.bottom - work.top) / 2;

    // Move to target monitor center first so GetWindowDpiScale returns that monitor's DPI.
    UINT beforeDpi = GetDpiForWindow(hwnd_);
    SetWindowPos(hwnd_, nullptr, cx, cy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (GetDpiForWindow(hwnd_) != beforeDpi) {
        ApplyTheme();
    }

    float scale = GetWindowDpiScale(hwnd_);
    float workWDip = static_cast<float>(work.right - work.left) / scale;
    float workHDip = static_cast<float>(work.bottom - work.top) / scale;
    float maxWDip = std::max(kMinWinWDip, workWDip * 0.84f);
    float maxHDip = std::max(kMinWinHDip, workHDip * 0.84f);

    // Choose horizontal (side-by-side) for portrait/tall images, vertical (stacked) for landscape/square images.
    sideBySide_ = showOriginal_ && (source_.height > source_.width);
    bool stacked = showOriginal_ && !sideBySide_;

    int refW = (!showOriginal_ && !translated_.Empty()) ? translated_.width : source_.width;
    int refH = (!showOriginal_ && !translated_.Empty()) ? translated_.height : source_.height;
    float natImgWDip = std::max(160.0f, static_cast<float>(refW) / scale);
    float natImgHDip = std::max(100.0f, static_cast<float>(refH) / scale);

    float chromeWDip = kOuterPadDip * 2.0f + (sideBySide_ ? kArrowGapDip : 0.0f);
    float chromeHDip = kOuterPadDip * 2.0f + kHeaderRowHeightDip + kSectionGapDip + (stacked ? kArrowGapDip : 0.0f);

    float availPaneWDip = sideBySide_ ? std::max(120.0f, (maxWDip - chromeWDip) * 0.5f)
                                      : std::max(160.0f, maxWDip - chromeWDip);
    float availPaneHDip = stacked ? std::max(90.0f, (maxHDip - chromeHDip) * 0.5f)
                                  : std::max(120.0f, maxHDip - chromeHDip);

    float fitScale = std::min({1.0f, availPaneWDip / natImgWDip, availPaneHDip / natImgHDip});
    float paneImgW = std::max(sideBySide_ ? 140.0f : 220.0f, natImgWDip * fitScale);
    float paneImgH = std::max(stacked ? 96.0f : 120.0f, natImgHDip * fitScale);

    winWidthDip_ = std::clamp(
        chromeWDip + (sideBySide_ ? paneImgW * 2.0f : paneImgW),
        kMinWinWDip, maxWDip);
    winHeightDip_ = std::clamp(
        chromeHDip + (stacked ? paneImgH * 2.0f : paneImgH),
        kMinWinHDip, maxHDip);

    int pxW = static_cast<int>(std::lround(winWidthDip_ * scale));
    int pxH = static_cast<int>(std::lround(winHeightDip_ * scale));

    // Always center strictly within the monitor work area regardless of showOriginal_.
    int x = work.left + ((work.right - work.left) - pxW) / 2;
    int y = work.top + ((work.bottom - work.top) - pxH) / 2;

    SetWindowPos(hwnd_, pinned_ ? HWND_TOPMOST : HWND_NOTOPMOST,
                 x, y, pxW, pxH, SWP_NOACTIVATE | SWP_NOCOPYBITS);
    renderer_.Resize(static_cast<UINT>(std::max(1, pxW)),
                     static_cast<UINT>(std::max(1, pxH)),
                     scale * 96.0f);
    RecalculateLayout();
}

void ImageTranslationWindow::RecalculateLayout() {
    float left = kOuterPadDip;
    float right = std::max(left + 120.0f, winWidthDip_ - kOuterPadDip);
    float headerTop = kOuterPadDip;

    float bx = right;
    closeBtnBounds_ = D2D1::RectF(bx - kBtnSizeDip, headerTop, bx, headerTop + kBtnSizeDip);
    bx -= kBtnSizeDip + kBtnGapDip;
    settingsBtnBounds_ = D2D1::RectF(bx - kBtnSizeDip, headerTop, bx, headerTop + kBtnSizeDip);
    bx -= kBtnSizeDip + kBtnGapDip;
    pinBtnBounds_ = D2D1::RectF(bx - kBtnSizeDip, headerTop, bx, headerTop + kBtnSizeDip);
    bx -= kBtnSizeDip + kBtnGapDip;
    copyBtnBounds_ = D2D1::RectF(bx - kBtnSizeDip, headerTop, bx, headerTop + kBtnSizeDip);
    bx -= kBtnSizeDip + kBtnGapDip;
    toggleOrigBtnBounds_ = D2D1::RectF(bx - kBtnSizeDip, headerTop, bx, headerTop + kBtnSizeDip);

    headerBounds_ = D2D1::RectF(0.0f, 0.0f, toggleOrigBtnBounds_.left - 4.0f, headerTop + kHeaderRowHeightDip + 4.0f);

    float bodyTop = headerTop + kHeaderRowHeightDip + kSectionGapDip;
    float bodyBottom = std::max(bodyTop + 80.0f, winHeightDip_ - kOuterPadDip);
    float bodyW = right - left;
    float bodyH = bodyBottom - bodyTop;

    if (!showOriginal_) {
        sourceImgViewport_ = D2D1::RectF(0, 0, 0, 0);
        arrowBounds_ = D2D1::RectF(0, 0, 0, 0);
        resultImgViewport_ = D2D1::RectF(left, bodyTop, right, bodyBottom);
    } else if (sideBySide_) {
        float halfW = std::max(50.0f, (bodyW - kArrowGapDip) * 0.5f);
        sourceImgViewport_ = D2D1::RectF(left, bodyTop, left + halfW, bodyBottom);
        arrowBounds_ = D2D1::RectF(sourceImgViewport_.right, bodyTop, sourceImgViewport_.right + kArrowGapDip, bodyBottom);
        resultImgViewport_ = D2D1::RectF(arrowBounds_.right, bodyTop, right, bodyBottom);
    } else {
        float halfH = std::max(50.0f, (bodyH - kArrowGapDip) * 0.5f);
        sourceImgViewport_ = D2D1::RectF(left, bodyTop, right, bodyTop + halfH);
        arrowBounds_ = D2D1::RectF(left, sourceImgViewport_.bottom, right, sourceImgViewport_.bottom + kArrowGapDip);
        resultImgViewport_ = D2D1::RectF(left, arrowBounds_.bottom, right, bodyBottom);
    }

    float rcx = (resultImgViewport_.left + resultImgViewport_.right) * 0.5f;
    float rcy = (resultImgViewport_.top + resultImgViewport_.bottom) * 0.5f;
    retryBtnBounds_ = D2D1::RectF(rcx - 36.0f, rcy + 16.0f, rcx + 36.0f, rcy + 42.0f);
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
    bool need = (state_ == State::Loading || zoomAnimating_) && IsVisible() && IsClientAnimationEnabled();
    if (need && !timerRunning_) {
        SetTimer(hwnd_, kTimerAnim, 10, nullptr);
        timerRunning_ = true;
    } else if (!need && timerRunning_) {
        KillTimer(hwnd_, kTimerAnim);
        timerRunning_ = false;
    }
}

void ImageTranslationWindow::OnMouseWheelZoom(int delta) {
    if (!hwnd_ || !IsWindow(hwnd_) || delta == 0) return;

    RECT rc{};
    if (!GetWindowRect(hwnd_, &rc)) return;
    float scale = GetWindowDpiScale(hwnd_);

    if (!zoomActive_) {
        zoomCenterX_ = static_cast<float>(rc.left + rc.right) * 0.5f;
        zoomCenterY_ = static_cast<float>(rc.top + rc.bottom) * 0.5f;
        zoomCurrentW_ = std::max(kMinWinWDip, static_cast<float>(rc.right - rc.left) / scale);
        zoomCurrentH_ = std::max(kMinWinHDip, static_cast<float>(rc.bottom - rc.top) / scale);
        zoomTargetW_ = zoomCurrentW_;
        zoomTargetH_ = zoomCurrentH_;
        zoomAspect_ = zoomCurrentW_ / std::max(1.0f, zoomCurrentH_);
        zoomLastTime_ = HighResTimeSeconds();
        zoomActive_ = true;
    }

    RECT work = GetMonitorWorkArea(POINT{static_cast<LONG>(std::lround(zoomCenterX_)),
                                         static_cast<LONG>(std::lround(zoomCenterY_))});
    float maxW = std::max(kMinWinWDip, static_cast<float>(work.right - work.left) / scale * 0.96f);
    float maxH = std::max(kMinWinHDip, static_cast<float>(work.bottom - work.top) / scale * 0.96f);

    float minBoundW = std::max(kMinWinWDip, kMinWinHDip * zoomAspect_);
    float maxBoundW = std::min(maxW, maxH * zoomAspect_);
    if (minBoundW > maxBoundW) return;

    float steps = static_cast<float>(delta) / static_cast<float>(WHEEL_DELTA);
    float nextTargetW = std::clamp(zoomTargetW_ * std::pow(1.10f, steps), minBoundW, maxBoundW);
    if (std::fabs(nextTargetW - zoomTargetW_) < 0.25f) return;

    zoomTargetW_ = nextTargetW;
    zoomTargetH_ = zoomTargetW_ / zoomAspect_;

    if (IsClientAnimationEnabled()) {
        if (!zoomAnimating_) {
            zoomAnimating_ = true;
            zoomLastTime_ = HighResTimeSeconds();
            UpdateAnimationTimer();
        }
    } else {
        zoomCurrentW_ = zoomTargetW_;
        zoomCurrentH_ = zoomTargetH_;
        zoomAnimating_ = false;
        ApplyZoomSize(zoomCurrentW_, zoomCurrentH_);
    }
}

void ImageTranslationWindow::ApplyZoomSize(float widthDip, float heightDip) {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    float scale = GetWindowDpiScale(hwnd_);
    int newW = static_cast<int>(std::lround(widthDip * scale));
    int newH = static_cast<int>(std::lround(heightDip * scale));
    int newX = static_cast<int>(std::lround(zoomCenterX_ - static_cast<float>(newW) * 0.5f));
    int newY = static_cast<int>(std::lround(zoomCenterY_ - static_cast<float>(newH) * 0.5f));

    RECT cur{};
    if (GetWindowRect(hwnd_, &cur) &&
        cur.left == newX && cur.top == newY &&
        (cur.right - cur.left) == newW && (cur.bottom - cur.top) == newH) {
        return;
    }

    // Align right after the DWM VSync boundary so SetWindowPos and the immediate Direct2D
    // present both land inside the exact same DWM composition frame (eliminates 1-frame jitter).
    DwmFlush();

    applyingZoomPos_ = true;
    SetWindowPos(hwnd_, nullptr, newX, newY, newW, newH,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOCOPYBITS | SWP_NOREDRAW);
    applyingZoomPos_ = false;

    winWidthDip_ = static_cast<float>(newW) / scale;
    winHeightDip_ = static_cast<float>(newH) / scale;
    renderer_.Resize(static_cast<UINT>(std::max(1, newW)),
                     static_cast<UINT>(std::max(1, newH)),
                     scale * 96.0f);
    RecalculateLayout();
    Render();
    ValidateRect(hwnd_, nullptr);
}

void ImageTranslationWindow::StepZoom() {
    if (!zoomAnimating_) return;
    double now = HighResTimeSeconds();
    float dt = static_cast<float>(std::clamp(now - zoomLastTime_, 0.001, 0.05));
    zoomLastTime_ = now;

    // Smooth exponential interpolation (same curve feel as SmoothScroller).
    float alpha = 1.0f - std::exp(-24.0f * dt);
    zoomCurrentW_ += (zoomTargetW_ - zoomCurrentW_) * alpha;
    zoomCurrentH_ = zoomCurrentW_ / zoomAspect_;

    if (std::fabs(zoomTargetW_ - zoomCurrentW_) <= 0.35f) {
        zoomCurrentW_ = zoomTargetW_;
        zoomCurrentH_ = zoomTargetH_;
        zoomAnimating_ = false;
        UpdateAnimationTimer();
    }

    ApplyZoomSize(zoomCurrentW_, zoomCurrentH_);
}

int ImageTranslationWindow::BeginTranslation(const RawBitmap& sourceImage,
                                             std::string_view subtitle,
                                             std::optional<POINT> monitorPt) {
    bool wasVisible = IsVisible();
    if (!EnsureWindow()) return 0;

    if (getPreferences_) {
        showOriginal_ = getPreferences_().imageTranslateShowOriginal;
    }

    ThemePalette latest = ThemePalette::Detect();
    if (latest.dark != palette_.dark) {
        palette_ = latest;
        ApplyTheme();
    }

    ++sequence_;
    state_ = State::Loading;
    (void)subtitle;
    subtitle_.clear();
    statusText_ = L"正在翻译图片";
    errorText_.clear();
    copiedFlash_ = false;
    source_ = sourceImage;
    translated_ = RawBitmap{};
    sourceBmp_.Reset();
    translatedBmp_.Reset();
    bitmapsDirty_ = true;
    hoveredZone_ = HitZone::None;
    pressedZone_ = HitZone::None;

    CenterAndResize(monitorPt);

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
    zoomActive_ = false;
    zoomAnimating_ = false;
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
    bool changed = false;
    ThemePalette latest = ThemePalette::Detect();
    if (latest.dark != palette_.dark) {
        palette_ = latest;
        ApplyTheme();
        changed = true;
    }
    if (getPreferences_) {
        bool wantOrig = getPreferences_().imageTranslateShowOriginal;
        if (wantOrig != showOriginal_) {
            SetShowOriginal(wantOrig, false);
            return;
        }
    }
    if (changed) InvalidateRect(hwnd_, nullptr, FALSE);
}

void ImageTranslationWindow::CopyResultImage() {
    if (state_ != State::Ready || translated_.Empty()) return;
    if (WriteClipboardImage(hwnd_, translated_.width, translated_.height, translated_.bgra.data())) {
        copiedFlash_ = true;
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

    PopupMenuItem sep;
    sep.isSeparator = true;
    sep.enabled = false;
    items.push_back(std::move(sep));

    PopupMenuItem toggleItem;
    toggleItem.id = 3;
    toggleItem.title = showOriginal_ ? L"隐藏原图" : L"显示原图";
    toggleItem.iconResId = IDR_SVG_IMAGE;
    toggleItem.accentIcon = false;
    items.push_back(std::move(toggleItem));

    float scale = GetWindowDpiScale(hwnd_);
    POINT pt{static_cast<int>(std::lround(dipX * scale)), static_cast<int>(std::lround(dipY * scale))};
    ClientToScreen(hwnd_, &pt);

    PopupMenu::Show(hwnd_, pt, 136.0f, std::move(items), palette_,
        [this](int id) {
            if (id == 1) CopyResultImage();
            else if (id == 2) CopySourceImage();
            else if (id == 3) SetShowOriginal(!showOriginal_, true);
        });
}

void ImageTranslationWindow::Render() {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    if (!renderer_.BeginDraw()) {
        renderer_.Attach(hwnd_, false, true);
        bitmapsDirty_ = true;
        if (!renderer_.BeginDraw()) return;
    }
    if (bitmapsDirty_) {
        RebuildBitmaps();
    }

    bool animEnabled = IsClientAnimationEnabled();
    float sweepPhase = static_cast<float>((TickMs() % 1250ULL)) / 1250.0f;
    D2D1_COLOR_F sweepPeak = palette_.dark ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f) : palette_.ink;

    renderer_.Clear(palette_.translationSurface);
    if (!hasDwmBorder_) {
        renderer_.StrokeRounded(D2D1::RectF(0.0f, 0.0f, winWidthDip_, winHeightDip_),
                                0.0f, palette_.translationOutline, 1.0f);
    }

    // Identical icon button style to TranslationWindow::Render()
    auto drawPanelIconBtn = [&](const D2D1_RECT_F& rc, int svgId, float iconSz,
                                HitZone zone, bool enabled, bool prominent) {
        bool hov = enabled && (hoveredZone_ == zone);
        bool prs = hov && (pressedZone_ == zone);

        if (prominent) {
            renderer_.FillRounded(rc, kBtnRadiusDip, palette_.translationAccent);
            if (prs) {
                renderer_.FillRounded(rc, kBtnRadiusDip, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.18f));
            } else if (hov) {
                renderer_.FillRounded(rc, kBtnRadiusDip, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.08f));
            }
        } else if (prs) {
            renderer_.FillRounded(rc, kBtnRadiusDip, WithAlpha(palette_.ink, 0.14f));
        } else if (hov) {
            renderer_.FillRounded(rc, kBtnRadiusDip, WithAlpha(palette_.ink, 0.075f));
        }

        D2D1_COLOR_F iconColor = prominent
                                     ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f)
                                     : (enabled ? palette_.ink : WithAlpha(palette_.ink, 0.42f));
        float cx = (rc.left + rc.right) * 0.5f;
        float cy = (rc.top + rc.bottom) * 0.5f;
        float half = iconSz * 0.5f;
        renderer_.DrawSvg(svgId,
                          D2D1::RectF(cx - half, cy - half, cx + half, cy + half),
                          iconColor, 1.25f);
    };

    // 1. Header bar: "图片翻译" + ToggleOriginal / Copy / Pin / Settings / Close
    renderer_.DrawTextStr(L"图片翻译",
                          D2D1::RectF(kOuterPadDip, kOuterPadDip,
                                      toggleOrigBtnBounds_.left - 8.0f, kOuterPadDip + kHeaderRowHeightDip),
                          14.0f, palette_.ink, DWRITE_FONT_WEIGHT_SEMI_BOLD);

    bool canCopy = (state_ == State::Ready && !translated_.Empty());
    drawPanelIconBtn(toggleOrigBtnBounds_, IDR_SVG_IMAGE, 14.0f, HitZone::ToggleOrigBtn, true, showOriginal_);
    drawPanelIconBtn(copyBtnBounds_, copiedFlash_ ? IDR_SVG_CHECK : IDR_SVG_COPY, 14.0f, HitZone::CopyBtn, canCopy, false);
    drawPanelIconBtn(pinBtnBounds_, IDR_SVG_PIN, 14.0f, HitZone::PinBtn, true, pinned_);
    drawPanelIconBtn(settingsBtnBounds_, IDR_SVG_SETTINGS, 14.0f, HitZone::SettingsBtn, true, false);
    drawPanelIconBtn(closeBtnBounds_, IDR_SVG_X, 16.0f, HitZone::CloseBtn, true, false);

    // 2. Render images directly on window surface with anti-aliased rounded corners (no nested card plates, no labels)
    auto drawRoundedBitmap = [](ID2D1RenderTarget* target, ID2D1Bitmap* bmp,
                                const D2D1_RECT_F& dst, float radius) {
        if (!target || !bmp) return;
        float dw = dst.right - dst.left;
        float dh = dst.bottom - dst.top;
        D2D1_SIZE_F srcSz = bmp->GetSize();
        if (dw <= 0.0f || dh <= 0.0f || srcSz.width <= 0.0f || srcSz.height <= 0.0f) return;

        D2D1_BITMAP_BRUSH_PROPERTIES bp = D2D1::BitmapBrushProperties(
            D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP,
            D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        D2D1_BRUSH_PROPERTIES base = D2D1::BrushProperties(
            1.0f,
            D2D1::Matrix3x2F::Scale(dw / srcSz.width, dh / srcSz.height) *
                D2D1::Matrix3x2F::Translation(dst.left, dst.top));
        ComPtr<ID2D1BitmapBrush> brush;
        if (SUCCEEDED(target->CreateBitmapBrush(bmp, bp, base, &brush)) && brush) {
            float r = std::min({radius, dw * 0.5f, dh * 0.5f});
            target->FillRoundedRectangle(D2D1::RoundedRect(dst, r, r), brush.Get());
        } else {
            target->DrawBitmap(bmp, dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
    };

    constexpr float kImageCornerRadiusDip = 6.0f;
    ID2D1RenderTarget* rt = renderer_.Target();
    if (showOriginal_) {
        if (rt && sourceBmp_) {
            D2D1_RECT_F dst = FitAspectRect(sourceImgViewport_, source_.width, source_.height);
            drawRoundedBitmap(rt, sourceBmp_.Get(), dst, kImageCornerRadiusDip);
        }

        // Direction arrow from original -> translated
        float ax = (arrowBounds_.left + arrowBounds_.right) * 0.5f;
        float ay = (arrowBounds_.top + arrowBounds_.bottom) * 0.5f;
        D2D1_COLOR_F arrowCol = palette_.muted;
        if (sideBySide_) {
            renderer_.DrawLine(ax - 7.0f, ay, ax + 6.5f, ay, arrowCol, 1.5f);
            renderer_.DrawLine(ax + 2.0f, ay - 4.5f, ax + 6.5f, ay, arrowCol, 1.5f);
            renderer_.DrawLine(ax + 2.0f, ay + 4.5f, ax + 6.5f, ay, arrowCol, 1.5f);
        } else {
            renderer_.DrawLine(ax, ay - 7.0f, ax, ay + 6.5f, arrowCol, 1.5f);
            renderer_.DrawLine(ax - 4.5f, ay + 2.0f, ax, ay + 6.5f, arrowCol, 1.5f);
            renderer_.DrawLine(ax + 4.5f, ay + 2.0f, ax, ay + 6.5f, arrowCol, 1.5f);
        }
    }

    if (state_ == State::Ready && rt && translatedBmp_) {
        D2D1_RECT_F dst = FitAspectRect(resultImgViewport_, translated_.width, translated_.height);
        drawRoundedBitmap(rt, translatedBmp_.Get(), dst, kImageCornerRadiusDip);
    } else if (state_ == State::Loading) {
        std::wstring msg = statusText_.empty() ? L"正在翻译图片" : statusText_;
        if (animEnabled) {
            renderer_.DrawSweepText(msg, resultImgViewport_, 14.0f, palette_.muted, sweepPeak, sweepPhase);
        } else {
            renderer_.DrawTextStr(msg, resultImgViewport_, 14.0f, palette_.muted,
                                  DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER,
                                  DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    } else if (state_ == State::Failed) {
        D2D1_RECT_F errRc = D2D1::RectF(resultImgViewport_.left + 12.0f, resultImgViewport_.top + 8.0f,
                                        resultImgViewport_.right - 12.0f, retryBtnBounds_.top - 8.0f);
        renderer_.DrawTextStr(errorText_.empty() ? L"图片翻译失败。" : errorText_,
                              errRc, 13.0f, palette_.danger, DWRITE_FONT_WEIGHT_NORMAL,
                              DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
                              true, true);
        if (onRetry_) {
            bool hov = (hoveredZone_ == HitZone::RetryBtn);
            bool prs = hov && (pressedZone_ == HitZone::RetryBtn);
            renderer_.FillRounded(retryBtnBounds_, kBtnRadiusDip, palette_.translationAccent);
            if (prs) {
                renderer_.FillRounded(retryBtnBounds_, kBtnRadiusDip, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.18f));
            } else if (hov) {
                renderer_.FillRounded(retryBtnBounds_, kBtnRadiusDip, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.08f));
            }
            renderer_.DrawTextStr(L"重试", retryBtnBounds_, 13.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f),
                                  DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER,
                                  DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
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
        tip = L"关闭";
    } else if (ContainsPoint(settingsBtnBounds_, dipX, dipY)) {
        next = HitZone::SettingsBtn;
        tip = L"设置";
    } else if (ContainsPoint(pinBtnBounds_, dipX, dipY)) {
        next = HitZone::PinBtn;
        tip = pinned_ ? L"取消置顶" : L"置顶";
    } else if (ContainsPoint(copyBtnBounds_, dipX, dipY)) {
        next = HitZone::CopyBtn;
        tip = copiedFlash_ ? L"已复制译图" : L"复制译图";
    } else if (ContainsPoint(toggleOrigBtnBounds_, dipX, dipY)) {
        next = HitZone::ToggleOrigBtn;
        tip = showOriginal_ ? L"隐藏原图" : L"显示原图";
    } else if (state_ == State::Failed && onRetry_ && ContainsPoint(retryBtnBounds_, dipX, dipY)) {
        next = HitZone::RetryBtn;
    } else if (showOriginal_ && ContainsPoint(sourceImgViewport_, dipX, dipY)) {
        next = HitZone::SourcePane;
    } else if (ContainsPoint(resultImgViewport_, dipX, dipY)) {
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
        case HitZone::ToggleOrigBtn:
            SetShowOriginal(!showOriginal_, true);
            break;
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
        case WM_WINDOWPOSCHANGING: {
            auto* wp = reinterpret_cast<WINDOWPOS*>(lParam);
            if (wp && (!(wp->flags & SWP_NOMOVE) || !(wp->flags & SWP_NOSIZE))) {
                wp->flags |= SWP_NOCOPYBITS;
            }
            break;
        }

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
            if (self->applyingZoomPos_) return 0;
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

        case WM_EXITSIZEMOVE:
            self->zoomActive_ = false;
            self->zoomAnimating_ = false;
            self->UpdateAnimationTimer();
            return 0;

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

        case WM_MOUSEWHEEL: {
            if (GetForegroundWindow() != hwnd || PopupMenu::IsOpen()) {
                return 0;
            }
            self->OnMouseWheelZoom(GET_WHEEL_DELTA_WPARAM(wParam));
            return 0;
        }

        case WM_KEYDOWN: {
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (wParam == VK_ESCAPE || (ctrl && (wParam == 'W' || wParam == 'w'))) {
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

        case WM_NCACTIVATE:
            if (wParam == FALSE) {
                return TRUE;
            }
            break;

        case WM_ACTIVATE:
            if (LOWORD(wParam) != WA_INACTIVE) {
                self->hasDwmBorder_ = SetDwmWindowBorderColor(hwnd, self->palette_.translationOutline);
            } else {
                ClearDwmWindowBorder(hwnd);
                if (!self->pinned_) {
                    PostMessageW(hwnd, WM_APP_IMG_CHECK_DEACTIVATE, 0, 0);
                }
            }
            return 0;

        case WM_APP_IMG_CHECK_DEACTIVATE: {
            if (!self->pinned_ && self->IsVisible() && !PopupMenu::IsOpen()) {
                HWND fg = GetForegroundWindow();
                if (fg != hwnd && !IsChild(hwnd, fg)) {
                    self->Dismiss();
                }
            }
            return 0;
        }

        case WM_TIMER:
            if (wParam == kTimerAnim) {
                if (self->zoomAnimating_) {
                    self->StepZoom();
                }
                if (self->state_ == State::Loading) {
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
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
