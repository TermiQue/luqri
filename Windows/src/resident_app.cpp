#include "resident_app.hpp"
#include "d2d_ui.hpp"
#include "resources.hpp"

#include <commctrl.h>
#include <d2d1.h>
#include <shellapi.h>
#include <wincodec.h>

namespace luqri {

namespace {

constexpr wchar_t kResidentWndClass[] = L"Luqri.ResidentHostWindow";

constexpr UINT WM_APP_TRAY_ICON        = WM_APP + 80;
constexpr UINT WM_APP_SHOW_SETTINGS    = WM_APP + 81;
constexpr UINT WM_APP_DISPATCH_COMMAND = WM_APP + 82;
constexpr UINT WM_APP_FRONTEND_IPC     = WM_APP + 83;
constexpr UINT WM_APP_FRONTEND_CLOSED  = WM_APP + 84;

constexpr UINT kTrayIconId = 1;

constexpr UINT_PTR kTimerInitOcrAudit   = 1;
constexpr UINT_PTR kTimerHourlyOcrAudit = 2;

constexpr UINT kMenuIdTranslate           = 101;
constexpr UINT kMenuIdRecognize           = 102;
constexpr UINT kMenuIdScreenshotTranslate = 103;
constexpr UINT kMenuIdSettings            = 201;
constexpr UINT kMenuIdQuit                = 202;

void EnableNativeDarkMenus() noexcept {
    HMODULE uxtheme = LoadLibraryW(L"uxtheme.dll");
    if (!uxtheme) return;
    using FnSetPreferredAppMode = int(WINAPI*)(int);
    using FnFlushMenuThemes = void(WINAPI*)();
    auto setMode = reinterpret_cast<FnSetPreferredAppMode>(
        GetProcAddress(uxtheme, MAKEINTRESOURCEA(135)));
    auto flushThemes = reinterpret_cast<FnFlushMenuThemes>(
        GetProcAddress(uxtheme, MAKEINTRESOURCEA(136)));
    if (setMode) setMode(1 /* AllowDark */);
    if (flushThemes) flushThemes();
}

std::wstring CurrentExecutablePath() {
    std::wstring buf(MAX_PATH, L'\0');
    while (true) {
        DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return {};
        if (len < buf.size() - 1) {
            buf.resize(len);
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
}

} // namespace

ResidentApp::ResidentApp(HANDLE settingsEvent, bool openSettingsOnLaunch)
    : settingsEvent_(settingsEvent),
      openSettingsOnLaunch_(openSettingsOnLaunch),
      preferences_(Preferences::Load()) {}

ResidentApp::~ResidentApp() {
    shutdownCancel_.Cancel();
    CancelAllCloudRequests();
    CancelActiveSelection();

    if (settingsWaitHandle_) {
        UnregisterWaitEx(settingsWaitHandle_, INVALID_HANDLE_VALUE);
        settingsWaitHandle_ = nullptr;
    }

    shortcuts_.reset();
    CloseFrontendSession(true);

    {
        std::unique_lock lock(workersMutex_);
        workersCv_.wait(lock, [this]() { return activeWorkers_ == 0; });
    }

    RemoveTrayIcon();
    DestroyTrayMenuBitmaps();

    if (hwnd_ && IsWindow(hwnd_)) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void ResidentApp::OnWorkerStarted() noexcept {
    std::lock_guard lock(workersMutex_);
    ++activeWorkers_;
}

void ResidentApp::OnWorkerFinished() noexcept {
    {
        std::lock_guard lock(workersMutex_);
        if (activeWorkers_ > 0) --activeWorkers_;
    }
    workersCv_.notify_all();
}

bool ResidentApp::InitHostWindow() {
    EnableNativeDarkMenus();
    wmTaskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = &ResidentApp::WndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_LUQRI_APP));
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = kResidentWndClass;
    RegisterClassExW(&wc);

    // Must be a top-level hidden window (not HWND_MESSAGE) so it receives broadcast TaskbarCreated messages!
    hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kResidentWndClass,
        L"LuqriResidentHost",
        WS_POPUP,
        0, 0, 0, 0,
        nullptr, nullptr, hInst, this);

