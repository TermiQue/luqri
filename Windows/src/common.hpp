#pragma once

#include <windows.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace luqri {

using Microsoft::WRL::ComPtr;

class AppError : public std::runtime_error {
public:
    explicit AppError(const std::string& message) : std::runtime_error(message) {}
    explicit AppError(const char* message) : std::runtime_error(message) {}
};

class CloudRejectedError : public AppError {
public:
    using AppError::AppError;
};

class OperationCancelledError : public AppError {
public:
    OperationCancelledError() : AppError("请求已取消。") {}
};

struct UniqueHandle {
    HANDLE handle = nullptr;

    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE h) noexcept : handle(h) {}
    ~UniqueHandle() { Reset(); }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    UniqueHandle(UniqueHandle&& other) noexcept : handle(other.handle) { other.handle = nullptr; }
    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) {
            Reset();
            handle = other.handle;
            other.handle = nullptr;
        }
        return *this;
    }

    [[nodiscard]] bool IsValid() const noexcept {
        return handle != nullptr && handle != INVALID_HANDLE_VALUE;
    }

    explicit operator bool() const noexcept { return IsValid(); }
    [[nodiscard]] HANDLE Get() const noexcept { return handle; }

    HANDLE Release() noexcept {
        HANDLE h = handle;
        handle = nullptr;
        return h;
    }

    void Reset(HANDLE next = nullptr) noexcept {
        if (IsValid()) CloseHandle(handle);
        handle = next;
    }
};

struct ComInitializer {
    HRESULT hr = E_FAIL;
    explicit ComInitializer(DWORD coInit = COINIT_APARTMENTTHREADED) noexcept {
        hr = CoInitializeEx(nullptr, coInit);
    }
    ~ComInitializer() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
    ComInitializer(const ComInitializer&) = delete;
    ComInitializer& operator=(const ComInitializer&) = delete;
};

struct CancellationState {
    std::atomic<bool> cancelled{false};
    std::mutex mutex;
    uint64_t nextId = 1;
    std::vector<std::pair<uint64_t, std::function<void()>>> callbacks;
};

class CancellationRegistration {
public:
    CancellationRegistration() noexcept = default;
    CancellationRegistration(std::weak_ptr<CancellationState> state, uint64_t id) noexcept
        : state_(std::move(state)), id_(id) {}

    ~CancellationRegistration() { Unregister(); }

    CancellationRegistration(const CancellationRegistration&) = delete;
    CancellationRegistration& operator=(const CancellationRegistration&) = delete;

    CancellationRegistration(CancellationRegistration&& other) noexcept
        : state_(std::move(other.state_)), id_(other.id_) {
        other.id_ = 0;
    }

    CancellationRegistration& operator=(CancellationRegistration&& other) noexcept {
        if (this != &other) {
            Unregister();
            state_ = std::move(other.state_);
            id_ = other.id_;
            other.id_ = 0;
        }
        return *this;
    }

    void Unregister() noexcept {
        if (id_ == 0) return;
        if (auto st = state_.lock()) {
            std::lock_guard lock(st->mutex);
            auto& cbs = st->callbacks;
            for (auto it = cbs.begin(); it != cbs.end(); ++it) {
                if (it->first == id_) {
                    cbs.erase(it);
                    break;
                }
            }
        }
        id_ = 0;
        state_.reset();
    }

private:
    std::weak_ptr<CancellationState> state_;
    uint64_t id_ = 0;
};

class CancellationToken {
public:
    CancellationToken() = default;
    explicit CancellationToken(std::shared_ptr<CancellationState> state) noexcept
        : state_(std::move(state)) {}

    [[nodiscard]] bool IsCancelled() const noexcept {
        return state_ && state_->cancelled.load(std::memory_order_acquire);
    }

    void ThrowIfCancelled() const {
        if (IsCancelled()) throw OperationCancelledError();
    }

