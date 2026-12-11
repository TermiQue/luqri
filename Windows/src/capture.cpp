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

bool CopyScreenPixels(HDC screenDc, const RECT& bounds, int outW, int outH, RawBitmap& out) {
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
    constexpr DWORD kCopyLayered = SRCCOPY | CAPTUREBLT;

    BOOL ok = FALSE;
    if (outW == srcW && outH == srcH) {
        ok = BitBlt(memDc, 0, 0, outW, outH, screenDc, bounds.left, bounds.top, kCopyLayered);
    } else {
        if (SetStretchBltMode(memDc, HALFTONE) != 0) {
            SetBrushOrgEx(memDc, 0, 0, nullptr);
            ok = StretchBlt(memDc, 0, 0, outW, outH, screenDc, bounds.left, bounds.top, srcW, srcH, kCopyLayered);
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
    }

    SelectObject(memDc, oldObj);
    DeleteObject(dib);
    DeleteDC(memDc);
    return success;
}

} // namespace

struct ScreenCapture::OverlayWindow {
    ScreenCapture* owner = nullptr;
    HWND hwnd = nullptr;
    RECT bounds{};
    bool hasHint = false;
    double dpiScale = 1.0;

    bool dragging = false;
    POINT startPt{};
    POINT currentPt{};

    HDC memDc = nullptr;
    HBITMAP dib = nullptr;
    void* dibBits = nullptr;
    int width = 0;
    int height = 0;

    ComPtr<ID2D1Factory> d2dFactory;
    ComPtr<IDWriteFactory> dwriteFactory;
    ComPtr<ID2D1DCRenderTarget> renderTarget;
    ComPtr<IDWriteTextFormat> hintFormat;
    float hintPillW = 0.0f;
    float hintPillH = 0.0f;

    ~OverlayWindow() {
        if (hwnd) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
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

        if (hasHint && dwriteFactory) {
            static constexpr wchar_t kHintText[] = L"拖动框选文字   ·   Esc 取消";
            float fontPx = static_cast<float>(13.0 * dpiScale);
            dwriteFactory->CreateTextFormat(
                L"Microsoft YaHei UI", nullptr,
                DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                fontPx, L"zh-CN", &hintFormat);
            if (hintFormat) {
                ComPtr<IDWriteTextLayout> layout;
                if (SUCCEEDED(dwriteFactory->CreateTextLayout(
                        kHintText, static_cast<UINT32>(std::wcslen(kHintText)),
                        hintFormat.Get(), 1000.0f, 200.0f, &layout)) && layout) {
                    DWRITE_TEXT_METRICS m{};
                    if (SUCCEEDED(layout->GetMetrics(&m))) {
                        hintPillW = std::ceil(m.widthIncludingTrailingWhitespace) + static_cast<float>(28.0 * dpiScale);
                        hintPillH = std::ceil(m.height) + static_cast<float>(16.0 * dpiScale);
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

    void Render(POINT pointerClient) {
        if (!renderTarget || !hwnd) return;
        renderTarget->BeginDraw();
        renderTarget->Clear(D2D1::ColorF(0, 0, 0, 0.0f));

        ComPtr<ID2D1SolidColorBrush> shadeBrush;
        ComPtr<ID2D1SolidColorBrush> whiteBrush;
        ComPtr<ID2D1SolidColorBrush> blackBrush;
        renderTarget->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 74.0f / 255.0f), &shadeBrush);
        renderTarget->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f), &whiteBrush);
        renderTarget->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f), &blackBrush);

