#include "preferences.hpp"
#include "crypto_http.hpp"
#include "resources.hpp"

#include <bit>
#include <objidl.h>
#include <shlobj.h>
#include <shobjidl.h>

namespace luqri {

namespace {

uint32_t WpfKeyToVk(int wpfKey) noexcept {
    if (wpfKey >= 34 && wpfKey <= 43) return static_cast<uint32_t>('0' + (wpfKey - 34));
    if (wpfKey >= 44 && wpfKey <= 69) return static_cast<uint32_t>('A' + (wpfKey - 44));
    if (wpfKey >= 74 && wpfKey <= 83) return static_cast<uint32_t>(VK_NUMPAD0 + (wpfKey - 74));
    if (wpfKey >= 90 && wpfKey <= 113) return static_cast<uint32_t>(VK_F1 + (wpfKey - 90));
    if (wpfKey >= 122 && wpfKey <= 139) return static_cast<uint32_t>(VK_BROWSER_BACK + (wpfKey - 122));
    switch (wpfKey) {
        case 1:   return VK_CANCEL;
        case 2:   return VK_BACK;
        case 3:   return VK_TAB;
        case 5:   return VK_CLEAR;
        case 6:   return VK_RETURN;
        case 7:   return VK_PAUSE;
        case 8:   return VK_CAPITAL;
        case 13:  return VK_ESCAPE;
        case 18:  return VK_SPACE;
        case 19:  return VK_PRIOR;
        case 20:  return VK_NEXT;
        case 21:  return VK_END;
        case 22:  return VK_HOME;
        case 23:  return VK_LEFT;
        case 24:  return VK_UP;
        case 25:  return VK_RIGHT;
        case 26:  return VK_DOWN;
        case 30:  return VK_SNAPSHOT;
        case 31:  return VK_INSERT;
        case 32:  return VK_DELETE;
        case 72:  return VK_APPS;
        case 84:  return VK_MULTIPLY;
        case 85:  return VK_ADD;
        case 86:  return VK_SEPARATOR;
        case 87:  return VK_SUBTRACT;
        case 88:  return VK_DECIMAL;
        case 89:  return VK_DIVIDE;
        case 114: return VK_NUMLOCK;
        case 115: return VK_SCROLL;
        case 140: return VK_OEM_1;
        case 141: return VK_OEM_PLUS;
        case 142: return VK_OEM_COMMA;
        case 143: return VK_OEM_MINUS;
        case 144: return VK_OEM_PERIOD;
        case 145: return VK_OEM_2;
        case 146: return VK_OEM_3;
        case 149: return VK_OEM_4;
        case 150: return VK_OEM_5;
        case 151: return VK_OEM_6;
        case 152: return VK_OEM_7;
        case 153: return VK_OEM_8;
        case 154: return VK_OEM_102;
        default:  return 0;
    }
}

// Dynamic ELS (elscore.dll) language detection matching LanguageDetection.cs
#pragma pack(push, 8)
struct ElsEnumOptions {
    size_t size;
    PCWSTR category;
    PCWSTR inputLanguage;
    PCWSTR outputLanguage;
    PCWSTR inputScript;
    PCWSTR outputScript;
    PCWSTR inputContentType;
    PCWSTR outputContentType;
    GUID* guid;
    DWORD flags;
};

struct ElsDataRange {
    DWORD startIndex;
    DWORD endIndex;
    PWSTR description;
    DWORD descriptionLength;
    PVOID data;
    DWORD dataSize;
    PCWSTR contentType;
    PWSTR* actionIds;
    DWORD actionsCount;
    PWSTR* actionDisplayNames;
};

struct ElsPropertyBag {
    size_t size;
    ElsDataRange* rgDataRanges;
    DWORD dataRangesCount;
    PVOID serviceData;
    DWORD serviceDataSize;
    PVOID callerData;
    DWORD callerDataSize;
    PVOID context;
};
#pragma pack(pop)

std::string DetectWithEls(std::wstring_view sample) {
    if (sample.empty()) return {};
    static HMODULE elsMod = LoadLibraryW(L"elscore.dll");
    if (!elsMod) return {};

    using FnGetServices = HRESULT(WINAPI*)(ElsEnumOptions*, void**, DWORD*);
    using FnFreeServices = HRESULT(WINAPI*)(void*);
    using FnRecognize = HRESULT(WINAPI*)(void*, PCWSTR, DWORD, DWORD, void*, ElsPropertyBag*);
    using FnFreeBag = HRESULT(WINAPI*)(ElsPropertyBag*);

    static auto getServices = reinterpret_cast<FnGetServices>(GetProcAddress(elsMod, "MappingGetServices"));
    static auto freeServices = reinterpret_cast<FnFreeServices>(GetProcAddress(elsMod, "MappingFreeServices"));
    static auto recognize = reinterpret_cast<FnRecognize>(GetProcAddress(elsMod, "MappingRecognizeText"));
    static auto freeBag = reinterpret_cast<FnFreeBag>(GetProcAddress(elsMod, "MappingFreePropertyBag"));
    if (!getServices || !freeServices || !recognize || !freeBag) return {};

    ElsEnumOptions opts{};
    opts.size = sizeof(opts);
    opts.category = L"Language Detection";
    void* services = nullptr;
    DWORD count = 0;
    if (FAILED(getServices(&opts, &services, &count)) || !services) return {};

    std::string detected;
    if (count > 0) {
        ElsPropertyBag bag{};
        bag.size = sizeof(bag);
        if (SUCCEEDED(recognize(services, sample.data(), static_cast<DWORD>(sample.size()), 0, nullptr, &bag))) {
            if (bag.dataRangesCount > 0 && bag.rgDataRanges && bag.rgDataRanges[0].data) {
                const auto* langWide = static_cast<const wchar_t*>(bag.rgDataRanges[0].data);
                detected = ToUtf8(langWide);
            }
            freeBag(&bag);
        }
    }
    freeServices(services);
    return detected;
}

std::filesystem::path SettingsFilePath() {
    return AppDataDirectory() / L"settings.json";
}

std::filesystem::path CredentialsFilePath(CloudProvider provider) {
    return AppDataDirectory() / (provider == CloudProvider::Aliyun ? L"aliyun.bin" : L"volcengine.bin");
}

std::filesystem::path SupplierKeyFilePath(std::string_view supplierId) {
    std::string safe;
    safe.reserve(supplierId.size());
    for (char c : supplierId) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            safe.push_back(c);
        }
    }
    if (safe.empty()) safe = "default";
    return AppDataDirectory() / ToWide("key-" + safe + ".bin");
}

} // namespace

// ======================== Shortcut ========================

