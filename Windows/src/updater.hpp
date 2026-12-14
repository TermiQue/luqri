#pragma once

#include "common.hpp"
#include "crypto_http.hpp"
#include "json.hpp"

namespace luqri {

inline constexpr const char* kDefaultLatestJsonUrl =
    "https://github.com/TermiQue/luqri/releases/latest/download/latest.json";
inline constexpr const char* kDefaultReleasePageUrl =
    "https://github.com/TermiQue/luqri/releases/latest";

enum class UpdatePhase : int {
    Idle = 0,
    Checking = 1,
    UpToDate = 2,
    Available = 3,
    Downloading = 4,
    Verifying = 5,
    ReadyToApply = 6,
    Applying = 7,
    Failed = 8
};

struct UpdateAsset {
    std::string url;
    std::string sha256; // 64 lowercase hex chars
    uint64_t size = 0;  // 0 = unspecified
};

struct UpdateManifest {
    int schemaVersion = 1;
    std::string version;
    std::string tag;
    std::string publishedAt;
    std::string releaseUrl;
    std::string notes;
    std::string minSupportedVersion;
    UpdateAsset asset;
    bool requiresManualUpgrade = false;
};

struct UpdateCheckResult {
    bool hasUpdate = false;
    UpdateManifest manifest;
};

struct StagedUpdate {
    std::string version;
    AppEdition edition = AppEdition::Portable;
    std::filesystem::path primaryPath;      // Extracted Luqri.exe (Portable) or Luqri-Setup-*.exe (Installed)
    std::filesystem::path licensePath;      // Optional extracted Lucide-LICENSE.txt (Portable)
    std::filesystem::path stagingDirectory; // Temp staging directory for cleanup
};

struct UpdateStatusSnapshot {
    UpdatePhase phase = UpdatePhase::Idle;
    std::string latestVersion;
    std::string releaseUrl;
    std::string notes;
    int progressPercent = -1; // -1 = indeterminate, 0..100 = percentage
    bool manualUpgradeRequired = false;
    std::string error;

    [[nodiscard]] JsonValue ToJson() const;
    static UpdateStatusSnapshot FromJson(const JsonValue& j);
};

[[nodiscard]] const char* CurrentArchKey() noexcept;
[[nodiscard]] const char* EditionManifestKey(AppEdition edition) noexcept;
[[nodiscard]] const wchar_t* EditionDisplayTitle(AppEdition edition) noexcept;

// Semantic Version 2.0.0 comparison (< 0 if a < b, 0 if equal, > 0 if a > b).
[[nodiscard]] int CompareVersionStrings(std::string_view a, std::string_view b) noexcept;

[[nodiscard]] std::string ResolveManifestUrl(bool* outAllowLoopbackHttp = nullptr);

[[nodiscard]] UpdateManifest ParseLatestManifest(const JsonValue& root,
                                                 AppEdition edition,
                                                 std::string_view currentVersion,
                                                 bool allowLoopbackHttp = false);

[[nodiscard]] UpdateCheckResult FetchLatestManifest(const HttpClient& http,
                                                    AppEdition edition,
                                                    const CancellationToken& token = {});

[[nodiscard]] std::optional<std::vector<uint8_t>> TryExtractFileFromZip(
    std::span<const uint8_t> zipBytes,
    std::string_view fileNameCaseInsensitive,
    size_t maxUncompressedBytes = 96 * 1024 * 1024);

[[nodiscard]] StagedUpdate DownloadAndStageUpdate(
    const HttpClient& http,
    const UpdateManifest& manifest,
    AppEdition edition,
    const std::function<void(UpdatePhase phase, int percent)>& onProgress = nullptr,
    const CancellationToken& token = {});

// Performs atomic in-place PE swap + relaunch (Portable) or launches silent Inno Setup upgrade (Installed).
// Throws AppError on failure; on success, the caller must exit the current process immediately.
void ApplyStagedUpdateAndLaunch(const StagedUpdate& staged, bool notifyUpdatedAfterRestart);

// Deletes leftover Luqri.exe.old / .new and obsolete cached update files on process startup.
void CleanupUpdateArtifactsOnStartup() noexcept;

} // namespace luqri
