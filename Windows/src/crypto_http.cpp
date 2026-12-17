#include "crypto_http.hpp"

#include <bcrypt.h>
#include <dpapi.h>
#include <shlobj.h>
#include <wincrypt.h>
#include <winhttp.h>

namespace luqri {

namespace {

BCRYPT_ALG_HANDLE CachedSha256Algorithm(bool hmac) {
    struct CachedAlg {
        BCRYPT_ALG_HANDLE handle = nullptr;
        explicit CachedAlg(bool isHmac) noexcept {
            ULONG flags = isHmac ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0;
            BCryptOpenAlgorithmProvider(&handle, BCRYPT_SHA256_ALGORITHM, nullptr, flags);
        }
        ~CachedAlg() {
            if (handle) BCryptCloseAlgorithmProvider(handle, 0);
        }
    };
    if (hmac) {
        static CachedAlg kHmacAlg(true);
        return kHmacAlg.handle;
    }
    static CachedAlg kShaAlg(false);
    return kShaAlg.handle;
}

struct HashCloser {
    BCRYPT_HASH_HANDLE h = nullptr;
    ~HashCloser() { if (h) BCryptDestroyHash(h); }
};

std::array<uint8_t, 32> ComputeSha256OrHmac(std::span<const uint8_t> key,
                                            std::span<const uint8_t> data,
                                            bool hmac) {
    BCRYPT_ALG_HANDLE alg = CachedSha256Algorithm(hmac);
    if (!alg) throw AppError("初始化系统 SHA-256 组件失败。");

    BCRYPT_HASH_HANDLE hash = nullptr;
    PUCHAR keyPtr = hmac ? const_cast<PUCHAR>(key.data()) : nullptr;
    ULONG keyLen = hmac ? static_cast<ULONG>(key.size()) : 0;
    NTSTATUS status = BCryptCreateHash(alg, &hash, nullptr, 0, keyPtr, keyLen, 0);
    if (status < 0 || !hash) throw AppError("创建哈希上下文失败。");
    HashCloser closeHash{hash};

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

std::string Sha256FileHexLower(const std::filesystem::path& path, const CancellationToken& token) {
    token.ThrowIfCancelled();
    BCRYPT_ALG_HANDLE alg = CachedSha256Algorithm(false);
    if (!alg) throw AppError("初始化系统 SHA-256 组件失败。");

    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ,
                                  FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!file) throw AppError("无法打开待校验的文件。");

    BCRYPT_HASH_HANDLE hash = nullptr;
    NTSTATUS status = BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0);
    if (status < 0 || !hash) throw AppError("创建哈希上下文失败。");
    HashCloser closeHash{hash};

    std::vector<uint8_t> buf(64 * 1024);
    while (true) {
        token.ThrowIfCancelled();
        DWORD read = 0;
        if (!ReadFile(file.Get(), buf.data(), static_cast<DWORD>(buf.size()), &read, nullptr)) {
            throw AppError("读取待校验文件失败。");
        }
        if (read == 0) break;
        status = BCryptHashData(hash, buf.data(), read, 0);
        if (status < 0) throw AppError("计算文件哈希数据失败。");
    }

    std::array<uint8_t, 32> digest{};
    status = BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0);
    if (status < 0) throw AppError("完成文件哈希摘要失败。");
    return HexLower(digest);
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

std::vector<uint8_t> Base64Decode(std::string_view encoded) {
    static constexpr std::array<int8_t, 256> kDec = []() {
        std::array<int8_t, 256> t{};
        t.fill(-1);
        for (int c = 'A'; c <= 'Z'; ++c) t[static_cast<size_t>(c)] = static_cast<int8_t>(c - 'A');
        for (int c = 'a'; c <= 'z'; ++c) t[static_cast<size_t>(c)] = static_cast<int8_t>(c - 'a' + 26);
        for (int c = '0'; c <= '9'; ++c) t[static_cast<size_t>(c)] = static_cast<int8_t>(c - '0' + 52);
        t[static_cast<size_t>('+')] = 62;
        t[static_cast<size_t>('/')] = 63;
        t[static_cast<size_t>('-')] = 62; // URL-safe tolerance
        t[static_cast<size_t>('_')] = 63;
        return t;
    }();

    std::vector<uint8_t> out;
    out.reserve((encoded.size() * 3) / 4);
    uint32_t buf = 0;
    int bits = 0;
    for (unsigned char ch : encoded) {
        if (ch == '=') break;
        int8_t v = kDec[ch];
        if (v < 0) continue; // skip whitespace/newlines
        buf = (buf << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((buf >> bits) & 0xFF));
        }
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

std::wstring QueryProcessImagePath(HANDLE process) {
    if (!process) return {};
    std::wstring buf(MAX_PATH, L'\0');
    while (true) {
        DWORD size = static_cast<DWORD>(buf.size());
        if (QueryFullProcessImageNameW(process, 0, buf.data(), &size)) {
            buf.resize(size);
            return buf;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || buf.size() >= 32768) {
            return {};
        }
        buf.resize(buf.size() * 2);
    }
}

bool StatFileSignature(const std::wstring& path, uint64_t& outWriteTime, uint64_t& outSize) noexcept {
    outWriteTime = 0;
    outSize = 0;
    if (path.empty()) return false;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        return false;
    }
    outWriteTime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                   static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
    outSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) |
              static_cast<uint64_t>(fad.nFileSizeLow);
    return true;
}

