#include "frontend_app.hpp"
#include "providers.hpp"
#include "windows_ocr.hpp"

namespace luqri {

namespace {

constexpr wchar_t kFrontendMsgWndClass[] = L"Luqri.FrontendMsgWindow";

constexpr UINT WM_APP_PIPE_MSG      = WM_APP + 60;
constexpr UINT WM_APP_PIPE_CLOSED   = WM_APP + 61;
constexpr UINT WM_APP_OCR_COMPLETED = WM_APP + 62;
constexpr UINT WM_APP_DEFERRED_MSG  = WM_APP + 63;

constexpr UINT_PTR kTimerIdlePoll = 1;

} // namespace

FrontendApp::FrontendApp()
    : preferences_(Preferences::Load()) {}

FrontendApp::~FrontendApp() {
    CancelActiveWork();
    screenCapture_.Cancel();
    ToastOverlay::CloseActive();
    PopupMenu::DismissActive();
    translationWindow_.reset();
    settingsWindow_.reset();
    if (session_) {
        session_->Close();
    }
    if (msgHwnd_ && IsWindow(msgHwnd_)) {
        DestroyWindow(msgHwnd_);
        msgHwnd_ = nullptr;
    }
}

void FrontendApp::CancelActiveWork() noexcept {
    ++activeWorkId_;
    if (activeWorkCancel_) {
        activeWorkCancel_->Cancel();
        activeWorkCancel_.reset();
    }
}

void FrontendApp::HideAllWindows() {
    CancelActiveWork();
    screenCapture_.Cancel();
    ToastOverlay::CloseActive();
    PopupMenu::DismissActive();
    if (translationWindow_) translationWindow_->Dismiss();
    if (settingsWindow_) settingsWindow_->Dismiss();
    CheckIdle();
}

void FrontendApp::RequestQuitApp() {
    CancelActiveWork();
    screenCapture_.Cancel();
    if (session_) {
        WindowMessage quitMsg;
        quitMsg.action = WindowAction::Quit;
        session_->TrySend(quitMsg);
    }
    shuttingDown_ = true;
    PostQuitMessage(0);
}

bool FrontendApp::InitMessageWindow() {
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = &FrontendApp::MsgWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kFrontendMsgWndClass;
    RegisterClassExW(&wc);

    msgHwnd_ = CreateWindowExW(0, kFrontendMsgWndClass, L"LuqriFrontendHost",
                               0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hInst, this);
    return msgHwnd_ != nullptr;
}

SettingsWindow& FrontendApp::EnsureSettingsWindow() {
    if (!settingsWindow_) {
        settingsWindow_ = std::make_unique<SettingsWindow>(
            session_,
            preferences_,
            unavailableCommands_,
            [this](const Preferences& updated) {
                preferences_ = updated;
                if (translationWindow_) {
                    if (preferences_.lightweightMode && !translationWindow_->IsVisible()) {
                        translationWindow_->Destroy();
                    } else {
                        translationWindow_->RefreshPreferences();
                    }
                }
            },
            [this]() { HideAllWindows(); },
            [this]() { RequestQuitApp(); });
        settingsWindow_->UpdateAutoUpdateStatus(updateStatus_);
    }
    return *settingsWindow_;
}

TranslationWindow& FrontendApp::EnsureTranslationWindow() {
    if (!translationWindow_) {
        translationWindow_ = std::make_unique<TranslationWindow>(
            session_,
            [this]() -> Preferences { return preferences_; },
            [this]() {
                busyGraceUntilTick_ = TickMs() + 1500;
                EnsureSettingsWindow().Present();
            },
            [this]() { HideAllWindows(); },
            [this]() { RequestQuitApp(); },
            [this]() { CancelActiveWork(); });
    }
    return *translationWindow_;
}

int FrontendApp::Run() {
    HANDLE hIn  = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!hIn || hIn == INVALID_HANDLE_VALUE || !hOut || hOut == INVALID_HANDLE_VALUE) {
        return 1;
    }

