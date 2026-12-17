#pragma once

#include "ipc.hpp"
#include "preferences.hpp"
#include "providers.hpp"
#include "selection.hpp"
#include "shortcuts.hpp"
#include "updater.hpp"

#include <shellapi.h>

namespace luqri {

class ResidentApp {
public:
    ResidentApp(HANDLE settingsEvent, bool openSettingsOnLaunch);
    ~ResidentApp();

    ResidentApp(const ResidentApp&) = delete;
    ResidentApp& operator=(const ResidentApp&) = delete;

    int Run();

private:
    struct PendingCommandDispatch {
        Command command = Command::Translate;
        POINT anchor{};
        std::optional<std::string> selectedText;
    };

    struct FrontendIpcEnvelope {
        std::shared_ptr<WindowSession> session;
        WindowMessage message;
    };

    struct InFlightRequest {
        std::weak_ptr<WindowSession> session;
        std::shared_ptr<CancellationSource> cancel;
    };

    struct UpdateCheckPayload {
        bool manual = false;
        std::optional<UpdateCheckResult> result;
        std::string error;
    };

    struct UpdateStagePayload {
        std::optional<StagedUpdate> staged;
        std::string error;
    };

    bool InitHostWindow();
    void AddTrayIcon() noexcept;
    void RemoveTrayIcon() noexcept;
    void ShowTrayBalloon(const wchar_t* title, const wchar_t* info, DWORD infoFlags = NIIF_WARNING) noexcept;
    void ShowTrayContextMenu() noexcept;
    void CaptureExternalForeground() noexcept;
    bool IsExternalWindow(HWND wnd) const noexcept;
    void ReloadPreferencesPreservingBindings();
    void CancelActiveSelection() noexcept;

    void OnShortcutTriggered(Command cmd, std::optional<DWORD> preCopyClipboardSeq = std::nullopt);
    void TriggerCommand(Command cmd, HWND fgWnd, POINT cursorPt,
                        std::optional<DWORD> preCopyClipboardSeq = std::nullopt);
    void DispatchCommandToFrontend(Command cmd, POINT anchor, std::optional<std::string> selectedText);
    void OpenSettings(std::optional<int> jumpSection = std::nullopt);

    std::shared_ptr<WindowSession> EnsureFrontendSession();
    void PrewarmFrontendIfStandardMode();
    void CloseFrontendSession(bool sendQuit) noexcept;
    bool HandoverIfExecutableReplaced(bool openSettingsAfterRestart) noexcept;

    void OnFrontendMessageFromWorker(const std::shared_ptr<WindowSession>& session, WindowMessage msg);
    void OnFrontendMessageOnUiThread(const std::shared_ptr<WindowSession>& session, const WindowMessage& msg);

    void SpawnCloudRequest(const std::shared_ptr<WindowSession>& session, WindowMessage req);
    void CancelCloudRequest(const std::string& requestId);
    void CancelSessionCloudRequests(const std::shared_ptr<WindowSession>& session);
    void CancelAllCloudRequests();
    void TriggerBackgroundVolcOcrSync();

    // Auto-update lifecycle (v2 manifest; installed edition only)
    void ScheduleUpdateChecks(bool includeInitial) noexcept;
    void BroadcastUpdateStatus() noexcept;
    void StartUpdateCheck(bool manual);
    void OnUpdateCheckCompleted(const UpdateCheckPayload& payload);
    void StartDownloadAndVerify();
    void CancelUpdateDownload() noexcept;
    void OnUpdateDownloadProgress(uint64_t downloaded, uint64_t total);
    void OnUpdateVerifying();
    void OnUpdateStaged(UpdateStagePayload payload);
    void ExecuteVerifiedUpdate();

    void OnWorkerStarted() noexcept;
    void OnWorkerFinished() noexcept;

    static VOID CALLBACK OnSettingsEventSignaled(PVOID context, BOOLEAN timerOrWaitFired);
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    HANDLE settingsEvent_ = nullptr;
    HANDLE settingsWaitHandle_ = nullptr;
    bool openSettingsOnLaunch_ = false;

    Preferences preferences_;
    CloudServices cloudServices_;
    SelectionReader selectionReader_;
    std::unique_ptr<GlobalShortcuts> shortcuts_;

    HWND hwnd_ = nullptr;
    HWND trayForeground_ = nullptr;
    HICON trayIcon_ = nullptr;
    bool ownsTrayIcon_ = false;
    UINT wmTaskbarCreated_ = 0;
    bool trayAdded_ = false;

    std::shared_ptr<WindowSession> frontendSession_;
    UniqueHandle frontendProcess_;
    DWORD frontendPid_ = 0;
    int frontendSequence_ = 0;

    std::mutex selectionCancelMutex_;
    std::shared_ptr<CancellationSource> activeSelectionCancel_;

    std::mutex requestsMutex_;
    std::unordered_map<std::string, InFlightRequest> inFlightRequests_;
    std::atomic<bool> volcAuditRunning_{false};
    CancellationSource shutdownCancel_;

    // Update manager state (owned by UI thread except atomic guard & cancel source)
    std::atomic<bool> updateWorkerRunning_{false};
    std::mutex updateCancelMutex_;
    std::shared_ptr<CancellationSource> activeUpdateCancel_;
    UpdateStatusSnapshot updateStatus_;
    std::optional<StagedUpdate> stagedUpdate_;
    bool applyingUpdate_ = false;
    bool handingOverToNewExe_ = false;

    std::wstring startupExePath_;
    uint64_t startupExeWriteTime_ = 0;
    uint64_t startupExeSize_ = 0;

    std::mutex workersMutex_;
    std::condition_variable workersCv_;
    size_t activeWorkers_ = 0;
};

} // namespace luqri
