#include "capture.hpp"

#include <d2d1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <windowsx.h>

namespace luqri {

namespace {

constexpr const wchar_t* kOverlayClass = L"Luqri.SelectionOverlay";

struct MonitorInfoItem {
    RECT bounds{};
};

BOOL CALLBACK EnumMonitorsCallback(HMONITOR, HDC, LPRECT rect, LPARAM data) {
    if (rect && data) {
        auto* list = reinterpret_cast<std::vector<MonitorInfoItem>*>(data);
        list->push_back(MonitorInfoItem{*rect});
    }
    return TRUE;
}

double DpiScaleForMonitorPoint(POINT pt) noexcept {
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    UINT dpiX = 96, dpiY = 96;
    if (mon) {
        using FnGetDpiForMonitor = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        static HMODULE shcore = GetModuleHandleW(L"shcore.dll");
        static auto getDpi = shcore
            ? reinterpret_cast<FnGetDpiForMonitor>(GetProcAddress(shcore, "GetDpiForMonitor"))
            : nullptr;
        if (getDpi && SUCCEEDED(getDpi(mon, 0 /* MDT_EFFECTIVE_DPI */, &dpiX, &dpiY))) {
            return std::max(96u, dpiX) / 96.0;
        }
    }
    return 1.0;
}

bool CopyScreenPixels(HDC screenDc, const RECT& bounds, int outW, int outH, RawBitmap& out,
                      bool normalizeAlpha = true) {
    HDC memDc = CreateCompatibleDC(screenDc);
    if (!memDc) return false;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = outW;
    bmi.bmiHeader.biHeight = -outH; // Top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib || !bits) {
        if (dib) DeleteObject(dib);
        DeleteDC(memDc);
        return false;
    }

    HGDIOBJ oldObj = SelectObject(memDc, dib);
    int srcW = bounds.right - bounds.left;
    int srcH = bounds.bottom - bounds.top;

    // On DWM-composited desktops (Windows 8/10/11), DWM already composites all layered windows into
    // the screen DC; avoiding CAPTUREBLT eliminates a 35-90ms win32k stall and cursor flicker.
    BOOL dwmComp = TRUE;
    DwmIsCompositionEnabled(&dwmComp);
    const DWORD rop = dwmComp ? SRCCOPY : (SRCCOPY | CAPTUREBLT);

    BOOL ok = FALSE;
    if (outW == srcW && outH == srcH) {
        ok = BitBlt(memDc, 0, 0, outW, outH, screenDc, bounds.left, bounds.top, rop);
    } else {
        if (SetStretchBltMode(memDc, HALFTONE) != 0) {
            SetBrushOrgEx(memDc, 0, 0, nullptr);
            ok = StretchBlt(memDc, 0, 0, outW, outH, screenDc, bounds.left, bounds.top, srcW, srcH, rop);
        }
    }
    GdiFlush();

    bool success = (ok != FALSE);
    if (success) {
        out.width = outW;
        out.height = outH;
        size_t byteCount = static_cast<size_t>(outW) * outH * 4;
        out.bgra.resize(byteCount);
        std::memcpy(out.bgra.data(), bits, byteCount);
        if (normalizeAlpha) {
            size_t qwords = byteCount / 8;
            auto* p64 = reinterpret_cast<uint64_t*>(out.bgra.data());
            for (size_t i = 0; i < qwords; ++i) {
                p64[i] |= 0xFF000000FF000000ULL;
            }
            if ((byteCount & 4) != 0) {
                out.bgra[byteCount - 1] = 0xFF;
            }
        }
    }