    if (!InitMessageWindow()) {
        return 1;
    }

    busyGraceUntilTick_ = TickMs() + 3000;
    session_ = std::make_shared<WindowSession>(hIn, hOut, false);
    HWND hostHwnd = msgHwnd_;

    session_->StartListening(
        [hostHwnd](WindowMessage msg) {
            auto* heapMsg = new WindowMessage(std::move(msg));
            if (!IsWindow(hostHwnd) ||
                !PostMessageW(hostHwnd, WM_APP_PIPE_MSG, 0, reinterpret_cast<LPARAM>(heapMsg))) {
                delete heapMsg;
            }
        },
        [hostHwnd]() {
            if (IsWindow(hostHwnd)) {
                PostMessageW(hostHwnd, WM_APP_PIPE_CLOSED, 0, 0);
            }
        });

    SetTimer(msgHwnd_, kTimerIdlePoll, 500, nullptr);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    KillTimer(msgHwnd_, kTimerIdlePoll);
    return static_cast<int>(msg.wParam);
}

void FrontendApp::HandleIncomingMessage(const WindowMessage& msg) {
    switch (msg.action) {
        case WindowAction::Shortcuts:
            unavailableCommands_ = msg.unavailable;
            if (settingsWindow_) {
                settingsWindow_->UpdateUnavailableShortcuts(unavailableCommands_);
            }
            break;

        case WindowAction::UpdateStatus:
            if (msg.updateStatus.has_value()) {
                updateStatus_ = *msg.updateStatus;
                if (settingsWindow_) {
                    settingsWindow_->UpdateAutoUpdateStatus(updateStatus_);
                }
            }
            break;

        case WindowAction::QueryUiDormant: {
            if (session_) {
                WindowMessage rep;
                rep.action = WindowAction::UiDormantReply;
                rep.dormant = IsUiDormantForSilentUpdate();
                session_->TrySend(rep);
            }
            break;
        }

        case WindowAction::Prewarm: {
            if (msg.sequence != 0) sequence_ = msg.sequence;
            idleSent_ = false;
            preferences_ = Preferences::Load();
            EnsureTranslationWindow().Prewarm();
            break;
        }

        case WindowAction::Settings: {
            if (msg.sequence != 0) sequence_ = msg.sequence;
            idleSent_ = false;
            busyGraceUntilTick_ = TickMs() + 1500;
            if (screenCapture_.IsSelecting()) {
                screenCapture_.Cancel();
                auto* deferred = new WindowMessage(msg);
                if (!msgHwnd_ || !PostMessageW(msgHwnd_, WM_APP_DEFERRED_MSG, 0, reinterpret_cast<LPARAM>(deferred))) {
                    delete deferred;
                }
                return;
            }
            preferences_ = Preferences::Load();
            std::optional<SettingsWindow::Section> targetSec;
            if (msg.jumpSection.has_value() &&
                *msg.jumpSection >= 0 &&
                *msg.jumpSection < static_cast<int>(SettingsWindow::Section::Count)) {
                targetSec = static_cast<SettingsWindow::Section>(*msg.jumpSection);
            }
            EnsureSettingsWindow().Present(targetSec);
            break;
        }

        case WindowAction::Command: {
            if (msg.sequence != 0) sequence_ = msg.sequence;
            idleSent_ = false;
            busyGraceUntilTick_ = TickMs() + 1500;
            if (screenCapture_.IsSelecting()) {
                CancelActiveWork();
                screenCapture_.Cancel();
                auto* deferred = new WindowMessage(msg);
                if (!msgHwnd_ || !PostMessageW(msgHwnd_, WM_APP_DEFERRED_MSG, 0, reinterpret_cast<LPARAM>(deferred))) {
                    delete deferred;
                }
                return;
            }
            preferences_ = Preferences::Load();
            POINT anchor{msg.x, msg.y};
            ExecuteCommand(msg.command, anchor, msg.text);
            break;
        }

        case WindowAction::Quit:
            shuttingDown_ = true;
            CancelActiveWork();
            screenCapture_.Cancel();
            ToastOverlay::CloseActive();
            PopupMenu::DismissActive();
            if (translationWindow_) translationWindow_->Destroy();
            if (settingsWindow_) settingsWindow_->Destroy();
            PostQuitMessage(0);
            break;

        default:
            break;
    }
}