uint32_t Shortcut::NormalizeVk(uint32_t vk) noexcept {
    if (vk == VK_LCONTROL || vk == VK_RCONTROL) return VK_CONTROL;
    if (vk == VK_LMENU || vk == VK_RMENU) return VK_MENU;
    if (vk == VK_LSHIFT || vk == VK_RSHIFT) return VK_SHIFT;
    return vk;
}

bool Shortcut::IsModifierVk(uint32_t vk) noexcept {
    return vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
           vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
           vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
           vk == VK_LWIN || vk == VK_RWIN;
}

bool Shortcut::IsStandaloneVk(uint32_t vk) noexcept {
    if (vk >= VK_F1 && vk <= VK_F24) return true;
    if (vk >= VK_BROWSER_BACK && vk <= VK_LAUNCH_APP2) return true;
    return vk == VK_SNAPSHOT || vk == VK_SCROLL || vk == VK_PAUSE ||
           vk == VK_CANCEL || vk == VK_INSERT || vk == VK_APPS;
}

bool Shortcut::IsReservedSingleCtrlShortcut(uint32_t mods, uint32_t vk) noexcept {
    if (mods != kModCtrl) return false;
    return vk == VK_OEM_COMMA || vk == 'A' || vk == 'C' || vk == 'H' || vk == 'M' ||
           vk == 'Q' || vk == 'V' || vk == 'W' || vk == 'X' || vk == 'Y' || vk == 'Z' ||
           vk == VK_RETURN;
}

bool Shortcut::IsValid() const noexcept {
    if ((modifiers & ~kModAll) != 0) return false;

    if (IsMouse()) {
        if (vk != 0 || doubleTap) return false;
        if (mouseButton == MouseShortcutButton::Middle) return modifiers != 0;
        return mouseButton == MouseShortcutButton::XButton1 || mouseButton == MouseShortcutButton::XButton2;
    }

    if (vk == 0) {
        int count = std::popcount(modifiers);
        return doubleTap ? count >= 1 : count >= 2;
    }

    if (vk > 0xFE || vk == VK_ESCAPE || IsModifierVk(vk)) return false;

    if (doubleTap) {
        return modifiers != 0 || IsStandaloneVk(vk) || vk == VK_CAPITAL;
    }
    if (modifiers == 0) {
        return vk != VK_F12 && IsStandaloneVk(vk);
    }
    if (modifiers == kModShift && !IsStandaloneVk(vk)) {
        return false;
    }
    return !IsReservedSingleCtrlShortcut(modifiers, vk);
}

std::string Shortcut::ModifierLabel(uint32_t mods) {
    std::string out;
    auto append = [&](const char* part) {
        if (!out.empty()) out.push_back('+');
        out += part;
    };
    if (mods & kModCtrl)  append("Ctrl");
    if (mods & kModAlt)   append("Alt");
    if (mods & kModShift) append("Shift");
    if (mods & kModWin)   append("Win");
    return out;
}

std::string Shortcut::KeyLabel(uint32_t k) {
    if (k >= '0' && k <= '9') return std::string(1, static_cast<char>(k));
    if (k >= 'A' && k <= 'Z') return std::string(1, static_cast<char>(k));
    if (k >= VK_NUMPAD0 && k <= VK_NUMPAD9) return "Num" + std::to_string(k - VK_NUMPAD0);
    if (k >= VK_F1 && k <= VK_F24) return "F" + std::to_string(k - VK_F1 + 1);
    switch (k) {
        case VK_MULTIPLY:   return "Num*";
        case VK_ADD:        return "Num+";
        case VK_SUBTRACT:   return "Num-";
        case VK_DECIMAL:    return "Num.";
        case VK_DIVIDE:     return "Num/";
        case VK_OEM_3:      return "`";
        case VK_OEM_MINUS:  return "-";
        case VK_OEM_PLUS:   return "=";
        case VK_OEM_4:      return "[";
        case VK_OEM_6:      return "]";
        case VK_OEM_5:      return "\\";
        case VK_OEM_1:      return ";";
        case VK_OEM_7:      return "'";
        case VK_OEM_COMMA:  return ",";
        case VK_OEM_PERIOD: return ".";
        case VK_OEM_2:      return "/";
        case VK_SPACE:      return "Space";
        case VK_TAB:        return "Tab";
        case VK_RETURN:     return "Enter";
        case VK_BACK:       return "Backspace";
        case VK_DELETE:     return "Delete";
        case VK_INSERT:     return "Insert";
        case VK_HOME:       return "Home";
        case VK_END:        return "End";
        case VK_PRIOR:      return "PgUp";
        case VK_NEXT:       return "PgDn";
        case VK_LEFT:       return "Left";
        case VK_UP:         return "Up";
        case VK_RIGHT:      return "Right";
        case VK_DOWN:       return "Down";
        case VK_SNAPSHOT:   return "PrtSc";
        case VK_CAPITAL:    return "CapsLock";
        case VK_SCROLL:     return "ScrollLock";
        case VK_PAUSE:      return "Pause";
        case VK_NUMLOCK:    return "NumLock";
        case VK_APPS:       return "Apps";
        default: {
            UINT scan = MapVirtualKeyW(k, MAPVK_VK_TO_VSC);
            wchar_t name[32]{};
            if (scan != 0 && GetKeyNameTextW(static_cast<LONG>(scan << 16), name, 32) > 0) {
                return ToUtf8(name);
            }
            return "VK" + std::to_string(k);
        }
    }
}

std::string Shortcut::ToString() const {
    std::string out = ModifierLabel(modifiers);
    auto append = [&](std::string_view part) {
        if (part.empty()) return;
        if (!out.empty()) out.push_back('+');
        out += part;
    };
    if (IsMouse()) {
        switch (mouseButton) {
            case MouseShortcutButton::Middle:   append("鼠标中键"); break;
            case MouseShortcutButton::XButton1: append("鼠标侧键1"); break;
            case MouseShortcutButton::XButton2: append("鼠标侧键2"); break;
            default: break;
        }
    } else if (vk != 0) {
        append(KeyLabel(vk));
    }
    return doubleTap ? ("双击 " + out) : out;
}

JsonValue Shortcut::ToJson() const {
    JsonValue obj = JsonValue::Object();
    obj.Set("Modifiers", static_cast<int64_t>(modifiers));
    obj.Set("Vk", static_cast<int64_t>(vk));
    if (doubleTap) obj.Set("DoubleTap", true);
    if (mouseButton != MouseShortcutButton::None) {
        obj.Set("MouseButton", static_cast<int64_t>(mouseButton));
    }
    return obj;
}