std::filesystem::path LocalAppDataLuqriDirectory() {
    static const std::filesystem::path kCachedDir = []() -> std::filesystem::path {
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
    }();
    return kCachedDir;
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
    if (session_) {
        // Enable HTTP/2 connection multiplexing on Windows 10/11 for faster repeated translation/OCR calls.
        DWORD http2Flag = 0x1; // WINHTTP_PROTOCOL_FLAG_HTTP2
        WinHttpSetOption(static_cast<HINTERNET>(session_),
                         133 /* WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL */,
                         &http2Flag, sizeof(http2Flag));
    }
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

namespace {

std::string QueryFinalWinHttpUrl(HINTERNET reqHandle, std::string_view fallback) {
    DWORD bufBytes = 0;
    WinHttpQueryOption(reqHandle, WINHTTP_OPTION_URL, nullptr, &bufBytes);
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bufBytes < sizeof(wchar_t)) {
        return std::string(fallback);
    }
    std::wstring wide(bufBytes / sizeof(wchar_t), L'\0');
    if (!WinHttpQueryOption(reqHandle, WINHTTP_OPTION_URL, wide.data(), &bufBytes)) {
        return std::string(fallback);
    }
    size_t len = bufBytes / sizeof(wchar_t);
    while (len > 0 && wide[len - 1] == L'\0') --len;
    wide.resize(len);
    return wide.empty() ? std::string(fallback) : ToUtf8(wide);
}

HttpResponse ExecuteWinHttpRequest(HINTERNET session,
                                   const HttpRequest& req,
                                   uint64_t maxBytes,
                                   bool enableDecompression,
                                   const std::function<void(uint64_t contentLength)>& onHeaders,
                                   const std::function<void(const uint8_t* data, size_t len)>& onChunk,
                                   const HttpProgressCallback& onProgress,
                                   const CancellationToken& token) {
    token.ThrowIfCancelled();
    if (!session) throw NetworkError("无法初始化系统 WinHTTP 会话。");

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

    HINTERNET conn = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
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

        DWORD redirectPolicy = (req.disallowInsecureRedirects && secure)
                                   ? WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP
                                   : WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
        WinHttpSetOption(op.Get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

        if (enableDecompression) {
            DWORD decompression = WINHTTP_DECOMPRESSION_FLAG_GZIP | WINHTTP_DECOMPRESSION_FLAG_DEFLATE;
            WinHttpSetOption(op.Get(), WINHTTP_OPTION_DECOMPRESSION, &decompression, sizeof(decompression));
        }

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

    auto throwSendOrRecvError = [&](DWORD err, const char* fallbackMsg) {
        token.ThrowIfCancelled();
        if (err == ERROR_WINHTTP_TIMEOUT) throw TimeoutError();
        if (err == ERROR_WINHTTP_REDIRECT_FAILED && req.disallowInsecureRedirects) {
            throw NetworkError("连接发生了不安全的重定向，已停止请求。");
        }
        throw NetworkError(fallbackMsg);
    };

    LPVOID bodyPtr = req.body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<uint8_t*>(req.body.data());
    DWORD bodyLen = static_cast<DWORD>(req.body.size());
    {
        auto op = state->BeginOp();
        if (!WinHttpSendRequest(op.Get(), WINHTTP_NO_ADDITIONAL_HEADERS, 0, bodyPtr, bodyLen, bodyLen, 0)) {
            throwSendOrRecvError(GetLastError(), "网络请求发送失败。");
        }
    }

    {
        auto op = state->BeginOp();
        if (!WinHttpReceiveResponse(op.Get(), nullptr)) {
            throwSendOrRecvError(GetLastError(), "网络响应接收失败。");
        }
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    uint64_t contentLength = 0;
    std::string finalUrl;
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

        finalUrl = QueryFinalWinHttpUrl(op.Get(), req.url);
    }

    if (req.disallowInsecureRedirects && secure && !StartsWithIgnoreCase(finalUrl, "https://")) {
        throw NetworkError("连接发生了非 HTTPS 重定向，已停止请求。");
    }

    if (contentLength > maxBytes) {
        throw NetworkError("服务响应体积超出限制。");
    }

    HttpResponse response;
    response.statusCode = static_cast<int>(statusCode);
    response.contentLength = contentLength;
    response.finalUrl = std::move(finalUrl);

    if (onHeaders) {
        onHeaders(contentLength);
    }

    uint64_t totalDownloaded = 0;
    uint64_t lastProgressTick = 0;
    if (onProgress) {
        onProgress(0, contentLength);
    }

    std::vector<uint8_t> chunkBuf(64 * 1024);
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
        DWORD toRead = std::min<DWORD>(avail, static_cast<DWORD>(chunkBuf.size()));
        if (totalDownloaded > maxBytes || toRead > maxBytes - totalDownloaded) {
            throw NetworkError("服务响应体积超出限制。");
        }
        DWORD downloaded = 0;
        {
            auto op = state->BeginOp();
            if (!WinHttpReadData(op.Get(), chunkBuf.data(), toRead, &downloaded)) {
                DWORD err = GetLastError();
                token.ThrowIfCancelled();
                if (err == ERROR_WINHTTP_TIMEOUT) throw TimeoutError();
                throw NetworkError("下载网络数据块失败。");
            }
        }
        if (downloaded == 0) break;
        if (onChunk) {
            onChunk(chunkBuf.data(), downloaded);
        }
        totalDownloaded += downloaded;

        if (onProgress) {
            uint64_t now = GetTickCount64();
            if (now - lastProgressTick >= 50) {
                lastProgressTick = now;
                onProgress(totalDownloaded, contentLength);
            }
        }
    }

    if (onProgress) {
        onProgress(totalDownloaded, contentLength > 0 ? contentLength : totalDownloaded);
    }

    cancelReg.Unregister();
    state->CancelAndClose();
    return response;
}

} // namespace