    return hwnd_ != nullptr;
}

void ResidentApp::AddTrayIcon() noexcept {
    if (!hwnd_) return;
    if (ownsTrayIcon_ && trayIcon_) {
        DestroyIcon(trayIcon_);
        trayIcon_ = nullptr;
        ownsTrayIcon_ = false;
    }

    HINSTANCE hInst = GetModuleHandleW(nullptr);
    HICON smallIcon = nullptr;
    if (SUCCEEDED(LoadIconMetric(hInst, MAKEINTRESOURCEW(IDI_LUQRI_APP), LIM_SMALL, &smallIcon)) && smallIcon) {
        trayIcon_ = smallIcon;
        ownsTrayIcon_ = true;
    } else {
        trayIcon_ = static_cast<HICON>(LoadImageW(
            hInst, MAKEINTRESOURCEW(IDI_LUQRI_APP), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
        if (!trayIcon_) {
            trayIcon_ = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_LUQRI_APP));
        }
        ownsTrayIcon_ = false;
    }

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAY_ICON;
    nid.hIcon = trayIcon_;
    wcscpy_s(nid.szTip, L"Luqri");

    if (trayAdded_) {
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    } else {
        trayAdded_ = (Shell_NotifyIconW(NIM_ADD, &nid) != FALSE);
    }
}

void ResidentApp::RemoveTrayIcon() noexcept {
    if (trayAdded_ && hwnd_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd_;
        nid.uID = kTrayIconId;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        trayAdded_ = false;
    }
    if (ownsTrayIcon_ && trayIcon_) {
        DestroyIcon(trayIcon_);
    }
    trayIcon_ = nullptr;
    ownsTrayIcon_ = false;
}

void ResidentApp::ShowTrayBalloon(const wchar_t* title, const wchar_t* info) noexcept {
    if (!trayAdded_ || !hwnd_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_WARNING;
    wcscpy_s(nid.szInfoTitle, title ? title : L"Luqri");
    wcscpy_s(nid.szInfo, info ? info : L"");
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

bool ResidentApp::IsExternalWindow(HWND wnd) const noexcept {
    if (!wnd || !IsWindow(wnd) || wnd == hwnd_) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(wnd, &pid);
    if (pid == 0 || pid == GetCurrentProcessId() || (frontendPid_ != 0 && pid == frontendPid_)) {
        return false;
    }
    wchar_t cls[64]{};
    if (GetClassNameW(wnd, cls, 64) > 0) {
        if (_wcsicmp(cls, L"Shell_TrayWnd") == 0 ||
            _wcsicmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
            _wcsicmp(cls, L"NotifyIconOverflowWindow") == 0) {
            return false;
        }
    }
    return true;
}

void ResidentApp::CaptureExternalForeground() noexcept {
    HWND fg = GetForegroundWindow();
    if (IsExternalWindow(fg)) {
        trayForeground_ = fg;
    }
}

void ResidentApp::ReloadPreferencesPreservingBindings() {
    auto savedBindings = preferences_.bindings;
    preferences_ = Preferences::Load();
    preferences_.bindings = std::move(savedBindings);
}

void ResidentApp::CancelActiveSelection() noexcept {
    std::lock_guard lock(selectionCancelMutex_);
    if (activeSelectionCancel_) {
        activeSelectionCancel_->Cancel();
        activeSelectionCancel_.reset();
    }
}

void ResidentApp::DestroyTrayMenuBitmaps() noexcept {
    if (textMenuBmp_) {
        DeleteObject(textMenuBmp_);
        textMenuBmp_ = nullptr;
    }
    if (ocrMenuBmp_) {
        DeleteObject(ocrMenuBmp_);
        ocrMenuBmp_ = nullptr;
    }
    menuBmpPx_ = 0;
}

void ResidentApp::EnsureTrayMenuBitmaps(bool darkTheme) noexcept {
    POINT pt{};
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    UINT dpiX = 96, dpiY = 96;
    if (mon) {
        using FnGetDpi = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
        static HMODULE shcore = GetModuleHandleW(L"shcore.dll");
        static auto getDpi = shcore ? reinterpret_cast<FnGetDpi>(GetProcAddress(shcore, "GetDpiForMonitor")) : nullptr;
        if (getDpi) getDpi(mon, 0, &dpiX, &dpiY);
    }
    int px = std::max(16, static_cast<int>(std::lround(16.0 * std::max(96u, dpiX) / 96.0)));

    if (textMenuBmp_ && ocrMenuBmp_ && menuBmpPx_ == px && menuBmpDark_ == darkTheme) {
        return;
    }
    DestroyTrayMenuBitmaps();
    menuBmpPx_ = px;
    menuBmpDark_ = darkTheme;

    auto createDib = [&](int size, void** outBits) -> HBITMAP {
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = size;
        bmi.bmiHeader.biHeight = -size;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        HDC screenDc = GetDC(nullptr);
        HBITMAP dib = CreateDIBSection(screenDc, &bmi, DIB_RGB_COLORS, outBits, nullptr, 0);
        if (screenDc) ReleaseDC(nullptr, screenDc);
        return dib;
    };

    // 1. Luqri app icon bitmap (16x16 scaled) for Translate & ScreenshotTranslate
    {
        HICON hIcon = static_cast<HICON>(LoadImageW(
            GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_LUQRI_APP),
            IMAGE_ICON, px, px, LR_DEFAULTCOLOR));
        if (hIcon) {
            ComPtr<IWICImagingFactory> wic;
            if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                           IID_PPV_ARGS(&wic))) && wic) {
                ComPtr<IWICBitmap> wicBmp;
                ComPtr<IWICFormatConverter> conv;
                if (SUCCEEDED(wic->CreateBitmapFromHICON(hIcon, &wicBmp)) && wicBmp &&
                    SUCCEEDED(wic->CreateFormatConverter(&conv)) && conv &&
                    SUCCEEDED(conv->Initialize(wicBmp.Get(), GUID_WICPixelFormat32bppPBGRA,
                                               WICBitmapDitherTypeNone, nullptr, 0.0,
                                               WICBitmapPaletteTypeCustom))) {
                    void* bits = nullptr;
                    HBITMAP dib = createDib(px, &bits);
                    if (dib && bits) {
                        UINT stride = static_cast<UINT>(px * 4);
                        if (SUCCEEDED(conv->CopyPixels(nullptr, stride, stride * static_cast<UINT>(px),
                                                       static_cast<BYTE*>(bits)))) {
                            textMenuBmp_ = dib;
                        } else {
                            DeleteObject(dib);
                        }
                    }
                }
            }
            DestroyIcon(hIcon);
        }
    }

    // 2. scan-text vector icon bitmap (16x16 scaled) for OCR Recognize (matching ResidentApp.cs)
    {
        void* bits = nullptr;
        HBITMAP dib = createDib(px, &bits);
        if (dib && bits) {
            HDC screenDc = GetDC(nullptr);
            HDC memDc = CreateCompatibleDC(screenDc);
            if (screenDc) ReleaseDC(nullptr, screenDc);
            if (memDc) {
                HGDIOBJ old = SelectObject(memDc, dib);
                ComPtr<ID2D1Factory> d2d;
                if (SUCCEEDED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2d))) && d2d) {
                    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                        D2D1_RENDER_TARGET_TYPE_DEFAULT,
                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                        96.0f, 96.0f);
                    ComPtr<ID2D1DCRenderTarget> rt;
                    RECT rc{0, 0, px, px};
                    if (SUCCEEDED(d2d->CreateDCRenderTarget(&props, &rt)) && rt &&
                        SUCCEEDED(rt->BindDC(memDc, &rc))) {
                        rt->BeginDraw();
                        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
                        float s = static_cast<float>(px) / 24.0f;
                        rt->SetTransform(D2D1::Matrix3x2F::Scale(s, s));

                        D2D1_STROKE_STYLE_PROPERTIES sp = D2D1::StrokeStyleProperties(
                            D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                            D2D1_LINE_JOIN_ROUND);
                        ComPtr<ID2D1StrokeStyle> st;
                        d2d->CreateStrokeStyle(sp, nullptr, 0, &st);

                        ComPtr<ID2D1SolidColorBrush> br;
                        D2D1_COLOR_F col = darkTheme
                            ? ColorFromHex(0xD0D0D0)
                            : ColorFromHex(0x696969); // DimGray
                        rt->CreateSolidColorBrush(col, &br);

                        auto drawPoly = [&](std::initializer_list<D2D1_POINT_2F> pts) {
                            if (pts.size() < 2 || !br) return;
                            ComPtr<ID2D1PathGeometry> path;
                            if (FAILED(d2d->CreatePathGeometry(&path)) || !path) return;
                            ComPtr<ID2D1GeometrySink> sink;
                            if (FAILED(path->Open(&sink)) || !sink) return;
                            auto it = pts.begin();
                            sink->BeginFigure(*it, D2D1_FIGURE_BEGIN_HOLLOW);
                            for (++it; it != pts.end(); ++it) sink->AddLine(*it);
                            sink->EndFigure(D2D1_FIGURE_END_OPEN);
                            sink->Close();
                            rt->DrawGeometry(path.Get(), br.Get(), 1.85f, st.Get());
                        };

                        drawPoly({{3, 7}, {3, 4}, {4, 3}, {7, 3}});
                        drawPoly({{17, 3}, {20, 3}, {21, 4}, {21, 7}});
                        drawPoly({{21, 17}, {21, 20}, {20, 21}, {17, 21}});
                        drawPoly({{7, 21}, {4, 21}, {3, 20}, {3, 17}});
                        if (br) {
                            rt->DrawLine({7, 8},  {15, 8},  br.Get(), 1.85f, st.Get());
                            rt->DrawLine({7, 12}, {17, 12}, br.Get(), 1.85f, st.Get());
                            rt->DrawLine({7, 16}, {13, 16}, br.Get(), 1.85f, st.Get());
                        }
                        if (SUCCEEDED(rt->EndDraw())) {
                            ocrMenuBmp_ = dib;
                            dib = nullptr;
                        }
                    }
                }
                SelectObject(memDc, old);
                DeleteDC(memDc);
            }
            if (dib) DeleteObject(dib);
        }
    }
}

