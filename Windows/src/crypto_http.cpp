#include "crypto_http.hpp"

#include <bcrypt.h>
#include <dpapi.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <winhttp.h>

namespace luqri {

namespace {

std::array<uint8_t, 32> ComputeSha256OrHmac(std::span<const uint8_t> key,
                                            std::span<const uint8_t> data,
                                            bool hmac) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    ULONG flags = hmac ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0;
    NTSTATUS status = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, flags);
    if (status < 0 || !alg) throw AppError("初始化系统 SHA-256 组件失败。");

    struct AlgCloser {
        BCRYPT_ALG_HANDLE h;
        ~AlgCloser() { if (h) BCryptCloseAlgorithmProvider(h, 0); }
    } closeAlg{alg};

    BCRYPT_HASH_HANDLE hash = nullptr;
    PUCHAR keyPtr = hmac ? const_cast<PUCHAR>(key.data()) : nullptr;
    ULONG keyLen = hmac ? static_cast<ULONG>(key.size()) : 0;
    status = BCryptCreateHash(alg, &hash, nullptr, 0, keyPtr, keyLen, 0);
    if (status < 0 || !hash) throw AppError("创建哈希上下文失败。");

    struct HashCloser {
        BCRYPT_HASH_HANDLE h;
        ~HashCloser() { if (h) BCryptDestroyHash(h); }
    } closeHash{hash};

    if (!data.empty()) {
        status = BCryptHashData(hash, const_cast<PUCHAR>(data.data()), static_cast<ULONG>(data.size()), 0);
        if (status < 0) throw AppError("计算哈希数据失败。");
    }

    std::array<uint8_t, 32> digest{};
    status = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
    if (status < 0) throw AppError("完成哈希摘要失败。");
    return digest;
}

class CancellableWinHttpState {
public:
    CancellableWinHttpState(HINTERNET conn, HINTERNET req) noexcept
        : conn_(conn), req_(req) {}
    ~CancellableWinHttpState() { CancelAndClose(); }

    CancellableWinHttpState(const CancellableWinHttpState&) = delete;
    CancellableWinHttpState& operator=(const CancellableWinHttpState&) = delete;

    class OpGuard {
    public:
        OpGuard(CancellableWinHttpState& st, HINTERNET h) noexcept : st_(&st), h_(h) {}
        ~OpGuard() { if (st_ && h_) st_->EndOp(); }
        OpGuard(const OpGuard&) = delete;
        OpGuard& operator=(const OpGuard&) = delete;
        [[nodiscard]] HINTERNET Get() const noexcept { return h_; }
    private:
        CancellableWinHttpState* st_ = nullptr;
        HINTERNET h_ = nullptr;
    };

    OpGuard BeginOp() {
        std::lock_guard lock(mutex_);
        if (closing_ || !req_) throw OperationCancelledError();
        ++activeOps_;
        return OpGuard(*this, req_);
    }

    void EndOp() noexcept {
        HINTERNET reqToClose = nullptr;
        HINTERNET connToClose = nullptr;
        {
            std::lock_guard lock(mutex_);
            if (--activeOps_ == 0 && closing_) {
                reqToClose = req_;
                connToClose = conn_;
                req_ = nullptr;
                conn_ = nullptr;
            }
        }
        if (reqToClose) WinHttpCloseHandle(reqToClose);
        if (connToClose) WinHttpCloseHandle(connToClose);
    }

    void CancelAndClose() noexcept {
        HINTERNET reqToCloseNow = nullptr;
        HINTERNET connToCloseNow = nullptr;
        {
            std::lock_guard lock(mutex_);
            closing_ = true;
            reqToCloseNow = req_;
            req_ = nullptr;
            if (activeOps_ == 0) {
                connToCloseNow = conn_;
                conn_ = nullptr;
            }
        }
        if (reqToCloseNow) WinHttpCloseHandle(reqToCloseNow);
        if (connToCloseNow) WinHttpCloseHandle(connToCloseNow);
    }

private:
    std::mutex mutex_;
    HINTERNET conn_ = nullptr;
    HINTERNET req_ = nullptr;
    int activeOps_ = 0;
    bool closing_ = false;
};

std::string SanitizeHeaderToken(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        if (c != '\r' && c != '\n') out.push_back(c);
    }
    return out;
}

} // namespace