        float fw = static_cast<float>(width);
        float fh = static_cast<float>(height);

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
                renderTarget->DrawRectangle(D2D1::RectF(left + 0.5f, top + 0.5f, right - 0.5f, bottom - 0.5f),
                                            whiteBrush.Get(), 1.0f);
            } else {
                renderTarget->FillRectangle(D2D1::RectF(0, 0, fw, fh), shadeBrush.Get());
            }
        } else {
            renderTarget->FillRectangle(D2D1::RectF(0, 0, fw, fh), shadeBrush.Get());

            if (hasHint && hintFormat) {
                float pillW = hintPillW;
                float pillH = hintPillH;
                float pillX = (fw - pillW) * 0.5f;
                float pillY = static_cast<float>(54.0 * dpiScale);
                float inflate = static_cast<float>(10.0 * dpiScale);

                bool cursorNearHint =
                    pointerClient.x >= (pillX - inflate) && pointerClient.x <= (pillX + pillW + inflate) &&
                    pointerClient.y >= (pillY - inflate) && pointerClient.y <= (pillY + pillH + inflate);

                if (!cursorNearHint) {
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

void ScreenCapture::Finish(std::optional<ScreenRegion> result) noexcept {
    if (!active_ || finished_) return;
    finished_ = true;
    result_ = result;

    HWND activeFg = GetForegroundWindow();
    bool hadOverlayFocus = false;
    for (const auto& ov : overlays_) {
        if (ov->hwnd && ov->hwnd == activeFg) hadOverlayFocus = true;
    }
    overlays_.clear();

    if (hadOverlayFocus && previousWindow_ && (restoreFocus_ || !result)) {
        SetForegroundWindow(previousWindow_);
    }
}

std::optional<ScreenRegion> ScreenCapture::SelectRegion(bool restoreFocus) {
    Cancel();
    previousWindow_ = GetForegroundWindow();
    restoreFocus_ = restoreFocus;
    result_.reset();
    finished_ = false;
    active_ = true;

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &ScreenCapture::OverlayWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    wc.lpszClassName = kOverlayClass;
    RegisterClassExW(&wc);

    ComPtr<ID2D1Factory> d2d;
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2d));
    ComPtr<IDWriteFactory> dw;
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                        reinterpret_cast<IUnknown**>(dw.GetAddressOf()));

    std::vector<MonitorInfoItem> monitors;
    EnumDisplayMonitors(nullptr, nullptr, &EnumMonitorsCallback, reinterpret_cast<LPARAM>(&monitors));
    if (monitors.empty() || !d2d) {
        active_ = false;
        return std::nullopt;
    }

    POINT cursor{};
    GetCursorPos(&cursor);
    OverlayWindow* activeOverlay = nullptr;

    for (const auto& mon : monitors) {
        auto ov = std::make_unique<OverlayWindow>();
        ov->owner = this;
        ov->bounds = mon.bounds;
        ov->hasHint = PtInRect(&mon.bounds, cursor) != FALSE;
        POINT center{(mon.bounds.left + mon.bounds.right) / 2, (mon.bounds.top + mon.bounds.bottom) / 2};
        ov->dpiScale = DpiScaleForMonitorPoint(center);

        if (!ov->InitSurface(d2d.Get(), dw.Get())) continue;

        ov->hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
            kOverlayClass, L"", WS_POPUP,
            mon.bounds.left, mon.bounds.top, ov->width, ov->height,
            nullptr, nullptr, hInst, ov.get());

        if (!ov->hwnd) continue;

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
    while (!finished_ && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_QUIT) {
            Finish(std::nullopt);
            PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    overlays_.clear();
    active_ = false;
    return result_;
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

        case WM_RBUTTONDOWN:
            ov->owner->Finish(std::nullopt);
            return 0;

        case WM_LBUTTONDOWN: {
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
            POINT pt = ov->ClampClient({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            if (ov->dragging) ov->currentPt = pt;
            ov->Render(pt);
            return 0;
        }

        case WM_LBUTTONUP: {
            if (!ov->dragging) return 0;
            POINT endPt = ov->ClampClient({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            POINT startPt = ov->startPt;
            ov->dragging = false;
            ReleaseCapture();

            int selW = std::abs(endPt.x - startPt.x);
            int selH = std::abs(endPt.y - startPt.y);
            if (selW < 4 || selH < 4) {
                ov->Render(endPt);
                return 0;
            }

            RECT screenSel{
                ov->bounds.left + std::min(startPt.x, endPt.x),
                ov->bounds.top  + std::min(startPt.y, endPt.y),
                ov->bounds.left + std::max(startPt.x, endPt.x),
                ov->bounds.top  + std::max(startPt.y, endPt.y)
            };
            RECT clipped{};
            if (IntersectRect(&clipped, &screenSel, &ov->bounds) &&
                (clipped.right - clipped.left) > 0 && (clipped.bottom - clipped.top) > 0) {
                POINT anchor{ov->bounds.left + endPt.x, ov->bounds.top + endPt.y};
                ov->owner->Finish(ScreenRegion{clipped, anchor});
            } else {
                ov->Render(endPt);
            }
            return 0;
        }

        case WM_CAPTURECHANGED:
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
    DwmFlush();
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