void ResidentApp::ShowTrayContextMenu() noexcept {
    if (!hwnd_) return;
    CaptureExternalForeground();
    ReloadPreferencesPreservingBindings();
    ThemePalette pal = ThemePalette::Detect();
    EnsureTrayMenuBitmaps(pal.dark);

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    auto appendCmdItem = [&](UINT menuId, Command cmdId) {
        const CommandInfo* info = CommandInfo::Find(cmdId);
        if (!info) return;
        std::wstring text = ToWide(info->title);
        if (!shortcuts_ || !shortcuts_->IsUnavailable(cmdId)) {
            text += L"\t" + preferences_.Binding(*info).ToWide();
        }
        AppendMenuW(menu, MF_STRING, menuId, text.c_str());

        HBITMAP bmp = (cmdId == Command::Recognize) ? ocrMenuBmp_ : textMenuBmp_;
        if (bmp) {
            MENUITEMINFOW mii{};
            mii.cbSize = sizeof(mii);
            mii.fMask = MIIM_BITMAP;
            mii.hbmpItem = bmp;
            SetMenuItemInfoW(menu, menuId, FALSE, &mii);
        }
    };

    appendCmdItem(kMenuIdTranslate, Command::Translate);
    appendCmdItem(kMenuIdRecognize, Command::Recognize);
    appendCmdItem(kMenuIdScreenshotTranslate, Command::ScreenshotTranslate);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuIdSettings, L"设置…");
    AppendMenuW(menu, MF_STRING, kMenuIdQuit, L"退出 Luqri");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    UINT chosen = TrackPopupMenu(menu,
                                 TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                 pt.x, pt.y, 0, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    auto runTrayCommand = [&](Command cmd) {
        HWND target = (trayForeground_ && IsExternalWindow(trayForeground_)) ? trayForeground_ : nullptr;
        if (target) {
            SetForegroundWindow(target);
        }
        TriggerCommand(cmd, target, pt);
    };

    switch (chosen) {
        case kMenuIdTranslate:
            runTrayCommand(Command::Translate);
            break;
        case kMenuIdRecognize:
            runTrayCommand(Command::Recognize);
            break;
        case kMenuIdScreenshotTranslate:
            runTrayCommand(Command::ScreenshotTranslate);
            break;
        case kMenuIdSettings:
            OpenSettings();
            break;
        case kMenuIdQuit:
            CloseFrontendSession(true);
            PostQuitMessage(0);
            break;
        default:
            break;
    }
}