    SelectObject(memDc, oldObj);
    DeleteObject(dib);
    DeleteDC(memDc);
    return success;
}

RawBitmap CropFromFrozenMonitor(const RawBitmap& frozen, int x0, int y0, int cropW, int cropH) {
    RawBitmap out;
    if (frozen.Empty() || cropW <= 0 || cropH <= 0) return out;
    x0 = std::clamp(x0, 0, frozen.width);
    y0 = std::clamp(y0, 0, frozen.height);
    cropW = std::min(cropW, frozen.width - x0);
    cropH = std::min(cropH, frozen.height - y0);
    if (cropW <= 0 || cropH <= 0) return out;

    out.width = cropW;
    out.height = cropH;
    size_t rowBytes = static_cast<size_t>(cropW) * 4;
    size_t totalBytes = rowBytes * static_cast<size_t>(cropH);
    out.bgra.resize(totalBytes);
    for (int y = 0; y < cropH; ++y) {
        const uint8_t* srcRow = frozen.bgra.data() + (static_cast<size_t>(y0 + y) * frozen.width + x0) * 4;
        uint8_t* dstRow = out.bgra.data() + static_cast<size_t>(y) * rowBytes;
        std::memcpy(dstRow, srcRow, rowBytes);
    }

    // Normalize alpha channel to opaque 0xFF only on the small cropped region for WIC/PNG/JPEG encoding.
    size_t qwords = totalBytes / 8;
    auto* p64 = reinterpret_cast<uint64_t*>(out.bgra.data());
    for (size_t i = 0; i < qwords; ++i) {
        p64[i] |= 0xFF000000FF000000ULL;
    }
    if ((totalBytes & 4) != 0) {
        out.bgra[totalBytes - 1] = 0xFF;
    }
    return out;
}

} // namespace

struct ScreenCapture::OverlayWindow {
    ScreenCapture* owner = nullptr;
    HWND hwnd = nullptr;
    RECT bounds{};
    bool hasHint = false;
    double dpiScale = 1.0;

    bool dragging = false;
    bool rightCancelling = false;
    POINT startPt{};
    POINT currentPt{};

    RawBitmap frozenBg;
    HDC memDc = nullptr;
    HBITMAP dib = nullptr;
    void* dibBits = nullptr;
    int width = 0;
    int height = 0;
    float hintPillW = 0.0f;
    float hintPillH = 0.0f;
    bool lastCursorNearHint = false;

    ComPtr<ID2D1Factory> d2dFactory;
    ComPtr<IDWriteFactory> dwriteFactory;
    ComPtr<ID2D1DCRenderTarget> renderTarget;
    ComPtr<ID2D1Bitmap> frozenBitmap;
    ComPtr<IDWriteTextFormat> hintFormat;
    ComPtr<ID2D1SolidColorBrush> shadeBrush;
    ComPtr<ID2D1SolidColorBrush> whiteBrush;
    ComPtr<ID2D1SolidColorBrush> blackBrush;

