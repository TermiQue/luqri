#pragma once

#include "preferences.hpp"
#include "updater.hpp"

#include <condition_variable>

namespace luqri {

enum class WindowAction : int {
    Settings = 0,
    Command = 1,
    Quit = 2,
    Idle = 3,
    Shortcuts = 4,
    SuspendShortcuts = 5,
    ResumeShortcuts = 6,
    ChangeShortcut = 7,
    RestoreShortcuts = 8,
    Translate = 9,
    Recognize = 10,
    ReadUsage = 11,
    Cancel = 12,
    Reply = 13,
    UpdateStatus = 14,
    CheckUpdate = 15,
    ApplyUpdate = 16,
    PreferencesUpdated = 17,
    Prewarm = 18,
    CancelUpdate = 19,
    TranslateImage = 20,
    CheckCapabilities = 21
};

struct WindowMessage {
    WindowAction action = WindowAction::Settings;
    std::string id;
    luqri::Command command = luqri::Command::Translate;
    int x = 0;
    int y = 0;
    int sequence = 0;
    std::optional<int> jumpSection;
    CloudProvider provider = CloudProvider::Volcengine;
    std::string supplierId;
    bool ocr = false;
    UsageKind usageKind = UsageKind::Translation;
    bool returnLines = false;
    bool cached = false;
    std::optional<std::string> text;
    std::string source;
    std::string target;
    std::vector<uint8_t> payload;
    std::optional<double> used;
    std::optional<int64_t> checkedAt;
    std::optional<std::string> note;
    std::optional<std::string> error;
    std::optional<Shortcut> binding;
    std::vector<luqri::Command> unavailable;
    std::optional<UpdateStatusSnapshot> updateStatus;
    std::optional<ProviderCapabilities> capabilities;

    [[nodiscard]] JsonValue ToJson() const;
    static WindowMessage FromJson(const JsonValue& j);
};

class WindowSession : public std::enable_shared_from_this<WindowSession> {
public:
    WindowSession(HANDLE inputPipe, HANDLE outputPipe, bool ownsHandles = true);
    ~WindowSession();

    WindowSession(const WindowSession&) = delete;
    WindowSession& operator=(const WindowSession&) = delete;

    void StartListening(std::function<void(WindowMessage)> onReceive,
                        std::function<void()> onDisconnected);

    bool TrySend(const WindowMessage& message) noexcept;
    void Send(const WindowMessage& message);

    [[nodiscard]] WindowMessage Request(WindowMessage message, const CancellationToken& token = {});

    void Close() noexcept;
    [[nodiscard]] bool IsClosed() const noexcept { return closed_.load(std::memory_order_acquire); }

private:
    bool ReadExact(uint8_t* dst, size_t count) noexcept;
    bool WriteExact(const uint8_t* src, size_t count) noexcept;
    void ReaderLoop(std::function<void(WindowMessage)> onReceive,
                    std::function<void()> onDisconnected);

    struct PendingReply {
        std::mutex mutex;
        std::condition_variable cv;
        bool completed = false;
        bool cancelled = false;
        bool disconnected = false;
        WindowMessage reply;
    };

    HANDLE input_ = nullptr;
    HANDLE output_ = nullptr;
    bool ownsHandles_ = true;
    std::atomic<bool> closed_{false};
    std::mutex handleMutex_;
    std::mutex writeMutex_;
    std::mutex repliesMutex_;
    std::unordered_map<std::string, std::shared_ptr<PendingReply>> replies_;
    std::thread readerThread_;
};

} // namespace luqri
