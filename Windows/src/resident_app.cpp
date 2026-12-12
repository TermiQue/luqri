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

constexpr UINT WM_APP_TRAY_ICON         = WM_APP + 80;
constexpr UINT WM_APP_SHOW_SETTINGS     = WM_APP + 81;
constexpr UINT WM_APP_DISPATCH_COMMAND  = WM_APP + 82;
constexpr UINT WM_APP_FRONTEND_IPC      = WM_APP + 83;
constexpr UINT WM_APP_FRONTEND_CLOSED   = WM_APP + 84;
constexpr UINT WM_APP_UPDATE_CHECK_DONE = WM_APP + 85;
constexpr UINT WM_APP_UPDATE_PROGRESS   = WM_APP + 86;
constexpr UINT WM_APP_UPDATE_STAGED     = WM_APP + 87;

constexpr UINT kTrayIconId = 1;

constexpr UINT_PTR kTimerInitOcrAudit        = 1;
constexpr UINT_PTR kTimerHourlyOcrAudit      = 2;
constexpr UINT_PTR kTimerInitUpdateCheck     = 3;
constexpr UINT_PTR kTimerPeriodicUpdateCheck = 4;
constexpr UINT_PTR kTimerIdleSilentApply     = 5;
constexpr UINT_PTR kTimerPrewarmFrontend     = 6;

constexpr UINT kMenuIdTranslate           = 101;
constexpr UINT kMenuIdRecognize           = 102;
constexpr UINT kMenuIdScreenshotTranslate = 103;
constexpr UINT kMenuIdSettings            = 201;
constexpr UINT kMenuIdQuit                = 202;
constexpr UINT kMenuIdUpdate              = 203;
constexpr int  kAboutSectionIndex         = 6;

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

std::wstring CurrentKernelImagePath() {
    std::wstring buf(MAX_PATH, L'\0');
    while (true) {
        DWORD size = static_cast<DWORD>(buf.size());
        if (QueryFullProcessImageNameW(GetCurrentProcess(), 0, buf.data(), &size)) {
            buf.resize(size);
            return buf;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || buf.size() >= 32768) {
            return {};
        }
        buf.resize(buf.size() * 2);
    }
}

bool StatExecutableSignature(const std::wstring& path, uint64_t& outWriteTime, uint64_t& outSize) noexcept {
    outWriteTime = 0;
    outSize = 0;
    if (path.empty()) return false;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return false;
    }
    outWriteTime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                   static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
    outSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) |
              static_cast<uint64_t>(fad.nFileSizeLow);
    return true;
}

} // namespace

ResidentApp::ResidentApp(HANDLE settingsEvent, bool openSettingsOnLaunch, bool notifyUpdatedOnLaunch)
    : settingsEvent_(settingsEvent),
      openSettingsOnLaunch_(openSettingsOnLaunch),
      notifyUpdatedOnLaunch_(notifyUpdatedOnLaunch),
      preferences_(Preferences::Load()),
      startupExePath_(CurrentExecutablePath()) {
    StatExecutableSignature(startupExePath_, startupExeWriteTime_, startupExeSize_);
}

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

    PopupMenu::DismissActive();
    RemoveTrayIcon();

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