int ResidentApp::Run() {
    if (!InitHostWindow()) {
        return 1;
    }

    AddTrayIcon();

    shortcuts_ = std::make_unique<GlobalShortcuts>(preferences_, [this](Command cmd) {
        OnShortcutTriggered(cmd);
    });

    if (settingsEvent_) {
        RegisterWaitForSingleObject(&settingsWaitHandle_,
                                    settingsEvent_,
                                    &ResidentApp::OnSettingsEventSignaled,
                                    this,
                                    INFINITE,
                                    WT_EXECUTEDEFAULT);
    }

    // Schedule initial (30s) and hourly Volcengine OCR CloudTrail sync
    SetTimer(hwnd_, kTimerInitOcrAudit, 30 * 1000, nullptr);
    SetTimer(hwnd_, kTimerHourlyOcrAudit, 3600 * 1000, nullptr);

    if (openSettingsOnLaunch_) {
        PostMessageW(hwnd_, WM_APP_SHOW_SETTINGS, 0, 0);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    KillTimer(hwnd_, kTimerInitOcrAudit);
    KillTimer(hwnd_, kTimerHourlyOcrAudit);
    return static_cast<int>(msg.wParam);
}

VOID CALLBACK ResidentApp::OnSettingsEventSignaled(PVOID context, BOOLEAN) {
    auto* self = static_cast<ResidentApp*>(context);
    if (self && self->hwnd_ && IsWindow(self->hwnd_)) {
        PostMessageW(self->hwnd_, WM_APP_SHOW_SETTINGS, 0, 0);
    }
}

void ResidentApp::OnShortcutTriggered(Command cmd) {
    POINT cursorPt{};
    GetCursorPos(&cursorPt);
    HWND fgWnd = GetForegroundWindow();
    TriggerCommand(cmd, fgWnd, cursorPt);
}

void ResidentApp::TriggerCommand(Command cmd, HWND fgWnd, POINT cursorPt) {
    CancelActiveSelection();

    if (cmd == Command::Translate && IsExternalWindow(fgWnd)) {
        auto cancelSrc = std::make_shared<CancellationSource>();
        {
            std::lock_guard lock(selectionCancelMutex_);
            activeSelectionCancel_ = cancelSrc;
        }

        CancellationToken token = cancelSrc->Token();
        HWND hostHwnd = hwnd_;

        OnWorkerStarted();
        std::thread([this, hostHwnd, fgWnd, cursorPt, token]() {
            struct Guard {
                ResidentApp* app;
                ~Guard() { app->OnWorkerFinished(); }
            } guard{this};

            ComInitializer comInit(COINIT_APARTMENTTHREADED);
            std::optional<std::string> selected;
            try {
                selected = selectionReader_.Read(fgWnd, token);
            } catch (...) {}

            if (token.IsCancelled()) return;
            if (GetForegroundWindow() != fgWnd) {
                selected.reset();
            }

            auto* payload = new PendingCommandDispatch();
            payload->command = Command::Translate;
            payload->anchor = cursorPt;
            payload->selectedText = std::move(selected);

            if (!IsWindow(hostHwnd) ||
                !PostMessageW(hostHwnd, WM_APP_DISPATCH_COMMAND, 0, reinterpret_cast<LPARAM>(payload))) {
                delete payload;
            }
        }).detach();
        return;
    }

    DispatchCommandToFrontend(cmd, cursorPt, std::nullopt);
}

void ResidentApp::DispatchCommandToFrontend(Command cmd, POINT anchor, std::optional<std::string> selectedText) {
    auto session = EnsureFrontendSession();
    if (!session) return;

    if (frontendPid_ != 0) {
        AllowSetForegroundWindow(frontendPid_);
    }

    WindowMessage msg;
    msg.action = WindowAction::Command;
    msg.command = cmd;
    msg.x = anchor.x;
    msg.y = anchor.y;
    msg.sequence = ++frontendSequence_;
    msg.text = std::move(selectedText);
    session->TrySend(msg);
}

void ResidentApp::OpenSettings() {
    CancelActiveSelection();

    auto session = EnsureFrontendSession();
    if (!session) return;

    if (frontendPid_ != 0) {
        AllowSetForegroundWindow(frontendPid_);
    }

    POINT pt{};
    GetCursorPos(&pt);

    WindowMessage msg;
    msg.action = WindowAction::Settings;
    msg.x = pt.x;
    msg.y = pt.y;
    msg.sequence = ++frontendSequence_;
    session->TrySend(msg);
}

std::shared_ptr<WindowSession> ResidentApp::EnsureFrontendSession() {
    if (frontendSession_ && !frontendSession_->IsClosed() &&
        frontendProcess_.IsValid() &&
        WaitForSingleObject(frontendProcess_.Get(), 0) == WAIT_TIMEOUT) {
        return frontendSession_;
    }

    CloseFrontendSession(false);

    std::wstring exePath = CurrentExecutablePath();
    if (exePath.empty()) return nullptr;

    SECURITY_ATTRIBUTES saInherit{};
    saInherit.nLength = sizeof(saInherit);
    saInherit.bInheritHandle = TRUE;

    HANDLE childStdinRead = nullptr;
    HANDLE parentWrite = nullptr;
    if (!CreatePipe(&childStdinRead, &parentWrite, &saInherit, 0)) {
        return nullptr;
    }
    SetHandleInformation(parentWrite, HANDLE_FLAG_INHERIT, 0);

    HANDLE parentRead = nullptr;
    HANDLE childStdoutWrite = nullptr;
    if (!CreatePipe(&parentRead, &childStdoutWrite, &saInherit, 0)) {
        CloseHandle(childStdinRead);
        CloseHandle(parentWrite);
        return nullptr;
    }
    SetHandleInformation(parentRead, HANDLE_FLAG_INHERIT, 0);

    std::wstring cmdLine = L"\"" + exePath + L"\" --window-session";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = childStdinRead;
    si.hStdOutput = childStdoutWrite;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);

    PROCESS_INFORMATION pi{};
    BOOL spawned = CreateProcessW(
        exePath.c_str(),
        cmdLine.data(),
        nullptr,
        nullptr,
        TRUE,
        0,
        nullptr,
        nullptr,
        &si,
        &pi);

    CloseHandle(childStdinRead);
    CloseHandle(childStdoutWrite);

    if (!spawned) {
        CloseHandle(parentRead);
        CloseHandle(parentWrite);
        ShowTrayBalloon(L"Luqri", L"无法启动 Luqri 界面进程。");
        return nullptr;
    }

    CloseHandle(pi.hThread);
    frontendProcess_.Reset(pi.hProcess);
    frontendPid_ = pi.dwProcessId;
    AllowSetForegroundWindow(frontendPid_);

    auto session = std::make_shared<WindowSession>(parentRead, parentWrite, true);
    frontendSession_ = session;
    HWND hostHwnd = hwnd_;

    std::weak_ptr<WindowSession> weakSession = session;
    session->StartListening(
        [this, weakSession](WindowMessage incoming) {
            if (auto s = weakSession.lock()) {
                OnFrontendMessageFromWorker(s, std::move(incoming));
            }
        },
        [hostHwnd]() {
            if (IsWindow(hostHwnd)) {
                PostMessageW(hostHwnd, WM_APP_FRONTEND_CLOSED, 0, 0);
            }
        });

    // Sync initial shortcut availability state to the new frontend process
    if (shortcuts_) {
        WindowMessage scMsg;
        scMsg.action = WindowAction::Shortcuts;
        scMsg.unavailable = shortcuts_->Unavailable();
        session->TrySend(scMsg);
    }

    return session;
}