    ~OverlayWindow() {
        if (hwnd) {
            BOOL cloak = TRUE;
            DwmSetWindowAttribute(hwnd, 13 /* DWMWA_CLOAK */, &cloak, sizeof(cloak));
            ShowWindow(hwnd, SW_HIDE);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        shadeBrush.Reset();
        whiteBrush.Reset();
        blackBrush.Reset();
        frozenBitmap.Reset();
        renderTarget.Reset();
        if (dib) DeleteObject(dib);
        if (memDc) DeleteDC(memDc);
    }

    bool InitSurface(ID2D1Factory* d2d, IDWriteFactory* dw) {
        d2dFactory = d2d;
        dwriteFactory = dw;
        width = bounds.right - bounds.left;
        height = bounds.bottom - bounds.top;
        if (width <= 0 || height <= 0) return false;

        HDC screenDc = GetDC(nullptr);
        memDc = CreateCompatibleDC(screenDc);
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width;
        bmi.bmiHeader.biHeight = -height;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
        ReleaseDC(nullptr, screenDc);
        if (!memDc || !dib || !dibBits) return false;
        SelectObject(memDc, dib);

        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_DEFAULT,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        if (FAILED(d2dFactory->CreateDCRenderTarget(&props, &renderTarget))) return false;

        RECT rc{0, 0, width, height};
        if (FAILED(renderTarget->BindDC(memDc, &rc))) return false;

        renderTarget->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 74.0f / 255.0f), &shadeBrush);
        renderTarget->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &whiteBrush);
        renderTarget->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f), &blackBrush);

        if (!frozenBg.Empty() && frozenBg.width == width && frozenBg.height == height) {
            D2D1_BITMAP_PROPERTIES bmpProps = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
                96.0f, 96.0f);
            renderTarget->CreateBitmap(
                D2D1::SizeU(static_cast<UINT32>(width), static_cast<UINT32>(height)),
                frozenBg.bgra.data(),
                static_cast<UINT32>(width * 4),
                &bmpProps,
                &frozenBitmap);
        }

        if (hasHint && dwriteFactory) {
            static constexpr wchar_t kHintText[] = L"拖动框选文字   ·   Esc 取消";
            float fontPx = static_cast<float>(13.0 * dpiScale);
            dwriteFactory->CreateTextFormat(
                L"Microsoft YaHei UI", nullptr,
                DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                fontPx, L"zh-CN", &hintFormat);
            if (hintFormat) {
                hintFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                ComPtr<IDWriteTextLayout> layout;
                if (SUCCEEDED(dwriteFactory->CreateTextLayout(
                        kHintText, static_cast<UINT32>(std::wcslen(kHintText)),
                        hintFormat.Get(), 2000.0f, 200.0f, &layout)) && layout) {
                    DWRITE_TEXT_METRICS metrics{};
                    if (SUCCEEDED(layout->GetMetrics(&metrics))) {
                        hintPillW = std::ceil(metrics.widthIncludingTrailingWhitespace) +
                                    static_cast<float>(28.0 * dpiScale);
                        hintPillH = std::ceil(metrics.height) +
                                    static_cast<float>(16.0 * dpiScale);
                    }
                }
                hintFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                hintFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
            if (hintPillW <= 0.0f) hintPillW = static_cast<float>(210.0 * dpiScale);
            if (hintPillH <= 0.0f) hintPillH = static_cast<float>(34.0 * dpiScale);
        }
        return true;
    }

    POINT ClampClient(POINT pt) const noexcept {
        pt.x = std::clamp<LONG>(pt.x, 0, width);
        pt.y = std::clamp<LONG>(pt.y, 0, height);
        return pt;
    }

    bool IsCursorNearHint(POINT pointerClient) const noexcept {
        if (!hasHint || !hintFormat) return false;
        float fw = static_cast<float>(width);
        float pillX = (fw - hintPillW) * 0.5f;
        float pillY = static_cast<float>(54.0 * dpiScale);
        float inflate = static_cast<float>(10.0 * dpiScale);
        return pointerClient.x >= (pillX - inflate) && pointerClient.x <= (pillX + hintPillW + inflate) &&
               pointerClient.y >= (pillY - inflate) && pointerClient.y <= (pillY + hintPillH + inflate);
    }

    void Render(POINT pointerClient) {
        if (!renderTarget || !hwnd) return;
        renderTarget->BeginDraw();
        renderTarget->Clear(D2D1::ColorF(0, 0, 0, 0.0f));

        float fw = static_cast<float>(width);
        float fh = static_cast<float>(height);

        if (frozenBitmap) {
            renderTarget->DrawBitmap(frozenBitmap.Get(), D2D1::RectF(0, 0, fw, fh),
                                     1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        }

        if (dragging) {
            float left   = static_cast<float>(std::min(startPt.x, currentPt.x));
            float right  = static_cast<float>(std::max(startPt.x, currentPt.x));
            float top    = static_cast<float>(std::min(startPt.y, currentPt.y));
            float bottom = static_cast<float>(std::max(startPt.y, currentPt.y));

            if (right - left > 0.5f && bottom - top > 0.5f) {
                renderTarget->FillRectangle(D2D1::RectF(0, 0, fw, top), shadeBrush.Get());
                renderTarget->FillRectangle(D2D1::RectF(0, bottom, fw, fh), shadeBrush.Get());
                renderTarget->FillRectangle(D2D1::RectF(0, top, left, bottom), shadeBrush.Get());
                renderTarget->FillRectangle(D2D1::RectF(right, top, fw, bottom), shadeBrush.Get());
                float strokePx = static_cast<float>(std::max(1.0, std::round(dpiScale)));
                float half = strokePx * 0.5f;
                renderTarget->DrawRectangle(D2D1::RectF(left + half, top + half, right - half, bottom - half),
                                            whiteBrush.Get(), strokePx);
            } else {
                renderTarget->FillRectangle(D2D1::RectF(0, 0, fw, fh), shadeBrush.Get());
            }
        } else {
            renderTarget->FillRectangle(D2D1::RectF(0, 0, fw, fh), shadeBrush.Get());

            if (hasHint && hintFormat) {
                bool cursorNearHint = IsCursorNearHint(pointerClient);
                lastCursorNearHint = cursorNearHint;

                if (!cursorNearHint) {
                    float pillW = hintPillW;
                    float pillH = hintPillH;
                    float pillX = (fw - pillW) * 0.5f;
                    float pillY = static_cast<float>(54.0 * dpiScale);
                    D2D1_ROUNDED_RECT pill = D2D1::RoundedRect(
                        D2D1::RectF(pillX, pillY, pillX + pillW, pillY + pillH),
                        static_cast<float>(7.0 * dpiScale),
                        static_cast<float>(7.0 * dpiScale));
                    renderTarget->FillRoundedRectangle(pill, whiteBrush.Get());

                    static constexpr wchar_t kHintText[] = L"拖动框选文字   ·   Esc 取消";
                    renderTarget->DrawTextW(kHintText, static_cast<UINT32>(std::wcslen(kHintText)),
                                            hintFormat.Get(), pill.rect, blackBrush.Get());
                }
            }
        }

        renderTarget->EndDraw();

        POINT ptDst{bounds.left, bounds.top};
        SIZE szWnd{width, height};
        POINT ptSrc{0, 0};
        BLENDFUNCTION blend{};
        blend.BlendOp = AC_SRC_OVER;
        blend.SourceConstantAlpha = 255;
        blend.AlphaFormat = AC_SRC_ALPHA;
        UpdateLayeredWindow(hwnd, nullptr, &ptDst, &szWnd, memDc, &ptSrc, 0, &blend, ULW_ALPHA);
    }
};

