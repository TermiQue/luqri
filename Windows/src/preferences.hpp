#pragma once

#include "common.hpp"
#include "json.hpp"

namespace luqri {

enum class Command : uint32_t {
    Translate = 1,
    Recognize = 2,
    ScreenshotTranslate = 3,
    ImageTranslate = 4
};

enum class ImageTranslateMode : int {
    Stitched = 0, // 本地拼接（OCR + 翻译 + 原图重绘）
    Native   = 1  // 云端原生图片翻译
};

enum class UsageKind : int {
    Translation      = 0,
    Ocr              = 1,
    ImageTranslation = 2
};

enum class CapabilityState : int {
    Unknown  = 0,
    Enabled  = 1,
    Disabled = 2
};

struct CapabilityCheckItem {
    CapabilityState service = CapabilityState::Unknown;
    CapabilityState usage   = CapabilityState::Unknown;
    std::string detail;
    std::optional<double> used;
    std::optional<int64_t> checkedAt;
    std::optional<std::string> note;

    [[nodiscard]] JsonValue ToJson() const;
    static CapabilityCheckItem FromJson(const JsonValue& j);
};

struct ProviderCapabilities {
    CapabilityCheckItem textTranslate;
    CapabilityCheckItem ocr;
    CapabilityCheckItem imageTranslate;
    bool hasChecked = false;
    int64_t checkedAt = 0;

    [[nodiscard]] JsonValue ToJson() const;
    static ProviderCapabilities FromJson(const JsonValue& j);
};

enum class MouseShortcutButton : int {
    None = 0,
    Middle = 1,
    XButton1 = 2,
    XButton2 = 3
};

enum class CloudProvider : int {
    Volcengine = 0,
    Aliyun = 1,
    Bilibili = 2,
    Google = 3,
    Edge = 4,
    OpenAiCompatible = 5,
    WindowsOcr = 6
};

enum class SupplierKind : int {
    Bilibili = 0,
    OpenAiCompatible = 1,
    Google = 2,
    Edge = 3,
    Volcengine = 4,
    Aliyun = 5,
    WindowsOcr = 6
};

// Modifier bitmask matches Win32 RegisterHotKey (MOD_ALT=1, MOD_CONTROL=2, MOD_SHIFT=4, MOD_WIN=8).
constexpr uint32_t kModNone  = 0;
constexpr uint32_t kModAlt   = MOD_ALT;     // 1
constexpr uint32_t kModCtrl  = MOD_CONTROL; // 2
constexpr uint32_t kModShift = MOD_SHIFT;   // 4
constexpr uint32_t kModWin   = MOD_WIN;     // 8
constexpr uint32_t kModAll   = kModAlt | kModCtrl | kModShift | kModWin;

struct Shortcut {
    uint32_t modifiers = 0;
    uint32_t vk = 0; // Win32 Virtual-Key code (0 when pure modifier or mouse)
    bool doubleTap = false;
    MouseShortcutButton mouseButton = MouseShortcutButton::None;

    bool operator==(const Shortcut&) const noexcept = default;

    [[nodiscard]] bool IsMouse() const noexcept { return mouseButton != MouseShortcutButton::None; }
    [[nodiscard]] bool IsPureModifier() const noexcept { return !IsMouse() && vk == 0 && !doubleTap; }
    [[nodiscard]] bool UsesKeyboardHook() const noexcept { return !IsMouse() && (doubleTap || vk == 0); }
    [[nodiscard]] bool IsValid() const noexcept;

    [[nodiscard]] std::string ToString() const;
    [[nodiscard]] std::wstring ToWide() const { return luqri::ToWide(ToString()); }

    [[nodiscard]] JsonValue ToJson() const;
    static Shortcut FromJson(const JsonValue& j);

    static std::string ModifierLabel(uint32_t mods);
    static std::string KeyLabel(uint32_t vk);
    static bool IsModifierVk(uint32_t vk) noexcept;
    static bool IsStandaloneVk(uint32_t vk) noexcept;
    static bool IsReservedSingleCtrlShortcut(uint32_t mods, uint32_t vk) noexcept;
    static uint32_t NormalizeVk(uint32_t vk) noexcept;
};

struct CommandInfo {
    Command id;
    const char* title;
    Shortcut defaultShortcut;