void ResidentApp::CloseFrontendSession(bool sendQuit) noexcept {
    if (shortcuts_) {
        shortcuts_->Resume();
    }
    if (frontendSession_) {
        auto oldSession = std::move(frontendSession_);
        CancelSessionCloudRequests(oldSession);
        if (sendQuit && !oldSession->IsClosed()) {
            WindowMessage quitMsg;
            quitMsg.action = WindowAction::Quit;
            oldSession->TrySend(quitMsg);
        }
        oldSession->Close();
    }
    frontendProcess_.Reset();
    frontendPid_ = 0;
}

void ResidentApp::OnFrontendMessageFromWorker(const std::shared_ptr<WindowSession>& session, WindowMessage msg) {
    switch (msg.action) {
        case WindowAction::Translate:
        case WindowAction::Recognize:
        case WindowAction::ReadUsage:
            SpawnCloudRequest(session, std::move(msg));
            return;

        case WindowAction::Cancel:
            CancelCloudRequest(msg.id);
            return;

        default: {
            HWND hostHwnd = hwnd_;
            auto* env = new FrontendIpcEnvelope{session, std::move(msg)};
            if (!IsWindow(hostHwnd) ||
                !PostMessageW(hostHwnd, WM_APP_FRONTEND_IPC, 0, reinterpret_cast<LPARAM>(env))) {
                delete env;
            }
            return;
        }
    }
}

