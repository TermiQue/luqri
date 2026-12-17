#include "updater.hpp"

#include <charconv>
#include <shellapi.h>
#include <winhttp.h>

namespace luqri {

namespace {

constexpr int64_t kPendingUpdateTtlSeconds = 7 * 86400;
constexpr const wchar_t* kPendingUpdateFileName = L"pending_update.json";
constexpr uint64_t kMaxSafeJsonInteger = static_cast<uint64_t>(INT64_MAX);

std::optional<uint32_t> ParseStrictVersionSegment(std::string_view seg) noexcept {
    if (seg.empty() || seg.size() > 10) return std::nullopt;
    if (seg.size() > 1 && seg.front() == '0') return std::nullopt;
    uint64_t value = 0;
    for (char c : seg) {
        if (c < '0' || c > '9') return std::nullopt;
        value = value * 10 + static_cast<uint64_t>(c - '0');
        if (value > 0xFFFFFFFFULL) return std::nullopt;
    }
    return static_cast<uint32_t>(value);
}

std::optional<uint64_t> ParseStrictPositiveUint64(std::string_view raw) noexcept {
    if (raw.empty() || raw.size() > 19) return std::nullopt;
    if (raw.front() == '0') return std::nullopt; // Reject 0 and leading zeros
    uint64_t value = 0;
    for (char c : raw) {
        if (c < '0' || c > '9') return std::nullopt;
        uint64_t digit = static_cast<uint64_t>(c - '0');
        if (value > (kMaxSafeJsonInteger - digit) / 10) return std::nullopt;
        value = value * 10 + digit;
    }
    return (value > 0) ? std::optional<uint64_t>(value) : std::nullopt;
}

bool IsValidUtf8Strict(std::span<const uint8_t> bytes) noexcept {
    if (bytes.empty()) return true;
    if (bytes.size() > static_cast<size_t>(INT_MAX)) return false;
    int needed = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        reinterpret_cast<const char*>(bytes.data()),
        static_cast<int>(bytes.size()),
        nullptr, 0);
    return needed > 0;
}

bool IsKnownWindowsPackageFilename(std::string_view filename) noexcept {
    return filename == kWindowsX64Package || filename == kWindowsArm64Package;
}

uint32_t ReadLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t QueryFileSizeOrThrow(const std::filesystem::path& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        throw AppError("无法读取已下载安装包的文件信息。");
    }
    return (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) |
           static_cast<uint64_t>(fad.nFileSizeLow);
}

void ValidatePeHeaderFile(const std::filesystem::path& path, uint64_t fileSize) {
    if (fileSize < 65536) {
        throw AppError("下载的安装包格式无效，已清理临时文件。");
    }
    UniqueHandle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) {
        throw AppError("无法读取已下载的安装包头部。");
    }

    uint8_t dosHeader[0x40]{};
    DWORD read = 0;
    if (!ReadFile(file.Get(), dosHeader, sizeof(dosHeader), &read, nullptr) ||
        read != sizeof(dosHeader) || dosHeader[0] != 'M' || dosHeader[1] != 'Z') {
        throw AppError("下载的安装包格式无效（非有效 Windows 安装程序），已清理临时文件。");
    }

    uint32_t peOffset = ReadLe32(dosHeader + 0x3C);
    if (peOffset < 0x40 || static_cast<uint64_t>(peOffset) + 24 > fileSize) {
        throw AppError("下载的安装包 PE 头部偏移无效，已清理临时文件。");
    }

    LARGE_INTEGER pos{};
    pos.QuadPart = static_cast<LONGLONG>(peOffset);
    if (!SetFilePointerEx(file.Get(), pos, nullptr, FILE_BEGIN)) {
        throw AppError("无法定位安装包 PE 签名。");
    }

    uint8_t peSig[4]{};
    if (!ReadFile(file.Get(), peSig, sizeof(peSig), &read, nullptr) ||
        read != sizeof(peSig) ||
        peSig[0] != 'P' || peSig[1] != 'E' || peSig[2] != 0 || peSig[3] != 0) {
        throw AppError("下载的安装包 PE 签名损坏，已清理临时文件。");
    }
}

bool IsDirectoryWritable(const std::filesystem::path& dir) noexcept {
    if (dir.empty()) return false;
    std::filesystem::path probe = dir / (L".luqri_write_" + ToWide(RandomHex(4)) + L".tmp");
    UniqueHandle h(CreateFileW(probe.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                               nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                               nullptr));
    return h.IsValid();
}

