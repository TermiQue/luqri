#pragma once

#include "capture.hpp"
#include "image_translation_window.hpp"
#include "ipc.hpp"
#include "preferences.hpp"
#include "settings_window.hpp"
#include "translation_window.hpp"

namespace luqri {

class FrontendApp {
public:
    FrontendApp();
    ~FrontendApp();

    FrontendApp(const FrontendApp&) = delete;
    FrontendApp& operator=(const FrontendApp&) = delete;

    int Run();

private:
    struct OcrCompletionPayload {
        Command command = Command::Recognize;
        uint64_t workId = 0;
        int loadingSequence = 0;
        POINT anchor{};
        std::string recognizedText;
        std::string errorText;
        bool cancelled = false;
    };

    struct ImageStatusPayload {
        uint64_t workId = 0;
        int sequence = 0;
        std::string statusText;
    };

    struct ImageCompletionPayload {
        uint64_t workId = 0;
        int sequence = 0;
        RawBitmap translatedImage;
        std::string errorText;
        bool cancelled = false;
    };

    bool InitMessageWindow();
    SettingsWindow& EnsureSettingsWindow();
    TranslationWindow& EnsureTranslationWindow();
    ImageTranslationWindow& EnsureImageTranslationWindow();
    void CancelActiveWork() noexcept;
    void HideAllWindows();
    void RequestQuitApp();

    void HandleIncomingMessage(const WindowMessage& msg);
    void ExecuteCommand(Command cmd, POINT anchor, std::optional<std::string> selectedText);
    void ExecuteOcrCommand(Command cmd, POINT anchor);
    void ExecuteImageTranslateCommand(POINT anchor);
    void StartImageTranslationJob(RawBitmap bitmap, POINT anchor);
    void OnOcrCompleted(const OcrCompletionPayload& payload);
    void OnImageStatus(const ImageStatusPayload& payload);
    void OnImageCompleted(const ImageCompletionPayload& payload);

    bool IsIdle() const noexcept;
    void CheckIdle() noexcept;

    static LRESULT CALLBACK MsgWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    std::shared_ptr<WindowSession> session_;
    Preferences preferences_;
    std::vector<Command> unavailableCommands_;
    UpdateStatusSnapshot updateStatus_;

    HWND msgHwnd_ = nullptr;
    std::unique_ptr<SettingsWindow> settingsWindow_;
    std::unique_ptr<TranslationWindow> translationWindow_;
    std::unique_ptr<ImageTranslationWindow> imageTranslationWindow_;
    ScreenCapture screenCapture_;

    int sequence_ = 0;
    uint64_t activeWorkId_ = 0;
    std::shared_ptr<CancellationSource> activeWorkCancel_;
    int activeOcrJobs_ = 0;
    int activeImageJobs_ = 0;
    POINT lastImageAnchor_{};
    uint64_t busyGraceUntilTick_ = 0;
    bool idleSent_ = false;
    bool shuttingDown_ = false;
};

} // namespace luqri
