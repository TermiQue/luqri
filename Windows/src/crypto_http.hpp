#pragma once

#include "common.hpp"

namespace luqri {

class NetworkError : public AppError {
public:
    using AppError::AppError;
};

class TimeoutError : public NetworkError {
public:
    TimeoutError() : NetworkError("请求超时，请重试。") {}
    explicit TimeoutError(const std::string& message) : NetworkError(message) {}
};

// Cryptography & encoding utilities (100% OS built-in BCrypt + DPAPI).
std::array<uint8_t, 32> Sha256(std::span<const uint8_t> data);
std::array<uint8_t, 32> Sha256(std::string_view text);
std::string Sha256HexLower(std::span<const uint8_t> data);
std::string Sha256HexLower(std::string_view text);
std::string Sha256FileHexLower(const std::filesystem::path& path, const CancellationToken& token = {});

std::array<uint8_t, 32> HmacSha256(std::span<const uint8_t> key, std::span<const uint8_t> data);
std::array<uint8_t, 32> HmacSha256(std::string_view key, std::string_view data);
std::string HmacSha256HexLower(std::span<const uint8_t> key, std::string_view data);

std::string HexLower(std::span<const uint8_t> bytes);
std::string RandomHex(size_t byteCount = 16);
std::string NewUuidString();

std::vector<uint8_t> DpapiProtect(std::span<const uint8_t> plain);
std::vector<uint8_t> DpapiUnprotect(std::span<const uint8_t> encrypted);

std::string Base64Encode(std::span<const uint8_t> data);
std::vector<uint8_t> Base64Decode(std::string_view encoded);
std::string UrlEncode(std::string_view text);
std::string FormUrlEncode(const std::vector<std::pair<std::string, std::string>>& fields);

enum class AppEdition : int {
    Portable = 0,
    Installed = 1
};

// Executable & user data directory paths (Portable vs Installed edition detection; unified %LOCALAPPDATA%\Luqri storage)
std::filesystem::path ExecutablePath();
std::filesystem::path ExecutableDirectory();
std::wstring QueryProcessImagePath(HANDLE process);
bool StatFileSignature(const std::wstring& path, uint64_t& outWriteTime, uint64_t& outSize) noexcept;
std::filesystem::path LocalAppDataLuqriDirectory();
AppEdition DetectAppEdition() noexcept;
[[nodiscard]] inline bool IsPortableEdition() noexcept {
    return DetectAppEdition() == AppEdition::Portable;
}

// Atomic file I/O
std::filesystem::path AppDataDirectory();
std::vector<uint8_t> ReadFileBytes(const std::filesystem::path& path);
std::optional<std::vector<uint8_t>> TryReadFileBytes(const std::filesystem::path& path);
void WriteFileAtomically(const std::filesystem::path& path, std::span<const uint8_t> bytes);
void WriteFileAtomically(const std::filesystem::path& path, std::string_view text);

// WinHTTP synchronous/cancellable HTTP client
struct HttpRequest {
    std::string method = "GET";
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::vector<uint8_t> body;
    int timeoutMs = 20000;
    bool disallowInsecureRedirects = false;

    void SetJsonBody(std::string_view json) {
        body.assign(reinterpret_cast<const uint8_t*>(json.data()),
                    reinterpret_cast<const uint8_t*>(json.data() + json.size()));
    }
    void SetStringBody(std::string_view str) {
        body.assign(reinterpret_cast<const uint8_t*>(str.data()),
                    reinterpret_cast<const uint8_t*>(str.data() + str.size()));
    }
};

struct HttpResponse {
    int statusCode = 0;
    uint64_t contentLength = 0;
    std::string finalUrl;
    std::vector<uint8_t> body;

    [[nodiscard]] bool IsSuccess() const noexcept {
        return statusCode >= 200 && statusCode < 300;
    }
    [[nodiscard]] std::string Text() const {
        return {reinterpret_cast<const char*>(body.data()), body.size()};
    }
};

using HttpProgressCallback = std::function<void(uint64_t downloadedBytes, uint64_t totalBytes)>;

class HttpClient {
public:
    HttpClient();
    ~HttpClient();

    HttpClient(const HttpClient&) = delete;
    HttpClient& operator=(const HttpClient&) = delete;

    [[nodiscard]] HttpResponse Send(const HttpRequest& req, const CancellationToken& token = {}) const;
    [[nodiscard]] HttpResponse Download(const HttpRequest& req,
                                        size_t maxBytes = 128 * 1024 * 1024,
                                        HttpProgressCallback onProgress = nullptr,
                                        const CancellationToken& token = {}) const;
    [[nodiscard]] HttpResponse DownloadToFile(const HttpRequest& req,
                                              const std::filesystem::path& destPath,
                                              uint64_t maxBytes,
                                              HttpProgressCallback onProgress = nullptr,
                                              const CancellationToken& token = {}) const;

private:
    void* session_ = nullptr; // HINTERNET
};

} // namespace luqri
