#pragma once

#include "common.hpp"
#include "crypto_http.hpp"
#include "json.hpp"

#include <compare>

namespace luqri {

inline constexpr const char* kRepositoryUrl =
    "https://github.com/TermiQue/luqri";
inline constexpr const char* kDefaultLatestJsonUrl =
    "https://github.com/TermiQue/luqri/releases/latest/download/latest.json";
inline constexpr const char* kDefaultReleasePageUrl =
    "https://github.com/TermiQue/luqri/releases/latest";

inline constexpr int kSupportedManifestSchemaVersion = 2;
inline constexpr size_t kMaxManifestBytes = 256 * 1024;

inline constexpr const char* kMacOsArm64Package = "Luqri-macOS-arm64.dmg";
inline constexpr const char* kWindowsX64Package = "Luqri-Setup-Windows-x64.exe";
inline constexpr const char* kWindowsArm64Package = "Luqri-Setup-Windows-arm64.exe";

enum class UpdatePhase : int {
    Idle = 0,
    Checking = 1,
    UpToDate = 2,
    Available = 3,
    Downloading = 4,
    Verifying = 5,
    Applying = 6,
    Updated = 7,
    Failed = 8
};

struct ReleaseVersion {
    uint32_t major = 0;
    uint32_t minor = 0;
    uint32_t patch = 0;

    auto operator<=>(const ReleaseVersion&) const noexcept = default;
    bool operator==(const ReleaseVersion&) const noexcept = default;

    [[nodiscard]] std::string ToString() const {
        return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
    }

    // Strict `major.minor.patch`: decimal non-negative integers, no leading zeros except `0`,
    // no `v` prefix, no whitespace, no prerelease or build metadata.
    [[nodiscard]] static std::optional<ReleaseVersion> Parse(std::string_view raw) noexcept;
};

struct ManifestPackageEntry {
    uint64_t size = 0;
    std::string sha256; // exact 64 lowercase hex characters
};

struct UpdateManifest {
    int schemaVersion = kSupportedManifestSchemaVersion;
    ReleaseVersion version{};
    std::unordered_map<std::string, ManifestPackageEntry> packages;
};

struct UpdatePackageTarget {
    std::string version;
    std::string filename;
    uint64_t size = 0;
    std::string sha256;
    std::string downloadUrl;
    std::string releaseUrl;

    bool operator==(const UpdatePackageTarget&) const noexcept = default;

    [[nodiscard]] JsonValue ToJson() const;
    static std::optional<UpdatePackageTarget> FromJson(const JsonValue& j);
};

struct UpdateCheckResult {
    bool hasUpdate = false;
    std::optional<UpdatePackageTarget> target;
};

struct StagedUpdate {
    UpdatePackageTarget target;
    std::filesystem::path installerPath;
    std::filesystem::path stagingDirectory;
};

struct UpdateStatusSnapshot {
    UpdatePhase phase = UpdatePhase::Idle;
    std::optional<UpdatePackageTarget> target;
    uint64_t downloadedBytes = 0;
    uint64_t totalBytes = 0;
    std::string updatedFromVersion;
    std::string error;

    [[nodiscard]] std::string LatestVersion() const {
        return target ? target->version : std::string{};
    }
    [[nodiscard]] bool HasActiveNotice() const noexcept {
        return phase == UpdatePhase::Available ||
               phase == UpdatePhase::Downloading ||
               phase == UpdatePhase::Verifying ||
               phase == UpdatePhase::Applying;
    }
    [[nodiscard]] bool IsBusy() const noexcept {
        return phase == UpdatePhase::Checking ||
               phase == UpdatePhase::Downloading ||
               phase == UpdatePhase::Verifying ||
               phase == UpdatePhase::Applying;
    }
    [[nodiscard]] int ProgressPercent() const noexcept {
        if (totalBytes == 0) return -1;
        uint64_t clamped = std::min(downloadedBytes, totalBytes);
        return static_cast<int>((clamped * 100ULL) / totalBytes);
    }
    [[nodiscard]] std::string ResolvedReleaseUrl() const {
        if (target && !target->releaseUrl.empty()) {
            return target->releaseUrl;
        }
        return kDefaultReleasePageUrl;
    }

    [[nodiscard]] JsonValue ToJson() const;
    static UpdateStatusSnapshot FromJson(const JsonValue& j);
};

[[nodiscard]] const char* CurrentArchKey() noexcept;
[[nodiscard]] const char* CurrentPackageFilename() noexcept;
[[nodiscard]] bool IsValidSha256Lower(std::string_view value) noexcept;
[[nodiscard]] bool IsAllowedUpdateUrl(std::string_view url, bool allowLoopbackHttp) noexcept;
[[nodiscard]] bool HasDebugUpdateUrlOverride() noexcept;
[[nodiscard]] std::string ResolveManifestUrl(bool* outAllowLoopbackHttp = nullptr);
[[nodiscard]] std::string ReleaseTagUrl(std::string_view version);
[[nodiscard]] std::string PackageDownloadUrl(std::string_view version,
                                             std::string_view filename,
                                             std::string_view repositoryBaseOverride = {});
[[nodiscard]] std::wstring FormatByteCount(uint64_t bytes);

// Strictly validates UTF-8 without BOM, schemaVersion == 2, exact fields, and no duplicate keys.
[[nodiscard]] UpdateManifest ParseLatestManifestBytes(std::span<const uint8_t> bytes);

[[nodiscard]] UpdateCheckResult EvaluateManifestUpdate(const UpdateManifest& manifest,
                                                       std::string_view currentVersion,
                                                       const char* packageFilename,
                                                       std::string_view repositoryBaseOverride = {},
                                                       bool allowLoopbackHttp = false);

[[nodiscard]] UpdateCheckResult FetchLatestManifest(const HttpClient& http,
                                                    const CancellationToken& token = {});

// Streams the pinned installer package to a temporary `.part` file, verifies exact size,
// SHA-256 digest, and PE header, then promotes it into a staging directory.
// Cleans up temporary files automatically on cancellation or failure.
[[nodiscard]] StagedUpdate DownloadAndVerifyInstaller(
    const HttpClient& http,
    const UpdatePackageTarget& target,
    const std::function<void(uint64_t downloaded, uint64_t total)>& onProgress = nullptr,
    const std::function<void()>& onVerifying = nullptr,
    const CancellationToken& token = {},
    const std::filesystem::path& updatesDirOverride = {});

// Re-verifies the staged installer, records pending_update.json, and launches Setup.
// Throws AppError on failure (after clearing pending_update.json and staging dir).
// On success, the caller must exit the current process immediately.
void LaunchVerifiedInstaller(const StagedUpdate& staged);

// Pending-update record persistence for post-restart version verification.
void RecordPendingUpdate(std::string_view fromVersion,
                         std::string_view targetVersion,
                         int64_t nowUnix = NowUnixSeconds(),
                         const std::filesystem::path& dataDirOverride = {});
void ClearPendingUpdate(const std::filesystem::path& dataDirOverride = {}) noexcept;

// Cleans up leftover temporary update artifacts and checks whether the running version
// matches a verified completed upgrade.
[[nodiscard]] UpdateStatusSnapshot EvaluateStartupUpdateStatus(
    std::string_view currentVersion = LUQRI_VERSION_STR,
    int64_t nowUnix = NowUnixSeconds(),
    const std::filesystem::path& dataDirOverride = {}) noexcept;

void CleanupUpdateDirectory(const std::filesystem::path& updatesDirOverride = {}) noexcept;

} // namespace luqri