ScreenCapture::ScreenCapture() = default;

ScreenCapture::~ScreenCapture() {
    Cancel();
}

void ScreenCapture::Cancel() noexcept {
    if (active_) Finish(std::nullopt);
}

void ScreenCapture::Finish(std::optional<CapturedSelection> result) noexcept {
    if (!active_ || finished_) return;
    finished_ = true;
    result_ = std::move(result);

    HWND activeFg = GetForegroundWindow();
    bool hadOverlayFocus = false;
    for (const auto& ov : overlays_) {
        if (ov->hwnd && ov->hwnd == activeFg) hadOverlayFocus = true;
    }
    overlays_.clear();

    if (hadOverlayFocus && previousWindow_ && (restoreFocus_ || !result_)) {
        SetForegroundWindow(previousWindow_);
    }
}

std::optional<CapturedSelection> ScreenCapture::SelectRegion(bool restoreFocus, int maxDimension) {
    Cancel();
    previousWindow_ = GetForegroundWindow();
    restoreFocus_ = restoreFocus;
    maxDimension_ = maxDimension;
    result_.reset();
    finished_ = false;
    active_ = true;

    static bool classRegistered = false;
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    if (!classRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &ScreenCapture::OverlayWndProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        wc.lpszClassName = kOverlayClass;
        RegisterClassExW(&wc);
        classRegistered = true;
    }

    static ComPtr<ID2D1Factory> s_d2d = []() {
        ComPtr<ID2D1Factory> f;
        D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, IID_PPV_ARGS(&f));
        return f;
    }();
    static ComPtr<IDWriteFactory> s_dw = []() {
        ComPtr<IDWriteFactory> f;
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(f.GetAddressOf()));
        return f;
    }();

    std::vector<MonitorInfoItem> monitors;
    EnumDisplayMonitors(nullptr, nullptr, &EnumMonitorsCallback, reinterpret_cast<LPARAM>(&monitors));
    if (monitors.empty() || !s_d2d) {
        active_ = false;
        return std::nullopt;
    }

    // Pre-freeze every monitor's desktop pixels BEFORE creating or activating any overlay window
    // so transient hover tooltips, context menus, and dropdowns remain frozen on screen.
    std::vector<RawBitmap> frozenMonitors(monitors.size());
    if (HDC screenDc = GetDC(nullptr)) {
        for (size_t i = 0; i < monitors.size(); ++i) {
            const RECT& mb = monitors[i].bounds;
            int mw = mb.right - mb.left;
            int mh = mb.bottom - mb.top;
            if (mw > 0 && mh > 0) {
                CopyScreenPixels(screenDc, mb, mw, mh, frozenMonitors[i], false);
            }
        }
        ReleaseDC(nullptr, screenDc);
    }

    POINT cursor{};
    GetCursorPos(&cursor);
    OverlayWindow* activeOverlay = nullptr;

    for (size_t i = 0; i < monitors.size(); ++i) {
        const auto& mon = monitors[i];
        auto ov = std::make_unique<OverlayWindow>();
        ov->owner = this;
        ov->bounds = mon.bounds;
        ov->hasHint = PtInRect(&mon.bounds, cursor) != FALSE;
        POINT center{(mon.bounds.left + mon.bounds.right) / 2, (mon.bounds.top + mon.bounds.bottom) / 2};
        ov->dpiScale = DpiScaleForMonitorPoint(center);
        ov->frozenBg = std::move(frozenMonitors[i]);

        if (!ov->InitSurface(s_d2d.Get(), s_dw.Get())) continue;

        ov->hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
            kOverlayClass, L"", WS_POPUP,
            mon.bounds.left, mon.bounds.top, ov->width, ov->height,
            nullptr, nullptr, hInst, ov.get());

        if (!ov->hwnd) continue;

        BOOL disableTransitions = TRUE;
        DwmSetWindowAttribute(ov->hwnd, 3 /* DWMWA_TRANSITIONS_FORCEDISABLED */,
                              &disableTransitions, sizeof(disableTransitions));
        int noRound = 1; // DWMWCP_DONOTROUND
        DwmSetWindowAttribute(ov->hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */,
                              &noRound, sizeof(noRound));

        POINT localCursor{cursor.x - mon.bounds.left, cursor.y - mon.bounds.top};
        ov->Render(ov->ClampClient(localCursor));
        ShowWindow(ov->hwnd, SW_SHOWNOACTIVATE);

        if (ov->hasHint || !activeOverlay) activeOverlay = ov.get();
        overlays_.push_back(std::move(ov));
    }

    if (overlays_.empty()) {
        active_ = false;
        return std::nullopt;
    }

    if (activeOverlay && activeOverlay->hwnd) {
        SetForegroundWindow(activeOverlay->hwnd);
    }

    MSG msg{};
    while (!finished_) {
        BOOL gm = GetMessageW(&msg, nullptr, 0, 0);
        if (gm <= 0) {
            Finish(std::nullopt);
            if (gm == 0) {
                PostQuitMessage(static_cast<int>(msg.wParam));
            }
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    overlays_.clear();
    active_ = false;
    return std::move(result_);
}

LRESULT CALLBACK ScreenCapture::OverlayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }

    auto* ov = reinterpret_cast<OverlayWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!ov || !ov->owner) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_SETCURSOR:
            SetCursor(LoadCursorW(nullptr, IDC_CROSS));
            return TRUE;

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if (wParam == VK_ESCAPE) {
                ov->owner->Finish(std::nullopt);
                return 0;
            }
            break;

        case WM_ACTIVATEAPP:
            if (wParam == FALSE) {
                ov->owner->Finish(std::nullopt);
                return 0;
            }
            break;

        case WM_RBUTTONDOWN:
            ov->dragging = false;
            ov->rightCancelling = true;
            SetCapture(hwnd);
            return 0;

        case WM_RBUTTONUP:
            if (ov->rightCancelling) {
                ov->rightCancelling = false;
                ReleaseCapture();
            }
            ov->owner->Finish(std::nullopt);
            return 0;

        case WM_LBUTTONDOWN: {
            if (ov->rightCancelling) return 0;
            SetForegroundWindow(hwnd);
            POINT pt = ov->ClampClient({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            ov->dragging = true;
            ov->startPt = pt;
            ov->currentPt = pt;
            SetCapture(hwnd);
            ov->Render(pt);
            return 0;
        }

        case WM_MOUSEMOVE: {
            LPARAM latestLp = lParam;
            MSG nextMove{};
            while (PeekMessageW(&nextMove, hwnd, WM_MOUSEMOVE, WM_MOUSEMOVE, PM_REMOVE)) {
                latestLp = nextMove.lParam;
            }
            POINT pt = ov->ClampClient({GET_X_LPARAM(latestLp), GET_Y_LPARAM(latestLp)});
            if (ov->dragging) {
                if (pt.x != ov->currentPt.x || pt.y != ov->currentPt.y) {
                    ov->currentPt = pt;
                    ov->Render(pt);
                }
            } else if (ov->hasHint && ov->IsCursorNearHint(pt) != ov->lastCursorNearHint) {
                ov->Render(pt);
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            if (!ov->dragging) return 0;
            POINT endPt = ov->ClampClient({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            POINT startPt = ov->startPt;
            ov->dragging = false;
            ReleaseCapture();

            int minPx = std::max(4, static_cast<int>(std::lround(4.0 * ov->dpiScale)));
            int selW = std::abs(endPt.x - startPt.x);
            int selH = std::abs(endPt.y - startPt.y);
            if (selW < minPx || selH < minPx) {
                ov->Render(endPt);
                return 0;
            }

            int localLeft   = std::min(startPt.x, endPt.x);
            int localTop    = std::min(startPt.y, endPt.y);
            int localRight  = std::max(startPt.x, endPt.x);
            int localBottom = std::max(startPt.y, endPt.y);

            RECT screenSel{
                ov->bounds.left + localLeft,
                ov->bounds.top  + localTop,
                ov->bounds.left + localRight,
                ov->bounds.top  + localBottom
            };
            RECT clipped{};
            if (IntersectRect(&clipped, &screenSel, &ov->bounds) &&
                (clipped.right - clipped.left) > 0 && (clipped.bottom - clipped.top) > 0) {
                POINT anchor{ov->bounds.left + endPt.x, ov->bounds.top + endPt.y};
                ScreenRegion region{clipped, anchor};
                RawBitmap cropped = CropFromFrozenMonitor(
                    ov->frozenBg,
                    clipped.left - ov->bounds.left,
                    clipped.top - ov->bounds.top,
                    clipped.right - clipped.left,
                    clipped.bottom - clipped.top);
                if (cropped.Empty()) {
                    try {
                        cropped = ScreenCapture::Capture(region, ov->owner->maxDimension_);
                    } catch (...) {}
                }
                ov->owner->Finish(CapturedSelection{region, std::move(cropped)});
            } else {
                ov->Render(endPt);
            }
            return 0;
        }

        case WM_CAPTURECHANGED:
            ov->rightCancelling = false;
            if (ov->dragging) {
                ov->dragging = false;
                POINT cursor{};
                GetCursorPos(&cursor);
                ov->Render(ov->ClampClient({cursor.x - ov->bounds.left, cursor.y - ov->bounds.top}));
            }
            return 0;

        case WM_CLOSE:
            ov->owner->Finish(std::nullopt);
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

RawBitmap ScreenCapture::Capture(const ScreenRegion& region, int maxDimension) {
    int srcW = region.bounds.right - region.bounds.left;
    int srcH = region.bounds.bottom - region.bounds.top;
    if (srcW <= 0 || srcH <= 0) throw AppError("无效的选区范围，请重新框选。");

    auto [outW, outH] = OcrImage::Fit(srcW, srcH, maxDimension);
    HDC screenDc = GetDC(nullptr);
    if (!screenDc) throw AppError("无法读取屏幕，请重新框选。");

    struct DcCloser {
        HDC dc;
        ~DcCloser() { if (dc) ReleaseDC(nullptr, dc); }
    } closeDc{screenDc};

    RawBitmap captured;
    if (CopyScreenPixels(screenDc, region.bounds, outW, outH, captured)) {
        return captured;
    }
    if ((outW != srcW || outH != srcH) &&
        CopyScreenPixels(screenDc, region.bounds, srcW, srcH, captured)) {
        return captured;
    }
    throw AppError("无法截取选区，请重新框选。");
}

} // namespace luqri