void ResidentApp::OnFrontendMessageOnUiThread(const std::shared_ptr<WindowSession>& session,
                                              const WindowMessage& msg) {
    switch (msg.action) {
        case WindowAction::SuspendShortcuts:
            if (shortcuts_) shortcuts_->Suspend();
            break;

        case WindowAction::ResumeShortcuts:
            if (shortcuts_) shortcuts_->Resume();
            break;

        case WindowAction::ChangeShortcut: {
            ReloadPreferencesPreservingBindings();
            WindowMessage reply;
            reply.action = WindowAction::Reply;
            reply.id = msg.id;

            try {
                if (shortcuts_ && msg.binding.has_value()) {
                    if (const auto* cmdInfo = CommandInfo::Find(msg.command)) {
                        std::string err = shortcuts_->Change(*cmdInfo, *msg.binding);
                        if (!err.empty()) reply.error = err;
                    }
                    reply.unavailable = shortcuts_->Unavailable();
                }
            } catch (const std::exception& ex) {
                reply.error = ex.what();
                if (shortcuts_) reply.unavailable = shortcuts_->Unavailable();
            }

            if (session) {
                if (shortcuts_) {
                    WindowMessage scMsg;
                    scMsg.action = WindowAction::Shortcuts;
                    scMsg.unavailable = shortcuts_->Unavailable();
                    session->TrySend(scMsg);
                }
                session->TrySend(reply);
            }
            break;
        }

        case WindowAction::RestoreShortcuts: {
            ReloadPreferencesPreservingBindings();
            WindowMessage reply;
            reply.action = WindowAction::Reply;
            reply.id = msg.id;
            try {
                if (shortcuts_) {
                    shortcuts_->RestoreDefaults();
                    reply.unavailable = shortcuts_->Unavailable();
                }
            } catch (const std::exception& ex) {
                reply.error = ex.what();
                if (shortcuts_) reply.unavailable = shortcuts_->Unavailable();
            }
            if (session) {
                if (shortcuts_) {
                    WindowMessage scMsg;
                    scMsg.action = WindowAction::Shortcuts;
                    scMsg.unavailable = shortcuts_->Unavailable();
                    session->TrySend(scMsg);
                }
                session->TrySend(reply);
            }
            break;
        }

        case WindowAction::Idle: {
            // Only retire this frontend session if its sequence matches the latest dispatched message
            if (session && session == frontendSession_ && msg.sequence == frontendSequence_) {
                CloseFrontendSession(true);
            }
            break;
        }

        case WindowAction::Quit:
            CloseFrontendSession(true);
            PostQuitMessage(0);
            break;

        default:
            break;
    }
}