void ResidentApp::ShowTrayBalloon(const wchar_t* title, const wchar_t* info,
                                  DWORD infoFlags, bool isUpdateBalloon) noexcept {
    if (!trayAdded_ || !hwnd_) return;
    balloonIsUpdateNotification_ = isUpdateBalloon;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = infoFlags;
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

void ResidentApp::ShowTrayContextMenu() noexcept {
    if (!hwnd_) return;
    CaptureExternalForeground();
    ReloadPreferencesPreservingBindings();
    ThemePalette pal = ThemePalette::Detect();

    std::vector<PopupMenuItem> items;
    items.reserve(6);

    auto appendCmdItem = [&](int menuId, Command cmdId) {
        const CommandInfo* info = CommandInfo::Find(cmdId);
        if (!info) return;
        PopupMenuItem it;
        it.id = menuId;
        it.title = ToWide(info->title);
        if (cmdId == Command::Recognize) {
            it.iconResId = IDR_SVG_SCAN_TEXT;
            it.accentIcon = false;
        } else {
            it.useAppIcon = true;
        }
        if (!shortcuts_ || !shortcuts_->IsUnavailable(cmdId)) {
            it.rightBadge = preferences_.Binding(*info).ToWide();
            it.monospaceBadge = true;
        }
        items.push_back(std::move(it));
    };

    appendCmdItem(static_cast<int>(kMenuIdTranslate), Command::Translate);
    appendCmdItem(static_cast<int>(kMenuIdRecognize), Command::Recognize);
    appendCmdItem(static_cast<int>(kMenuIdScreenshotTranslate), Command::ScreenshotTranslate);

    PopupMenuItem sep;
    sep.isSeparator = true;
    sep.enabled = false;
    items.push_back(std::move(sep));

    PopupMenuItem settingsItem;
    settingsItem.id = static_cast<int>(kMenuIdSettings);
    settingsItem.title = L"设置…";
    settingsItem.iconResId = IDR_SVG_SETTINGS_2;
    settingsItem.accentIcon = false;
    items.push_back(std::move(settingsItem));

    if (updateStatus_.phase == UpdatePhase::Available ||
        updateStatus_.phase == UpdatePhase::Downloading ||
        updateStatus_.phase == UpdatePhase::Verifying ||
        updateStatus_.phase == UpdatePhase::ReadyToApply) {
        PopupMenuItem updItem;
        updItem.id = static_cast<int>(kMenuIdUpdate);
        updItem.iconResId = IDR_SVG_SPARKLES;
        updItem.accentIcon = true;
        if (updateStatus_.phase == UpdatePhase::ReadyToApply) {
            updItem.title = L"新版本已就绪 v" + ToWide(updateStatus_.latestVersion);
            updItem.rightBadge = L"热更新";
        } else {
            updItem.title = L"发现新版本 v" + ToWide(updateStatus_.latestVersion);
            updItem.rightBadge = L"查看";
        }
        items.push_back(std::move(updItem));
    }

    PopupMenuItem quitItem;
    quitItem.id = static_cast<int>(kMenuIdQuit);
    quitItem.title = L"退出 Luqri";
    quitItem.iconResId = IDR_SVG_LOG_OUT;
    quitItem.accentIcon = false;
    items.push_back(std::move(quitItem));

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);

    PopupMenu::Show(
        hwnd_, pt, 184.0f, std::move(items), pal,
        [this, pt](int chosen) {
            auto runTrayCommand = [&](Command cmd) {
                HWND target = (trayForeground_ && IsExternalWindow(trayForeground_)) ? trayForeground_ : nullptr;
                if (target) {
                    SetForegroundWindow(target);
                }
                TriggerCommand(cmd, target, pt);
            };

            switch (static_cast<UINT>(chosen)) {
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
                case kMenuIdUpdate:
                    OpenSettings(kAboutSectionIndex);
                    break;
                case kMenuIdQuit:
                    CloseFrontendSession(true);
                    PostQuitMessage(0);
                    break;
                default:
                    break;
            }
        },
        nullptr, false, 0, true);
}

