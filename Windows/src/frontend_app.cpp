#include "frontend_app.hpp"
#include "image_translator.hpp"
#include "providers.hpp"
#include "windows_ocr.hpp"

namespace luqri {

namespace {

constexpr wchar_t kFrontendMsgWndClass[] = L"Luqri.FrontendMsgWindow";

constexpr UINT WM_APP_PIPE_MSG      = WM_APP + 60;
constexpr UINT WM_APP_PIPE_CLOSED   = WM_APP + 61;
constexpr UINT WM_APP_OCR_COMPLETED = WM_APP + 62;
constexpr UINT WM_APP_DEFERRED_MSG  = WM_APP + 63;
constexpr UINT WM_APP_IMG_STATUS    = WM_APP + 64;
constexpr UINT WM_APP_IMG_COMPLETED = WM_APP + 65;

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
    imageTranslationWindow_.reset();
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
    if (imageTranslationWindow_) imageTranslationWindow_->Dismiss();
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
                if (imageTranslationWindow_) {
                    if (preferences_.lightweightMode && !imageTranslationWindow_->IsVisible()) {
                        imageTranslationWindow_->Destroy();
                    } else {
                        imageTranslationWindow_->RefreshPreferences();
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

ImageTranslationWindow& FrontendApp::EnsureImageTranslationWindow() {
    if (!imageTranslationWindow_) {
        imageTranslationWindow_ = std::make_unique<ImageTranslationWindow>(
            [this]() -> Preferences { return preferences_; },
            [this]() {
                busyGraceUntilTick_ = TickMs() + 1500;
                EnsureSettingsWindow().Present(SettingsWindow::Section::ImageTranslation);
            },
            [this]() { HideAllWindows(); },
            [this]() { RequestQuitApp(); },
            [this]() { CancelActiveWork(); },
            [this]() {
                if (imageTranslationWindow_ && !imageTranslationWindow_->SourceImage().Empty()) {
                    preferences_ = Preferences::Load();
                    RawBitmap copy = imageTranslationWindow_->SourceImage();
                    StartImageTranslationJob(std::move(copy), lastImageAnchor_);
                }
            },
            [this](bool showOriginal) {
                preferences_.imageTranslateShowOriginal = showOriginal;
                try { preferences_.Save(); } catch (...) {}
                if (settingsWindow_) settingsWindow_->ReloadPreferences();
            });
    }
    return *imageTranslationWindow_;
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
            if (imageTranslationWindow_) imageTranslationWindow_->Destroy();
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
        return;
    }

    if (cmd == Command::ImageTranslate) {
        ExecuteImageTranslateCommand(anchor);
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

void FrontendApp::ExecuteImageTranslateCommand(POINT anchor) {
    (void)anchor;
    if (screenCapture_.IsSelecting()) return;

    bool cloakedPinnedTrans = false;
    bool cloakedPinnedImg = false;
    if (translationWindow_) {
        if (translationWindow_->IsPinned() && translationWindow_->IsVisible() && translationWindow_->Handle()) {
            SetWindowCloaked(translationWindow_->Handle(), true);
            cloakedPinnedTrans = true;
        } else {
            translationWindow_->Dismiss();
        }
    }
    if (imageTranslationWindow_) {
        if (imageTranslationWindow_->IsPinned() && imageTranslationWindow_->IsVisible() && imageTranslationWindow_->Handle()) {
            SetWindowCloaked(imageTranslationWindow_->Handle(), true);
            cloakedPinnedImg = true;
        } else {
            imageTranslationWindow_->Dismiss();
        }
    }

    auto cancelSrc = std::make_shared<CancellationSource>();
    activeWorkCancel_ = cancelSrc;
    CancellationToken captureToken = cancelSrc->Token();

    int maxDim = (preferences_.imageTranslateMode == ImageTranslateMode::Stitched &&
                  preferences_.ActiveImageStitchOcrProvider() == CloudProvider::WindowsOcr)
                     ? WindowsOcr::kMaximumDimension
                     : OcrImage::kMaximumDimension;
    auto captured = screenCapture_.SelectRegion(false, maxDim);

    if (cloakedPinnedTrans && translationWindow_ && translationWindow_->Handle()) {
        SetWindowCloaked(translationWindow_->Handle(), false);
    }
    if (cloakedPinnedImg && imageTranslationWindow_ && imageTranslationWindow_->Handle()) {
        SetWindowCloaked(imageTranslationWindow_->Handle(), false);
    }

    if (!captured.has_value() || captureToken.IsCancelled()) {
        busyGraceUntilTick_ = TickMs() + 600;
        return;
    }

    RawBitmap bitmap = std::move(captured->frozenImage);
    POINT resultAnchor = captured->region.anchor;
    if (bitmap.Empty()) {
        ToastOverlay::Show(L"无法截取选区，请重新框选。", resultAnchor, ThemePalette::Detect(), 4000);
        busyGraceUntilTick_ = TickMs() + 4300;
        return;
    }

    StartImageTranslationJob(std::move(bitmap), resultAnchor);
}

void FrontendApp::StartImageTranslationJob(RawBitmap bitmap, POINT anchor) {
    CancelActiveWork();
    lastImageAnchor_ = anchor;

    auto cancelSrc = std::make_shared<CancellationSource>();
    activeWorkCancel_ = cancelSrc;
    uint64_t workId = activeWorkId_;
    CancellationToken workToken = cancelSrc->Token();

    Preferences prefs = preferences_;
    bool isNative = (prefs.imageTranslateMode == ImageTranslateMode::Native);

    if (isNative) {
        auto activeImg = prefs.ActiveImageTranslateProvider();
        std::string subtitle = activeImg.has_value()
            ? ("原生 · " + CloudProviderName(*activeImg))
            : "原生";
        int seq = EnsureImageTranslationWindow().BeginTranslation(bitmap, subtitle, anchor);
        if (!activeImg.has_value()) {
            imageTranslationWindow_->FailTranslation(seq, "请先在设置「供应商」中配置并开通阿里云或火山引擎的图片翻译服务。");
            return;
        }

        CloudProvider imgProvider = *activeImg;
        ++activeImageJobs_;
        busyGraceUntilTick_ = TickMs() + 48000;
        HWND hostHwnd = msgHwnd_;
        auto session = session_;

        static std::atomic<uint64_t> s_imgSeq{1};
        std::string reqId = "img-" + std::to_string(s_imgSeq.fetch_add(1));

        std::thread([session, hostHwnd, workId, seq, imgProvider, prefs = std::move(prefs),
                     reqId, workToken, bmp = std::move(bitmap)]() {
            ComInitializer comInit(COINIT_MULTITHREADED);
            auto* out = new ImageCompletionPayload();
            out->workId = workId;
            out->sequence = seq;
            try {
                if (!session) throw AppError("Luqri 后台进程已断开。");
                std::vector<uint8_t> jpeg = OcrImage::EncodeJpegNoPad(bmp, OcrImage::kMaximumDimension, 8'000'000, workToken);
                workToken.ThrowIfCancelled();

                WindowMessage req;
                req.action = WindowAction::TranslateImage;
                req.id = reqId;
                req.provider = imgProvider;
                req.source = prefs.source;
                req.target = prefs.target.empty() ? "zh-Hans" : prefs.target;
                req.payload = std::move(jpeg);

                WindowMessage reply = session->Request(std::move(req), workToken);
                if (workToken.IsCancelled()) {
                    out->cancelled = true;
                } else if (reply.error.has_value() && !reply.error->empty()) {
                    out->errorText = *reply.error;
                } else if (reply.payload.empty()) {
                    out->errorText = "未返回翻译后的图片。";
                } else {
                    out->translatedImage = OcrImage::DecodeImageBytes(reply.payload);
                }
            } catch (const OperationCancelledError&) {
                if (workToken.IsCancelled()) out->cancelled = true;
                else out->errorText = "请求超时，请重试。";
            } catch (const std::exception& ex) {
                if (workToken.IsCancelled()) out->cancelled = true;
                else out->errorText = CloudServices::DescribeError(CloudProviderName(imgProvider) + "图片翻译", ex);
            }

            if (!IsWindow(hostHwnd) ||
                !PostMessageW(hostHwnd, WM_APP_IMG_COMPLETED, 0, reinterpret_cast<LPARAM>(out))) {
                delete out;
            }
        }).detach();
        return;
    }

    // Stitched mode: selected OCR (with bounds) -> selected translation -> render onto original image
    CloudProvider ocrProv = prefs.ActiveImageStitchOcrProvider();
    auto transSupOpt = prefs.ActiveImageStitchTranslationSupplier();
    std::string transName = transSupOpt.has_value() ? transSupOpt->DisplayName() : "未配置翻译";
    std::string subtitle = "拼接 · " + CloudProviderName(ocrProv) + " + " + transName;
    int seq = EnsureImageTranslationWindow().BeginTranslation(bitmap, subtitle, anchor);

    if (!transSupOpt.has_value()) {
        imageTranslationWindow_->FailTranslation(seq, "请先在设置「供应商」中配置可用的翻译服务。");
        return;
    }

    SupplierConfig transSup = std::move(*transSupOpt);
    ++activeImageJobs_;
    busyGraceUntilTick_ = TickMs() + 60000;
    HWND hostHwnd = msgHwnd_;
    auto session = session_;

    static std::atomic<uint64_t> s_stitchSeq{1};
    std::string baseId = "stitch-" + std::to_string(s_stitchSeq.fetch_add(1));

    std::thread([session, hostHwnd, workId, seq, ocrProv, transSup = std::move(transSup),
                 prefs = std::move(prefs), baseId, workToken, bmp = std::move(bitmap)]() {
        ComInitializer comInit(COINIT_MULTITHREADED);
        auto postStatus = [&](std::string text) {
            if (workToken.IsCancelled() || !IsWindow(hostHwnd)) return;
            auto* st = new ImageStatusPayload{workId, seq, std::move(text)};
            if (!PostMessageW(hostHwnd, WM_APP_IMG_STATUS, 0, reinterpret_cast<LPARAM>(st))) {
                delete st;
            }
        };

        auto* out = new ImageCompletionPayload();
        out->workId = workId;
        out->sequence = seq;
        try {
            // 1. OCR with bounding boxes
            postStatus("正在识别文字");
            std::vector<OcrLine> lines;
            if (ocrProv == CloudProvider::WindowsOcr) {
                lines = WindowsOcr::RecognizeLines(bmp, prefs.source, workToken);
            } else {
                if (!session) throw AppError("Luqri 后台进程已断开。");
                std::vector<uint8_t> encoded = (ocrProv == CloudProvider::Aliyun)
                    ? OcrImage::EncodeAliyunJpeg(bmp, workToken)
                    : OcrImage::EncodeVolcengineForm(bmp, workToken);
                OcrImage::CanvasTransform tr = OcrImage::ComputeTransform(bmp.width, bmp.height);
                workToken.ThrowIfCancelled();

                WindowMessage req;
                req.action = WindowAction::Recognize;
                req.id = baseId + "-ocr";
                req.provider = ocrProv;
                req.returnLines = true;
                req.payload = std::move(encoded);
                WindowMessage reply = session->Request(std::move(req), workToken);
                if (reply.error.has_value() && !reply.error->empty()) {
                    throw AppError(*reply.error);
                }
                if (reply.text.has_value()) {
                    lines = OcrLine::DeserializeList(*reply.text);
                    for (auto& l : lines) l.bounds = tr.MapBack(l.bounds);
                }
            }
            workToken.ThrowIfCancelled();

            auto blocks = ImageTranslator::GroupOcrLines(lines, &bmp);
            if (blocks.empty()) {
                throw AppError("选区中没有识别到文字。");
            }

            // 2. Translate blocks
            postStatus("正在翻译文字");
            if (!session) throw AppError("Luqri 后台进程已断开。");
            const TranslationLanguage* srcLang = prefs.source.empty()
                ? nullptr
                : TranslationLanguage::Find(prefs.source);
            std::string targetCode = prefs.target;
            if (targetCode.empty()) {
                std::string allText;
                for (const auto& b : blocks) {
                    if (!allText.empty()) allText.push_back('\n');
                    allText += b.sourceText;
                }
                targetCode = TranslationLanguage::TargetFor(allText, srcLang).code;
            }

            int subReqIdx = 0;
            auto translateText = [&](const std::string& text) -> std::string {
                workToken.ThrowIfCancelled();
                WindowMessage req;
                req.action = WindowAction::Translate;
                req.id = baseId + "-t" + std::to_string(++subReqIdx);
                req.supplierId = transSup.id;
                req.text = text;
                req.source = prefs.source;
                req.target = targetCode;
                WindowMessage reply = session->Request(std::move(req), workToken);
                if (reply.error.has_value() && !reply.error->empty()) {
                    throw AppError(*reply.error);
                }
                return reply.text.value_or("");
            };

            if (blocks.size() == 1) {
                blocks[0].translatedText = TrimUtf8(translateText(blocks[0].sourceText));
            } else {
                std::string joined = ImageTranslator::JoinForBatch(blocks);
                std::string batchResp = translateText(joined);
                auto split = ImageTranslator::SplitBatchResult(batchResp, blocks.size());
                if (split.has_value()) {
                    for (size_t i = 0; i < blocks.size(); ++i) {
                        blocks[i].translatedText = std::move((*split)[i]);
                    }
                } else {
                    for (auto& blk : blocks) {
                        blk.translatedText = TrimUtf8(translateText(blk.sourceText));
                    }
                }
            }
            workToken.ThrowIfCancelled();

            // 3. Render translated image locally
            postStatus("正在合成图片");
            out->translatedImage = ImageTranslator::RenderTranslatedImage(bmp, blocks, workToken);
        } catch (const OperationCancelledError&) {
            if (workToken.IsCancelled()) out->cancelled = true;
            else out->errorText = "请求超时，请重试。";
        } catch (const std::exception& ex) {
            if (workToken.IsCancelled()) out->cancelled = true;
            else out->errorText = ex.what();
        }

        if (!IsWindow(hostHwnd) ||
            !PostMessageW(hostHwnd, WM_APP_IMG_COMPLETED, 0, reinterpret_cast<LPARAM>(out))) {
            delete out;
        }
    }).detach();
}

void FrontendApp::OnImageStatus(const ImageStatusPayload& payload) {
    if (payload.workId != activeWorkId_ || !imageTranslationWindow_) return;
    imageTranslationWindow_->UpdateStatus(payload.sequence, payload.statusText);
}

void FrontendApp::OnImageCompleted(const ImageCompletionPayload& payload) {
    if (activeImageJobs_ > 0) --activeImageJobs_;
    if (payload.cancelled || payload.workId != activeWorkId_ || !imageTranslationWindow_) {
        return;
    }
    if (!payload.errorText.empty()) {
        imageTranslationWindow_->FailTranslation(payload.sequence, payload.errorText);
    } else if (payload.translatedImage.Empty()) {
        imageTranslationWindow_->FailTranslation(payload.sequence, "未生成有效的翻译图片。");
    } else {
        imageTranslationWindow_->CompleteTranslation(payload.sequence, payload.translatedImage);
    }
    busyGraceUntilTick_ = TickMs() + 500;
}

bool FrontendApp::IsIdle() const noexcept {
    if (shuttingDown_) return false;
    if (TickMs() < busyGraceUntilTick_) return false;
    if (screenCapture_.IsSelecting()) return false;
    if (activeOcrJobs_ > 0 || activeImageJobs_ > 0) return false;
    if (PopupMenu::IsOpen()) return false;
    if (ToastOverlay::IsVisible()) return false;
    if (settingsWindow_ && (settingsWindow_->IsVisible() || settingsWindow_->Handle() != nullptr)) return false;
    if (translationWindow_ && (translationWindow_->IsVisible() || translationWindow_->Handle() != nullptr)) return false;
    if (imageTranslationWindow_ && (imageTranslationWindow_->IsVisible() || imageTranslationWindow_->Handle() != nullptr)) return false;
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

        case WM_APP_IMG_STATUS: {
            std::unique_ptr<ImageStatusPayload> payload(reinterpret_cast<ImageStatusPayload*>(lParam));
            if (payload) {
                self->OnImageStatus(*payload);
            }
            return 0;
        }

        case WM_APP_IMG_COMPLETED: {
            std::unique_ptr<ImageCompletionPayload> payload(reinterpret_cast<ImageCompletionPayload*>(lParam));
            if (payload) {
                self->OnImageCompleted(*payload);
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
            while (PeekMessageW(&queued, hwnd, WM_APP_PIPE_MSG, WM_APP_IMG_COMPLETED, PM_REMOVE)) {
                if (queued.message == WM_APP_PIPE_MSG || queued.message == WM_APP_DEFERRED_MSG) {
                    delete reinterpret_cast<WindowMessage*>(queued.lParam);
                } else if (queued.message == WM_APP_OCR_COMPLETED) {
                    delete reinterpret_cast<OcrCompletionPayload*>(queued.lParam);
                } else if (queued.message == WM_APP_IMG_STATUS) {
                    delete reinterpret_cast<ImageStatusPayload*>(queued.lParam);
                } else if (queued.message == WM_APP_IMG_COMPLETED) {
                    delete reinterpret_cast<ImageCompletionPayload*>(queued.lParam);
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