std::filesystem::path ResolveDataDir(const std::filesystem::path& overrideDir) {
    return overrideDir.empty() ? AppDataDirectory() : overrideDir;
}

std::filesystem::path ResolveUpdatesDir(const std::filesystem::path& overrideDir) {
    return overrideDir.empty() ? (AppDataDirectory() / L"updates") : overrideDir;
}

std::string ReadEnvTrimmed(const wchar_t* name) {
    wchar_t buf[2048]{};
    DWORD len = GetEnvironmentVariableW(name, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0 || len >= std::size(buf)) return {};
    return std::string(TrimView(ToUtf8(std::wstring_view(buf, len))));
}

std::optional<std::string> ReadDebugBaseUrlOverride() {
    std::string raw = ReadEnvTrimmed(L"LUQRI_UPDATE_BASE_URL");
    return raw.empty() ? std::nullopt : std::optional<std::string>(std::move(raw));
}

bool IsLoopbackHost(std::string_view host) noexcept {
    return EqualsIgnoreCase(host, "127.0.0.1") ||
           EqualsIgnoreCase(host, "localhost") ||
           host == "[::1]" ||
           host == "::1";
}

void VerifyInstallerFileMatchesTarget(const std::filesystem::path& path,
                                      const UpdatePackageTarget& target,
                                      const CancellationToken& token) {
    uint64_t actualSize = QueryFileSizeOrThrow(path);
    if (actualSize != target.size) {
        throw AppError("下载的安装包大小与清单不符，已清理临时文件。");
    }
    std::string actualHash = Sha256FileHexLower(path, token);
    if (actualHash != target.sha256) {
        throw AppError("下载的安装包 SHA-256 校验失败，已清理临时文件。");
    }
    ValidatePeHeaderFile(path, actualSize);
}

} // namespace

// ======================== ReleaseVersion ========================

std::optional<ReleaseVersion> ReleaseVersion::Parse(std::string_view raw) noexcept {
    if (raw.empty()) return std::nullopt;
    for (unsigned char c : raw) {
        if (c >= 0x80) return std::nullopt;
    }
    size_t d1 = raw.find('.');
    if (d1 == std::string_view::npos) return std::nullopt;
    size_t d2 = raw.find('.', d1 + 1);
    if (d2 == std::string_view::npos) return std::nullopt;
    if (raw.find('.', d2 + 1) != std::string_view::npos) return std::nullopt;

    auto maj = ParseStrictVersionSegment(raw.substr(0, d1));
    auto min = ParseStrictVersionSegment(raw.substr(d1 + 1, d2 - d1 - 1));
    auto pat = ParseStrictVersionSegment(raw.substr(d2 + 1));
    if (!maj || !min || !pat) return std::nullopt;

    return ReleaseVersion{*maj, *min, *pat};
}

// ======================== Serialization ========================

JsonValue UpdatePackageTarget::ToJson() const {
    JsonValue j = JsonValue::Object();
    j.Set("Version", version);
    j.Set("Filename", filename);
    j.Set("Size", size);
    j.Set("Sha256", sha256);
    j.Set("DownloadUrl", downloadUrl);
    j.Set("ReleaseUrl", releaseUrl);
    return j;
}

std::optional<UpdatePackageTarget> UpdatePackageTarget::FromJson(const JsonValue& j) {
    if (!j.IsObject()) return std::nullopt;
    UpdatePackageTarget t;
    t.version = j.Str("Version");
    t.filename = j.Str("Filename");
    if (j.Field("Size").IsNumber()) {
        int64_t sz = j.Field("Size").AsInt64(0);
        if (sz > 0) t.size = static_cast<uint64_t>(sz);
    }
    t.sha256 = j.Str("Sha256");
    t.downloadUrl = j.Str("DownloadUrl");
    t.releaseUrl = j.Str("ReleaseUrl");
    if (t.version.empty() || t.filename.empty() || t.size == 0 || !IsValidSha256Lower(t.sha256)) {
        return std::nullopt;
    }
    return t;
}

JsonValue UpdateStatusSnapshot::ToJson() const {
    JsonValue j = JsonValue::Object();
    j.Set("Phase", static_cast<int64_t>(phase));
    if (target.has_value()) j.Set("Target", target->ToJson());
    if (downloadedBytes > 0) j.Set("DownloadedBytes", downloadedBytes);
    if (totalBytes > 0) j.Set("TotalBytes", totalBytes);
    if (!updatedFromVersion.empty()) j.Set("UpdatedFromVersion", updatedFromVersion);
    if (!error.empty()) j.Set("Error", error);
    return j;
}