Shortcut Shortcut::FromJson(const JsonValue& j) {
    Shortcut s;
    if (!j.IsObject()) return s;
    s.modifiers = static_cast<uint32_t>(j.Field("Modifiers").AsInt64(0));
    if (j.HasField("Vk")) {
        s.vk = static_cast<uint32_t>(j.Field("Vk").AsInt64(0));
    } else if (j.HasField("Key")) {
        s.vk = WpfKeyToVk(j.Field("Key").AsInt(0));
    }
    s.doubleTap = j.Field("DoubleTap").AsBool(false);
    s.mouseButton = static_cast<MouseShortcutButton>(j.Field("MouseButton").AsInt(0));
    return s;
}

// ======================== CommandInfo & TranslationLanguage ========================

std::span<const CommandInfo> CommandInfo::All() noexcept {
    static const CommandInfo kCommands[] = {
        {Command::Translate,           "划词翻译", {kModAlt, '1', false, MouseShortcutButton::None}},
        {Command::Recognize,           "OCR 识别", {kModAlt, '2', false, MouseShortcutButton::None}},
        {Command::ScreenshotTranslate, "OCR 翻译", {kModAlt, '3', false, MouseShortcutButton::None}},
    };
    return kCommands;
}

const CommandInfo* CommandInfo::Find(Command id) noexcept {
    for (const auto& cmd : All()) {
        if (cmd.id == id) return &cmd;
    }
    return nullptr;
}

std::span<const TranslationLanguage> TranslationLanguage::All() noexcept {
    static const TranslationLanguage kLanguages[] = {
        {"zh-Hans", "简体中文"},
        {"zh-Hant", "繁體中文"},
        {"en",      "英语"},
        {"ja",      "日语"},
        {"ko",      "韩语"},
        {"fr",      "法语"},
        {"de",      "德语"},
        {"es",      "西班牙语"},
        {"it",      "意大利语"},
        {"pt",      "葡萄牙语"},
        {"ru",      "俄语"},
        {"ar",      "阿拉伯语"},
    };
    return kLanguages;
}

const TranslationLanguage* TranslationLanguage::Find(std::string_view code) noexcept {
    if (code.empty()) return nullptr;
    for (const auto& lang : All()) {
        if (code == lang.code) return &lang;
    }
    return nullptr;
}