int ResidentApp::Run() {
    StartupRegistration::ReconcileOnLaunch();

    if (!InitHostWindow()) {
        return 1;
    }

    AddTrayIcon();

    shortcuts_ = std::make_unique<GlobalShortcuts>(
        preferences_,
        [this](Command cmd, std::optional<DWORD> preCopySeq) {
            OnShortcutTriggered(cmd, preCopySeq);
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

    // Pre-warm UI session + Direct2D/RichEdit window in standard (non-lightweight) mode for <5ms first hotkey wake-up
    if (!preferences_.lightweightMode) {
        SetTimer(hwnd_, kTimerPrewarmFrontend, 250, nullptr);
    }

    // Schedule initial (8s, or 500ms when LUQRI_UPDATE_URL override is active) and periodic (6h) automatic update checks
    wchar_t customUpdBuf[8]{};
    UINT initCheckDelayMs = (GetEnvironmentVariableW(L"LUQRI_UPDATE_URL", customUpdBuf, 8) > 0)
                                ? 500u
                                : (8u * 1000u);
    SetTimer(hwnd_, kTimerInitUpdateCheck, initCheckDelayMs, nullptr);
    SetTimer(hwnd_, kTimerPeriodicUpdateCheck, 6 * 3600 * 1000, nullptr);

    if (notifyUpdatedOnLaunch_) {
        std::wstring info = L"已热更新至 Luqri v" LUQRI_VERSION_WSTR L"。";
        ShowTrayBalloon(L"Luqri 更新完成", info.c_str(), NIIF_INFO, false);
    }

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
    KillTimer(hwnd_, kTimerInitUpdateCheck);
    KillTimer(hwnd_, kTimerPeriodicUpdateCheck);
    KillTimer(hwnd_, kTimerPrewarmFrontend);
    if (silentApplyTimerRunning_) {
        KillTimer(hwnd_, kTimerIdleSilentApply);
        silentApplyTimerRunning_ = false;
    }
    return static_cast<int>(msg.wParam);
}

VOID CALLBACK ResidentApp::OnSettingsEventSignaled(PVOID context, BOOLEAN) {
    auto* self = static_cast<ResidentApp*>(context);
    if (self && self->hwnd_ && IsWindow(self->hwnd_)) {
        PostMessageW(self->hwnd_, WM_APP_SHOW_SETTINGS, 0, 0);
    }
}

void ResidentApp::OnShortcutTriggered(Command cmd, std::optional<DWORD> preCopyClipboardSeq) {
    PopupMenu::DismissActive();
    POINT cursorPt{};
    GetCursorPos(&cursorPt);
    HWND fgWnd = GetForegroundWindow();
    TriggerCommand(cmd, fgWnd, cursorPt, preCopyClipboardSeq);
}

bool ResidentApp::HandoverIfExecutableReplaced(bool openSettingsAfterRestart) noexcept {
    if (applyingHotUpdate_ || handingOverToNewExe_) return handingOverToNewExe_;
    if (startupExePath_.empty()) return false;

    uint64_t diskWt = 0;
    uint64_t diskSz = 0;
    if (!StatExecutableSignature(startupExePath_, diskWt, diskSz) || diskSz == 0) {
        return false;
    }

    std::wstring kernelImg = CurrentKernelImagePath();
    bool renamedAway = !kernelImg.empty() && (_wcsicmp(kernelImg.c_str(), startupExePath_.c_str()) != 0);
    bool diskChanged = (startupExeWriteTime_ != 0 || startupExeSize_ != 0) &&
                       (diskWt != startupExeWriteTime_ || diskSz != startupExeSize_);
    if (!renamedAway && !diskChanged) {
        return false;
    }

    handingOverToNewExe_ = true;

    UniqueHandle oldFrontend;
    if (frontendProcess_.IsValid()) {
        HANDLE dup = nullptr;
        if (DuplicateHandle(GetCurrentProcess(), frontendProcess_.Get(),
                            GetCurrentProcess(), &dup, SYNCHRONIZE, FALSE, 0)) {
            oldFrontend.Reset(dup);
        }
    }
    CloseFrontendSession(true);
    if (oldFrontend.IsValid()) {
        WaitForSingleObject(oldFrontend.Get(), 500);
    }

    std::wstring cmdLine = L"\"" + startupExePath_ + L"\" --wait-pid " +
                           std::to_wstring(GetCurrentProcessId());
    if (openSettingsAfterRestart) {
        cmdLine += L" --settings";
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring workDir = std::filesystem::path(startupExePath_).parent_path().wstring();
    if (!CreateProcessW(startupExePath_.c_str(),
                        cmdLine.data(),
                        nullptr,
                        nullptr,
                        FALSE,
                        0,
                        nullptr,
                        workDir.empty() ? nullptr : workDir.c_str(),
                        &si,
                        &pi)) {
        handingOverToNewExe_ = false;
        return false;
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    RemoveTrayIcon();
    if (hwnd_ && IsWindow(hwnd_)) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    PostQuitMessage(0);
    return true;
}

void ResidentApp::TriggerCommand(Command cmd, HWND fgWnd, POINT cursorPt,
                                 std::optional<DWORD> preCopyClipboardSeq) {
    if (HandoverIfExecutableReplaced(false)) return;
    CancelActiveSelection();

    if (cmd == Command::Translate && IsExternalWindow(fgWnd)) {
        // Pre-spawn / warm up the frontend UI process in parallel while reading foreground selection!
        bool wasCold = (!frontendSession_ || frontendSession_->IsClosed() ||
                        !frontendProcess_.IsValid() ||
                        WaitForSingleObject(frontendProcess_.Get(), 0) != WAIT_TIMEOUT);
        if (auto session = EnsureFrontendSession(); session && wasCold) {
            WindowMessage pw;
            pw.action = WindowAction::Prewarm;
            pw.sequence = ++frontendSequence_;
            session->TrySend(pw);
        }

        auto cancelSrc = std::make_shared<CancellationSource>();
        {
            std::lock_guard lock(selectionCancelMutex_);
            activeSelectionCancel_ = cancelSrc;
        }

        CancellationToken token = cancelSrc->Token();
        HWND hostHwnd = hwnd_;

        OnWorkerStarted();
        std::thread([this, hostHwnd, fgWnd, cursorPt, token, preCopyClipboardSeq]() {
            struct Guard {
                ResidentApp* app;
                ~Guard() { app->OnWorkerFinished(); }
            } guard{this};

            ComInitializer comInit(COINIT_APARTMENTTHREADED);
            std::optional<std::string> selected;
            try {
                selected = selectionReader_.Read(fgWnd, token, preCopyClipboardSeq);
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

void ResidentApp::OpenSettings(std::optional<int> jumpSection) {
    if (HandoverIfExecutableReplaced(true)) return;
    PopupMenu::DismissActive();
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
    msg.jumpSection = jumpSection;
    session->TrySend(msg);
}

void ResidentApp::PrewarmFrontendIfStandardMode() {
    if (applyingHotUpdate_) return;
    ReloadPreferencesPreservingBindings();
    if (preferences_.lightweightMode) return;

    auto session = EnsureFrontendSession();
    if (!session) return;

    WindowMessage pw;
    pw.action = WindowAction::Prewarm;
    pw.sequence = ++frontendSequence_;
    session->TrySend(pw);
}

std::shared_ptr<WindowSession> ResidentApp::EnsureFrontendSession() {
    if (HandoverIfExecutableReplaced(false)) return nullptr;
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

    // Sync initial shortcut availability state and update snapshot to the new frontend process
    if (shortcuts_) {
        WindowMessage scMsg;
        scMsg.action = WindowAction::Shortcuts;
        scMsg.unavailable = shortcuts_->Unavailable();
        session->TrySend(scMsg);
    }
    if (updateStatus_.phase != UpdatePhase::Idle) {
        WindowMessage upMsg;
        upMsg.action = WindowAction::UpdateStatus;
        upMsg.updateStatus = updateStatus_;
        session->TrySend(upMsg);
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
                if (stagedUpdate_.has_value() && preferences_.autoInstallUpdates) {
                    TrySilentUpdateIfIdle();
                }
            }
            break;
        }

        case WindowAction::PreferencesUpdated: {
            ReloadPreferencesPreservingBindings();
            if (!preferences_.lightweightMode) {
                PrewarmFrontendIfStandardMode();
            }
            if (preferences_.autoCheckUpdates && preferences_.autoInstallUpdates &&
                latestManifest_.has_value() &&
                CompareVersionStrings(latestManifest_->version, LUQRI_VERSION_STR) > 0 &&
                !latestManifest_->requiresManualUpgrade) {
                StartDownloadAndStage(false);
            }
            break;
        }

        case WindowAction::CheckUpdate:
            StartUpdateCheck(true);
            break;

        case WindowAction::ApplyUpdate:
            if (latestManifest_.has_value() &&
                CompareVersionStrings(latestManifest_->version, LUQRI_VERSION_STR) > 0) {
                StartDownloadAndStage(true);
            } else {
                StartUpdateCheck(true);
            }
            break;

        case WindowAction::UiDormantReply:
            if (msg.dormant && stagedUpdate_.has_value() &&
                preferences_.autoCheckUpdates && preferences_.autoInstallUpdates &&
                IsResidentIdleForSilentUpdate()) {
                ExecuteHotUpdateNow(false);
            }
            break;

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

void ResidentApp::BroadcastUpdateStatus() noexcept {
    if (!frontendSession_ || frontendSession_->IsClosed()) return;
    WindowMessage msg;
    msg.action = WindowAction::UpdateStatus;
    msg.updateStatus = updateStatus_;
    frontendSession_->TrySend(msg);
}

void ResidentApp::StartUpdateCheck(bool manual) {
    if (applyingHotUpdate_) return;
    ReloadPreferencesPreservingBindings();
    if (!manual && !preferences_.autoCheckUpdates) return;

    bool expected = false;
    if (!updateWorkerRunning_.compare_exchange_strong(expected, true)) return;

    if (manual || updateStatus_.phase == UpdatePhase::Idle || updateStatus_.phase == UpdatePhase::UpToDate) {
        updateStatus_.phase = UpdatePhase::Checking;
        updateStatus_.progressPercent = -1;
        updateStatus_.error.clear();
        BroadcastUpdateStatus();
    }

    HWND hostHwnd = hwnd_;
    AppEdition edition = DetectAppEdition();
    CancellationToken token = shutdownCancel_.Token();

    OnWorkerStarted();
    std::thread([this, hostHwnd, manual, edition, token]() {
        struct Guard {
            ResidentApp* app;
            ~Guard() { app->OnWorkerFinished(); }
        } guard{this};

        auto* out = new UpdateCheckPayload();
        out->manual = manual;
        try {
            HttpClient http;
            out->result = FetchLatestManifest(http, edition, token);
        } catch (const OperationCancelledError&) {
            updateWorkerRunning_.store(false, std::memory_order_release);
            delete out;
            return;
        } catch (const std::exception& ex) {
            out->error = ex.what();
        }

        updateWorkerRunning_.store(false, std::memory_order_release);
        if (!IsWindow(hostHwnd) ||
            !PostMessageW(hostHwnd, WM_APP_UPDATE_CHECK_DONE, 0, reinterpret_cast<LPARAM>(out))) {
            delete out;
        }
    }).detach();
}

void ResidentApp::OnUpdateCheckCompleted(const UpdateCheckPayload& payload) {
    if (applyingHotUpdate_) return;

    if (!payload.error.empty() || !payload.result.has_value()) {
        if (payload.manual) {
            updateStatus_.phase = UpdatePhase::Failed;
            updateStatus_.progressPercent = -1;
            updateStatus_.error = payload.error.empty() ? "检查更新失败，请稍后重试。" : payload.error;
            BroadcastUpdateStatus();
        } else if (updateStatus_.phase == UpdatePhase::Checking) {
            updateStatus_.phase = UpdatePhase::Idle;
            updateStatus_.error.clear();
            BroadcastUpdateStatus();
        }
        return;
    }

    const UpdateCheckResult& res = *payload.result;
    latestManifest_ = res.manifest;

    if (!res.hasUpdate) {
        stagedUpdate_.reset();
        updateStatus_.phase = UpdatePhase::UpToDate;
        updateStatus_.latestVersion = LUQRI_VERSION_STR;
        updateStatus_.releaseUrl = res.manifest.releaseUrl;
        updateStatus_.notes.clear();
        updateStatus_.progressPercent = -1;
        updateStatus_.manualUpgradeRequired = false;
        updateStatus_.error.clear();
        BroadcastUpdateStatus();
        return;
    }

    bool alreadyStaged = stagedUpdate_.has_value() &&
                         stagedUpdate_->version == res.manifest.version &&
                         GetFileAttributesW(stagedUpdate_->primaryPath.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (!alreadyStaged) {
        stagedUpdate_.reset();
    }

    updateStatus_.phase = alreadyStaged ? UpdatePhase::ReadyToApply : UpdatePhase::Available;
    updateStatus_.latestVersion = res.manifest.version;
    updateStatus_.releaseUrl = res.manifest.releaseUrl;
    updateStatus_.notes = res.manifest.notes;
    updateStatus_.progressPercent = alreadyStaged ? 100 : -1;
    updateStatus_.manualUpgradeRequired = res.manifest.requiresManualUpgrade;
    updateStatus_.error.clear();
    BroadcastUpdateStatus();

    ReloadPreferencesPreservingBindings();
    if (preferences_.autoCheckUpdates && preferences_.autoInstallUpdates && !res.manifest.requiresManualUpgrade) {
        StartDownloadAndStage(false);
        return;
    }

    if (!payload.manual && lastNotifiedVersion_ != res.manifest.version) {
        lastNotifiedVersion_ = res.manifest.version;
        std::wstring info = L"发现新版本 v" + ToWide(res.manifest.version) +
                            L"，点击打开「设置 → 关于」即可一键热更新。";
        ShowTrayBalloon(L"Luqri 有可用更新", info.c_str(), NIIF_INFO, true);
    }
}

void ResidentApp::StartDownloadAndStage(bool immediateManualApply) {
    if (applyingHotUpdate_ || !latestManifest_.has_value()) return;

    if (latestManifest_->requiresManualUpgrade) {
        if (immediateManualApply) {
            std::wstring url = ToWide(latestManifest_->releaseUrl.empty()
                                          ? kDefaultReleasePageUrl
                                          : latestManifest_->releaseUrl);
            ShellExecuteW(hwnd_, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        return;
    }

    if (stagedUpdate_.has_value() &&
        stagedUpdate_->version == latestManifest_->version &&
        GetFileAttributesW(stagedUpdate_->primaryPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        updateStatus_.phase = UpdatePhase::ReadyToApply;
        updateStatus_.progressPercent = 100;
        updateStatus_.error.clear();
        BroadcastUpdateStatus();
        if (immediateManualApply) {
            ExecuteHotUpdateNow(true);
        } else if (preferences_.autoInstallUpdates) {
            if (!silentApplyTimerRunning_ && hwnd_) {
                SetTimer(hwnd_, kTimerIdleSilentApply, 5000, nullptr);
                silentApplyTimerRunning_ = true;
            }
            TrySilentUpdateIfIdle();
        }
        return;
    }

    if (immediateManualApply) {
        pendingImmediateApply_ = true;
    }

    bool expected = false;
    if (!updateWorkerRunning_.compare_exchange_strong(expected, true)) {
        return;
    }

    pendingImmediateApply_ = immediateManualApply;
    updateStatus_.phase = UpdatePhase::Downloading;
    updateStatus_.progressPercent = 0;
    updateStatus_.error.clear();
    BroadcastUpdateStatus();

    HWND hostHwnd = hwnd_;
    UpdateManifest manifestCopy = *latestManifest_;
    AppEdition edition = DetectAppEdition();
    CancellationToken token = shutdownCancel_.Token();

    OnWorkerStarted();
    std::thread([this, hostHwnd, manifestCopy = std::move(manifestCopy), edition, token]() {
        struct Guard {
            ResidentApp* app;
            ~Guard() { app->OnWorkerFinished(); }
        } guard{this};

        auto* out = new UpdateStagePayload();
        try {
            HttpClient http;
            out->staged = DownloadAndStageUpdate(
                http,
                manifestCopy,
                edition,
                [hostHwnd](UpdatePhase phase, int pct) {
                    if (IsWindow(hostHwnd)) {
                        PostMessageW(hostHwnd, WM_APP_UPDATE_PROGRESS,
                                     static_cast<WPARAM>(phase), static_cast<LPARAM>(pct));
                    }
                },
                token);
        } catch (const OperationCancelledError&) {
            updateWorkerRunning_.store(false, std::memory_order_release);
            delete out;
            return;
        } catch (const std::exception& ex) {
            out->error = ex.what();
        }

        updateWorkerRunning_.store(false, std::memory_order_release);
        if (!IsWindow(hostHwnd) ||
            !PostMessageW(hostHwnd, WM_APP_UPDATE_STAGED, 0, reinterpret_cast<LPARAM>(out))) {
            delete out;
        }
    }).detach();
}

void ResidentApp::OnUpdateStageProgress(UpdatePhase phase, int percent) {
    if (applyingHotUpdate_) return;
    if (updateStatus_.phase != UpdatePhase::Downloading &&
        updateStatus_.phase != UpdatePhase::Verifying) {
        return;
    }
    updateStatus_.phase = phase;
    updateStatus_.progressPercent = percent;
    BroadcastUpdateStatus();
}

void ResidentApp::OnUpdateStaged(UpdateStagePayload payload) {
    if (applyingHotUpdate_) return;

    bool immediate = pendingImmediateApply_;
    pendingImmediateApply_ = false;

    if (!payload.error.empty() || !payload.staged.has_value()) {
        updateStatus_.phase = UpdatePhase::Failed;
        updateStatus_.progressPercent = -1;
        updateStatus_.error = payload.error.empty() ? "下载或校验更新包失败。" : payload.error;
        BroadcastUpdateStatus();
        return;
    }

    stagedUpdate_ = std::move(*payload.staged);
    updateStatus_.phase = UpdatePhase::ReadyToApply;
    updateStatus_.progressPercent = 100;
    updateStatus_.error.clear();
    BroadcastUpdateStatus();

    if (immediate) {
        ExecuteHotUpdateNow(true);
        return;
    }

    ReloadPreferencesPreservingBindings();
    if (preferences_.autoCheckUpdates && preferences_.autoInstallUpdates) {
        if (!silentApplyTimerRunning_ && hwnd_) {
            SetTimer(hwnd_, kTimerIdleSilentApply, 5000, nullptr);
            silentApplyTimerRunning_ = true;
        }
        TrySilentUpdateIfIdle();
    }
}

bool ResidentApp::IsResidentIdleForSilentUpdate() const noexcept {
    if (applyingHotUpdate_) return false;
    if (PopupMenu::IsOpen()) return false;
    {
        std::lock_guard lock(const_cast<std::mutex&>(selectionCancelMutex_));
        if (activeSelectionCancel_) return false;
    }
    {
        std::lock_guard lock(const_cast<std::mutex&>(requestsMutex_));
        if (!inFlightRequests_.empty()) return false;
    }
    return true;
}

void ResidentApp::TrySilentUpdateIfIdle() {
    if (!stagedUpdate_.has_value() || applyingHotUpdate_) return;
    ReloadPreferencesPreservingBindings();
    if (!preferences_.autoCheckUpdates || !preferences_.autoInstallUpdates) {
        if (silentApplyTimerRunning_ && hwnd_) {
            KillTimer(hwnd_, kTimerIdleSilentApply);
            silentApplyTimerRunning_ = false;
        }
        return;
    }
    if (!IsResidentIdleForSilentUpdate()) return;

    if (!frontendSession_ || frontendSession_->IsClosed()) {
        ExecuteHotUpdateNow(false);
        return;
    }

    WindowMessage q;
    q.action = WindowAction::QueryUiDormant;
    frontendSession_->TrySend(q);
}

void ResidentApp::ExecuteHotUpdateNow(bool notifyUpdatedAfterRestart) {
    if (applyingHotUpdate_ || !stagedUpdate_.has_value()) return;
    applyingHotUpdate_ = true;

    if (silentApplyTimerRunning_ && hwnd_) {
        KillTimer(hwnd_, kTimerIdleSilentApply);
        silentApplyTimerRunning_ = false;
    }

    updateStatus_.phase = UpdatePhase::Applying;
    updateStatus_.error.clear();
    BroadcastUpdateStatus();

    UniqueHandle oldFrontendProc;
    if (frontendProcess_.IsValid()) {
        HANDLE dup = nullptr;
        if (DuplicateHandle(GetCurrentProcess(), frontendProcess_.Get(),
                            GetCurrentProcess(), &dup, SYNCHRONIZE, FALSE, 0)) {
            oldFrontendProc.Reset(dup);
        }
    }
    CloseFrontendSession(true);
    if (oldFrontendProc.IsValid()) {
        WaitForSingleObject(oldFrontendProc.Get(), 600);
    }

    try {
        ApplyStagedUpdateAndLaunch(*stagedUpdate_, notifyUpdatedAfterRestart);
        RemoveTrayIcon();
        if (hwnd_ && IsWindow(hwnd_)) {
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
        PostQuitMessage(0);
    } catch (const std::exception& ex) {
        applyingHotUpdate_ = false;
        updateStatus_.phase = UpdatePhase::Failed;
        updateStatus_.progressPercent = -1;
        updateStatus_.error = ex.what();
        if (notifyUpdatedAfterRestart) {
            OpenSettings(kAboutSectionIndex);
        }
    }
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
            if (lParam == NIN_BALLOONUSERCLICK) {
                if (self->balloonIsUpdateNotification_) {
                    self->OpenSettings(kAboutSectionIndex);
                } else {
                    self->OpenSettings();
                }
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
                if (self->stagedUpdate_.has_value() && self->preferences_.autoInstallUpdates) {
                    self->TrySilentUpdateIfIdle();
                }
            }
            return 0;

        case WM_APP_UPDATE_CHECK_DONE: {
            std::unique_ptr<UpdateCheckPayload> p(reinterpret_cast<UpdateCheckPayload*>(lParam));
            if (p) {
                self->OnUpdateCheckCompleted(*p);
            }
            return 0;
        }

        case WM_APP_UPDATE_PROGRESS:
            self->OnUpdateStageProgress(static_cast<UpdatePhase>(wParam), static_cast<int>(lParam));
            return 0;

        case WM_APP_UPDATE_STAGED: {
            std::unique_ptr<UpdateStagePayload> p(reinterpret_cast<UpdateStagePayload*>(lParam));
            if (p) {
                self->OnUpdateStaged(std::move(*p));
            }
            return 0;
        }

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
            if (wParam == kTimerInitUpdateCheck) {
                KillTimer(hwnd, kTimerInitUpdateCheck);
                self->StartUpdateCheck(false);
                return 0;
            }
            if (wParam == kTimerPeriodicUpdateCheck) {
                self->StartUpdateCheck(false);
                return 0;
            }
            if (wParam == kTimerIdleSilentApply) {
                self->TrySilentUpdateIfIdle();
                return 0;
            }
            if (wParam == kTimerPrewarmFrontend) {
                KillTimer(hwnd, kTimerPrewarmFrontend);
                self->PrewarmFrontendIfStandardMode();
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
            return 0;

        case WM_NCDESTROY: {
            MSG queued{};
            while (PeekMessageW(&queued, hwnd, WM_APP_DISPATCH_COMMAND, WM_APP_UPDATE_STAGED, PM_REMOVE)) {
                if (queued.message == WM_APP_DISPATCH_COMMAND) {
                    delete reinterpret_cast<PendingCommandDispatch*>(queued.lParam);
                } else if (queued.message == WM_APP_FRONTEND_IPC) {
                    delete reinterpret_cast<FrontendIpcEnvelope*>(queued.lParam);
                } else if (queued.message == WM_APP_UPDATE_CHECK_DONE) {
                    delete reinterpret_cast<UpdateCheckPayload*>(queued.lParam);
                } else if (queued.message == WM_APP_UPDATE_STAGED) {
                    delete reinterpret_cast<UpdateStagePayload*>(queued.lParam);
                }
            }
            self->hwnd_ = nullptr;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            PostQuitMessage(0);
            break;
        }

        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace luqri