UpdateStatusSnapshot UpdateStatusSnapshot::FromJson(const JsonValue& j) {
    UpdateStatusSnapshot s;
    s.phase = static_cast<UpdatePhase>(j.Field("Phase").AsInt(0));
    if (j.HasField("Target") && j.Field("Target").IsObject()) {
        s.target = UpdatePackageTarget::FromJson(j.Field("Target"));
    }
    if (j.Field("DownloadedBytes").IsNumber()) {
        int64_t v = j.Field("DownloadedBytes").AsInt64(0);
        if (v > 0) s.downloadedBytes = static_cast<uint64_t>(v);
    }
    if (j.Field("TotalBytes").IsNumber()) {
        int64_t v = j.Field("TotalBytes").AsInt64(0);
        if (v > 0) s.totalBytes = static_cast<uint64_t>(v);
    }
    s.updatedFromVersion = j.Str("UpdatedFromVersion");
    s.error = j.Str("Error");
    return s;
}

// ======================== Metadata & URLs ========================

const char* CurrentArchKey() noexcept {
#if defined(_M_ARM64)
    return "arm64";
#elif defined(_M_AMD64) || defined(_M_X64)
    return "x64";
#else
    return "unsupported";
#endif
}

const char* CurrentPackageFilename() noexcept {
#if defined(_M_ARM64)
    return kWindowsArm64Package;
#elif defined(_M_AMD64) || defined(_M_X64)
    return kWindowsX64Package;
#else
    return nullptr;
#endif
}

bool IsValidSha256Lower(std::string_view value) noexcept {
    if (value.size() != 64) return false;
    for (char c : value) {
        bool isDigit = (c >= '0' && c <= '9');
        bool isLowerHex = (c >= 'a' && c <= 'f');
        if (!isDigit && !isLowerHex) return false;
    }
    return true;
}

bool IsAllowedUpdateUrl(std::string_view url, bool allowLoopbackHttp) noexcept {
    std::string_view trimmed = TrimView(url);
    if (trimmed.empty() || trimmed.size() > 2048) return false;
    for (unsigned char c : trimmed) {
        if (c <= 0x20 || c == 0x7F) return false;
    }

    std::wstring wide = ToWide(trimmed);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wide.c_str(), static_cast<DWORD>(wide.size()), 0, &parts)) {
        return false;
    }
    if (parts.dwHostNameLength == 0) return false;
    if (parts.nScheme == INTERNET_SCHEME_HTTPS) return true;
    if (allowLoopbackHttp && parts.nScheme == INTERNET_SCHEME_HTTP) {
        std::string host = ToUtf8(std::wstring_view(parts.lpszHostName, parts.dwHostNameLength));
        return IsLoopbackHost(host);
    }
    return false;
}

bool HasDebugUpdateUrlOverride() noexcept {
    try {
        return !ReadEnvTrimmed(L"LUQRI_UPDATE_URL").empty();
    } catch (...) {
        return false;
    }
}

std::string ResolveManifestUrl(bool* outAllowLoopbackHttp) {
    std::string custom = ReadEnvTrimmed(L"LUQRI_UPDATE_URL");
    if (!custom.empty()) {
        if (outAllowLoopbackHttp) {
            *outAllowLoopbackHttp = IsAllowedUpdateUrl(custom, true) &&
                                    !StartsWithIgnoreCase(custom, "https://");
        }
        return custom;
    }
    if (outAllowLoopbackHttp) *outAllowLoopbackHttp = false;
    return kDefaultLatestJsonUrl;
}

std::string ReleaseTagUrl(std::string_view version) {
    return std::string(kRepositoryUrl) + "/releases/tag/v" + std::string(version);
}

std::string PackageDownloadUrl(std::string_view version,
                               std::string_view filename,
                               std::string_view repositoryBaseOverride) {
    std::string base;
    if (!repositoryBaseOverride.empty()) {
        base = std::string(TrimView(repositoryBaseOverride));
    } else if (auto envBase = ReadDebugBaseUrlOverride()) {
        base = std::move(*envBase);
    } else {
        base = kRepositoryUrl;
    }
    while (!base.empty() && base.back() == '/') {
        base.pop_back();
    }
    return base + "/releases/download/v" + std::string(version) + "/" + std::string(filename);
}