const TranslationLanguage* TranslationLanguage::Detect(std::string_view utf8Text) {
    std::wstring wide = TrimWide(ToWide(utf8Text));
    if (wide.empty()) return nullptr;
    if (wide.size() > 512) {
        size_t cut = 512;
        if (wide[cut] >= 0xDC00 && wide[cut] <= 0xDFFF) --cut;
        wide.resize(cut);
    }

    // Fast path for short pure-ASCII words with Latin letters.
    if (wide.size() <= 16) {
        bool allAscii = true;
        bool hasAlpha = false;
        for (wchar_t ch : wide) {
            if (ch >= 128) { allAscii = false; break; }
            if ((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z')) hasAlpha = true;
        }
        if (allAscii && hasAlpha) return &All()[2]; // en
    }

    std::wstring normalized = wide;
    int normLen = NormalizeString(NormalizationC, wide.data(), static_cast<int>(wide.size()), nullptr, 0);
    if (normLen > 0) {
        std::wstring buf(static_cast<size_t>(normLen), L'\0');
        int actual = NormalizeString(NormalizationC, wide.data(), static_cast<int>(wide.size()), buf.data(), normLen);
        if (actual > 0) {
            buf.resize(static_cast<size_t>(actual));
            normalized = std::move(buf);
        }
    }

    std::string elsCode = DetectWithEls(normalized);
    if (!elsCode.empty() && !EqualsIgnoreCase(elsCode, "und") && !EqualsIgnoreCase(elsCode, "unknown")) {
        if (const auto* match = Find(elsCode)) return match;
        if (StartsWithIgnoreCase(elsCode, "zh-Hant") || StartsWithIgnoreCase(elsCode, "zh-TW") ||
            StartsWithIgnoreCase(elsCode, "zh-HK") || StartsWithIgnoreCase(elsCode, "zh-MO")) {
            return &All()[1];
        }
        if (StartsWithIgnoreCase(elsCode, "zh")) return &All()[0];
        size_t sep = elsCode.find_first_of("-_");
        if (sep != std::string::npos) {
            std::string primary = ToLowerAscii(elsCode.substr(0, sep));
            if (const auto* match = Find(primary)) return match;
        }
        // Matches original Preferences.cs: when ELS explicitly identified another language
        // outside the 12 built-in languages (e.g. Thai, Vietnamese, Dutch), return nullptr
        // immediately rather than falling through to naive script heuristics.
        return nullptr;
    }

    bool hasOtherScript = false;
    bool hasHan = false;
    bool hasLatin = false;
    for (size_t i = 0; i < wide.size(); ++i) {
        uint32_t cp = wide[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < wide.size() &&
            wide[i + 1] >= 0xDC00 && wide[i + 1] <= 0xDFFF) {
            cp = 0x10000u + (((cp - 0xD800u) << 10) | (wide[i + 1] - 0xDC00u));
            ++i;
        }
        if ((cp >= 0x3040 && cp <= 0x30FF) || (cp >= 0xAC00 && cp <= 0xD7AF) ||
            (cp >= 0x1100 && cp <= 0x11FF) || (cp >= 0x0400 && cp <= 0x052F) ||
            (cp >= 0x0600 && cp <= 0x06FF)) {
            hasOtherScript = true;
        } else if ((cp >= 0x3400 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF) ||
                   (cp >= 0x20000 && cp <= 0x3134F)) {
            hasHan = true;
        } else if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) {
            hasLatin = true;
        }
    }
    if (hasOtherScript) return nullptr;
    if (hasHan) return &All()[0];
    return hasLatin ? &All()[2] : nullptr;
}

const TranslationLanguage& TranslationLanguage::TargetFor(std::string_view utf8Text,
                                                          const TranslationLanguage* source) {
    const auto* effective = source ? source : Detect(utf8Text);
    return (effective && effective->IsChinese()) ? All()[2] : All()[0];
}

// ======================== SupplierConfig ========================

int SupplierConfig::IconResourceId() const noexcept {
    switch (kind) {
        case SupplierKind::Bilibili:   return IDR_SVG_TV;
        case SupplierKind::WindowsOcr: return IDR_SVG_WINDOWS_GRID;
        case SupplierKind::Google:     return IDR_SVG_GLOBE;
        case SupplierKind::Edge:       return IDR_SVG_COMPASS;
        case SupplierKind::Volcengine: return IDR_SVG_FLAME;
        case SupplierKind::Aliyun:     return IDR_SVG_LANGUAGES;
        default:                       return IDR_SVG_SPARKLES;
    }
}

std::string SupplierConfig::DefaultName(SupplierKind kind) {
    switch (kind) {
        case SupplierKind::Bilibili:   return "bilibili";
        case SupplierKind::WindowsOcr: return "Windows";
        case SupplierKind::Google:     return "Google 翻译";
        case SupplierKind::Edge:       return "Edge 翻译";
        case SupplierKind::Volcengine: return "火山引擎";
        case SupplierKind::Aliyun:     return "阿里云";
        default:                       return "OpenAI 兼容";
    }
}

std::string SupplierConfig::DisplayName() const {
    std::string trimmed = Trim(name);
    return trimmed.empty() ? DefaultName(kind) : trimmed;
}

SupplierConfig SupplierConfig::CreateDefaultBilibili() {
    SupplierConfig s;
    s.id = kBilibiliId;
    s.kind = SupplierKind::Bilibili;
    s.name = "bilibili";
    s.baseUrl = "https://index-translate.bilibili.com/v1";
    s.model = "Index-Translate-35B-A3B";
    s.allowKeyless = true;
    s.userAgent = "Index-Translate-Client/1.0";
    return s;
}

SupplierConfig SupplierConfig::CreateDefaultWindowsOcr() {
    SupplierConfig s;
    s.id = kWindowsOcrId;
    s.kind = SupplierKind::WindowsOcr;
    s.name = "Windows";
    s.allowKeyless = true;
    return s;
}

SupplierConfig SupplierConfig::Create(SupplierKind kind, std::string_view customName) {
    if (kind == SupplierKind::Bilibili) return CreateDefaultBilibili();
    if (kind == SupplierKind::WindowsOcr) return CreateDefaultWindowsOcr();
    SupplierConfig s;
    s.kind = kind;
    switch (kind) {
        case SupplierKind::Google:     s.id = kGoogleId;     break;
        case SupplierKind::Edge:       s.id = kEdgeId;       break;
        case SupplierKind::Volcengine: s.id = kVolcengineId; break;
        case SupplierKind::Aliyun:     s.id = kAliyunId;     break;
        default:
            s.id = "openai-" + RandomHex(4);
            break;
    }
    std::string trimmed = Trim(customName);
    s.name = trimmed.empty() ? DefaultName(kind) : trimmed;
    return s;
}

JsonValue SupplierConfig::ToJson() const {
    JsonValue obj = JsonValue::Object();
    obj.Set("Id", id);
    obj.Set("Kind", static_cast<int64_t>(kind));
    obj.Set("Name", name);
    obj.Set("BaseUrl", baseUrl);
    obj.Set("Model", model);
    obj.Set("AllowKeyless", allowKeyless);
    obj.Set("UserAgent", userAgent);
    return obj;
}

SupplierConfig SupplierConfig::FromJson(const JsonValue& j) {
    SupplierConfig s;
    s.id = j.Str("Id");
    s.kind = static_cast<SupplierKind>(j.Field("Kind").AsInt(0));
    s.name = j.Str("Name");
    s.baseUrl = j.Str("BaseUrl");
    s.model = j.Str("Model");
    s.allowKeyless = j.Field("AllowKeyless").AsBool(false);
    s.userAgent = j.Str("UserAgent");
    if (s.kind == SupplierKind::Bilibili) {
        s.id = kBilibiliId;
        s.allowKeyless = true;
    } else if (s.kind == SupplierKind::WindowsOcr) {
        s.id = kWindowsOcrId;
        s.allowKeyless = true;
    }
    if (s.id.empty()) s.id = "openai-" + RandomHex(4);
    if (s.name.empty()) s.name = DefaultName(s.kind);
    return s;
}

std::string CloudProviderName(CloudProvider provider) {
    switch (provider) {
        case CloudProvider::WindowsOcr:       return "Windows";
        case CloudProvider::Bilibili:         return "bilibili";
        case CloudProvider::Google:           return "Google 翻译";
        case CloudProvider::Edge:             return "Edge 翻译";
        case CloudProvider::OpenAiCompatible: return "OpenAI 兼容";
        case CloudProvider::Aliyun:           return "阿里云";
        default:                              return "火山引擎";
    }
}

// ======================== Preferences ========================

Preferences Preferences::CreateDefault() {
    Preferences p;
    p.suppliers.push_back(SupplierConfig::CreateDefaultBilibili());
    p.suppliers.push_back(SupplierConfig::CreateDefaultWindowsOcr());
    p.enabledTranslationIds.push_back(SupplierConfig::kBilibiliId);
    p.ocrProvider = CloudProvider::WindowsOcr;
    return p;
}

void Preferences::EnsureBuiltInSuppliers() {
    std::optional<SupplierConfig> bili;
    std::optional<SupplierConfig> winOcr;
    std::vector<SupplierConfig> others;
    others.reserve(suppliers.size());

    for (auto& s : suppliers) {
        if (s.kind == SupplierKind::Bilibili || s.id == SupplierConfig::kBilibiliId) {
            if (!bili.has_value()) {
                s.id = SupplierConfig::kBilibiliId;
                s.kind = SupplierKind::Bilibili;
                s.allowKeyless = true;
                if (Trim(s.name).empty()) s.name = "bilibili";
                bili = std::move(s);
            }
        } else if (s.kind == SupplierKind::WindowsOcr || s.id == SupplierConfig::kWindowsOcrId) {
            if (!winOcr.has_value()) {
                s = SupplierConfig::CreateDefaultWindowsOcr();
                winOcr = std::move(s);
            }
        } else {
            others.push_back(std::move(s));
        }
    }

    suppliers.clear();
    suppliers.push_back(bili.has_value() ? std::move(*bili) : SupplierConfig::CreateDefaultBilibili());
    suppliers.push_back(winOcr.has_value() ? std::move(*winOcr) : SupplierConfig::CreateDefaultWindowsOcr());
    for (auto& s : others) {
        suppliers.push_back(std::move(s));
    }

    std::erase_if(enabledTranslationIds, [&](const std::string& id) {
        const auto* sup = FindSupplier(id);
        return !sup || !sup->SupportsTextTranslation();
    });
}

namespace {

struct CachedPreferencesState {
    std::mutex mutex;
    bool valid = false;
    bool fileExists = false;
    uint64_t writeTime = 0;
    uint64_t fileSize = 0;
    bool hasVolcCreds = false;
    bool hasAliCreds = false;
    Preferences prefs;
};

CachedPreferencesState& PrefsCache() {
    static CachedPreferencesState s_cache;
    return s_cache;
}

bool StatFileSignature(const std::filesystem::path& path, uint64_t& outWriteTime, uint64_t& outSize) noexcept {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        outWriteTime = 0;
        outSize = 0;
        return false;
    }
    outWriteTime = (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                   static_cast<uint64_t>(fad.ftLastWriteTime.dwLowDateTime);
    outSize = (static_cast<uint64_t>(fad.nFileSizeHigh) << 32) |
              static_cast<uint64_t>(fad.nFileSizeLow);
    return true;
}

void InvalidatePrefsCache() noexcept {
    auto& c = PrefsCache();
    std::lock_guard lk(c.mutex);
    c.valid = false;
}

} // namespace

Preferences Preferences::Load() {
    const std::filesystem::path settingsPath = SettingsFilePath();
    uint64_t writeTime = 0;
    uint64_t fileSize = 0;
    const bool fileExists = StatFileSignature(settingsPath, writeTime, fileSize);

    const bool hasVolcCreds = HasStoredCredentials(CloudProvider::Volcengine);
    const bool hasAliCreds  = HasStoredCredentials(CloudProvider::Aliyun);

    if (fileExists) {
        auto& cache = PrefsCache();
        std::lock_guard lk(cache.mutex);
        if (cache.valid && cache.fileExists &&
            cache.writeTime == writeTime && cache.fileSize == fileSize &&
            cache.hasVolcCreds == hasVolcCreds && cache.hasAliCreds == hasAliCreds) {
            return cache.prefs;
        }
    }

    if (!fileExists) {
        auto& cache = PrefsCache();
        std::lock_guard lk(cache.mutex);
        if (cache.valid && !cache.fileExists &&
            cache.hasVolcCreds == hasVolcCreds && cache.hasAliCreds == hasAliCreds) {
            return cache.prefs;
        }
    }

    auto storeAndReturn = [&](Preferences result) -> Preferences {
        auto& cache = PrefsCache();
        std::lock_guard lk(cache.mutex);
        cache.valid = true;
        cache.fileExists = fileExists;
        cache.writeTime = writeTime;
        cache.fileSize = fileSize;
        cache.hasVolcCreds = hasVolcCreds;
        cache.hasAliCreds = hasAliCreds;
        cache.prefs = result;
        return result;
    };

    auto createInitialOrLegacyCreds = [&]() -> Preferences {
        if (!hasVolcCreds && !hasAliCreds) {
            return CreateDefault();
        }
        // Upgrading v1.0.x user who saved Volcengine/Aliyun keys without generating settings.json:
        // preserve their configured provider(s) and also offer an unchecked bilibili entry.
        Preferences p;
        p.suppliers.push_back(SupplierConfig::CreateDefaultBilibili());
        p.suppliers.push_back(SupplierConfig::CreateDefaultWindowsOcr());
        p.ocrProvider = CloudProvider::WindowsOcr;
        if (hasVolcCreds) {
            p.suppliers.push_back(SupplierConfig::Create(SupplierKind::Volcengine));
            p.enabledTranslationIds.push_back(SupplierConfig::kVolcengineId);
        }
        if (hasAliCreds) {
            p.suppliers.push_back(SupplierConfig::Create(SupplierKind::Aliyun));
            if (!hasVolcCreds) {
                p.enabledTranslationIds.push_back(SupplierConfig::kAliyunId);
            }
        }
        return p;
    };

    auto bytes = fileExists ? TryReadFileBytes(settingsPath) : std::nullopt;
    if (!bytes) return storeAndReturn(createInitialOrLegacyCreds());

    try {
        JsonValue root = JsonValue::Parse(*bytes);
        if (!root.IsObject()) return storeAndReturn(createInitialOrLegacyCreds());

        Preferences p;
        p.source = root.Str("Source");
        p.target = root.Str("Target");
        p.lightweightMode = root.Field("LightweightMode").AsBool(false);
        p.autoCheckUpdates = root.Field("AutoCheckUpdates").AsBool(true);
        p.autoInstallUpdates = root.Field("AutoInstallUpdates").AsBool(false);
        p.ocrProvider = CloudProvider::WindowsOcr;
        if (root.HasField("OcrService") && root.Field("OcrService").IsString()) {
            std::string ocrSvc = ToLowerAscii(TrimView(root.Str("OcrService")));
            if (ocrSvc == "volcengine") p.ocrProvider = CloudProvider::Volcengine;
            else if (ocrSvc == "aliyun") p.ocrProvider = CloudProvider::Aliyun;
            else p.ocrProvider = CloudProvider::WindowsOcr;
        } else if (root.Field("OcrProvider").AsInt(-1) == static_cast<int>(CloudProvider::WindowsOcr)) {
            p.ocrProvider = CloudProvider::WindowsOcr;
        }

        const JsonValue& bindingsObj = root.Field("Bindings");
        if (bindingsObj.IsObject()) {
            for (const auto& [keyStr, val] : bindingsObj.AsObject()) {
                Command cmdId{};
                if (keyStr == "Translate" || keyStr == "1") cmdId = Command::Translate;
                else if (keyStr == "Recognize" || keyStr == "2") cmdId = Command::Recognize;
                else if (keyStr == "ScreenshotTranslate" || keyStr == "3") cmdId = Command::ScreenshotTranslate;
                else continue;
                Shortcut sc = Shortcut::FromJson(val);
                if (sc.IsValid()) p.bindings[cmdId] = sc;
            }
        }

        if (root.HasField("Suppliers") && root.Field("Suppliers").IsArray()) {
            std::unordered_set<std::string> validIds;
            for (const auto& item : root.Field("Suppliers").AsArray()) {
                if (!item.IsObject()) continue;
                SupplierConfig sc = SupplierConfig::FromJson(item);
                validIds.insert(sc.id);
                p.suppliers.push_back(std::move(sc));
            }
            if (root.HasField("EnabledTranslationIds") && root.Field("EnabledTranslationIds").IsArray()) {
                for (const auto& idVal : root.Field("EnabledTranslationIds").AsArray()) {
                    if (idVal.IsString() && validIds.contains(idVal.AsString())) {
                        if (std::find(p.enabledTranslationIds.begin(), p.enabledTranslationIds.end(), idVal.AsString()) ==
                            p.enabledTranslationIds.end()) {
                            p.enabledTranslationIds.push_back(idVal.AsString());
                        }
                    }
                }
            } else if (validIds.contains(SupplierConfig::kBilibiliId)) {
                p.enabledTranslationIds.push_back(SupplierConfig::kBilibiliId);
            }
        } else {
            // Migrate from older v1.0.x settings.json schemas seamlessly.
            std::vector<int> legacyProviders;
            bool hasLegacyList = false;
            if (root.Field("TranslationProviders").IsArray()) {
                hasLegacyList = true;
                for (const auto& v : root.Field("TranslationProviders").AsArray()) {
                    legacyProviders.push_back(v.AsInt(-1));
                }
            } else if (root.HasField("TranslationEnabled") || root.HasField("TranslationProvider")) {
                hasLegacyList = true;
                if (root.Field("TranslationEnabled").AsBool(true)) {
                    legacyProviders.push_back(root.Field("TranslationProvider").AsInt(0));
                }
            } else {
                // Original Preferences.cs defaulted TranslationProviders to [Volcengine].
                if (hasVolcCreds) {
                    hasLegacyList = true;
                    legacyProviders.push_back(static_cast<int>(CloudProvider::Volcengine));
                } else if (hasAliCreds) {
                    hasLegacyList = true;
                    legacyProviders.push_back(static_cast<int>(CloudProvider::Aliyun));
                }
            }

            auto hasLegacy = [&](CloudProvider cp) {
                return std::find(legacyProviders.begin(), legacyProviders.end(), static_cast<int>(cp)) != legacyProviders.end();
            };

            if (hasVolcCreds || hasLegacy(CloudProvider::Volcengine)) {
                p.suppliers.push_back(SupplierConfig::Create(SupplierKind::Volcengine));
                if (hasLegacy(CloudProvider::Volcengine)) p.enabledTranslationIds.push_back(SupplierConfig::kVolcengineId);
            }
            if (hasAliCreds || hasLegacy(CloudProvider::Aliyun)) {
                p.suppliers.push_back(SupplierConfig::Create(SupplierKind::Aliyun));
                if (hasLegacy(CloudProvider::Aliyun)) p.enabledTranslationIds.push_back(SupplierConfig::kAliyunId);
            }
            if (hasLegacy(CloudProvider::Google)) {
                p.suppliers.push_back(SupplierConfig::Create(SupplierKind::Google));
                p.enabledTranslationIds.push_back(SupplierConfig::kGoogleId);
            }
            if (hasLegacy(CloudProvider::Edge)) {
                p.suppliers.push_back(SupplierConfig::Create(SupplierKind::Edge));
                p.enabledTranslationIds.push_back(SupplierConfig::kEdgeId);
            }
            const JsonValue& legacyOpenAi = root.Field("OpenAi");
            if (legacyOpenAi.IsObject() && (!legacyOpenAi.Str("BaseUrl").empty() || !legacyOpenAi.Str("Model").empty())) {
                SupplierConfig custom = SupplierConfig::Create(SupplierKind::OpenAiCompatible);
                custom.baseUrl = legacyOpenAi.Str("BaseUrl");
                custom.model = legacyOpenAi.Str("Model");
                custom.allowKeyless = legacyOpenAi.Field("AllowKeyless").AsBool(false);
                custom.userAgent = legacyOpenAi.Str("UserAgent");
                auto oldKeyPath = AppDataDirectory() / L"openai.bin";
                if (auto oldBytes = TryReadFileBytes(oldKeyPath)) {
                    try { WriteFileAtomically(SupplierKeyFilePath(custom.id), *oldBytes); } catch (...) {}
                }
                if (hasLegacy(CloudProvider::OpenAiCompatible)) p.enabledTranslationIds.push_back(custom.id);
                p.suppliers.push_back(std::move(custom));
            }
            // Also attach an unchecked bilibili supplier (or enabled if no legacy provider was configured).
            p.suppliers.push_back(SupplierConfig::CreateDefaultBilibili());
            if (!hasLegacyList || hasLegacy(CloudProvider::Bilibili)) {
                p.enabledTranslationIds.push_back(SupplierConfig::kBilibiliId);
            }
        }

        p.EnsureBuiltInSuppliers();
        if (auto activeOcr = p.ActiveOcrProvider()) {
            p.ocrProvider = *activeOcr;
        }
        return storeAndReturn(std::move(p));
    } catch (...) {
        return storeAndReturn(createInitialOrLegacyCreds());
    }
}

void Preferences::Save() const {
    JsonValue root = JsonValue::Object();
    if (!source.empty()) root.Set("Source", source);
    if (!target.empty()) root.Set("Target", target);
    root.Set("LightweightMode", lightweightMode);
    root.Set("AutoCheckUpdates", autoCheckUpdates);
    root.Set("AutoInstallUpdates", autoInstallUpdates);

    JsonValue supArr = JsonValue::Array();
    for (const auto& s : suppliers) supArr.Push(s.ToJson());
    root.Set("Suppliers", std::move(supArr));

    JsonValue enabledArr = JsonValue::Array();
    for (const auto& id : enabledTranslationIds) enabledArr.Push(id);
    root.Set("EnabledTranslationIds", std::move(enabledArr));

    const char* ocrServiceStr = (ocrProvider == CloudProvider::Volcengine) ? "volcengine"
        : (ocrProvider == CloudProvider::Aliyun) ? "aliyun" : "windows";
    root.Set("OcrService", ocrServiceStr);
    root.Set("OcrProvider", static_cast<int64_t>(ocrProvider));

    JsonValue bindObj = JsonValue::Object();
    for (const auto& cmd : CommandInfo::All()) {
        auto it = bindings.find(cmd.id);
        if (it != bindings.end() && it->second.IsValid()) {
            const char* name = (cmd.id == Command::Translate) ? "Translate"
                : (cmd.id == Command::Recognize) ? "Recognize" : "ScreenshotTranslate";
            bindObj.Set(name, it->second.ToJson());
        }
    }
    root.Set("Bindings", std::move(bindObj));

    const std::filesystem::path settingsPath = SettingsFilePath();
    WriteFileAtomically(settingsPath, root.Dump());

    uint64_t wt = 0;
    uint64_t sz = 0;
    if (StatFileSignature(settingsPath, wt, sz)) {
        const bool hasVolc = HasStoredCredentials(CloudProvider::Volcengine);
        const bool hasAli  = HasStoredCredentials(CloudProvider::Aliyun);
        auto& cache = PrefsCache();
        std::lock_guard lk(cache.mutex);
        cache.valid = true;
        cache.fileExists = true;
        cache.writeTime = wt;
        cache.fileSize = sz;
        cache.hasVolcCreds = hasVolc;
        cache.hasAliCreds = hasAli;
        cache.prefs = *this;
    } else {
        InvalidatePrefsCache();
    }
}

Shortcut Preferences::Binding(const CommandInfo& cmd) const {
    auto it = bindings.find(cmd.id);
    return (it != bindings.end() && it->second.IsValid()) ? it->second : cmd.defaultShortcut;
}

const SupplierConfig* Preferences::FindSupplier(std::string_view id) const noexcept {
    if (id.empty()) return nullptr;
    for (const auto& s : suppliers) {
        if (s.id == id) return &s;
    }
    return nullptr;
}

SupplierConfig* Preferences::FindSupplierMut(std::string_view id) noexcept {
    if (id.empty()) return nullptr;
    for (auto& s : suppliers) {
        if (s.id == id) return &s;
    }
    return nullptr;
}

const SupplierConfig* Preferences::FindSupplier(CloudProvider provider) const noexcept {
    SupplierKind expected = SupplierKind::Volcengine;
    switch (provider) {
        case CloudProvider::Bilibili:         expected = SupplierKind::Bilibili; break;
        case CloudProvider::WindowsOcr:       expected = SupplierKind::WindowsOcr; break;
        case CloudProvider::Google:           expected = SupplierKind::Google; break;
        case CloudProvider::Edge:             expected = SupplierKind::Edge; break;
        case CloudProvider::Volcengine:       expected = SupplierKind::Volcengine; break;
        case CloudProvider::Aliyun:           expected = SupplierKind::Aliyun; break;
        case CloudProvider::OpenAiCompatible: expected = SupplierKind::OpenAiCompatible; break;
    }
    for (const auto& s : suppliers) {
        if (s.kind == expected) return &s;
    }
    return nullptr;
}

bool Preferences::UsesTranslation(std::string_view supplierId) const noexcept {
    const auto* sup = FindSupplier(supplierId);
    if (!sup || !sup->SupportsTextTranslation()) return false;
    return std::find(enabledTranslationIds.begin(), enabledTranslationIds.end(), supplierId) !=
           enabledTranslationIds.end();
}

std::vector<SupplierConfig> Preferences::EnabledTranslationSuppliers() const {
    std::vector<SupplierConfig> out;
    for (const auto& s : suppliers) {
        if (s.SupportsTextTranslation() && UsesTranslation(s.id)) out.push_back(s);
    }
    return out;
}

std::vector<CloudProvider> Preferences::AvailableOcrProviders() const {
    std::vector<CloudProvider> out;
    for (const auto& s : suppliers) {
        if (auto op = s.OcrCloudProvider()) {
            if (std::find(out.begin(), out.end(), *op) == out.end()) {
                out.push_back(*op);
            }
        }
    }
    if (out.empty()) {
        out.push_back(CloudProvider::WindowsOcr);
    }
    return out;
}

std::optional<CloudProvider> Preferences::ActiveOcrProvider() const {
    auto avail = AvailableOcrProviders();
    if (avail.empty()) return CloudProvider::WindowsOcr;
    if (std::find(avail.begin(), avail.end(), ocrProvider) != avail.end()) {
        return ocrProvider;
    }
    return CloudProvider::WindowsOcr;
}

bool Preferences::HasStoredCredentials(CloudProvider provider) noexcept {
    if (provider != CloudProvider::Volcengine && provider != CloudProvider::Aliyun) {
        return false;
    }
    return GetFileAttributesW(CredentialsFilePath(provider).c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::optional<Credentials> Preferences::ReadCredentials(CloudProvider provider) {
    auto raw = TryReadFileBytes(CredentialsFilePath(provider));
    if (!raw) return std::nullopt;
    std::vector<uint8_t> plain = DpapiUnprotect(*raw);
    struct ZeroGuard {
        std::vector<uint8_t>& b;
        ~ZeroGuard() { if (!b.empty()) SecureZeroMemory(b.data(), b.size()); }
    } zero{plain};

    JsonValue j = JsonValue::Parse(plain);
    Credentials c;
    c.accessKey = j.Str("AccessKey");
    c.secretKey = j.Str("SecretKey");
    if (c.accessKey.empty() && c.secretKey.empty()) return std::nullopt;
    return c;
}

Credentials Preferences::RequireCredentials(CloudProvider provider) {
    auto c = ReadCredentials(provider);
    if (!c || c->accessKey.empty() || c->secretKey.empty()) {
        throw AppError("请在设置中填写" + CloudProviderName(provider) + "访问密钥。");
    }
    return std::move(*c);
}

void Preferences::SaveCredentials(CloudProvider provider, const Credentials& creds) {
    JsonValue j = JsonValue::Object();
    j.Set("AccessKey", creds.accessKey);
    j.Set("SecretKey", creds.secretKey);
    std::vector<uint8_t> plain = j.DumpBytes();
    struct ZeroGuard {
        std::vector<uint8_t>& b;
        ~ZeroGuard() { if (!b.empty()) SecureZeroMemory(b.data(), b.size()); }
    } zero{plain};
    auto cipher = DpapiProtect(plain);
    WriteFileAtomically(CredentialsFilePath(provider), cipher);
    InvalidatePrefsCache();
}

void Preferences::RemoveCredentials(CloudProvider provider) {
    std::error_code ec;
    std::filesystem::remove(CredentialsFilePath(provider), ec);
    InvalidatePrefsCache();
}

bool Preferences::HasStoredSupplierApiKey(std::string_view supplierId) noexcept {
    return GetFileAttributesW(SupplierKeyFilePath(supplierId).c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::optional<std::string> Preferences::ReadSupplierApiKey(std::string_view supplierId) {
    auto raw = TryReadFileBytes(SupplierKeyFilePath(supplierId));
    if (!raw) return std::nullopt;
    std::vector<uint8_t> plain = DpapiUnprotect(*raw);
    std::string key(reinterpret_cast<const char*>(plain.data()), plain.size());
    if (!plain.empty()) SecureZeroMemory(plain.data(), plain.size());
    if (key.empty()) return std::nullopt;
    return key;
}

void Preferences::SaveSupplierApiKey(std::string_view supplierId, std::string_view apiKey) {
    std::vector<uint8_t> plain(reinterpret_cast<const uint8_t*>(apiKey.data()),
                               reinterpret_cast<const uint8_t*>(apiKey.data() + apiKey.size()));
    auto cipher = DpapiProtect(plain);
    if (!plain.empty()) SecureZeroMemory(plain.data(), plain.size());
    WriteFileAtomically(SupplierKeyFilePath(supplierId), cipher);
}

void Preferences::RemoveSupplierApiKey(std::string_view supplierId) {
    std::error_code ec;
    std::filesystem::remove(SupplierKeyFilePath(supplierId), ec);
}

std::filesystem::path Preferences::QuotaPath(std::string_view fileName) {
    return AppDataDirectory() / ToWide(fileName);
}

// ======================== StartupRegistration ========================

namespace StartupRegistration {

namespace {

constexpr const wchar_t* kLegacyRunKeyPath = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kLegacyValueName  = L"Luqri";
constexpr const wchar_t* kShortcutFileName = L"Luqri.lnk";

bool HasCustomStartupDirOverride() noexcept {
    wchar_t buf[8]{};
    DWORD len = GetEnvironmentVariableW(L"LUQRI_STARTUP_DIR", buf, 8);
    return len > 0;
}

bool HasLegacyRunRegistryEntry() noexcept {
    if (HasCustomStartupDirOverride()) return false;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kLegacyRunKeyPath, 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }
    wchar_t buf[512]{};
    DWORD type = 0;
    DWORD bytes = sizeof(buf) - sizeof(wchar_t);
    LSTATUS status = RegQueryValueExW(key, kLegacyValueName, nullptr, &type,
                                      reinterpret_cast<LPBYTE>(buf), &bytes);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
    return !TrimWide(buf).empty();
}

void RemoveLegacyRunRegistryEntryIfPresent() noexcept {
    if (!HasLegacyRunRegistryEntry()) return;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kLegacyRunKeyPath, 0, KEY_SET_VALUE, &key) == ERROR_SUCCESS) {
        RegDeleteValueW(key, kLegacyValueName);
        RegCloseKey(key);
    }
}

void WriteStartupShortcut(const std::filesystem::path& lnkPath, const std::filesystem::path& exePath) {
    if (lnkPath.empty() || exePath.empty()) {
        throw AppError("无法定位 Windows 启动文件夹或程序路径。");
    }

    ComInitializer comGuard(COINIT_APARTMENTTHREADED);
    ComPtr<IShellLinkW> shellLink;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shellLink));
    if (FAILED(hr) || !shellLink) {
        throw AppError("无法初始化 Windows 快捷方式接口 (IShellLinkW)。");
    }

    std::wstring exeStr = exePath.wstring();
    std::wstring dirStr = exePath.parent_path().wstring();
    if (FAILED(shellLink->SetPath(exeStr.c_str())) ||
        FAILED(shellLink->SetArguments(kArgument)) ||
        FAILED(shellLink->SetWorkingDirectory(dirStr.c_str()))) {
        throw AppError("无法配置开机自启快捷方式属性。");
    }
    shellLink->SetIconLocation(exeStr.c_str(), 0);
    shellLink->SetDescription(L"Luqri");

    ComPtr<IPersistFile> persistFile;
    if (FAILED(shellLink.As(&persistFile)) || !persistFile) {
        throw AppError("无法获取快捷方式保存接口 (IPersistFile)。");
    }

    std::error_code ec;
    std::filesystem::create_directories(lnkPath.parent_path(), ec);
    if (FAILED(persistFile->Save(lnkPath.c_str(), TRUE))) {
        throw AppError("无法写入启动文件夹快捷方式 Luqri.lnk。");
    }
}

bool ShortcutMatchesExecutable(const std::filesystem::path& lnkPath,
                               const std::filesystem::path& exePath) noexcept {
    if (lnkPath.empty() || exePath.empty()) return false;

    ComInitializer comGuard(COINIT_APARTMENTTHREADED);
    ComPtr<IShellLinkW> shellLink;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shellLink))) ||
        !shellLink) {
        return false;
    }
    ComPtr<IPersistFile> persistFile;
    if (FAILED(shellLink.As(&persistFile)) || !persistFile) return false;
    if (FAILED(persistFile->Load(lnkPath.c_str(), STGM_READ))) return false;

    wchar_t targetBuf[1024]{};
    if (FAILED(shellLink->GetPath(targetBuf, 1024, nullptr, SLGP_RAWPATH))) return false;

    wchar_t dirBuf[1024]{};
    if (FAILED(shellLink->GetWorkingDirectory(dirBuf, 1024))) return false;

    wchar_t argBuf[256]{};
    if (FAILED(shellLink->GetArguments(argBuf, 256))) return false;

    std::wstring expectedExe = exePath.wstring();
    std::wstring expectedDir = exePath.parent_path().wstring();
    return (_wcsicmp(targetBuf, expectedExe.c_str()) == 0) &&
           (_wcsicmp(dirBuf, expectedDir.c_str()) == 0) &&
           (TrimWide(argBuf) == kArgument);
}

} // namespace