void ResidentApp::SpawnCloudRequest(const std::shared_ptr<WindowSession>& session, WindowMessage req) {
    auto cancelSrc = std::make_shared<CancellationSource>();
    if (!req.id.empty()) {
        std::lock_guard lock(requestsMutex_);
        inFlightRequests_[req.id] = InFlightRequest{session, cancelSrc};
    }

    CancellationToken token = cancelSrc->Token();
    std::string reqId = req.id;

    OnWorkerStarted();
    std::thread([this, session, req = std::move(req), reqId, token]() {
        struct Guard {
            ResidentApp* app;
            ~Guard() { app->OnWorkerFinished(); }
        } guard{this};

        WindowMessage reply;
        reply.action = WindowAction::Reply;
        reply.id = reqId;

        std::string serviceTitle = "翻译服务";
        try {
            if (req.action == WindowAction::Translate) {
                Preferences latest = Preferences::Load();
                if (const auto* sup = latest.FindSupplier(req.supplierId)) {
                    serviceTitle = sup->DisplayName();
                }

                const TranslationLanguage* srcLang = req.source.empty()
                    ? nullptr
                    : TranslationLanguage::Find(req.source);
                const TranslationLanguage* dstLang = req.target.empty()
                    ? nullptr
                    : TranslationLanguage::Find(req.target);
                std::string inputText = req.text.value_or("");
                if (!dstLang) {
                    dstLang = &TranslationLanguage::TargetFor(inputText, srcLang);
                }

                reply.text = cloudServices_.TranslateSupplier(
                    req.supplierId, req.provider, inputText, srcLang, *dstLang, token);
            } else if (req.action == WindowAction::Recognize) {
                serviceTitle = CloudProviderName(req.provider) + " OCR";
                reply.text = cloudServices_.Recognize(req.provider, req.payload, token);
            } else if (req.action == WindowAction::ReadUsage) {
                serviceTitle = CloudProviderName(req.provider);
                auto snap = cloudServices_.ReadUsage(req.provider, req.ocr, req.cached, token);
                if (snap.has_value()) {
                    reply.used = snap->used;
                    reply.checkedAt = snap->checkedAt;
                    reply.note = snap->note;
                }
            }
        } catch (const OperationCancelledError& ex) {
            if (token.IsCancelled()) {
                if (!reqId.empty()) {
                    std::lock_guard lock(requestsMutex_);
                    inFlightRequests_.erase(reqId);
                }
                return;
            }
            reply.error = CloudServices::DescribeError(serviceTitle, ex);
        } catch (const std::exception& ex) {
            reply.error = CloudServices::DescribeError(serviceTitle, ex);
        }

        if (!reqId.empty()) {
            std::lock_guard lock(requestsMutex_);
            inFlightRequests_.erase(reqId);
        }

        if (session && !token.IsCancelled()) {
            session->TrySend(reply);
        }
    }).detach();
}

void ResidentApp::CancelCloudRequest(const std::string& requestId) {
    if (requestId.empty()) return;
    std::shared_ptr<CancellationSource> target;
    {
        std::lock_guard lock(requestsMutex_);
        auto it = inFlightRequests_.find(requestId);
        if (it != inFlightRequests_.end()) {
            target = it->second.cancel;
            inFlightRequests_.erase(it);
        }
    }
    if (target) {
        target->Cancel();
    }
}