std::string HexLower(std::span<const uint8_t> bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(bytes.size() * 2);
    for (size_t i = 0; i < bytes.size(); ++i) {
        out[i * 2] = kHex[bytes[i] >> 4];
        out[i * 2 + 1] = kHex[bytes[i] & 0x0F];
    }
    return out;
}

std::array<uint8_t, 32> Sha256(std::span<const uint8_t> data) {
    return ComputeSha256OrHmac({}, data, false);
}

std::array<uint8_t, 32> Sha256(std::string_view text) {
    return Sha256({reinterpret_cast<const uint8_t*>(text.data()), text.size()});
}

std::string Sha256HexLower(std::span<const uint8_t> data) {
    auto d = Sha256(data);
    return HexLower(d);
}

std::string Sha256HexLower(std::string_view text) {
    auto d = Sha256(text);
    return HexLower(d);
}

std::array<uint8_t, 32> HmacSha256(std::span<const uint8_t> key, std::span<const uint8_t> data) {
    return ComputeSha256OrHmac(key, data, true);
}

std::array<uint8_t, 32> HmacSha256(std::string_view key, std::string_view data) {
    return HmacSha256(
        {reinterpret_cast<const uint8_t*>(key.data()), key.size()},
        {reinterpret_cast<const uint8_t*>(data.data()), data.size()});
}

std::string HmacSha256HexLower(std::span<const uint8_t> key, std::string_view data) {
    auto d = HmacSha256(key, {reinterpret_cast<const uint8_t*>(data.data()), data.size()});
    return HexLower(d);
}

std::string RandomHex(size_t byteCount) {
    std::vector<uint8_t> buf(byteCount);
    if (!buf.empty()) {
        BCryptGenRandom(nullptr, buf.data(), static_cast<ULONG>(buf.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    }
    return HexLower(buf);
}

std::string NewUuidString() {
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) {
        return RandomHex(16);
    }
    char buf[40]{};
    std::snprintf(buf, sizeof(buf),
                  "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  guid.Data1, guid.Data2, guid.Data3,
                  guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3],
                  guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7]);
    return buf;
}

std::vector<uint8_t> DpapiProtect(std::span<const uint8_t> plain) {
    static const BYTE kDummy = 0;
    DATA_BLOB inBlob{};
    inBlob.cbData = static_cast<DWORD>(plain.size());
    inBlob.pbData = plain.empty() ? const_cast<BYTE*>(&kDummy) : const_cast<BYTE*>(plain.data());
    DATA_BLOB outBlob{};
    if (!CryptProtectData(&inBlob, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        throw AppError("无法使用系统 DPAPI 加密本地密钥。");
    }
    std::vector<uint8_t> result(outBlob.pbData, outBlob.pbData + outBlob.cbData);
    LocalFree(outBlob.pbData);
    return result;
}

std::vector<uint8_t> DpapiUnprotect(std::span<const uint8_t> encrypted) {
    if (encrypted.empty()) return {};
    DATA_BLOB inBlob{};
    inBlob.cbData = static_cast<DWORD>(encrypted.size());
    inBlob.pbData = const_cast<BYTE*>(encrypted.data());
    DATA_BLOB outBlob{};
    if (!CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        throw AppError("无法解密已保存的本地密钥。");
    }
    std::vector<uint8_t> result(outBlob.pbData, outBlob.pbData + outBlob.cbData);
    SecureZeroMemory(outBlob.pbData, outBlob.cbData);
    LocalFree(outBlob.pbData);
    return result;
}

std::string Base64Encode(std::span<const uint8_t> data) {
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= data.size()) {
        uint32_t triple = (static_cast<uint32_t>(data[i]) << 16) |
                          (static_cast<uint32_t>(data[i + 1]) << 8) |
                          static_cast<uint32_t>(data[i + 2]);
        out.push_back(kTable[(triple >> 18) & 0x3F]);
        out.push_back(kTable[(triple >> 12) & 0x3F]);
        out.push_back(kTable[(triple >> 6) & 0x3F]);
        out.push_back(kTable[triple & 0x3F]);
        i += 3;
    }
    size_t rem = data.size() - i;
    if (rem == 1) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2) {
        uint32_t v = (static_cast<uint32_t>(data[i]) << 16) | (static_cast<uint32_t>(data[i + 1]) << 8);
        out.push_back(kTable[(v >> 18) & 0x3F]);
        out.push_back(kTable[(v >> 12) & 0x3F]);
        out.push_back(kTable[(v >> 6) & 0x3F]);
        out.push_back('=');
    }
    return out;
}