std::wstring FormatByteCount(uint64_t bytes) {
    wchar_t buf[64]{};
    constexpr double kKb = 1024.0;
    constexpr double kMb = 1024.0 * 1024.0;
    constexpr double kGb = 1024.0 * 1024.0 * 1024.0;
    double val = static_cast<double>(bytes);
    if (val >= kGb) {
        std::swprintf(buf, std::size(buf), L"%.1f GB", val / kGb);
    } else if (val >= kMb) {
        std::swprintf(buf, std::size(buf), L"%.1f MB", val / kMb);
    } else if (val >= kKb) {
        std::swprintf(buf, std::size(buf), L"%.0f KB", val / kKb);
    } else {
        std::swprintf(buf, std::size(buf), L"%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

// ======================== Manifest Parsing ========================

UpdateManifest ParseLatestManifestBytes(std::span<const uint8_t> bytes) {
    if (bytes.empty()) {
        throw AppError("更新清单内容为空。");
    }
    if (bytes.size() > kMaxManifestBytes) {
        throw AppError("更新清单体积超出限制。");
    }
    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) {
        throw AppError("更新清单不得包含 UTF-8 BOM。");
    }
    if (!IsValidUtf8Strict(bytes)) {
        throw AppError("更新清单不是有效的 UTF-8 编码。");
    }

    JsonValue root;
    try {
        root = JsonValue::Parse(bytes);
    } catch (const std::exception&) {
        throw AppError("更新清单 JSON 语法无效。");
    }

    if (!root.IsObject()) {
        throw AppError("更新清单根节点无效。");
    }

    const auto& topEntries = root.AsObject();
    if (topEntries.size() != 3) {
        throw AppError("更新清单字段数量不符合规范。");
    }

    const JsonValue* schemaVal = nullptr;
    const JsonValue* versionVal = nullptr;
    const JsonValue* packagesVal = nullptr;

    for (const auto& [key, val] : topEntries) {
        if (key == "schemaVersion") {
            if (schemaVal) throw AppError("更新清单包含重复字段。");
            schemaVal = &val;
        } else if (key == "version") {
            if (versionVal) throw AppError("更新清单包含重复字段。");
            versionVal = &val;
        } else if (key == "packages") {
            if (packagesVal) throw AppError("更新清单包含重复字段。");
            packagesVal = &val;
        } else {
            throw AppError("更新清单包含未定义的额外字段。");
        }
    }

    if (!schemaVal || !schemaVal->IsNumber() ||
        schemaVal->RawNumber() != "2") {
        throw AppError("不支持的更新清单版本，请手动下载最新版本。");
    }

    if (!versionVal || !versionVal->IsString()) {
        throw AppError("更新清单版本号格式无效。");
    }
    auto parsedVersion = ReleaseVersion::Parse(versionVal->AsString());
    if (!parsedVersion) {
        throw AppError("更新清单版本号格式无效。");
    }

    if (!packagesVal || !packagesVal->IsObject()) {
        throw AppError("更新清单安装包列表无效。");
    }
    const auto& pkgEntries = packagesVal->AsObject();
    if (pkgEntries.size() != 3) {
        throw AppError("更新清单安装包列表不完整或包含额外字段。");
    }

    UpdateManifest manifest;
    manifest.schemaVersion = kSupportedManifestSchemaVersion;
    manifest.version = *parsedVersion;

    for (const auto& [pkgName, pkgVal] : pkgEntries) {
        if (pkgName != kMacOsArm64Package &&
            pkgName != kWindowsX64Package &&
            pkgName != kWindowsArm64Package) {
            throw AppError("更新清单包含未知安装包项。");
        }
        if (manifest.packages.contains(pkgName)) {
            throw AppError("更新清单包含重复的安装包项。");
        }
        if (!pkgVal.IsObject() || pkgVal.AsObject().size() != 2) {
            throw AppError("更新清单安装包字段不符合规范。");
        }

        const JsonValue* sizeVal = nullptr;
        const JsonValue* shaVal = nullptr;
        for (const auto& [fk, fv] : pkgVal.AsObject()) {
            if (fk == "size") {
                if (sizeVal) throw AppError("更新清单安装包包含重复字段。");
                sizeVal = &fv;
            } else if (fk == "sha256") {
                if (shaVal) throw AppError("更新清单安装包包含重复字段。");
                shaVal = &fv;
            } else {
                throw AppError("更新清单安装包包含额外字段。");
            }
        }

        if (!sizeVal || !sizeVal->IsNumber()) {
            throw AppError("更新清单安装包大小无效。");
        }
        auto parsedSize = ParseStrictPositiveUint64(sizeVal->RawNumber());
        if (!parsedSize) {
            throw AppError("更新清单安装包大小无效。");
        }

        if (!shaVal || !shaVal->IsString() || !IsValidSha256Lower(shaVal->AsString())) {
            throw AppError("更新清单 SHA-256 摘要格式无效。");
        }

        manifest.packages.emplace(pkgName, ManifestPackageEntry{*parsedSize, shaVal->AsString()});
    }

    if (manifest.packages.size() != 3) {
        throw AppError("更新清单缺少必需的安装包条目。");
    }
    return manifest;
}

UpdateCheckResult EvaluateManifestUpdate(const UpdateManifest& manifest,
                                         std::string_view currentVersion,
                                         const char* packageFilename,
                                         std::string_view repositoryBaseOverride,
                                         bool allowLoopbackHttp) {
    auto localVersion = ReleaseVersion::Parse(currentVersion);
    if (!localVersion) {
        throw AppError("当前应用版本号格式无效。");
    }

    UpdateCheckResult res;
    if (!(manifest.version > *localVersion)) {
        res.hasUpdate = false;
        return res;
    }

    if (!packageFilename || !IsKnownWindowsPackageFilename(packageFilename)) {
        throw AppError("当前设备架构不支持自动更新，请前往发布页手动下载。");
    }

    auto it = manifest.packages.find(packageFilename);
    if (it == manifest.packages.end()) {
        throw AppError("更新清单未提供当前架构的安装包。");
    }

    std::string versionStr = manifest.version.ToString();
    std::string downloadUrl = PackageDownloadUrl(versionStr, packageFilename, repositoryBaseOverride);
    if (!IsAllowedUpdateUrl(downloadUrl, allowLoopbackHttp)) {
        throw AppError("更新包下载地址无效（必须使用 HTTPS）。");
    }

    UpdatePackageTarget target;
    target.version = versionStr;
    target.filename = packageFilename;
    target.size = it->second.size;
    target.sha256 = it->second.sha256;
    target.downloadUrl = std::move(downloadUrl);
    target.releaseUrl = ReleaseTagUrl(versionStr);

    res.hasUpdate = true;
    res.target = std::move(target);
    return res;
}

UpdateCheckResult FetchLatestManifest(const HttpClient& http, const CancellationToken& token) {
    bool allowLoopback = false;
    std::string manifestUrl = ResolveManifestUrl(&allowLoopback);
    if (!IsAllowedUpdateUrl(manifestUrl, allowLoopback)) {
        throw AppError("更新清单地址必须使用 HTTPS。");
    }

    HttpRequest req;
    req.method = "GET";
    req.url = std::move(manifestUrl);
    req.timeoutMs = 15000;
    req.disallowInsecureRedirects = true;
    req.headers.emplace_back("Accept", "application/json");
    req.headers.emplace_back("Cache-Control", "no-cache");

    HttpResponse resp = http.Download(req, kMaxManifestBytes, nullptr, token);
    if (!resp.IsSuccess()) {
        throw NetworkError("更新服务器返回异常状态（HTTP " + std::to_string(resp.statusCode) + "）。");
    }
    if (!IsAllowedUpdateUrl(resp.finalUrl, allowLoopback)) {
        throw NetworkError("更新连接发生了非 HTTPS 重定向，已停止更新。");
    }

    UpdateManifest manifest = ParseLatestManifestBytes(resp.body);
    return EvaluateManifestUpdate(manifest, LUQRI_VERSION_STR, CurrentPackageFilename(),
                                  {}, allowLoopback);
}

// ======================== Download, Verify & Launch ========================

StagedUpdate DownloadAndVerifyInstaller(
    const HttpClient& http,
    const UpdatePackageTarget& target,
    const std::function<void(uint64_t downloaded, uint64_t total)>& onProgress,
    const std::function<void()>& onVerifying,
    const CancellationToken& token,
    const std::filesystem::path& updatesDirOverride) {
    token.ThrowIfCancelled();

    bool allowLoopback = HasDebugUpdateUrlOverride();
    if (!ReleaseVersion::Parse(target.version).has_value() ||
        !IsKnownWindowsPackageFilename(target.filename) ||
        target.size == 0 ||
        !IsValidSha256Lower(target.sha256) ||
        !IsAllowedUpdateUrl(target.downloadUrl, allowLoopback)) {
        throw AppError("更新目标参数无效，已停止更新。");
    }

    std::filesystem::path updatesDir = ResolveUpdatesDir(updatesDirOverride);
    std::error_code ec;
    std::filesystem::create_directories(updatesDir, ec);

    std::filesystem::path partPath =
        updatesDir / ToWide(target.filename + "." + RandomHex(6) + ".part");
    std::filesystem::path stageDir;
    bool promoted = false;

    struct CleanupGuard {
        const std::filesystem::path& part;
        const std::filesystem::path& stage;
        bool& done;
        ~CleanupGuard() {
            if (!done) {
                DeleteFileW(part.c_str());
                if (!stage.empty()) {
                    std::error_code ignore;
                    std::filesystem::remove_all(stage, ignore);
                }
            }
        }
    } cleanup{partPath, stageDir, promoted};

    if (onProgress) {
        onProgress(0, target.size);
    }

    HttpRequest req;
    req.method = "GET";
    req.url = target.downloadUrl;
    req.timeoutMs = 120000;
    req.disallowInsecureRedirects = true;
    req.headers.emplace_back("Cache-Control", "no-cache");

    HttpResponse resp = http.DownloadToFile(
        req,
        partPath,
        target.size,
        [&](uint64_t downloaded, uint64_t) {
            if (onProgress) {
                onProgress(std::min(downloaded, target.size), target.size);
            }
        },
        token);

    if (!resp.IsSuccess()) {
        throw NetworkError("更新服务器返回异常状态（HTTP " + std::to_string(resp.statusCode) + "）。");
    }
    if (!IsAllowedUpdateUrl(resp.finalUrl, allowLoopback)) {
        throw NetworkError("更新连接发生了非 HTTPS 重定向，已停止更新。");
    }
    if (resp.contentLength > 0 && resp.contentLength != target.size) {
        throw AppError("下载的安装包大小与清单不符，已清理临时文件。");
    }

    token.ThrowIfCancelled();
    if (onVerifying) {
        onVerifying();
    }

    VerifyInstallerFileMatchesTarget(partPath, target, token);
    token.ThrowIfCancelled();

    stageDir = updatesDir / ToWide("stage-" + target.version + "-" + RandomHex(4));
    std::filesystem::create_directories(stageDir, ec);
    std::filesystem::path finalPath = stageDir / ToWide(target.filename);
    if (!MoveFileExW(partPath.c_str(), finalPath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        throw AppError("无法保存已校验的安装包。");
    }

    promoted = true;
    return StagedUpdate{target, std::move(finalPath), std::move(stageDir)};
}

void LaunchVerifiedInstaller(const StagedUpdate& staged) {
    std::filesystem::path currentDir = ExecutableDirectory();
    if (currentDir.empty()) {
        throw AppError("无法定位当前运行的 Luqri 安装目录。");
    }
    if (GetFileAttributesW(staged.installerPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        throw AppError("未找到已就绪的更新安装程序。");
    }

    try {
        VerifyInstallerFileMatchesTarget(staged.installerPath, staged.target, {});
    } catch (...) {
        if (!staged.stagingDirectory.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(staged.stagingDirectory, ec);
        }
        throw;
    }

    std::wstring cleanDir = currentDir.wstring();
    while (cleanDir.size() > 3 && (cleanDir.back() == L'\\' || cleanDir.back() == L'/')) {
        cleanDir.pop_back();
    }

    std::wstring params = L"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS "
                          L"/DIR=\"" + cleanDir + L"\" /LUQRI_HOTUPDATE=1 /LUQRI_NOTIFY_UPDATED=1";

    RecordPendingUpdate(LUQRI_VERSION_STR, staged.target.version);

    bool writable = IsDirectoryWritable(currentDir);
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC;
    sei.lpVerb = writable ? L"open" : L"runas";
    sei.lpFile = staged.installerPath.c_str();
    sei.lpParameters = params.c_str();
    sei.lpDirectory = cleanDir.c_str();
    sei.nShow = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&sei)) {
        DWORD err = GetLastError();
        ClearPendingUpdate();
        if (!staged.stagingDirectory.empty()) {
            std::error_code ec;
            std::filesystem::remove_all(staged.stagingDirectory, ec);
        }
        if (err == ERROR_CANCELLED) {
            throw AppError("已取消管理员权限授权，更新未执行。");
        }
        throw AppError("无法启动更新安装程序（错误码 " + std::to_string(err) + "）。");
    }
}

// ======================== Pending Update & Cleanup ========================

void RecordPendingUpdate(std::string_view fromVersion,
                         std::string_view targetVersion,
                         int64_t nowUnix,
                         const std::filesystem::path& dataDirOverride) {
    try {
        JsonValue j = JsonValue::Object();
        j.Set("fromVersion", fromVersion);
        j.Set("targetVersion", targetVersion);
        j.Set("createdAt", nowUnix);
        WriteFileAtomically(ResolveDataDir(dataDirOverride) / kPendingUpdateFileName, j.Dump());
    } catch (...) {
    }
}

void ClearPendingUpdate(const std::filesystem::path& dataDirOverride) noexcept {
    try {
        std::filesystem::path path = ResolveDataDir(dataDirOverride) / kPendingUpdateFileName;
        DeleteFileW(path.c_str());
    } catch (...) {
    }
}

void CleanupUpdateDirectory(const std::filesystem::path& updatesDirOverride) noexcept {
    try {
        std::filesystem::path updatesDir = ResolveUpdatesDir(updatesDirOverride);
        std::error_code ec;
        if (!std::filesystem::exists(updatesDir, ec)) return;
        for (const auto& entry : std::filesystem::directory_iterator(updatesDir, ec)) {
            std::error_code itemEc;
            std::filesystem::remove_all(entry.path(), itemEc);
        }
    } catch (...) {
    }
}

UpdateStatusSnapshot EvaluateStartupUpdateStatus(std::string_view currentVersion,
                                                 int64_t nowUnix,
                                                 const std::filesystem::path& dataDirOverride) noexcept {
    UpdateStatusSnapshot status;
    status.phase = UpdatePhase::Idle;

    try {
        if (dataDirOverride.empty()) {
            std::filesystem::path exe = ExecutablePath();
            if (!exe.empty()) {
                std::filesystem::path oldExe = exe;
                oldExe += L".old";
                std::filesystem::path newTmp = exe;
                newTmp += L".new";
                for (int attempt = 0; attempt < 5; ++attempt) {
                    bool oldGone = (GetFileAttributesW(oldExe.c_str()) == INVALID_FILE_ATTRIBUTES) ||
                                   (DeleteFileW(oldExe.c_str()) != FALSE);
                    bool newGone = (GetFileAttributesW(newTmp.c_str()) == INVALID_FILE_ATTRIBUTES) ||
                                   (DeleteFileW(newTmp.c_str()) != FALSE);
                    if (oldGone && newGone) break;
                    Sleep(80);
                }
            }
        }

        std::filesystem::path dataDir = ResolveDataDir(dataDirOverride);
        CleanupUpdateDirectory(dataDir / L"updates");

        std::filesystem::path pendingPath = dataDir / kPendingUpdateFileName;
        auto bytes = TryReadFileBytes(pendingPath);
        if (!bytes) return status;

        JsonValue root = JsonValue::Parse(*bytes);
        if (!root.IsObject()) {
            ClearPendingUpdate(dataDirOverride);
            return status;
        }

        std::string fromStr = root.Str("fromVersion");
        std::string targetStr = root.Str("targetVersion");
        int64_t createdAt = root.Field("createdAt").AsInt64(0);

        auto running = ReleaseVersion::Parse(currentVersion);
        auto fromVer = ReleaseVersion::Parse(fromStr);
        auto targetVer = ReleaseVersion::Parse(targetStr);
        if (!running || !fromVer || !targetVer || createdAt <= 0) {
            ClearPendingUpdate(dataDirOverride);
            return status;
        }

        if (*running >= *targetVer && *running > *fromVer) {
            ClearPendingUpdate(dataDirOverride);
            status.phase = UpdatePhase::Updated;
            status.updatedFromVersion = std::move(fromStr);
            return status;
        }

        if (nowUnix - createdAt > kPendingUpdateTtlSeconds) {
            ClearPendingUpdate(dataDirOverride);
        }
    } catch (...) {
        ClearPendingUpdate(dataDirOverride);
    }

    return status;
}

} // namespace luqri