std::filesystem::path ShortcutPath() {
    wchar_t customDir[1024]{};
    DWORD customLen = GetEnvironmentVariableW(L"LUQRI_STARTUP_DIR", customDir, 1024);
    if (customLen > 0 && customLen < 1024) {
        return std::filesystem::path(customDir) / kShortcutFileName;
    }

    static const std::filesystem::path kCachedStartupShortcut = []() -> std::filesystem::path {
        PWSTR rawPath = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Startup, KF_FLAG_CREATE, nullptr, &rawPath)) && rawPath) {
            std::filesystem::path dir(rawPath);
            CoTaskMemFree(rawPath);
            return dir / kShortcutFileName;
        }

        wchar_t appData[MAX_PATH]{};
        DWORD len = GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            return std::filesystem::path(appData) /
                   L"Microsoft\\Windows\\Start Menu\\Programs\\Startup" / kShortcutFileName;
        }
        return {};
    }();
    return kCachedStartupShortcut;
}

bool IsConfigured() {
    std::filesystem::path lnk = ShortcutPath();
    if (!lnk.empty() && GetFileAttributesW(lnk.c_str()) != INVALID_FILE_ATTRIBUTES) {
        return true;
    }
    return HasLegacyRunRegistryEntry();
}

void SetConfigured(bool enabled) {
    std::filesystem::path lnk = ShortcutPath();
    if (lnk.empty()) {
        throw AppError("无法定位 Windows 启动文件夹。");
    }

    if (!enabled) {
        RemoveLegacyRunRegistryEntryIfPresent();
        if (GetFileAttributesW(lnk.c_str()) != INVALID_FILE_ATTRIBUTES) {
            if (!DeleteFileW(lnk.c_str())) {
                DWORD err = GetLastError();
                if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
                    throw AppError("无法移除启动文件夹快捷方式 Luqri.lnk。");
                }
            }
        }
        return;
    }

    std::filesystem::path exe = ExecutablePath();
    if (exe.empty()) {
        throw AppError("无法读取当前 Luqri 可执行文件路径。");
    }
    WriteStartupShortcut(lnk, exe);
    RemoveLegacyRunRegistryEntryIfPresent();
}

void ReconcileOnLaunch() noexcept {
    try {
        std::filesystem::path lnk = ShortcutPath();
        std::filesystem::path exe = ExecutablePath();
        if (lnk.empty() || exe.empty()) return;

        bool hasLnk = (GetFileAttributesW(lnk.c_str()) != INVALID_FILE_ATTRIBUTES);
        if (HasLegacyRunRegistryEntry()) {
            if (!hasLnk) {
                WriteStartupShortcut(lnk, exe);
                hasLnk = true;
            }
            RemoveLegacyRunRegistryEntryIfPresent();
            return;
        }

        if (hasLnk && !ShortcutMatchesExecutable(lnk, exe)) {
            WriteStartupShortcut(lnk, exe);
        }
    } catch (...) {
    }
}

} // namespace StartupRegistration

} // namespace luqri