std::string UrlEncode(std::string_view text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(text.size() + 16);
    for (unsigned char c : text) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

std::string FormUrlEncode(const std::vector<std::pair<std::string, std::string>>& fields) {
    std::string out;
    for (size_t i = 0; i < fields.size(); ++i) {
        if (i > 0) out.push_back('&');
        out += UrlEncode(fields[i].first);
        out.push_back('=');
        out += UrlEncode(fields[i].second);
    }
    return out;
}

std::filesystem::path ExecutablePath() {
    std::wstring buf(MAX_PATH, L'\0');
    while (true) {
        DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) return {};
        if (len < buf.size() - 1) {
            buf.resize(len);
            return std::filesystem::path(std::move(buf));
        }
        buf.resize(buf.size() * 2);
    }
}

std::filesystem::path ExecutableDirectory() {
    std::filesystem::path exe = ExecutablePath();
    return exe.empty() ? std::filesystem::path{} : exe.parent_path();
}

std::filesystem::path LocalAppDataLuqriDirectory() {
    PWSTR rawPath = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &rawPath)) && rawPath) {
        std::filesystem::path p(rawPath);
        CoTaskMemFree(rawPath);
        return p / L"Luqri";
    }
    wchar_t envBuf[MAX_PATH]{};
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", envBuf, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        return std::filesystem::path(envBuf) / L"Luqri";
    }
    return std::filesystem::temp_directory_path() / L"Luqri";
}

AppEdition DetectAppEdition() noexcept {
    try {
        std::filesystem::path dir = ExecutableDirectory();
        if (dir.empty()) return AppEdition::Installed;
        std::filesystem::path marker = dir / L".installed";
        if (GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return AppEdition::Installed;
        }
        std::filesystem::path unins = dir / L"unins000.exe";
        if (GetFileAttributesW(unins.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return AppEdition::Installed;
        }
        return AppEdition::Portable;
    } catch (...) {
        return AppEdition::Installed;
    }
}

std::filesystem::path AppDataDirectory() {
    if (DetectAppEdition() == AppEdition::Portable) {
        static std::filesystem::path cachedPortableDir = []() -> std::filesystem::path {
            std::filesystem::path dir = ExecutableDirectory();
            if (dir.empty()) return LocalAppDataLuqriDirectory();
            std::filesystem::path dataDir = dir / L"data";
            std::error_code ec;
            std::filesystem::create_directories(dataDir, ec);
            DWORD attrs = GetFileAttributesW(dataDir.c_str());
            if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                std::filesystem::path probe = dataDir / L".write_probe.tmp";
                UniqueHandle h(CreateFileW(probe.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                                           nullptr, CREATE_ALWAYS,
                                           FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                                           nullptr));
                if (h.IsValid()) {
                    return dataDir;
                }
            }
            return LocalAppDataLuqriDirectory();
        }();
        return cachedPortableDir;
    }
    return LocalAppDataLuqriDirectory();
}

std::optional<std::vector<uint8_t>> TryReadFileBytes(const std::filesystem::path& path) {
    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return std::nullopt;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.Get(), &size) || size.QuadPart < 0 || size.QuadPart > 64 * 1024 * 1024) {
        return std::nullopt;
    }
    std::vector<uint8_t> out(static_cast<size_t>(size.QuadPart));
    size_t offset = 0;
    while (offset < out.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - offset, 1 << 20));
        DWORD read = 0;
        if (!ReadFile(file.Get(), out.data() + offset, chunk, &read, nullptr)) return std::nullopt;
        if (read == 0) break;
        offset += read;
    }
    out.resize(offset);
    return out;
}

std::vector<uint8_t> ReadFileBytes(const std::filesystem::path& path) {
    auto data = TryReadFileBytes(path);
    if (!data) throw AppError("无法读取本地文件。");
    return std::move(*data);
}