void FrontendApp::ExecuteCommand(Command cmd, POINT anchor, std::optional<std::string> selectedText) {
    CancelActiveWork();
    screenCapture_.Cancel();
    ToastOverlay::CloseActive();
    PopupMenu::DismissActive();

    if (cmd == Command::Translate) {
        auto& trWin = EnsureTranslationWindow();
        if (selectedText.has_value() && HasNonWhitespace(*selectedText)) {
            trWin.PresentText(*selectedText, true, false, anchor);
        } else {
            // Strict parity with original Windows & macOS: never auto-read or upload clipboard on empty selection
            trWin.PresentText("", false, false, anchor);
        }
        return;
    }

    if (cmd == Command::Recognize || cmd == Command::ScreenshotTranslate) {
        ExecuteOcrCommand(cmd, anchor);
    }
}

void FrontendApp::ExecuteOcrCommand(Command cmd, POINT anchor) {
    (void)anchor;
    if (screenCapture_.IsSelecting()) return;

    bool cloakedPinnedTranslation = false;
    if (translationWindow_) {
        if (translationWindow_->IsPinned() && translationWindow_->IsVisible() && translationWindow_->Handle()) {
            SetWindowCloaked(translationWindow_->Handle(), true);
            cloakedPinnedTranslation = true;
        } else {
            translationWindow_->Dismiss();
        }
    }

    auto cancelSrc = std::make_shared<CancellationSource>();
    activeWorkCancel_ = cancelSrc;
    uint64_t workId = activeWorkId_;
    CancellationToken workToken = cancelSrc->Token();

    bool isTranslate = (cmd == Command::ScreenshotTranslate);
    CloudProvider activeOcrPref = preferences_.ActiveOcrProvider().value_or(CloudProvider::WindowsOcr);
    int maxCaptureDim = (activeOcrPref == CloudProvider::WindowsOcr)
                            ? WindowsOcr::kMaximumDimension
                            : OcrImage::kMaximumDimension;
    auto captured = screenCapture_.SelectRegion(!isTranslate, maxCaptureDim);

    if (!captured.has_value() || workToken.IsCancelled()) {
        if (cloakedPinnedTranslation && translationWindow_ && translationWindow_->Handle()) {
            SetWindowCloaked(translationWindow_->Handle(), false);
        }
        busyGraceUntilTick_ = TickMs() + 600;
        return;
    }

    if (!isTranslate && cloakedPinnedTranslation && translationWindow_ && translationWindow_->Handle()) {
        SetWindowCloaked(translationWindow_->Handle(), false);
    }

    RawBitmap bitmap = std::move(captured->frozenImage);
    POINT resultAnchor = captured->region.anchor;
    if (bitmap.Empty()) {
        const char* err = "无法截取选区，请重新框选。";
        if (isTranslate) {
            EnsureTranslationWindow().PresentError(err, resultAnchor);
        } else {
            ToastOverlay::Show(ToWide(err), resultAnchor, ThemePalette::Detect(), 4000);
            busyGraceUntilTick_ = TickMs() + 4300;
        }
        return;
    }

    auto activeOcr = preferences_.ActiveOcrProvider();
    if (!activeOcr.has_value()) {
        const char* err = "请先在设置中添加火山引擎或阿里云以使用 OCR。";
        if (isTranslate) {
            EnsureTranslationWindow().PresentError(err, resultAnchor);
        } else {
            ToastOverlay::Show(ToWide(err), resultAnchor, ThemePalette::Detect(), 4000);
            busyGraceUntilTick_ = TickMs() + 4300;
        }
        return;
    }

    CloudProvider ocrProvider = *activeOcr;
    std::string sourceLangHint = preferences_.source;
    int loadingSeq = 0;
    if (isTranslate) {
        loadingSeq = EnsureTranslationWindow().BeginLoadingInput(resultAnchor);
    } else {
        busyGraceUntilTick_ = TickMs() + 16000;
    }

    ++activeOcrJobs_;
    HWND hostHwnd = msgHwnd_;
    auto session = session_;

    static std::atomic<uint64_t> s_ocrSeq{1};
    std::string reqId = "ocr-" + std::to_string(s_ocrSeq.fetch_add(1));

    std::thread([session, hostHwnd, cmd, workId, loadingSeq, resultAnchor, ocrProvider,
                 sourceLangHint = std::move(sourceLangHint), reqId, workToken,
                 bmp = std::move(bitmap)]() {
        ComInitializer comInit(COINIT_MULTITHREADED);
        auto* out = new OcrCompletionPayload();
        out->command = cmd;
        out->workId = workId;
        out->loadingSequence = loadingSeq;
        out->anchor = resultAnchor;

        try {
            if (ocrProvider == CloudProvider::WindowsOcr) {
                out->recognizedText = TrimUtf8(WindowsOcr::Recognize(bmp, sourceLangHint, workToken));
                if (workToken.IsCancelled()) {
                    out->cancelled = true;
                }
            } else {
                std::vector<uint8_t> encoded = (ocrProvider == CloudProvider::Aliyun)
                    ? OcrImage::EncodeAliyunJpeg(bmp, workToken)
                    : OcrImage::EncodeVolcengineForm(bmp, workToken);

                workToken.ThrowIfCancelled();
                if (!session) {
                    out->errorText = "Luqri 后台进程已断开。";
                } else {
                    WindowMessage req;
                    req.action = WindowAction::Recognize;
                    req.id = reqId;
                    req.provider = ocrProvider;
                    req.payload = std::move(encoded);

                    WindowMessage reply = session->Request(std::move(req), workToken);
                    if (workToken.IsCancelled()) {
                        out->cancelled = true;
                    } else if (reply.error.has_value() && !reply.error->empty()) {
                        out->errorText = *reply.error;
                    } else if (reply.text.has_value()) {
                        out->recognizedText = TrimUtf8(*reply.text);
                    } else {
                        out->errorText = "OCR 未返回文字。";
                    }
                }
            }
        } catch (const OperationCancelledError&) {
            if (workToken.IsCancelled()) {
                out->cancelled = true;
            } else {
                out->errorText = "请求超时，请重试。";
            }
        } catch (const std::exception& ex) {
            if (workToken.IsCancelled()) {
                out->cancelled = true;
            } else {
                out->errorText = CloudServices::DescribeError(CloudProviderName(ocrProvider), ex);
            }
        }

        if (!IsWindow(hostHwnd) ||
            !PostMessageW(hostHwnd, WM_APP_OCR_COMPLETED, 0, reinterpret_cast<LPARAM>(out))) {
            delete out;
        }
    }).detach();
}

