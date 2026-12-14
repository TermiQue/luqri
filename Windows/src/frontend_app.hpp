#pragma once

#include "capture.hpp"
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

    bool InitMessageWindow();
    SettingsWindow& EnsureSettingsWindow();
    TranslationWindow& EnsureTranslationWindow();
    void CancelActiveWork() noexcept;
    void HideAllWindows();
    void RequestQuitApp();

    void HandleIncomingMessage(const WindowMessage& msg);
    void ExecuteCommand(Command cmd, POINT anchor, std::optional<std::string> selectedText);
    void ExecuteOcrCommand(Command cmd, POINT anchor);
    void OnOcrCompleted(const OcrCompletionPayload& payload);

    bool IsIdle() const noexcept;
    bool IsUiDormantForSilentUpdate() const noexcept;
    void CheckIdle() noexcept;

    static LRESULT CALLBACK MsgWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    std::shared_ptr<WindowSession> session_;
    Preferences preferences_;
    std::vector<Command> unavailableCommands_;
    UpdateStatusSnapshot updateStatus_;

    HWND msgHwnd_ = nullptr;
    std::unique_ptr<SettingsWindow> settingsWindow_;
    std::unique_ptr<TranslationWindow> translationWindow_;
    ScreenCapture screenCapture_;

    int sequence_ = 0;
    uint64_t activeWorkId_ = 0;
    std::shared_ptr<CancellationSource> activeWorkCancel_;
    int activeOcrJobs_ = 0;
    uint64_t busyGraceUntilTick_ = 0;
    bool idleSent_ = false;
    bool shuttingDown_ = false;
};

} // namespace luqri