void WriteFileAtomically(const std::filesystem::path& path, std::span<const uint8_t> bytes) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::filesystem::path tmp = path;
    tmp += L"." + ToWide(RandomHex(6)) + L".tmp";

    {
        UniqueHandle file(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr,
                                      CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file) throw AppError("无法写入本地配置文件。");
        size_t offset = 0;
        while (offset < bytes.size()) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset, 1 << 20));
            DWORD written = 0;
            if (!WriteFile(file.Get(), bytes.data() + offset, chunk, &written, nullptr) || written != chunk) {
                file.Reset();
                DeleteFileW(tmp.c_str());
                throw AppError("写入本地配置文件失败。");
            }
            offset += written;
        }
        FlushFileBuffers(file.Get());
    }

    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        throw AppError("更新本地配置文件失败。");
    }
}

void WriteFileAtomically(const std::filesystem::path& path, std::string_view text) {
    WriteFileAtomically(path, {reinterpret_cast<const uint8_t*>(text.data()), text.size()});
}

HttpClient::HttpClient() {
    session_ = WinHttpOpen(L"Luqri/" LUQRI_VERSION_WSTR,
                           WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                           WINHTTP_NO_PROXY_NAME,
                           WINHTTP_NO_PROXY_BYPASS,
                           0);
}

HttpClient::~HttpClient() {
    if (session_) {
        WinHttpCloseHandle(static_cast<HINTERNET>(session_));
        session_ = nullptr;
    }
}

HttpResponse HttpClient::Send(const HttpRequest& req, const CancellationToken& token) const {
    return Download(req, 32 * 1024 * 1024, nullptr, token);
}

