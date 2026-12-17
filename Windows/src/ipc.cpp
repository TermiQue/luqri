#include "ipc.hpp"
#include "crypto_http.hpp"

namespace luqri {

namespace {
constexpr int32_t kMaxFrameLength   = 24 * 1024 * 1024;
constexpr int32_t kMaxPayloadLength = 16'000'000;
}

JsonValue WindowMessage::ToJson() const {
    JsonValue j = JsonValue::Object();
    j.Set("Action", static_cast<int64_t>(action));
    if (!id.empty()) j.Set("Id", id);
    if (command != luqri::Command::Translate || action == WindowAction::Command || action == WindowAction::ChangeShortcut) {
        j.Set("Command", static_cast<int64_t>(command));
    }
    if (x != 0) j.Set("X", static_cast<int64_t>(x));
    if (y != 0) j.Set("Y", static_cast<int64_t>(y));
    if (sequence != 0) j.Set("Sequence", static_cast<int64_t>(sequence));
    if (jumpSection) j.Set("JumpSection", static_cast<int64_t>(*jumpSection));
    if (provider != CloudProvider::Volcengine) j.Set("Provider", static_cast<int64_t>(provider));
    if (!supplierId.empty()) j.Set("SupplierId", supplierId);
    if (ocr) j.Set("Ocr", true);
    if (usageKind != UsageKind::Translation) j.Set("UsageKind", static_cast<int64_t>(usageKind));
    if (returnLines) j.Set("ReturnLines", true);
    if (cached) j.Set("Cached", true);
    if (text) j.Set("Text", *text);
    if (!source.empty()) j.Set("Source", source);
    if (!target.empty()) j.Set("Target", target);
    if (used) j.Set("Used", *used);
    if (checkedAt) j.Set("CheckedAt", *checkedAt);
    if (note) j.Set("Note", *note);
    if (error) j.Set("Error", *error);
    if (binding) j.Set("Binding", binding->ToJson());
    if (!unavailable.empty()) {
        JsonValue arr = JsonValue::Array();
        for (auto cmd : unavailable) arr.Push(static_cast<int64_t>(cmd));
        j.Set("Unavailable", std::move(arr));
    }
    if (updateStatus) j.Set("UpdateStatus", updateStatus->ToJson());
    if (capabilities) j.Set("Capabilities", capabilities->ToJson());
    return j;
}

WindowMessage WindowMessage::FromJson(const JsonValue& j) {
    WindowMessage m;
    m.action = static_cast<WindowAction>(j.Field("Action").AsInt(0));
    m.id = j.Str("Id");
    if (j.HasField("Command")) {
        m.command = static_cast<luqri::Command>(j.Field("Command").AsInt(1));
    }
    m.x = j.Field("X").AsInt(0);
    m.y = j.Field("Y").AsInt(0);
    m.sequence = j.Field("Sequence").AsInt(0);
    if (j.HasField("JumpSection") && j.Field("JumpSection").IsNumber()) {
        m.jumpSection = j.Field("JumpSection").AsInt(0);
    }
    m.provider = static_cast<CloudProvider>(j.Field("Provider").AsInt(0));
    m.supplierId = j.Str("SupplierId");
    m.ocr = j.Field("Ocr").AsBool(false);
    if (j.HasField("UsageKind")) {
        int uk = j.Field("UsageKind").AsInt(0);
        if (uk >= 0 && uk <= 2) m.usageKind = static_cast<UsageKind>(uk);
    } else if (m.ocr) {
        m.usageKind = UsageKind::Ocr;
    }
    m.returnLines = j.Field("ReturnLines").AsBool(false);
    m.cached = j.Field("Cached").AsBool(false);
    m.text = j.OptStr("Text");
    m.source = j.Str("Source");
    m.target = j.Str("Target");
    if (j.Field("Used").IsNumber()) m.used = j.Field("Used").AsDouble();
    if (j.Field("CheckedAt").IsNumber()) m.checkedAt = j.Field("CheckedAt").AsInt64();
    m.note = j.OptStr("Note");
    m.error = j.OptStr("Error");
    if (j.HasField("Binding") && j.Field("Binding").IsObject()) {
        m.binding = Shortcut::FromJson(j.Field("Binding"));
    }
    if (j.HasField("Unavailable") && j.Field("Unavailable").IsArray()) {
        for (const auto& item : j.Field("Unavailable").AsArray()) {
            m.unavailable.push_back(static_cast<luqri::Command>(item.AsInt(1)));
        }
    }
    if (j.HasField("UpdateStatus") && j.Field("UpdateStatus").IsObject()) {
        m.updateStatus = UpdateStatusSnapshot::FromJson(j.Field("UpdateStatus"));
    }
    if (j.HasField("Capabilities") && j.Field("Capabilities").IsObject()) {
        m.capabilities = ProviderCapabilities::FromJson(j.Field("Capabilities"));
    }
    return m;
}

WindowSession::WindowSession(HANDLE inputPipe, HANDLE outputPipe, bool ownsHandles)
    : input_(inputPipe), output_(outputPipe), ownsHandles_(ownsHandles) {}

WindowSession::~WindowSession() {
    Close();
    if (readerThread_.joinable()) {
        if (readerThread_.get_id() == std::this_thread::get_id()) {
            readerThread_.detach();
        } else {
            readerThread_.join();
        }
    }
    HANDLE inH = nullptr;
    {
        std::lock_guard lock(handleMutex_);
        inH = input_;
        input_ = nullptr;
    }
    if (ownsHandles_ && inH && inH != INVALID_HANDLE_VALUE) {
        CloseHandle(inH);
    }
}

void WindowSession::StartListening(std::function<void(WindowMessage)> onReceive,
                                   std::function<void()> onDisconnected) {
    readerThread_ = std::thread(&WindowSession::ReaderLoop, this,
                                std::move(onReceive), std::move(onDisconnected));
}

bool WindowSession::ReadExact(uint8_t* dst, size_t count) noexcept {
    size_t offset = 0;
    while (offset < count) {
        HANDLE h = nullptr;
        {
            std::lock_guard lock(handleMutex_);
            h = input_;
        }
        if (!h || h == INVALID_HANDLE_VALUE) return false;
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(count - offset, 1 << 20));
        DWORD got = 0;
        if (!ReadFile(h, dst + offset, chunk, &got, nullptr) || got == 0) {
            return false;
        }
        offset += got;
    }
    return true;
}