    static std::span<const CommandInfo> All() noexcept;
    static const CommandInfo* Find(Command id) noexcept;
};

struct TranslationLanguage {
    const char* code;
    const char* title;

    [[nodiscard]] bool IsChinese() const noexcept {
        return std::strncmp(code, "zh", 2) == 0;
    }
    [[nodiscard]] std::string CloudCode() const {
        return std::strcmp(code, "zh-Hans") == 0 ? "zh" : code;
    }
    [[nodiscard]] std::string VoiceLocale() const {
        if (std::strcmp(code, "zh-Hans") == 0) return "zh-CN";
        if (std::strcmp(code, "zh-Hant") == 0) return "zh-TW";
        return code;
    }

    static std::span<const TranslationLanguage> All() noexcept;
    static const TranslationLanguage* Find(std::string_view code) noexcept;
    static const TranslationLanguage* Detect(std::string_view utf8Text);
    static const TranslationLanguage& TargetFor(std::string_view utf8Text, const TranslationLanguage* source);
};

struct Credentials {
    std::string accessKey;
    std::string secretKey;
};

struct SupplierConfig {
    static constexpr const char* kBilibiliId   = "bilibili";
    static constexpr const char* kWindowsOcrId = "windows-ocr";
    static constexpr const char* kGoogleId     = "google";
    static constexpr const char* kEdgeId       = "edge";
    static constexpr const char* kVolcengineId = "volcengine";
    static constexpr const char* kAliyunId     = "aliyun";

    std::string id;
    SupplierKind kind = SupplierKind::Bilibili;
    std::string name;
    std::string baseUrl;
    std::string model;
    bool allowKeyless = false;
    std::string userAgent;
    ProviderCapabilities capabilities;

    [[nodiscard]] bool IsBuiltInDefault() const noexcept {
        return kind == SupplierKind::Bilibili || kind == SupplierKind::WindowsOcr;
    }
    [[nodiscard]] bool CanDelete() const noexcept {
        return !IsBuiltInDefault();
    }
    [[nodiscard]] bool IsExpandable() const noexcept {
        return !IsBuiltInDefault();
    }
    [[nodiscard]] bool IsOpenAiLike() const noexcept {
        return kind == SupplierKind::Bilibili || kind == SupplierKind::OpenAiCompatible;
    }
    [[nodiscard]] bool SupportsTextTranslation() const noexcept {
        return kind != SupplierKind::WindowsOcr;
    }
    [[nodiscard]] bool SupportsOcr() const noexcept {
        return kind == SupplierKind::WindowsOcr ||
               kind == SupplierKind::Volcengine ||
               kind == SupplierKind::Aliyun;
    }
    [[nodiscard]] bool SupportsImageTranslation() const noexcept {
        return kind == SupplierKind::Volcengine || kind == SupplierKind::Aliyun;
    }
    [[nodiscard]] bool IsTextTranslationEnabled() const noexcept {
        if (!SupportsTextTranslation()) return false;
        if (HasQuota() && capabilities.hasChecked &&
            capabilities.textTranslate.service == CapabilityState::Disabled) {
            return false;
        }
        return true;
    }
    [[nodiscard]] bool IsOcrEnabled() const noexcept {
        if (!SupportsOcr()) return false;
        if (HasQuota() && capabilities.hasChecked &&
            capabilities.ocr.service == CapabilityState::Disabled) {
            return false;
        }
        return true;
    }
    [[nodiscard]] bool IsImageTranslationEnabled() const noexcept {
        if (!SupportsImageTranslation()) return false;
        if (HasQuota() && capabilities.hasChecked &&
            capabilities.imageTranslate.service == CapabilityState::Disabled) {
            return false;
        }
        return true;
    }
    [[nodiscard]] bool HasQuota() const noexcept {
        return kind == SupplierKind::Volcengine || kind == SupplierKind::Aliyun;
    }
    [[nodiscard]] std::optional<CloudProvider> OcrCloudProvider() const noexcept {
        if (kind == SupplierKind::WindowsOcr) return CloudProvider::WindowsOcr;
        if (kind == SupplierKind::Volcengine) return CloudProvider::Volcengine;
        if (kind == SupplierKind::Aliyun) return CloudProvider::Aliyun;
        return std::nullopt;
    }
    [[nodiscard]] std::optional<CloudProvider> MeteredProvider() const noexcept {
        if (kind == SupplierKind::Volcengine) return CloudProvider::Volcengine;
        if (kind == SupplierKind::Aliyun) return CloudProvider::Aliyun;
        return std::nullopt;
    }
    [[nodiscard]] int IconResourceId() const noexcept;
    [[nodiscard]] std::string DisplayName() const;