HttpResponse HttpClient::Download(const HttpRequest& req,
                                  size_t maxBytes,
                                  HttpProgressCallback onProgress,
                                  const CancellationToken& token) const {
    token.ThrowIfCancelled();
    if (!session_) throw NetworkError("无法初始化系统 WinHTTP 会话。");

    std::wstring wideUrl = ToWide(req.url);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);

    if (!WinHttpCrackUrl(wideUrl.c_str(), static_cast<DWORD>(wideUrl.size()), 0, &parts) ||
        parts.dwHostNameLength == 0) {
        throw AppError("无效的网络请求地址。");
    }

    bool secure = (parts.nScheme == INTERNET_SCHEME_HTTPS);
    if (!secure && parts.nScheme != INTERNET_SCHEME_HTTP) {
        throw AppError("仅支持 HTTP 或 HTTPS 接口地址。");
    }

    std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring pathAndQuery;
    if (parts.dwUrlPathLength > 0) pathAndQuery.append(parts.lpszUrlPath, parts.dwUrlPathLength);
    else pathAndQuery.push_back(L'/');
    if (parts.dwExtraInfoLength > 0) pathAndQuery.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);

    HINTERNET conn = WinHttpConnect(static_cast<HINTERNET>(session_), host.c_str(), parts.nPort, 0);
    if (!conn) throw NetworkError("无法创建网络连接。");

    std::wstring method = ToWide(req.method);
    DWORD openFlags = WINHTTP_FLAG_REFRESH | (secure ? WINHTTP_FLAG_SECURE : 0);
    HINTERNET rawRequest = WinHttpOpenRequest(conn, method.c_str(), pathAndQuery.c_str(),
                                              nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES, openFlags);
    if (!rawRequest) {
        WinHttpCloseHandle(conn);
        throw NetworkError("无法创建 HTTP 请求。");
    }

    auto state = std::make_shared<CancellableWinHttpState>(conn, rawRequest);
    struct StateCloser {
        std::shared_ptr<CancellableWinHttpState> st;
        ~StateCloser() { if (st) st->CancelAndClose(); }
    } closeState{state};

    auto cancelReg = token.RegisterCancel([state]() { state->CancelAndClose(); });

    {
        auto op = state->BeginOp();
        int t = std::max(3000, req.timeoutMs);
        int connectT = std::min(10000, t);
        WinHttpSetTimeouts(op.Get(), connectT, connectT, t, t);

        DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
        WinHttpSetOption(op.Get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

        DWORD decompression = WINHTTP_DECOMPRESSION_FLAG_GZIP | WINHTTP_DECOMPRESSION_FLAG_DEFLATE;
        WinHttpSetOption(op.Get(), WINHTTP_OPTION_DECOMPRESSION, &decompression, sizeof(decompression));

        for (const auto& [name, val] : req.headers) {
            std::string cleanName = SanitizeHeaderToken(TrimView(name));
            if (cleanName.empty()) continue;
            std::string cleanVal = SanitizeHeaderToken(val);
            std::wstring line = ToWide(cleanName) + L": " + ToWide(cleanVal);
            WinHttpAddRequestHeaders(op.Get(), line.c_str(), static_cast<DWORD>(line.size()),
                                     WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
        }
    }

    token.ThrowIfCancelled();

    LPVOID bodyPtr = req.body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<uint8_t*>(req.body.data());
    DWORD bodyLen = static_cast<DWORD>(req.body.size());
    {
        auto op = state->BeginOp();
        if (!WinHttpSendRequest(op.Get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, bodyPtr, bodyLen, bodyLen, 0)) {
            DWORD err = GetLastError();
            token.ThrowIfCancelled();
            if (err == ERROR_WINHTTP_TIMEOUT) throw TimeoutError();
            throw NetworkError("网络请求发送失败。");
        }
    }

    {
        auto op = state->BeginOp();
        if (!WinHttpReceiveResponse(op.Get(), nullptr)) {
            DWORD err = GetLastError();
            token.ThrowIfCancelled();
            if (err == ERROR_WINHTTP_TIMEOUT) throw TimeoutError();
            throw NetworkError("网络响应接收失败。");
        }
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    uint64_t contentLength = 0;
    {
        auto op = state->BeginOp();
        if (!WinHttpQueryHeaders(op.Get(),
                                 WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX,
                                 &statusCode, &statusSize, WINHTTP_NO_HEADER_INDEX)) {
            token.ThrowIfCancelled();
            throw NetworkError("无法读取 HTTP 状态码。");
        }

        wchar_t lenBuf[32]{};
        DWORD lenBytes = sizeof(lenBuf) - sizeof(wchar_t);
        if (WinHttpQueryHeaders(op.Get(), WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                                lenBuf, &lenBytes, WINHTTP_NO_HEADER_INDEX)) {
            contentLength = _wcstoui64(lenBuf, nullptr, 10);
        }
    }

    if (contentLength > maxBytes) {
        throw NetworkError("服务响应体积超出限制。");
    }

    HttpResponse response;
    response.statusCode = static_cast<int>(statusCode);
    if (contentLength > 0 && contentLength <= maxBytes) {
        response.body.reserve(static_cast<size_t>(contentLength));
    }

    uint64_t lastProgressTick = 0;
    if (onProgress) {
        onProgress(0, contentLength);
    }

    while (true) {
        token.ThrowIfCancelled();
        DWORD avail = 0;
        {
            auto op = state->BeginOp();
            if (!WinHttpQueryDataAvailable(op.Get(), &avail)) {
                DWORD err = GetLastError();
                token.ThrowIfCancelled();
                if (err == ERROR_WINHTTP_TIMEOUT) throw TimeoutError();
                throw NetworkError("读取网络数据流失败。");
            }
        }
        if (avail == 0) break;
        DWORD toRead = std::min<DWORD>(avail, 64 * 1024);
        if (response.body.size() + toRead > maxBytes) {
            throw NetworkError("服务响应体积超出限制。");
        }
        size_t prev = response.body.size();
        response.body.resize(prev + toRead);
        DWORD downloaded = 0;
        {
            auto op = state->BeginOp();
            if (!WinHttpReadData(op.Get(), response.body.data() + prev, toRead, &downloaded)) {
                DWORD err = GetLastError();
                token.ThrowIfCancelled();
                if (err == ERROR_WINHTTP_TIMEOUT) throw TimeoutError();
                throw NetworkError("下载网络数据块失败。");
            }
        }
        response.body.resize(prev + downloaded);
        if (downloaded == 0) break;

        if (onProgress) {
            uint64_t now = GetTickCount64();
            if (now - lastProgressTick >= 50) {
                lastProgressTick = now;
                onProgress(response.body.size(), contentLength);
            }
        }
    }

    if (onProgress) {
        onProgress(response.body.size(), contentLength > 0 ? contentLength : response.body.size());
    }

    cancelReg.Unregister();
    state->CancelAndClose();
    return response;
}

} // namespace luqri