void ResidentApp::CancelSessionCloudRequests(const std::shared_ptr<WindowSession>& session) {
    if (!session) return;
    std::vector<std::shared_ptr<CancellationSource>> toCancel;
    {
        std::lock_guard lock(requestsMutex_);
        for (auto it = inFlightRequests_.begin(); it != inFlightRequests_.end();) {
            auto owner = it->second.session.lock();
            if (!owner || owner == session) {
                toCancel.push_back(std::move(it->second.cancel));
                it = inFlightRequests_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& src : toCancel) {
        if (src) src->Cancel();
    }
}

void ResidentApp::CancelAllCloudRequests() {
    std::vector<std::shared_ptr<CancellationSource>> all;
    {
        std::lock_guard lock(requestsMutex_);
        all.reserve(inFlightRequests_.size());
        for (auto& kv : inFlightRequests_) {
            all.push_back(std::move(kv.second.cancel));
        }
        inFlightRequests_.clear();
    }
    for (auto& src : all) {
        if (src) src->Cancel();
    }
}

void ResidentApp::TriggerBackgroundVolcOcrSync() {
    Preferences latest = Preferences::Load();
    if (!latest.FindSupplier(CloudProvider::Volcengine)) return;
    if (!Preferences::HasStoredCredentials(CloudProvider::Volcengine)) return;

    bool expected = false;
    if (!volcAuditRunning_.compare_exchange_strong(expected, true)) return;

    CancellationToken token = shutdownCancel_.Token();
    OnWorkerStarted();
    std::thread([this, token]() {
        struct Guard {
            ResidentApp* app;
            ~Guard() { app->OnWorkerFinished(); }
        } guard{this};

        try {
            cloudServices_.ReadUsage(CloudProvider::Volcengine, true, false, token);
        } catch (...) {}
        volcAuditRunning_.store(false, std::memory_order_release);
    }).detach();
}

LRESULT CALLBACK ResidentApp::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ResidentApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<ResidentApp*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<ResidentApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);

    if (self->wmTaskbarCreated_ != 0 && msg == self->wmTaskbarCreated_) {
        self->trayAdded_ = false;
        self->AddTrayIcon();
        return 0;
    }

    switch (msg) {
        case WM_APP_TRAY_ICON:
            if (lParam == WM_LBUTTONDOWN || lParam == WM_RBUTTONDOWN) {
                self->CaptureExternalForeground();
                return 0;
            }
            if (lParam == WM_LBUTTONUP) {
                self->OpenSettings();
                return 0;
            }
            if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                self->ShowTrayContextMenu();
                return 0;
            }
            return 0;

        case WM_APP_SHOW_SETTINGS:
            self->OpenSettings();
            return 0;

        case WM_APP_DISPATCH_COMMAND: {
            std::unique_ptr<PendingCommandDispatch> p(reinterpret_cast<PendingCommandDispatch*>(lParam));
            if (p) {
                self->DispatchCommandToFrontend(p->command, p->anchor, std::move(p->selectedText));
            }
            return 0;
        }

        case WM_APP_FRONTEND_IPC: {
            std::unique_ptr<FrontendIpcEnvelope> env(reinterpret_cast<FrontendIpcEnvelope*>(lParam));
            if (env) {
                self->OnFrontendMessageOnUiThread(env->session, env->message);
            }
            return 0;
        }

        case WM_APP_FRONTEND_CLOSED:
            // Reap exited child session cleanly if it closed on its own
            if (self->frontendSession_ && self->frontendSession_->IsClosed()) {
                if (self->shortcuts_) self->shortcuts_->Resume();
                self->CloseFrontendSession(false);
            }
            return 0;

        case WM_TIMER:
            if (wParam == kTimerInitOcrAudit) {
                KillTimer(hwnd, kTimerInitOcrAudit);
                self->TriggerBackgroundVolcOcrSync();
                return 0;
            }
            if (wParam == kTimerHourlyOcrAudit) {
                self->TriggerBackgroundVolcOcrSync();
                return 0;
            }
            break;

        case WM_CLOSE:
            self->CloseFrontendSession(true);
            DestroyWindow(hwnd);
            return 0;

        case WM_ENDSESSION:
            if (wParam) {
                self->CloseFrontendSession(true);
            }
            return 0;

        case WM_DESTROY:
            self->RemoveTrayIcon();
            PostQuitMessage(0);
            return 0;

        case WM_NCDESTROY: {
            MSG queued{};
            while (PeekMessageW(&queued, hwnd, WM_APP_DISPATCH_COMMAND, WM_APP_FRONTEND_IPC, PM_REMOVE)) {
                if (queued.message == WM_APP_DISPATCH_COMMAND) {
                    delete reinterpret_cast<PendingCommandDispatch*>(queued.lParam);
                } else if (queued.message == WM_APP_FRONTEND_IPC) {
                    delete reinterpret_cast<FrontendIpcEnvelope*>(queued.lParam);
                }
            }
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
        }

        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace luqri