bool WindowSession::WriteExact(const uint8_t* src, size_t count) noexcept {
    size_t offset = 0;
    while (offset < count) {
        HANDLE h = nullptr;
        {
            std::lock_guard lock(handleMutex_);
            h = output_;
        }
        if (!h || h == INVALID_HANDLE_VALUE) return false;
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(count - offset, 1 << 20));
        DWORD written = 0;
        if (!WriteFile(h, src + offset, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        offset += written;
    }
    return true;
}

void WindowSession::ReaderLoop(std::function<void(WindowMessage)> onReceive,
                               std::function<void()> onDisconnected) {
    std::vector<uint8_t> envelope;
    while (!IsClosed()) {
        int32_t header[2]{};
        if (!ReadExact(reinterpret_cast<uint8_t*>(header), sizeof(header))) break;
        int32_t jsonLen = header[0];
        int32_t payloadLen = header[1];
        if (jsonLen <= 0 || jsonLen > kMaxFrameLength || payloadLen < 0 || payloadLen > kMaxPayloadLength) {
            break;
        }

        envelope.resize(static_cast<size_t>(jsonLen));
        if (!ReadExact(envelope.data(), envelope.size())) {
            SecureZeroMemory(envelope.data(), envelope.size());
            break;
        }

        WindowMessage msg;
        bool parsedOk = false;
        try {
            JsonValue j = JsonValue::Parse(envelope);
            msg = WindowMessage::FromJson(j);
            parsedOk = true;
        } catch (...) {}
        // Translation text can be private; wipe envelope buffer immediately.
        SecureZeroMemory(envelope.data(), envelope.size());
        if (!parsedOk) break;

        if (payloadLen > 0) {
            msg.payload.resize(static_cast<size_t>(payloadLen));
            if (!ReadExact(msg.payload.data(), msg.payload.size())) break;
        }

        if (msg.action == WindowAction::Reply) {
            std::shared_ptr<PendingReply> waiter;
            {
                std::lock_guard lock(repliesMutex_);
                auto it = replies_.find(msg.id);
                if (it != replies_.end()) waiter = it->second;
            }
            if (waiter) {
                {
                    std::lock_guard lock(waiter->mutex);
                    waiter->reply = std::move(msg);
                    waiter->completed = true;
                }
                waiter->cv.notify_all();
            }
        } else if (onReceive) {
            try { onReceive(std::move(msg)); } catch (...) {}
        }
    }

    Close();
    if (onDisconnected) {
        try { onDisconnected(); } catch (...) {}
    }
}

void WindowSession::Send(const WindowMessage& message) {
    if (IsClosed()) throw AppError("Luqri 后台进程已断开。");
    std::string json = message.ToJson().Dump();
    struct ZeroStr {
        std::string& s;
        ~ZeroStr() { if (!s.empty()) SecureZeroMemory(s.data(), s.size()); }
    } zero{json};

    if (json.size() > static_cast<size_t>(kMaxFrameLength) ||
        message.payload.size() > static_cast<size_t>(kMaxPayloadLength)) {
        throw AppError("窗口消息体积超出限制。");
    }

    int32_t header[2] = {
        static_cast<int32_t>(json.size()),
        static_cast<int32_t>(message.payload.size())
    };

    std::lock_guard lock(writeMutex_);
    if (IsClosed()) throw AppError("Luqri 后台进程已断开。");
    if (!WriteExact(reinterpret_cast<const uint8_t*>(header), sizeof(header)) ||
        !WriteExact(reinterpret_cast<const uint8_t*>(json.data()), json.size()) ||
        (!message.payload.empty() && !WriteExact(message.payload.data(), message.payload.size()))) {
        throw AppError("写入跨进程管道失败。");
    }
}

bool WindowSession::TrySend(const WindowMessage& message) noexcept {
    try {
        Send(message);
        return true;
    } catch (...) {
        return false;
    }
}

WindowMessage WindowSession::Request(WindowMessage message, const CancellationToken& token) {
    token.ThrowIfCancelled();
    if (IsClosed()) throw AppError("Luqri 后台进程已断开。");

    std::string reqId = message.id.empty() ? NewUuidString() : message.id;
    message.id = reqId;
    auto waiter = std::make_shared<PendingReply>();

    {
        std::lock_guard lock(repliesMutex_);
        replies_[reqId] = waiter;
    }

    struct Cleanup {
        WindowSession* self;
        std::string id;
        ~Cleanup() {
            std::lock_guard lock(self->repliesMutex_);
            self->replies_.erase(id);
        }
    } cleanup{this, reqId};

    auto cancelReg = token.RegisterCancel([waiter]() {
        {
            std::lock_guard lock(waiter->mutex);
            waiter->cancelled = true;
        }
        waiter->cv.notify_all();
    });

    Send(message);

    WindowMessage reply;
    {
        std::unique_lock lock(waiter->mutex);
        waiter->cv.wait(lock, [&]() {
            return waiter->completed || waiter->cancelled || waiter->disconnected || IsClosed() || token.IsCancelled();
        });
        if (token.IsCancelled() || waiter->cancelled) {
            lock.unlock();
            WindowMessage cancelMsg;
            cancelMsg.action = WindowAction::Cancel;
            cancelMsg.id = reqId;
            TrySend(cancelMsg);
            throw OperationCancelledError();
        }
        if (!waiter->completed) {
            throw AppError("Luqri 后台进程已断开。");
        }
        reply = std::move(waiter->reply);
    }

    if (reply.error && !reply.error->empty()) {
        throw AppError(*reply.error);
    }
    return reply;
}

void WindowSession::Close() noexcept {
    if (closed_.exchange(true, std::memory_order_acq_rel)) return;

    HANDLE outH = nullptr;
    {
        std::lock_guard wlock(writeMutex_);
        std::lock_guard hlock(handleMutex_);
        outH = output_;
        output_ = nullptr;
    }
    if (outH && outH != INVALID_HANDLE_VALUE) {
        CancelIoEx(outH, nullptr);
        if (ownsHandles_) CloseHandle(outH);
    }

    HANDLE inH = nullptr;
    bool closeInNow = false;
    {
        std::lock_guard hlock(handleMutex_);
        inH = input_;
        if (!readerThread_.joinable() || readerThread_.get_id() == std::this_thread::get_id()) {
            input_ = nullptr;
            closeInNow = true;
        }
    }
    if (inH && inH != INVALID_HANDLE_VALUE) {
        CancelIoEx(inH, nullptr);
        if (closeInNow && ownsHandles_) CloseHandle(inH);
    }

    std::vector<std::shared_ptr<PendingReply>> pending;
    {
        std::lock_guard lock(repliesMutex_);
        for (auto& [_, w] : replies_) pending.push_back(w);
    }
    for (auto& w : pending) {
        {
            std::lock_guard lock(w->mutex);
            w->disconnected = true;
        }
        w->cv.notify_all();
    }
}

} // namespace luqri