    [[nodiscard]] CancellationRegistration RegisterCancel(std::function<void()> callback) const {
        if (!state_ || !callback) return {};
        bool fireNow = false;
        uint64_t id = 0;
        {
            std::lock_guard lock(state_->mutex);
            if (state_->cancelled.load(std::memory_order_acquire)) {
                fireNow = true;
            } else {
                id = state_->nextId++;
                state_->callbacks.emplace_back(id, std::move(callback));
            }
        }
        if (fireNow) {
            callback();
            return {};
        }
        return CancellationRegistration(state_, id);
    }

    void OnCancel(std::function<void()> callback) const {
        if (!state_ || !callback) return;
        bool fireNow = false;
        {
            std::lock_guard lock(state_->mutex);
            if (state_->cancelled.load(std::memory_order_acquire)) {
                fireNow = true;
            } else {
                state_->callbacks.emplace_back(0, std::move(callback));
            }
        }
        if (fireNow) callback();
    }

private:
    std::shared_ptr<CancellationState> state_;
};

class CancellationSource {
public:
    CancellationSource() : state_(std::make_shared<CancellationState>()) {}

    [[nodiscard]] CancellationToken Token() const noexcept {
        return CancellationToken(state_);
    }

    [[nodiscard]] bool IsCancelled() const noexcept {
        return state_->cancelled.load(std::memory_order_acquire);
    }

    void Cancel() noexcept {
        std::vector<std::pair<uint64_t, std::function<void()>>> toFire;
        {
            std::lock_guard lock(state_->mutex);
            if (state_->cancelled.exchange(true, std::memory_order_acq_rel)) return;
            toFire.swap(state_->callbacks);
        }
        for (auto& [_, fn] : toFire) {
            try {
                if (fn) fn();
            } catch (...) {}
        }
    }

private:
    std::shared_ptr<CancellationState> state_;
};

inline std::wstring ToWide(std::string_view utf8) {
    if (utf8.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

inline std::string ToUtf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

inline bool IsAsciiSpace(unsigned char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

inline std::string_view TrimView(std::string_view sv) noexcept {
    size_t start = 0;
    while (start < sv.size() && IsAsciiSpace(static_cast<unsigned char>(sv[start]))) ++start;
    size_t end = sv.size();
    while (end > start && IsAsciiSpace(static_cast<unsigned char>(sv[end - 1]))) --end;
    return sv.substr(start, end - start);
}

inline std::string Trim(std::string_view sv) {
    return std::string(TrimView(sv));
}

inline bool IsWideSpaceOrZeroWidth(wchar_t c) noexcept {
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == L'\f' || c == L'\v' ||
           c == 0x00A0 || c == 0x200B || c == 0x3000 || c == 0xFEFF;
}

inline std::wstring TrimWide(std::wstring_view sv) {
    size_t start = 0;
    while (start < sv.size() && IsWideSpaceOrZeroWidth(sv[start])) ++start;
    size_t end = sv.size();
    while (end > start && IsWideSpaceOrZeroWidth(sv[end - 1])) --end;
    return std::wstring(sv.substr(start, end - start));
}

inline std::string TrimUtf8(std::string_view utf8) {
    return ToUtf8(TrimWide(ToWide(utf8)));
}

inline bool HasNonWhitespace(std::string_view utf8) {
    bool hasNonAscii = false;
    for (unsigned char c : utf8) {
        if (c < 0x80) {
            if (!IsAsciiSpace(c)) return true;
        } else {
            hasNonAscii = true;
            break;
        }
    }
    if (!hasNonAscii) return false;
    std::wstring wide = ToWide(utf8);
    for (wchar_t ch : wide) {
        if (!IsWideSpaceOrZeroWidth(ch)) return true;
    }
    return false;
}

inline char AsciiLower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv);
    for (char& c : out) c = AsciiLower(c);
    return out;
}

inline bool EqualsIgnoreCase(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (AsciiLower(a[i]) != AsciiLower(b[i])) return false;
    }
    return true;
}

inline bool StartsWithIgnoreCase(std::string_view str, std::string_view prefix) noexcept {
    return str.size() >= prefix.size() && EqualsIgnoreCase(str.substr(0, prefix.size()), prefix);
}