void FrontendApp::OnOcrCompleted(const OcrCompletionPayload& payload) {
    if (activeOcrJobs_ > 0) --activeOcrJobs_;
    if (payload.cancelled || payload.workId != activeWorkId_) {
        return;
    }

    if (payload.command == Command::ScreenshotTranslate) {
        if (!translationWindow_) return;
        if (!payload.errorText.empty()) {
            translationWindow_->CompleteLoadingInput(payload.loadingSequence, "", false, payload.errorText);
        } else if (!HasNonWhitespace(payload.recognizedText)) {
            translationWindow_->CompleteLoadingInput(payload.loadingSequence, "", false, "选区中没有识别到文字。");
        } else {
            translationWindow_->CompleteLoadingInput(payload.loadingSequence, payload.recognizedText, true);
        }
        return;
    }

    // Command::Recognize: silent copy to clipboard, show non-activating toast ONLY on error (matching original Windows & macOS)
    ThemePalette pal = ThemePalette::Detect();
    if (!payload.errorText.empty()) {
        ToastOverlay::Show(ToWide(payload.errorText), payload.anchor, pal, 4000);
        busyGraceUntilTick_ = TickMs() + 4300;
    } else if (!HasNonWhitespace(payload.recognizedText)) {
        ToastOverlay::Show(L"选区中没有识别到文字。", payload.anchor, pal, 4000);
        busyGraceUntilTick_ = TickMs() + 4300;
    } else {
        WriteClipboardText(msgHwnd_, ToWide(payload.recognizedText));
        busyGraceUntilTick_ = TickMs() + 300;
    }
}