HttpResponse HttpClient::Download(const HttpRequest& req,
                                  size_t maxBytes,
                                  HttpProgressCallback onProgress,
                                  const CancellationToken& token) const {
    std::vector<uint8_t> buffer;
    HttpResponse resp = ExecuteWinHttpRequest(
        static_cast<HINTERNET>(session_),
        req,
        static_cast<uint64_t>(maxBytes),
        true,
        [&](uint64_t contentLength) {
            if (contentLength > 0 && contentLength <= maxBytes) {
                buffer.reserve(static_cast<size_t>(contentLength));
            }
        },
        [&](const uint8_t* data, size_t len) {
            buffer.insert(buffer.end(), data, data + len);
        },
        onProgress,
        token);
    resp.body = std::move(buffer);
    return resp;
}

HttpResponse HttpClient::DownloadToFile(const HttpRequest& req,
                                        const std::filesystem::path& destPath,
                                        uint64_t maxBytes,
                                        HttpProgressCallback onProgress,
                                        const CancellationToken& token) const {
    std::error_code ec;
    if (destPath.has_parent_path()) {
        std::filesystem::create_directories(destPath.parent_path(), ec);
    }

    UniqueHandle file;
    bool succeeded = false;
    struct FileGuard {
        UniqueHandle& h;
        const std::filesystem::path& p;
        bool& ok;
        ~FileGuard() {
            if (h) h.Reset();
            if (!ok) DeleteFileW(p.c_str());
        }
    } guard{file, destPath, succeeded};

    HttpResponse resp = ExecuteWinHttpRequest(
        static_cast<HINTERNET>(session_),
        req,
        maxBytes,
        false,
        [&](uint64_t) {
            file.Reset(CreateFileW(destPath.c_str(), GENERIC_WRITE, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!file) {
                throw AppError("无法创建下载临时文件。");
            }
        },
        [&](const uint8_t* data, size_t len) {
            if (!file) return;
            size_t offset = 0;
            while (offset < len) {
                DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - offset, 1 << 20));
                DWORD written = 0;
                if (!WriteFile(file.Get(), data + offset, chunk, &written, nullptr) || written != chunk) {
                    throw AppError("写入下载临时文件失败。");
                }
                offset += written;
            }
        },
        onProgress,
        token);

    if (!resp.IsSuccess()) {
        return resp;
    }
    if (file) {
        FlushFileBuffers(file.Get());
        file.Reset();
    }
    succeeded = true;
    return resp;
}

} // namespace luqri