    static std::string DefaultName(SupplierKind kind);
    static SupplierConfig CreateDefaultBilibili();
    static SupplierConfig CreateDefaultWindowsOcr();
    static SupplierConfig Create(SupplierKind kind, std::string_view customName = {});

    [[nodiscard]] JsonValue ToJson() const;
    static SupplierConfig FromJson(const JsonValue& j);
};

std::string CloudProviderName(CloudProvider provider);

class Preferences {
public:
    std::string source; // empty = auto detect
    std::string target; // empty = auto select
    bool lightweightMode = false;
    bool autoCheckUpdates = true;
    std::vector<SupplierConfig> suppliers;
    std::vector<std::string> enabledTranslationIds;
    CloudProvider ocrProvider = CloudProvider::WindowsOcr;
    ImageTranslateMode imageTranslateMode = ImageTranslateMode::Stitched;
    CloudProvider imageTranslateProvider = CloudProvider::Aliyun;
    bool imageTranslateShowOriginal = false;
    CloudProvider imageStitchOcrProvider = CloudProvider::WindowsOcr;
    std::string imageStitchTranslationId; // empty = auto pick first enabled/configured supplier
    std::unordered_map<Command, Shortcut> bindings;

    static Preferences CreateDefault();
    static Preferences Load();
    void Save() const;
    void EnsureBuiltInSuppliers();

    [[nodiscard]] Shortcut Binding(const CommandInfo& cmd) const;
    [[nodiscard]] const SupplierConfig* FindSupplier(std::string_view id) const noexcept;
    [[nodiscard]] SupplierConfig* FindSupplierMut(std::string_view id) noexcept;
    [[nodiscard]] const SupplierConfig* FindSupplier(CloudProvider provider) const noexcept;

    [[nodiscard]] bool UsesTranslation(std::string_view supplierId) const noexcept;
    [[nodiscard]] static bool IsSupplierConfigured(const SupplierConfig& supplier) noexcept;
    [[nodiscard]] std::vector<SupplierConfig> ConfiguredTranslationSuppliers() const;
    [[nodiscard]] std::vector<SupplierConfig> EnabledTranslationSuppliers() const;
    [[nodiscard]] std::vector<CloudProvider> AvailableOcrProviders() const;
    [[nodiscard]] std::optional<CloudProvider> ActiveOcrProvider() const;
    [[nodiscard]] std::vector<CloudProvider> AvailableImageTranslateProviders() const;
    [[nodiscard]] std::optional<CloudProvider> ActiveImageTranslateProvider() const;
    [[nodiscard]] CloudProvider ActiveImageStitchOcrProvider() const;
    [[nodiscard]] std::optional<SupplierConfig> ActiveImageStitchTranslationSupplier() const;

    static Credentials RequireCredentials(CloudProvider provider);
    static std::optional<Credentials> ReadCredentials(CloudProvider provider);
    static bool HasStoredCredentials(CloudProvider provider) noexcept;
    static void SaveCredentials(CloudProvider provider, const Credentials& creds);
    static void RemoveCredentials(CloudProvider provider);

    static std::optional<std::string> ReadSupplierApiKey(std::string_view supplierId);
    static bool HasStoredSupplierApiKey(std::string_view supplierId) noexcept;
    static void SaveSupplierApiKey(std::string_view supplierId, std::string_view apiKey);
    static void RemoveSupplierApiKey(std::string_view supplierId);

    static std::filesystem::path QuotaPath(std::string_view fileName);
};

namespace StartupRegistration {
    inline constexpr const wchar_t* kArgument = L"--startup";
    std::filesystem::path ShortcutPath();
    bool IsConfigured();
    void SetConfigured(bool enabled);
    void ReconcileOnLaunch() noexcept;
}

} // namespace luqri