bool FrontendApp::IsIdle() const noexcept {
    if (!IsUiDormantForSilentUpdate()) return false;
    if (settingsWindow_ && settingsWindow_->Handle() != nullptr) return false;
    if (translationWindow_ && translationWindow_->Handle() != nullptr) return false;
    return true;
}

bool FrontendApp::IsUiDormantForSilentUpdate() const noexcept {
    if (shuttingDown_) return false;
    if (TickMs() < busyGraceUntilTick_) return false;
    if (screenCapture_.IsSelecting()) return false;
    if (activeOcrJobs_ > 0) return false;
    if (PopupMenu::IsOpen()) return false;
    if (ToastOverlay::IsVisible()) return false;
    if (settingsWindow_ && settingsWindow_->IsVisible()) return false;
    if (translationWindow_ && translationWindow_->IsVisible()) return false;
    return true;
}

void FrontendApp::CheckIdle() noexcept {
    if (!IsIdle()) {
        idleSent_ = false;
        return;
    }
    if (!idleSent_ && session_) {
        idleSent_ = true;
        WindowMessage idleMsg;
        idleMsg.action = WindowAction::Idle;
        idleMsg.sequence = sequence_;
        session_->TrySend(idleMsg);
    }
}

LRESULT CALLBACK FrontendApp::MsgWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    FrontendApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        self = static_cast<FrontendApp*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<FrontendApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_APP_PIPE_MSG:
        case WM_APP_DEFERRED_MSG: {
            std::unique_ptr<WindowMessage> incoming(reinterpret_cast<WindowMessage*>(lParam));
            if (incoming) {
                self->HandleIncomingMessage(*incoming);
            }
            return 0;
        }

        case WM_APP_PIPE_CLOSED:
            self->shuttingDown_ = true;
            PostQuitMessage(0);
            return 0;

        case WM_APP_OCR_COMPLETED: {
            std::unique_ptr<OcrCompletionPayload> payload(reinterpret_cast<OcrCompletionPayload*>(lParam));
            if (payload) {
                self->OnOcrCompleted(*payload);
            }
            return 0;
        }

        case WM_TIMER:
            if (wParam == kTimerIdlePoll) {
                self->CheckIdle();
                return 0;
            }
            break;

        case WM_NCDESTROY: {
            MSG queued{};
            while (PeekMessageW(&queued, hwnd, WM_APP_PIPE_MSG, WM_APP_DEFERRED_MSG, PM_REMOVE)) {
                if (queued.message == WM_APP_PIPE_MSG || queued.message == WM_APP_DEFERRED_MSG) {
                    delete reinterpret_cast<WindowMessage*>(queued.lParam);
                } else if (queued.message == WM_APP_OCR_COMPLETED) {
                    delete reinterpret_cast<OcrCompletionPayload*>(queued.lParam);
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
