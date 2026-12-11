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

class CancellationToken {
public:
    CancellationToken() = default;
    explicit CancellationToken(std::shared_ptr<std::atomic<bool>> flag,
                               std::shared_ptr<std::mutex> cbMutex = nullptr,
                               std::shared_ptr<std::vector<std::function<void()>>> callbacks = nullptr)
        : flag_(std::move(flag)), cbMutex_(std::move(cbMutex)), callbacks_(std::move(callbacks)) {}

    [[nodiscard]] bool IsCancelled() const noexcept {
        return flag_ && flag_->load(std::memory_order_acquire);
    }

    void ThrowIfCancelled() const {
        if (IsCancelled()) throw OperationCancelledError();
    }

    void OnCancel(std::function<void()> callback) const {
        if (!flag_ || !cbMutex_ || !callbacks_) return;
        bool fireNow = false;
        {
            std::lock_guard lock(*cbMutex_);
            if (flag_->load(std::memory_order_acquire)) {
                fireNow = true;
            } else {
                callbacks_->push_back(std::move(callback));
            }
        }
        if (fireNow && callback) callback();
    }

private:
    std::shared_ptr<std::atomic<bool>> flag_;
    std::shared_ptr<std::mutex> cbMutex_;
    std::shared_ptr<std::vector<std::function<void()>>> callbacks_;
};

class CancellationSource {
public:
    CancellationSource()
        : flag_(std::make_shared<std::atomic<bool>>(false)),
          cbMutex_(std::make_shared<std::mutex>()),
          callbacks_(std::make_shared<std::vector<std::function<void()>>>()) {}

    [[nodiscard]] CancellationToken Token() const {
        return CancellationToken(flag_, cbMutex_, callbacks_);
    }

    [[nodiscard]] bool IsCancelled() const noexcept {
        return flag_->load(std::memory_order_acquire);
    }

    void Cancel() noexcept {
        std::vector<std::function<void()>> toFire;
        {
            std::lock_guard lock(*cbMutex_);
            if (flag_->exchange(true, std::memory_order_acq_rel)) return;
            toFire.swap(*callbacks_);
        }
        for (auto& fn : toFire) {
            try {
                if (fn) fn();
            } catch (...) {}
        }
    }

private:
    std::shared_ptr<std::atomic<bool>> flag_;
    std::shared_ptr<std::mutex> cbMutex_;
    std::shared_ptr<std::vector<std::function<void()>>> callbacks_;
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

inline std::wstring TrimWide(std::wstring_view sv) {
    size_t start = 0;
    while (start < sv.size() && (sv[start] == L' ' || sv[start] == L'\t' || sv[start] == L'\r' || sv[start] == L'\n' || sv[start] == 0x3000)) ++start;
    size_t end = sv.size();
    while (end > start && (sv[end - 1] == L' ' || sv[end - 1] == L'\t' || sv[end - 1] == L'\r' || sv[end - 1] == L'\n' || sv[end - 1] == 0x3000)) --end;
    return std::wstring(sv.substr(start, end - start));
}

inline bool HasNonWhitespace(std::string_view utf8) {
    return !TrimWide(ToWide(utf8)).empty();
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