inline bool EndsWithIgnoreCase(std::string_view str, std::string_view suffix) noexcept {
    return str.size() >= suffix.size() && EqualsIgnoreCase(str.substr(str.size() - suffix.size()), suffix);
}

inline int64_t NowUnixSeconds() noexcept {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

inline uint64_t TickMs() noexcept {
    return GetTickCount64();
}

inline std::tm UtcTm(int64_t unixSec) noexcept {
    std::time_t t = static_cast<std::time_t>(unixSec);
    std::tm out{};
    gmtime_s(&out, &t);
    return out;
}

// Billing timezone is UTC+8 (matching Volcengine & Aliyun billing boundary).
inline std::tm BillingTm(int64_t unixSec) noexcept {
    return UtcTm(unixSec + 8 * 3600);
}

inline std::string BillingMonth(int64_t unixSec) {
    std::tm tm = BillingTm(unixSec);
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d", tm.tm_year + 1900, tm.tm_mon + 1);
    return buf;
}

inline int64_t BillingMonthStartUnix(int64_t unixSec) noexcept {
    std::tm tm = BillingTm(unixSec);
    tm.tm_mday = 1;
    tm.tm_hour = 0;
    tm.tm_min = 0;
    tm.tm_sec = 0;
    return static_cast<int64_t>(_mkgmtime(&tm)) - 8 * 3600;
}

inline std::string FormatIso8601Utc(int64_t unixSec) {
    std::tm tm = UtcTm(unixSec);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02dT%02d:%02d:%02dZ",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

inline std::string FormatCompactUtc(int64_t unixSec) {
    std::tm tm = UtcTm(unixSec);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d%02d%02dT%02d%02d%02dZ",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

inline std::string FormatBillingDateTime(int64_t unixSec) {
    std::tm tm = BillingTm(unixSec);
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

inline std::optional<int64_t> ParseIso8601ToUnix(std::string_view text) {
    text = TrimView(text);
    if (text.size() < 19) return std::nullopt;
    int year = 0, mon = 0, day = 0, hour = 0, min = 0, sec = 0;
    char sep1 = 0, sep2 = 0, sepT = 0, sep3 = 0, sep4 = 0;
    std::string copy(text);
    if (std::sscanf(copy.c_str(), "%d%c%d%c%d%c%d%c%d%c%d",
                    &year, &sep1, &mon, &sep2, &day, &sepT, &hour, &sep3, &min, &sep4, &sec) < 11) {
        return std::nullopt;
    }
    std::tm tm{};
    tm.tm_year = year - 1900;
    tm.tm_mon = mon - 1;
    tm.tm_mday = day;
    tm.tm_hour = hour;
    tm.tm_min = min;
    tm.tm_sec = sec;
    int64_t utc = static_cast<int64_t>(_mkgmtime(&tm));
    if (utc < 0) return std::nullopt;

    // Parse optional timezone offset (+HH:MM or -HH:MM) after seconds/fractional seconds.
    size_t pos = 19;
    if (pos < text.size() && text[pos] == '.') {
        ++pos;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') ++pos;
    }
    if (pos < text.size() && (text[pos] == '+' || text[pos] == '-')) {
        int sign = (text[pos] == '-') ? -1 : 1;
        int offH = 0, offM = 0;
        std::string tz(text.substr(pos + 1));
        if (std::sscanf(tz.c_str(), "%d:%d", &offH, &offM) >= 1) {
            utc -= sign * (offH * 3600 + offM * 60);
        }
    }
    return utc;
}

inline std::span<const uint8_t> LoadEmbeddedResource(int resourceId, int resourceType) {
    HMODULE mod = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(resourceId), MAKEINTRESOURCEW(resourceType));
    if (!res) return {};
    DWORD size = SizeofResource(mod, res);
    HGLOBAL loaded = LoadResource(mod, res);
    if (!loaded || size == 0) return {};
    const auto* ptr = static_cast<const uint8_t*>(LockResource(loaded));
    if (!ptr) return {};
    return {ptr, static_cast<size_t>(size)};
}

} // namespace luqri
