#include "common.hpp"
#include "json.hpp"
#include "resources.hpp"

#include <bcrypt.h>
#include <bit>
#include <commctrl.h>
#include <cwchar>
#include <objidl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>

namespace {

using namespace luqri;

constexpr const wchar_t* kDefaultRunRegPath =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunValueName = L"Luqri";
constexpr const wchar_t* kDefaultUninstallRegPath =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{9A384458-00F3-47D6-B675-ADDB4DD28B28}_is1";
constexpr const wchar_t* kShortcutFileName = L"Luqri.lnk";
constexpr const wchar_t* kStartupArgument = L"--startup";

// ======================== Basic File & Env Helpers ========================

std::wstring ReadEnvWide(const wchar_t* name) {
    wchar_t buf[2048]{};
    DWORD len = GetEnvironmentVariableW(name, buf, 2048);
    if (len > 0 && len < 2048) {
        return std::wstring(buf, len);
    }
    return {};
}

std::filesystem::path SelfExecutablePath() {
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

std::string RandomHexBytes(size_t byteCount) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::vector<uint8_t> buf(byteCount, 0);
    if (!buf.empty()) {
        BCryptGenRandom(nullptr, buf.data(), static_cast<ULONG>(buf.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    }
    std::string out(byteCount * 2, '0');
    for (size_t i = 0; i < buf.size(); ++i) {
        out[i * 2] = kHex[buf[i] >> 4];
        out[i * 2 + 1] = kHex[buf[i] & 0x0F];
    }
    return out;
}

bool FileExists(const std::filesystem::path& p) noexcept {
    if (p.empty()) return false;
    DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool DirExists(const std::filesystem::path& p) noexcept {
    if (p.empty()) return false;
    DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::optional<std::vector<uint8_t>> TryReadBytes(const std::filesystem::path& path) {
    UniqueHandle h(CreateFileW(path.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!h.IsValid()) return std::nullopt;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h.Get(), &size) || size.QuadPart < 0 || size.QuadPart > 64LL * 1024 * 1024) {
        return std::nullopt;
    }
    std::vector<uint8_t> out(static_cast<size_t>(size.QuadPart));
    size_t offset = 0;
    while (offset < out.size()) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(out.size() - offset, 1024 * 1024));
        DWORD read = 0;
        if (!ReadFile(h.Get(), out.data() + offset, chunk, &read, nullptr)) return std::nullopt;
        if (read == 0) break;
        offset += read;
    }
    out.resize(offset);
    return out;
}

bool WriteBytesAtomically(const std::filesystem::path& path, std::span<const uint8_t> bytes) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    std::filesystem::path tmp = path;
    tmp += L"." + ToWide(RandomHexBytes(4)) + L".tmp";
    {
        UniqueHandle h(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!h.IsValid()) return false;
        size_t offset = 0;
        while (offset < bytes.size()) {
            DWORD chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset, 1024 * 1024));
            DWORD written = 0;
            if (!WriteFile(h.Get(), bytes.data() + offset, chunk, &written, nullptr) || written != chunk) {
                h.Reset();
                DeleteFileW(tmp.c_str());
                return false;
            }
            offset += written;
        }
        FlushFileBuffers(h.Get());
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

bool WriteTextAtomically(const std::filesystem::path& path, std::string_view text) {
    return WriteBytesAtomically(
        path, {reinterpret_cast<const uint8_t*>(text.data()), text.size()});
}

std::wstring NormalizeDirKey(const std::filesystem::path& p) {
    if (p.empty()) return {};
    std::error_code ec;
    std::filesystem::path abs = std::filesystem::weakly_canonical(p, ec);
    std::wstring s = (ec ? p.lexically_normal() : abs).wstring();
    while (s.size() > 3 && (s.back() == L'\\' || s.back() == L'/')) {
        s.pop_back();
    }
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(towlower(ch));
    }
    return s;
}

bool SamePathCaseInsensitive(const std::filesystem::path& a, const std::filesystem::path& b) {
    if (a.empty() || b.empty()) return false;
    return NormalizeDirKey(a) == NormalizeDirKey(b);
}

std::filesystem::path KnownFolderOrEmpty(REFKNOWNFOLDERID rfid) {
    PWSTR raw = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(rfid, 0, nullptr, &raw)) && raw) {
        std::filesystem::path p(raw);
        CoTaskMemFree(raw);
        return p;
    }
    return {};
}

bool IsProtectedUserRootFolder(const std::filesystem::path& dir) {
    if (dir.empty()) return true;
    std::wstring norm = NormalizeDirKey(dir);
    if (norm.size() <= 3) return true; // Drive root like c:\

    const KNOWNFOLDERID kProtectedFolders[] = {
        FOLDERID_Desktop,
        FOLDERID_Downloads,
        FOLDERID_Documents,
        FOLDERID_Profile,
        FOLDERID_LocalAppData,
        FOLDERID_RoamingAppData,
        FOLDERID_ProgramFiles,
        FOLDERID_ProgramFilesX86,
        FOLDERID_Windows,
        FOLDERID_System
    };
    for (const auto& fid : kProtectedFolders) {
        auto kp = KnownFolderOrEmpty(fid);
        if (!kp.empty() && NormalizeDirKey(kp) == norm) {
            return true;
        }
    }
    return false;
}

// New C++20 native Luqri.exe embeds RT_SVG_DATA (256) resources starting at IDR_SVG_CHECK (201).
// Legacy v1.0.x C#/WPF Luqri.exe is a .NET apphost without native RT_SVG_DATA Win32 resources.
bool IsNativeCppLuqriExecutable(const std::filesystem::path& exePath) noexcept {
    if (!FileExists(exePath)) return false;
    HMODULE mod = LoadLibraryExW(
        exePath.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!mod) return false;
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(IDR_SVG_CHECK), MAKEINTRESOURCEW(RT_SVG_DATA));
    FreeLibrary(mod);
    return res != nullptr;
}

// ======================== Registry & Shortcut Helpers ========================

std::optional<std::wstring> QueryRegString(HKEY root, const std::wstring& subKey, const wchar_t* valueName) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subKey.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) {
        return std::nullopt;
    }
    wchar_t buf[1024]{};
    DWORD type = 0;
    DWORD bytes = sizeof(buf) - sizeof(wchar_t);
    LSTATUS st = RegQueryValueExW(key, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &bytes);
    RegCloseKey(key);
    if (st != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        return std::nullopt;
    }
    std::wstring val = TrimWide(buf);
    if (val.empty()) return std::nullopt;
    return val;
}

bool DeleteRegValueIfPresent(HKEY root, const std::wstring& subKey, const wchar_t* valueName) noexcept {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, subKey.c_str(), 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    LSTATUS st = RegDeleteValueW(key, valueName);
    RegCloseKey(key);
    return st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND;
}

std::filesystem::path ExtractExePathFromCommandLine(const std::wstring& cmd) {
    if (cmd.empty()) return {};
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(cmd.c_str(), &argc);
    if (!argv) return {};
    std::filesystem::path p;
    if (argc >= 1 && argv[0] && argv[0][0] != L'\0') {
        p = std::filesystem::path(argv[0]);
    }
    LocalFree(argv);
    return p;
}

bool WriteStartupShortcut(const std::filesystem::path& lnkPath, const std::filesystem::path& exePath) {
    if (lnkPath.empty() || exePath.empty()) return false;
    ComPtr<IShellLinkW> shellLink;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shellLink))) ||
        !shellLink) {
        return false;
    }
    std::wstring exeStr = exePath.wstring();
    std::wstring dirStr = exePath.parent_path().wstring();
    if (FAILED(shellLink->SetPath(exeStr.c_str())) ||
        FAILED(shellLink->SetArguments(kStartupArgument)) ||
        FAILED(shellLink->SetWorkingDirectory(dirStr.c_str()))) {
        return false;
    }
    shellLink->SetIconLocation(exeStr.c_str(), 0);
    shellLink->SetDescription(L"Luqri");

    ComPtr<IPersistFile> persistFile;
    if (FAILED(shellLink.As(&persistFile)) || !persistFile) return false;
    std::error_code ec;
    std::filesystem::create_directories(lnkPath.parent_path(), ec);
    return SUCCEEDED(persistFile->Save(lnkPath.c_str(), TRUE));
}

std::filesystem::path ReadShortcutTargetPath(const std::filesystem::path& lnkPath) {
    if (!FileExists(lnkPath)) return {};
    ComPtr<IShellLinkW> shellLink;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&shellLink))) ||
        !shellLink) {
        return {};
    }
    ComPtr<IPersistFile> persistFile;
    if (FAILED(shellLink.As(&persistFile)) || !persistFile) return {};
    if (FAILED(persistFile->Load(lnkPath.c_str(), STGM_READ))) return {};

    wchar_t targetBuf[1024]{};
    if (FAILED(shellLink->GetPath(targetBuf, 1024, nullptr, SLGP_RAWPATH))) return {};
    return std::filesystem::path(targetBuf);
}

// ======================== Legacy v1.0.x Schema Migration ========================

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

constexpr uint32_t kModAlt   = MOD_ALT;
constexpr uint32_t kModCtrl  = MOD_CONTROL;
constexpr uint32_t kModShift = MOD_SHIFT;
constexpr uint32_t kModWin   = MOD_WIN;
constexpr uint32_t kModAll   = kModAlt | kModCtrl | kModShift | kModWin;

bool IsModifierVk(uint32_t vk) noexcept {
    return vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
           vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
           vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
           vk == VK_LWIN || vk == VK_RWIN;
}

bool IsStandaloneVk(uint32_t vk) noexcept {
    if (vk >= VK_F1 && vk <= VK_F24) return true;
    if (vk >= VK_BROWSER_BACK && vk <= VK_LAUNCH_APP2) return true;
    return vk == VK_SNAPSHOT || vk == VK_SCROLL || vk == VK_PAUSE ||
           vk == VK_CANCEL || vk == VK_INSERT || vk == VK_APPS;
}

bool IsReservedSingleCtrl(uint32_t mods, uint32_t vk) noexcept {
    if (mods != kModCtrl) return false;
    return vk == VK_OEM_COMMA || vk == 'A' || vk == 'C' || vk == 'H' || vk == 'M' ||
           vk == 'Q' || vk == 'V' || vk == 'W' || vk == 'X' || vk == 'Y' || vk == 'Z' ||
           vk == VK_RETURN;
}

struct MigratedShortcut {
    uint32_t modifiers = 0;
    uint32_t vk = 0;
    bool doubleTap = false;
    int mouseButton = 0;

    [[nodiscard]] bool IsValid() const noexcept {
        if ((modifiers & ~kModAll) != 0) return false;
        if (mouseButton != 0) {
            if (vk != 0 || doubleTap) return false;
            if (mouseButton == 1) return modifiers != 0;
            return mouseButton == 2 || mouseButton == 3;
        }
        if (vk == 0) {
            int count = std::popcount(modifiers);
            return doubleTap ? count >= 1 : count >= 2;
        }
        if (vk > 0xFE || vk == VK_ESCAPE || IsModifierVk(vk)) return false;
        if (doubleTap) return modifiers != 0 || IsStandaloneVk(vk) || vk == VK_CAPITAL;
        if (modifiers == 0) return vk != VK_F12 && IsStandaloneVk(vk);
        if (modifiers == kModShift && !IsStandaloneVk(vk)) return false;
        return !IsReservedSingleCtrl(modifiers, vk);
    }

    [[nodiscard]] JsonValue ToJson() const {
        JsonValue obj = JsonValue::Object();
        obj.Set("Modifiers", static_cast<int64_t>(modifiers));
        obj.Set("Vk", static_cast<int64_t>(vk));
        if (doubleTap) obj.Set("DoubleTap", true);
        if (mouseButton != 0) obj.Set("MouseButton", static_cast<int64_t>(mouseButton));
        return obj;
    }
};

JsonValue MakeSupplierJson(std::string id,
                           int kind,
                           std::string name,
                           std::string baseUrl = {},
                           std::string model = {},
                           bool allowKeyless = false,
                           std::string userAgent = {}) {
    JsonValue obj = JsonValue::Object();
    obj.Set("Id", std::move(id));
    obj.Set("Kind", static_cast<int64_t>(kind));
    obj.Set("Name", std::move(name));
    obj.Set("BaseUrl", std::move(baseUrl));
    obj.Set("Model", std::move(model));
    obj.Set("AllowKeyless", allowKeyless);
    obj.Set("UserAgent", std::move(userAgent));
    return obj;
}

JsonValue MakeDefaultBilibiliJson() {
    return MakeSupplierJson(
        "bilibili", 0, "bilibili",
        "https://index-translate.bilibili.com/v1",
        "Index-Translate-35B-A3B",
        true,
        "Index-Translate-Client/1.0");
}

JsonValue MakeDefaultWindowsOcrJson() {
    return MakeSupplierJson("windows-ocr", 6, "Windows", {}, {}, true, {});
}

std::filesystem::path SupplierKeyFile(const std::filesystem::path& dataDir, std::string_view supplierId) {
    std::string safe;
    safe.reserve(supplierId.size());
    for (char c : supplierId) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '-') {
            safe.push_back(c);
        }
    }
    if (safe.empty()) safe = "default";
    return dataDir / ToWide("key-" + safe + ".bin");
}

bool SettingsJsonHasLegacyFields(const JsonValue& root) {
    if (!root.IsObject()) return false;
    if (!root.HasField("Suppliers") || !root.Field("Suppliers").IsArray()) return true;
    if (root.HasField("TranslationProviders") || root.HasField("TranslationEnabled") ||
        root.HasField("TranslationProvider") || root.HasField("OpenAi") ||
        root.HasField("OcrProvider")) {
        return true;
    }
    if (!root.HasField("OcrService") || !root.Field("OcrService").IsString()) {
        return true;
    }

    bool hasBili = false;
    bool hasWinOcr = false;
    for (const auto& item : root.Field("Suppliers").AsArray()) {
        if (!item.IsObject()) continue;
        int kind = item.Field("Kind").AsInt(-1);
        if (kind == 0 || item.Str("Id") == "bilibili") hasBili = true;
        if (kind == 6 || item.Str("Id") == "windows-ocr") hasWinOcr = true;
    }
    if (!hasBili || !hasWinOcr) return true;

    const JsonValue& bindObj = root.Field("Bindings");
    if (bindObj.IsObject()) {
        for (const auto& [k, v] : bindObj.AsObject()) {
            if (k == "1" || k == "2" || k == "3") return true;
            if (v.IsObject() && v.HasField("Key") && !v.HasField("Vk")) return true;
        }
    }
    return false;
}

bool IsPortableLuqriDataFile(const std::wstring& fileNameLower) {
    if (fileNameLower == L"settings.json" ||
        fileNameLower == L"volcengine.bin" ||
        fileNameLower == L"aliyun.bin" ||
        fileNameLower == L"openai.bin") {
        return true;
    }
    if (fileNameLower.starts_with(L"key-") && fileNameLower.ends_with(L".bin")) {
        return true;
    }
    if (fileNameLower.ends_with(L"-usage.json") || fileNameLower.ends_with(L"-quota.json")) {
        return true;
    }
    return false;
}

bool DirectoryHasPortableLuqriData(const std::filesystem::path& dataSubDir) {
    if (!DirExists(dataSubDir)) return false;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator(dataSubDir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::wstring name = entry.path().filename().wstring();
        for (wchar_t& ch : name) ch = static_cast<wchar_t>(towlower(ch));
        if (IsPortableLuqriDataFile(name)) return true;
    }
    return false;
}

// Strict check that a folder actually contains legacy v1.0.x .NET/WPF Luqri files
bool DirectoryHasLegacyDotNetLuqri(const std::filesystem::path& dir, bool isKnownLuqriInstallDir) {
    if (!DirExists(dir)) return false;
    if (FileExists(dir / L"Luqri.dll") ||
        FileExists(dir / L"Luqri.deps.json") ||
        FileExists(dir / L"Luqri.runtimeconfig.json") ||
        FileExists(dir / L"Luqri.pdb") ||
        FileExists(dir / L"zh-Hans\\Luqri.resources.dll") ||
        FileExists(dir / L"zh-Hant\\Luqri.resources.dll")) {
        return true;
    }
    if (isKnownLuqriInstallDir) {
        if (FileExists(dir / L"coreclr.dll") ||
            FileExists(dir / L"hostfxr.dll") ||
            FileExists(dir / L"wpfgfx_cor3.dll") ||
            FileExists(dir / L"PresentationFramework.dll")) {
            return true;
        }
        std::filesystem::path exe = dir / L"Luqri.exe";
        if (FileExists(exe) && !IsNativeCppLuqriExecutable(exe)) {
            return true;
        }
    }
    return false;
}

// ======================== Process Control ========================

struct RunningProcessResult {
    int stoppedCount = 0;
    std::filesystem::path nativeExeToRelaunch;
};

RunningProcessResult StopRunningLuqriProcesses(const std::vector<std::filesystem::path>& targetDirs,
                                               bool restrictToTargetDirs) {
    RunningProcessResult res;
    const DWORD selfPid = GetCurrentProcessId();
    const std::filesystem::path selfPath = SelfExecutablePath();

    std::unordered_set<std::wstring> normDirs;
    for (const auto& d : targetDirs) {
        if (!d.empty()) normDirs.insert(NormalizeDirKey(d));
    }

    auto matchesScope = [&](const std::filesystem::path& imgPath) -> bool {
        if (!restrictToTargetDirs) return true;
        if (imgPath.empty()) return false;
        return normDirs.contains(NormalizeDirKey(imgPath.parent_path()));
    };

    // 1. Politely request any ResidentHostWindow to exit first
    if (HWND host = FindWindowW(L"Luqri.ResidentHostWindow", L"LuqriResidentHost")) {
        DWORD hostPid = 0;
        GetWindowThreadProcessId(host, &hostPid);
        if (hostPid != 0 && hostPid != selfPid) {
            std::filesystem::path hostImg;
            UniqueHandle hp(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, hostPid));
            if (hp.IsValid()) {
                wchar_t imgBuf[2048]{};
                DWORD imgLen = 2048;
                if (QueryFullProcessImageNameW(hp.Get(), 0, imgBuf, &imgLen)) {
                    hostImg = std::filesystem::path(std::wstring(imgBuf, imgLen));
                }
            }
            if (matchesScope(hostImg)) {
                if (!hostImg.empty() && IsNativeCppLuqriExecutable(hostImg)) {
                    res.nativeExeToRelaunch = hostImg;
                }
                PostMessageW(host, WM_CLOSE, 0, 0);
                if (hp.IsValid()) {
                    if (WaitForSingleObject(hp.Get(), 2500) == WAIT_OBJECT_0) {
                        ++res.stoppedCount;
                    }
                } else {
                    Sleep(400);
                }
            }
        }
    }

    // 2. Enumerate any remaining Luqri.exe processes (including old WinForms/WPF tray processes)
    UniqueHandle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snap.IsValid()) return res;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (!Process32FirstW(snap.Get(), &pe)) return res;

    do {
        if (pe.th32ProcessID == 0 || pe.th32ProcessID == selfPid) continue;
        if (_wcsicmp(pe.szExeFile, L"Luqri.exe") != 0) continue;

        UniqueHandle proc(OpenProcess(
            PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE,
            FALSE, pe.th32ProcessID));
        if (!proc.IsValid()) continue;

        std::filesystem::path imgPath;
        wchar_t imgBuf[2048]{};
        DWORD imgLen = 2048;
        if (QueryFullProcessImageNameW(proc.Get(), 0, imgBuf, &imgLen)) {
            imgPath = std::filesystem::path(std::wstring(imgBuf, imgLen));
        }
        if (!imgPath.empty() && SamePathCaseInsensitive(imgPath, selfPath)) continue;
        if (!matchesScope(imgPath)) continue;

        if (!imgPath.empty() && IsNativeCppLuqriExecutable(imgPath) && res.nativeExeToRelaunch.empty()) {
            res.nativeExeToRelaunch = imgPath;
        }

        // Send WM_CLOSE to all top-level windows belonging to this PID first
        DWORD targetPid = pe.th32ProcessID;
        EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
            DWORD wndPid = 0;
            GetWindowThreadProcessId(hwnd, &wndPid);
            if (wndPid == static_cast<DWORD>(lp)) {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            }
            return TRUE;
        }, static_cast<LPARAM>(targetPid));

        if (WaitForSingleObject(proc.Get(), 1500) != WAIT_OBJECT_0) {
            TerminateProcess(proc.Get(), 0);
            WaitForSingleObject(proc.Get(), 3000);
        }
        ++res.stoppedCount;
    } while (Process32NextW(snap.Get(), &pe));

    return res;
}

// ======================== Migration & Cleanup Engine ========================

struct MigrateOptions {
    bool silent = false;
    bool noSystemScan = false;
    std::filesystem::path dataDir;
    std::filesystem::path startupDir;
    std::wstring runRegPath;
    std::wstring uninstallRegPath;
    std::vector<std::filesystem::path> extraDirs;
};

struct CandidateDirInfo {
    std::filesystem::path path;
    bool isKnownInstallDir = false;
    bool hasPortableDataDir = false;
    bool hasLegacyDotNetFiles = false;
    bool hasNativeLuqriExe = false;
};

struct InspectionPlan {
    std::filesystem::path dataDir;
    std::filesystem::path startupShortcutPath;
    std::optional<std::wstring> legacyRunCommand;
    std::filesystem::path legacyRunExePath;
    bool needsConfigMigration = false;
    bool hasLegacyOpenAiBin = false;
    bool hasDanglingStartupLnk = false;
    std::vector<CandidateDirInfo> dirs;

    [[nodiscard]] bool HasAnyWork() const noexcept {
        if (legacyRunCommand.has_value() || needsConfigMigration ||
            hasLegacyOpenAiBin || hasDanglingStartupLnk) {
            return true;
        }
        for (const auto& d : dirs) {
            if (d.hasPortableDataDir || d.hasLegacyDotNetFiles) return true;
        }
        return false;
    }
};

struct ExecutionReport {
    int stoppedProcesses = 0;
    int migratedPortableFiles = 0;
    bool migratedSettingsJson = false;
    bool migratedOpenAiKey = false;
    bool cleanedRegistryRun = false;
    bool createdStartupShortcut = false;
    bool removedBrokenShortcut = false;
    int uninstalledLegacyApps = 0;
    int deletedLegacyFiles = 0;
    uint64_t freedBytes = 0;
    bool relaunchedNativeApp = false;
};

InspectionPlan BuildInspectionPlan(const MigrateOptions& opts) {
    InspectionPlan plan;
    plan.dataDir = opts.dataDir;
    plan.startupShortcutPath = opts.startupDir.empty()
        ? std::filesystem::path{}
        : (opts.startupDir / kShortcutFileName);

    // 1. Check legacy registry auto-start entry
    if (!opts.runRegPath.empty()) {
        plan.legacyRunCommand = QueryRegString(HKEY_CURRENT_USER, opts.runRegPath, kRunValueName);
        if (plan.legacyRunCommand) {
            plan.legacyRunExePath = ExtractExePathFromCommandLine(*plan.legacyRunCommand);
        }
    }

    // 2. Check existing Startup\Luqri.lnk for dangling old target
    if (!plan.startupShortcutPath.empty() && FileExists(plan.startupShortcutPath)) {
        std::filesystem::path target = ReadShortcutTargetPath(plan.startupShortcutPath);
        if (!target.empty() && (!FileExists(target) || !IsNativeCppLuqriExecutable(target))) {
            plan.hasDanglingStartupLnk = true;
        }
    }

    // 3. Collect candidate directories
    std::unordered_set<std::wstring> seenDirs;
    auto addCandidate = [&](const std::filesystem::path& dir, bool isKnownInstallDir) {
        if (dir.empty() || !DirExists(dir)) return;
        std::wstring key = NormalizeDirKey(dir);
        if (key.empty()) return;
        for (auto& existing : plan.dirs) {
            if (NormalizeDirKey(existing.path) == key) {
                if (isKnownInstallDir) {
                    existing.isKnownInstallDir = true;
                    existing.hasLegacyDotNetFiles = DirectoryHasLegacyDotNetLuqri(existing.path, true);
                }
                return;
            }
        }
        seenDirs.insert(key);
        CandidateDirInfo info;
        info.path = dir;
        info.isKnownInstallDir = isKnownInstallDir;
        info.hasPortableDataDir = DirectoryHasPortableLuqriData(dir / L"data");
        info.hasLegacyDotNetFiles = DirectoryHasLegacyDotNetLuqri(dir, isKnownInstallDir);
        info.hasNativeLuqriExe = IsNativeCppLuqriExecutable(dir / L"Luqri.exe");
        plan.dirs.push_back(std::move(info));
    };

    for (const auto& d : opts.extraDirs) {
        addCandidate(d, true);
    }

    std::filesystem::path selfDir = SelfExecutablePath().parent_path();
    if (!opts.noSystemScan && !selfDir.empty()) {
        addCandidate(selfDir, false);
    }

    if (!plan.legacyRunExePath.empty()) {
        addCandidate(plan.legacyRunExePath.parent_path(), true);
    }

    if (!opts.uninstallRegPath.empty()) {
        if (auto appPath = QueryRegString(HKEY_CURRENT_USER, opts.uninstallRegPath, L"Inno Setup: App Path")) {
            addCandidate(std::filesystem::path(*appPath), true);
        } else if (auto loc = QueryRegString(HKEY_CURRENT_USER, opts.uninstallRegPath, L"InstallLocation")) {
            addCandidate(std::filesystem::path(*loc), true);
        }
    }

    if (!opts.noSystemScan) {
        std::filesystem::path localAppData = KnownFolderOrEmpty(FOLDERID_LocalAppData);
        if (!localAppData.empty()) {
            addCandidate(localAppData / L"Programs" / L"Luqri", true);
        }
    }

    // 4. Inspect %LOCALAPPDATA%\Luqri config & credential state
    if (!plan.dataDir.empty()) {
        plan.hasLegacyOpenAiBin = FileExists(plan.dataDir / L"openai.bin");
        std::filesystem::path settingsPath = plan.dataDir / L"settings.json";
        bool hasVolc = FileExists(plan.dataDir / L"volcengine.bin");
        bool hasAli  = FileExists(plan.dataDir / L"aliyun.bin");

        if (FileExists(settingsPath)) {
            if (auto bytes = TryReadBytes(settingsPath)) {
                try {
                    JsonValue root = JsonValue::Parse(*bytes);
                    plan.needsConfigMigration = SettingsJsonHasLegacyFields(root);
                } catch (...) {
                    plan.needsConfigMigration = (hasVolc || hasAli);
                }
            }
        } else if (hasVolc || hasAli) {
            plan.needsConfigMigration = true;
        }
    }

    return plan;
}

void TransferPortableDataDirectory(const std::filesystem::path& portableDataDir,
                                   const std::filesystem::path& targetDataDir,
                                   ExecutionReport& report) {
    if (!DirExists(portableDataDir) || targetDataDir.empty()) return;
    if (SamePathCaseInsensitive(portableDataDir, targetDataDir)) return;

    std::error_code ec;
    std::filesystem::create_directories(targetDataDir, ec);

    std::vector<std::filesystem::path> filesToRemove;
    for (const auto& entry : std::filesystem::directory_iterator(portableDataDir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::filesystem::path src = entry.path();
        std::wstring lowerName = src.filename().wstring();
        for (wchar_t& ch : lowerName) ch = static_cast<wchar_t>(towlower(ch));

        if (!IsPortableLuqriDataFile(lowerName)) continue;

        std::filesystem::path dst = targetDataDir / src.filename();
        bool shouldCopy = !FileExists(dst);
        if (!shouldCopy) {
            auto srcTime = std::filesystem::last_write_time(src, ec);
            std::error_code ec2;
            auto dstTime = std::filesystem::last_write_time(dst, ec2);
            if (!ec && !ec2 && srcTime > dstTime) {
                shouldCopy = true;
            }
        }

        if (shouldCopy) {
            if (auto bytes = TryReadBytes(src)) {
                if (WriteBytesAtomically(dst, *bytes)) {
                    ++report.migratedPortableFiles;
                    filesToRemove.push_back(src);
                }
            }
        } else {
            filesToRemove.push_back(src);
        }
    }

    for (const auto& f : filesToRemove) {
        std::filesystem::remove(f, ec);
    }

    // Remove obsolete updates cache inside portable data\ if present
    if (DirExists(portableDataDir / L"updates")) {
        std::filesystem::remove_all(portableDataDir / L"updates", ec);
    }

    // Remove data\ directory itself if now empty
    std::filesystem::remove(portableDataDir, ec);
}

void MigrateDataDirectorySchema(const std::filesystem::path& dataDir, ExecutionReport& report) {
    if (dataDir.empty()) return;

    const std::filesystem::path settingsPath = dataDir / L"settings.json";
    const std::filesystem::path openaiBinPath = dataDir / L"openai.bin";
    const bool hasVolcCreds = FileExists(dataDir / L"volcengine.bin");
    const bool hasAliCreds  = FileExists(dataDir / L"aliyun.bin");
    const bool hasSettings  = FileExists(settingsPath);
    const bool hasOpenAiBin = FileExists(openaiBinPath);

    if (!hasSettings && !hasVolcCreds && !hasAliCreds && !hasOpenAiBin) {
        return;
    }

    JsonValue oldRoot = JsonValue::Object();
    bool parsedExisting = false;
    if (hasSettings) {
        if (auto bytes = TryReadBytes(settingsPath)) {
            try {
                JsonValue parsed = JsonValue::Parse(*bytes);
                if (parsed.IsObject()) {
                    oldRoot = std::move(parsed);
                    parsedExisting = true;
                }
            } catch (...) {
            }
        }
    }

    const bool schemaNeedsUpdate = !parsedExisting
        ? (hasVolcCreds || hasAliCreds)
        : SettingsJsonHasLegacyFields(oldRoot);

    if (!schemaNeedsUpdate) {
        if (hasOpenAiBin) {
            std::error_code ec;
            if (std::filesystem::remove(openaiBinPath, ec)) {
                report.migratedOpenAiKey = true;
            }
        }
        return;
    }

    std::string source = oldRoot.Str("Source");
    std::string target = oldRoot.Str("Target");
    bool lightweightMode = oldRoot.Field("LightweightMode").AsBool(false);
    bool autoCheckUpdates = oldRoot.Field("AutoCheckUpdates").AsBool(true);
    bool autoInstallUpdates = oldRoot.Field("AutoInstallUpdates").AsBool(false);

    // Migrate suppliers & enabled translation IDs
    std::optional<JsonValue> biliSupplier;
    std::vector<JsonValue> otherSuppliers;
    std::unordered_set<std::string> validIds;
    std::vector<std::string> enabledIds;
    auto pushEnabledUnique = [&](const std::string& id) {
        if (id.empty() || id == "windows-ocr") return;
        if (std::find(enabledIds.begin(), enabledIds.end(), id) == enabledIds.end()) {
            enabledIds.push_back(id);
        }
    };

    if (oldRoot.HasField("Suppliers") && oldRoot.Field("Suppliers").IsArray()) {
        for (const auto& item : oldRoot.Field("Suppliers").AsArray()) {
            if (!item.IsObject()) continue;
            int kind = item.Field("Kind").AsInt(0);
            std::string id = item.Str("Id");
            std::string name = Trim(item.Str("Name"));
            if (kind == 0 || id == "bilibili") {
                if (!biliSupplier.has_value()) {
                    biliSupplier = MakeSupplierJson(
                        "bilibili", 0,
                        name.empty() ? "bilibili" : name,
                        item.Str("BaseUrl").empty() ? "https://index-translate.bilibili.com/v1" : item.Str("BaseUrl"),
                        item.Str("Model").empty() ? "Index-Translate-35B-A3B" : item.Str("Model"),
                        true,
                        item.Str("UserAgent").empty() ? "Index-Translate-Client/1.0" : item.Str("UserAgent"));
                }
                validIds.insert("bilibili");
            } else if (kind == 6 || id == "windows-ocr") {
                validIds.insert("windows-ocr");
            } else {
                if (id.empty()) id = "openai-" + RandomHexBytes(4);
                if (name.empty()) {
                    name = (kind == 2) ? "Google 翻译"
                         : (kind == 3) ? "Edge 翻译"
                         : (kind == 4) ? "火山引擎"
                         : (kind == 5) ? "阿里云" : "OpenAI 兼容";
                }
                validIds.insert(id);
                otherSuppliers.push_back(MakeSupplierJson(
                    id, kind, name,
                    item.Str("BaseUrl"), item.Str("Model"),
                    item.Field("AllowKeyless").AsBool(false),
                    item.Str("UserAgent")));
            }
        }

        if (oldRoot.HasField("EnabledTranslationIds") && oldRoot.Field("EnabledTranslationIds").IsArray()) {
            for (const auto& v : oldRoot.Field("EnabledTranslationIds").AsArray()) {
                if (v.IsString() && validIds.contains(v.AsString())) {
                    pushEnabledUnique(v.AsString());
                }
            }
        } else {
            pushEnabledUnique("bilibili");
        }
    } else {
        // Legacy v1.0.x TranslationProviders / TranslationEnabled / OpenAi / credential-only schema
        std::vector<int> legacyProviders;
        bool hasLegacyList = false;
        if (oldRoot.Field("TranslationProviders").IsArray()) {
            hasLegacyList = true;
            for (const auto& v : oldRoot.Field("TranslationProviders").AsArray()) {
                legacyProviders.push_back(v.AsInt(-1));
            }
        } else if (oldRoot.HasField("TranslationEnabled") || oldRoot.HasField("TranslationProvider")) {
            hasLegacyList = true;
            if (oldRoot.Field("TranslationEnabled").AsBool(true)) {
                legacyProviders.push_back(oldRoot.Field("TranslationProvider").AsInt(0));
            }
        } else if (hasVolcCreds) {
            hasLegacyList = true;
            legacyProviders.push_back(0); // Volcengine
        } else if (hasAliCreds) {
            hasLegacyList = true;
            legacyProviders.push_back(1); // Aliyun
        }

        auto hasLegacy = [&](int cp) {
            return std::find(legacyProviders.begin(), legacyProviders.end(), cp) != legacyProviders.end();
        };

        if (hasVolcCreds || hasLegacy(0)) {
            otherSuppliers.push_back(MakeSupplierJson("volcengine", 4, "火山引擎"));
            validIds.insert("volcengine");
            if (hasLegacy(0)) pushEnabledUnique("volcengine");
        }
        if (hasAliCreds || hasLegacy(1)) {
            otherSuppliers.push_back(MakeSupplierJson("aliyun", 5, "阿里云"));
            validIds.insert("aliyun");
            if (hasLegacy(1)) pushEnabledUnique("aliyun");
        }
        if (hasLegacy(3)) {
            otherSuppliers.push_back(MakeSupplierJson("google", 2, "Google 翻译"));
            validIds.insert("google");
            pushEnabledUnique("google");
        }
        if (hasLegacy(4)) {
            otherSuppliers.push_back(MakeSupplierJson("edge", 3, "Edge 翻译"));
            validIds.insert("edge");
            pushEnabledUnique("edge");
        }

        const JsonValue& legacyOpenAi = oldRoot.Field("OpenAi");
        if (legacyOpenAi.IsObject() &&
            (!legacyOpenAi.Str("BaseUrl").empty() || !legacyOpenAi.Str("Model").empty())) {
            std::string customId = "openai-" + RandomHexBytes(4);
            otherSuppliers.push_back(MakeSupplierJson(
                customId, 1, "OpenAI 兼容",
                legacyOpenAi.Str("BaseUrl"),
                legacyOpenAi.Str("Model"),
                legacyOpenAi.Field("AllowKeyless").AsBool(false),
                legacyOpenAi.Str("UserAgent")));
            validIds.insert(customId);
            if (hasOpenAiBin) {
                if (auto keyBytes = TryReadBytes(openaiBinPath)) {
                    if (WriteBytesAtomically(SupplierKeyFile(dataDir, customId), *keyBytes)) {
                        report.migratedOpenAiKey = true;
                    }
                }
            }
            if (hasLegacy(5)) pushEnabledUnique(customId);
        }

        if (!hasLegacyList || hasLegacy(2)) {
            pushEnabledUnique("bilibili");
        }
    }

    JsonValue suppliersArr = JsonValue::Array();
    suppliersArr.Push(biliSupplier.has_value() ? std::move(*biliSupplier) : MakeDefaultBilibiliJson());
    suppliersArr.Push(MakeDefaultWindowsOcrJson());
    for (auto& s : otherSuppliers) {
        suppliersArr.Push(std::move(s));
    }

    // Migrate OCR service selection
    std::string ocrService = "windows";
    if (oldRoot.HasField("OcrService") && oldRoot.Field("OcrService").IsString()) {
        std::string svc = ToLowerAscii(TrimView(oldRoot.Str("OcrService")));
        if (svc == "volcengine" && validIds.contains("volcengine")) ocrService = "volcengine";
        else if (svc == "aliyun" && validIds.contains("aliyun")) ocrService = "aliyun";
    } else if (oldRoot.HasField("OcrProvider")) {
        int legacyOcr = oldRoot.Field("OcrProvider").AsInt(-1);
        if (legacyOcr == 0 && hasVolcCreds && validIds.contains("volcengine")) {
            ocrService = "volcengine";
        } else if (legacyOcr == 1 && hasAliCreds && validIds.contains("aliyun")) {
            ocrService = "aliyun";
        }
    }

    // Migrate keyboard & mouse shortcut bindings (WPF Key -> Win32 Vk)
    JsonValue newBindings = JsonValue::Object();
    const JsonValue& oldBindings = oldRoot.Field("Bindings");
    if (oldBindings.IsObject()) {
        for (const auto& [keyStr, val] : oldBindings.AsObject()) {
            if (!val.IsObject()) continue;
            const char* canonicalName = nullptr;
            if (keyStr == "Translate" || keyStr == "1") canonicalName = "Translate";
            else if (keyStr == "Recognize" || keyStr == "2") canonicalName = "Recognize";
            else if (keyStr == "ScreenshotTranslate" || keyStr == "3") canonicalName = "ScreenshotTranslate";
            else continue;

            MigratedShortcut sc;
            sc.modifiers = static_cast<uint32_t>(val.Field("Modifiers").AsInt64(0));
            if (val.HasField("Vk")) {
                sc.vk = static_cast<uint32_t>(val.Field("Vk").AsInt64(0));
            } else if (val.HasField("Key")) {
                sc.vk = WpfKeyToVk(val.Field("Key").AsInt(0));
            }
            sc.doubleTap = val.Field("DoubleTap").AsBool(false);
            sc.mouseButton = val.Field("MouseButton").AsInt(0);
            if (sc.IsValid()) {
                newBindings.Set(canonicalName, sc.ToJson());
            }
        }
    }

    JsonValue newRoot = JsonValue::Object();
    if (!source.empty()) newRoot.Set("Source", source);
    if (!target.empty()) newRoot.Set("Target", target);
    newRoot.Set("LightweightMode", lightweightMode);
    newRoot.Set("AutoCheckUpdates", autoCheckUpdates);
    newRoot.Set("AutoInstallUpdates", autoInstallUpdates);
    newRoot.Set("Suppliers", std::move(suppliersArr));

    JsonValue enabledArr = JsonValue::Array();
    for (const auto& id : enabledIds) enabledArr.Push(id);
    newRoot.Set("EnabledTranslationIds", std::move(enabledArr));
    newRoot.Set("OcrService", ocrService);
    newRoot.Set("Bindings", std::move(newBindings));

    if (WriteTextAtomically(settingsPath, newRoot.Dump())) {
        report.migratedSettingsJson = true;
    }

    if (hasOpenAiBin) {
        std::error_code ec;
        std::filesystem::remove(openaiBinPath, ec);
    }
}

bool DirectoryContainsOnlyResourceDlls(const std::filesystem::path& subDir) {
    std::error_code ec;
    bool hasAny = false;
    for (const auto& entry : std::filesystem::directory_iterator(subDir, ec)) {
        if (!entry.is_regular_file(ec)) return false;
        std::wstring fn = entry.path().filename().wstring();
        for (wchar_t& ch : fn) ch = static_cast<wchar_t>(towlower(ch));
        if (!fn.ends_with(L".resources.dll")) return false;
        hasAny = true;
    }
    return hasAny;
}

void DeleteFileAccounting(const std::filesystem::path& filePath, ExecutionReport& report) {
    std::error_code ec;
    uint64_t sz = std::filesystem::file_size(filePath, ec);
    if (ec) sz = 0;
    SetFileAttributesW(filePath.c_str(), FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileW(filePath.c_str())) {
        ++report.deletedLegacyFiles;
        report.freedBytes += sz;
    }
}

void DeleteDirAccounting(const std::filesystem::path& dirPath, ExecutionReport& report) {
    if (!DirExists(dirPath)) return;
    std::error_code ec;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dirPath, ec)) {
        if (entry.is_regular_file(ec)) {
            uint64_t sz = entry.file_size(ec);
            if (!ec) report.freedBytes += sz;
            ++report.deletedLegacyFiles;
        }
    }
    std::filesystem::remove_all(dirPath, ec);
}

void CleanupLegacyDotNetDirectory(const CandidateDirInfo& info, ExecutionReport& report) {
    const std::filesystem::path& dir = info.path;
    if (!DirExists(dir) || !info.hasLegacyDotNetFiles) return;
    if (IsProtectedUserRootFolder(dir)) return;

    const std::filesystem::path selfPath = SelfExecutablePath();
    const bool hasNativeExe = IsNativeCppLuqriExecutable(dir / L"Luqri.exe");
    const bool hasModernInstallMarker = FileExists(dir / L".installed");
    const std::filesystem::path uninsExe = dir / L"unins000.exe";

    // Pure legacy v1.0.x Inno Setup install (no modern .installed marker and no native Luqri.exe):
    // invoke unins000.exe silently first so Windows "Installed Apps" & Start Menu entries are cleanly removed.
    if (!hasNativeExe && !hasModernInstallMarker && FileExists(uninsExe)) {
        std::wstring cmdLine = L"\"" + uninsExe.wstring() +
                               L"\" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        std::wstring workDir = dir.wstring();
        if (CreateProcessW(uninsExe.c_str(), cmdLine.data(), nullptr, nullptr, FALSE,
                           0, nullptr, workDir.c_str(), &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 20000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            ++report.uninstalledLegacyApps;
            Sleep(250);
        }
    }

    if (!DirExists(dir)) return;

    // Sweep remaining legacy .NET / WPF files while strictly preserving any modern native Luqri files
    std::error_code ec;
    std::vector<std::filesystem::path> filesToDelete;
    std::vector<std::filesystem::path> dirsToDelete;

    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        const std::filesystem::path p = entry.path();
        if (SamePathCaseInsensitive(p, selfPath)) continue;

        std::wstring nameLower = p.filename().wstring();
        for (wchar_t& ch : nameLower) ch = static_cast<wchar_t>(towlower(ch));

        if (entry.is_directory(ec)) {
            if (nameLower == L"zh-hans" || nameLower == L"zh-hant" ||
                DirectoryContainsOnlyResourceDlls(p)) {
                dirsToDelete.push_back(p);
            }
            continue;
        }

        if (!entry.is_regular_file(ec)) continue;

        // Preserve modern Luqri files when new version is already present in this folder
        if (nameLower == L"luqri.exe") {
            if (!IsNativeCppLuqriExecutable(p)) {
                filesToDelete.push_back(p);
            }
            continue;
        }
        if (hasNativeExe && (nameLower == L"lucide-license.txt" || nameLower == L".installed")) {
            continue;
        }
        if (hasNativeExe && hasModernInstallMarker && nameLower.starts_with(L"unins")) {
            continue;
        }

        // Delete .NET / WPF runtime files & legacy artifacts
        if (nameLower.ends_with(L".dll") ||
            nameLower.ends_with(L".pdb") ||
            nameLower.ends_with(L".deps.json") ||
            nameLower.ends_with(L".runtimeconfig.json") ||
            nameLower.ends_with(L".prev") ||
            nameLower.ends_with(L".old") ||
            (!hasNativeExe && (nameLower == L"lucide-license.txt" || nameLower.starts_with(L"unins")))) {
            filesToDelete.push_back(p);
        }
    }

    for (const auto& d : dirsToDelete) {
        DeleteDirAccounting(d, report);
    }
    for (const auto& f : filesToDelete) {
        DeleteFileAccounting(f, report);
    }

    // If the old install folder is now completely empty, remove the empty folder as well
    if (!hasNativeExe && DirExists(dir)) {
        std::filesystem::remove(dir, ec);
    }
}

std::filesystem::path LocateActiveNativeLuqriExe(const MigrateOptions& opts,
                                                 const InspectionPlan& plan,
                                                 const std::filesystem::path& stoppedNativeExe) {
    if (!stoppedNativeExe.empty() && IsNativeCppLuqriExecutable(stoppedNativeExe)) {
        return stoppedNativeExe;
    }
    for (const auto& d : opts.extraDirs) {
        std::filesystem::path cand = d / L"Luqri.exe";
        if (IsNativeCppLuqriExecutable(cand)) return cand;
    }
    std::filesystem::path besideSelf = SelfExecutablePath().parent_path() / L"Luqri.exe";
    if (!opts.noSystemScan && IsNativeCppLuqriExecutable(besideSelf)) {
        return besideSelf;
    }
    if (!plan.legacyRunExePath.empty() && IsNativeCppLuqriExecutable(plan.legacyRunExePath)) {
        return plan.legacyRunExePath;
    }
    for (const auto& d : plan.dirs) {
        std::filesystem::path cand = d.path / L"Luqri.exe";
        if (IsNativeCppLuqriExecutable(cand)) return cand;
    }
    if (!plan.startupShortcutPath.empty() && FileExists(plan.startupShortcutPath)) {
        std::filesystem::path target = ReadShortcutTargetPath(plan.startupShortcutPath);
        if (IsNativeCppLuqriExecutable(target)) return target;
    }
    return {};
}

ExecutionReport ExecuteMigrationPlan(const MigrateOptions& opts, const InspectionPlan& plan) {
    ExecutionReport report;

    std::vector<std::filesystem::path> targetDirs;
    for (const auto& d : plan.dirs) targetDirs.push_back(d.path);

    // 1. Stop any running Luqri processes before modifying files
    RunningProcessResult procRes = StopRunningLuqriProcesses(targetDirs, opts.noSystemScan);
    report.stoppedProcesses = procRes.stoppedCount;

    // 2. Transfer any transitional portable <dir>\data\* files into %LOCALAPPDATA%\Luqri
    for (const auto& d : plan.dirs) {
        if (d.hasPortableDataDir) {
            TransferPortableDataDirectory(d.path / L"data", plan.dataDir, report);
        }
    }

    // 3. Migrate %LOCALAPPDATA%\Luqri\settings.json & credentials to pure modern schema
    MigrateDataDirectorySchema(plan.dataDir, report);

    // 4. Clean up legacy v1.0.x .NET/WPF application files
    for (const auto& d : plan.dirs) {
        if (d.hasLegacyDotNetFiles) {
            CleanupLegacyDotNetDirectory(d, report);
        }
    }

    // 5. Migrate & clean legacy HKCU\...\Run\Luqri registry startup entry
    std::filesystem::path nativeExe = LocateActiveNativeLuqriExe(opts, plan, procRes.nativeExeToRelaunch);
    if (plan.legacyRunCommand.has_value() && !opts.runRegPath.empty()) {
        if (DeleteRegValueIfPresent(HKEY_CURRENT_USER, opts.runRegPath, kRunValueName)) {
            report.cleanedRegistryRun = true;
        }
        if (!nativeExe.empty() && !plan.startupShortcutPath.empty()) {
            if (WriteStartupShortcut(plan.startupShortcutPath, nativeExe)) {
                report.createdStartupShortcut = true;
            }
        }
    }

    // Remove dangling Startup\Luqri.lnk if it points to a deleted legacy executable
    if (!plan.startupShortcutPath.empty() && FileExists(plan.startupShortcutPath)) {
        std::filesystem::path lnkTarget = ReadShortcutTargetPath(plan.startupShortcutPath);
        if (!lnkTarget.empty() && (!FileExists(lnkTarget) || !IsNativeCppLuqriExecutable(lnkTarget))) {
            if (!nativeExe.empty()) {
                if (WriteStartupShortcut(plan.startupShortcutPath, nativeExe)) {
                    report.createdStartupShortcut = true;
                }
            } else if (DeleteFileW(plan.startupShortcutPath.c_str())) {
                report.removedBrokenShortcut = true;
            }
        }
    }

    // 6. Relaunch native Luqri.exe if it was running prior to migration
    if (!procRes.nativeExeToRelaunch.empty() && IsNativeCppLuqriExecutable(procRes.nativeExeToRelaunch)) {
        std::wstring cmdLine = L"\"" + procRes.nativeExeToRelaunch.wstring() + L"\" --startup";
        std::wstring workDir = procRes.nativeExeToRelaunch.parent_path().wstring();
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        BOOL ok = CreateProcessW(procRes.nativeExeToRelaunch.c_str(), cmdLine.data(),
                                 nullptr, nullptr, FALSE, CREATE_BREAKAWAY_FROM_JOB,
                                 nullptr, workDir.c_str(), &si, &pi);
        if (!ok) {
            std::wstring cmdLineRetry = L"\"" + procRes.nativeExeToRelaunch.wstring() + L"\" --startup";
            ok = CreateProcessW(procRes.nativeExeToRelaunch.c_str(), cmdLineRetry.data(),
                                nullptr, nullptr, FALSE, 0,
                                nullptr, workDir.c_str(), &si, &pi);
        }
        if (ok) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            report.relaunchedNativeApp = true;
        }
    }

    return report;
}

// ======================== Native Dialog UI ========================

std::wstring FormatBytesReadable(uint64_t bytes) {
    wchar_t buf[64]{};
    if (bytes >= 1024ULL * 1024) {
        double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
        std::swprintf(buf, 64, L"%.1f MB", mb);
    } else if (bytes >= 1024ULL) {
        double kb = static_cast<double>(bytes) / 1024.0;
        std::swprintf(buf, 64, L"%.1f KB", kb);
    } else {
        std::swprintf(buf, 64, L"%llu B", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

bool ConfirmWithUserDialog(const InspectionPlan& plan) {
    std::wstring details;
    auto addLine = [&](const std::wstring& line) {
        if (!details.empty()) details += L"\n";
        details += L"• " + line;
    };

    for (const auto& d : plan.dirs) {
        if (d.hasPortableDataDir) {
            addLine(L"转移旧便携目录配置数据：" + (d.path / L"data").wstring());
        }
    }
    if (plan.needsConfigMigration || plan.hasLegacyOpenAiBin) {
        addLine(L"迁移旧版配置文件与密钥至新版格式：" + plan.dataDir.wstring());
    }
    if (plan.legacyRunCommand.has_value()) {
        addLine(L"清理注册表开机自启项并迁移为启动文件夹快捷方式");
    } else if (plan.hasDanglingStartupLnk) {
        addLine(L"修复或清理指向旧版本的启动快捷方式 Luqri.lnk");
    }
    for (const auto& d : plan.dirs) {
        if (d.hasLegacyDotNetFiles) {
            if (d.hasNativeLuqriExe) {
                addLine(L"清理程序目录内的旧版 .NET/WPF 残留文件（保留新版 Luqri.exe）：" + d.path.wstring());
            } else {
                addLine(L"卸载并清理旧版 .NET/WPF 程序目录：" + d.path.wstring());
            }
        }
    }

    const TASKDIALOG_BUTTON buttons[] = {
        {IDOK, L"开始清理并迁移"},
        {IDCANCEL, L"取消"}
    };

    TASKDIALOGCONFIG tdc{};
    tdc.cbSize = sizeof(tdc);
    tdc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    tdc.pszWindowTitle = L"Luqri 旧版清理与迁移工具";
    tdc.pszMainIcon = TD_INFORMATION_ICON;
    tdc.pszMainInstruction = L"检测到旧版 Luqri 数据或残留文件";
    tdc.pszContent = details.c_str();
    tdc.pButtons = buttons;
    tdc.cButtons = static_cast<UINT>(std::size(buttons));
    tdc.nDefaultButton = IDOK;

    int pressed = 0;
    if (SUCCEEDED(TaskDialogIndirect(&tdc, &pressed, nullptr, nullptr))) {
        return pressed == IDOK;
    }

    std::wstring fallback = L"检测到以下旧版项目，是否立即清理并迁移至新版格式？\n\n" + details;
    return MessageBoxW(nullptr, fallback.c_str(), L"Luqri 旧版清理与迁移工具",
                       MB_OKCANCEL | MB_ICONQUESTION) == IDOK;
}

void ShowNothingToDoDialog() {
    TASKDIALOGCONFIG tdc{};
    tdc.cbSize = sizeof(tdc);
    tdc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    tdc.dwCommonButtons = TDCBF_OK_BUTTON;
    tdc.pszWindowTitle = L"Luqri 旧版清理与迁移工具";
    tdc.pszMainIcon = TD_INFORMATION_ICON;
    tdc.pszMainInstruction = L"未检测到旧版残留或待迁移配置";
    tdc.pszContent = L"当前系统未发现旧版 Luqri (.NET/WPF) 残留文件、旧版配置结构或注册表自启项，无需执行清理或迁移。";

    int pressed = 0;
    if (FAILED(TaskDialogIndirect(&tdc, &pressed, nullptr, nullptr))) {
        MessageBoxW(nullptr, tdc.pszContent, tdc.pszWindowTitle, MB_OK | MB_ICONINFORMATION);
    }
}

void ShowCompletionDialog(const ExecutionReport& rep) {
    std::wstring summary;
    auto addLine = [&](const std::wstring& line) {
        if (!summary.empty()) summary += L"\n";
        summary += L"• " + line;
    };

    if (rep.migratedPortableFiles > 0) {
        addLine(L"已转移旧便携目录配置与密钥文件 " + std::to_wstring(rep.migratedPortableFiles) + L" 个");
    }
    if (rep.migratedSettingsJson) {
        addLine(L"已将旧版配置与快捷键完整迁移至新版供应商配置格式");
    }
    if (rep.migratedOpenAiKey) {
        addLine(L"已迁移旧版 OpenAI 兼容密钥并清理冗余密钥文件");
    }
    if (rep.cleanedRegistryRun) {
        if (rep.createdStartupShortcut) {
            addLine(L"已清理旧版注册表开机自启项，并迁移为启动目录 Luqri.lnk");
        } else {
            addLine(L"已清理旧版注册表开机自启项（安装或放置新版后可在设置中开启自启）");
        }
    } else if (rep.removedBrokenShortcut) {
        addLine(L"已清理失效的旧版启动快捷方式 Luqri.lnk");
    }
    if (rep.uninstalledLegacyApps > 0) {
        addLine(L"已静默卸载旧版安装记录");
    }
    if (rep.deletedLegacyFiles > 0) {
        addLine(L"已清理旧版残留文件 " + std::to_wstring(rep.deletedLegacyFiles) +
                L" 个（释放 " + FormatBytesReadable(rep.freedBytes) + L"）");
    }
    if (rep.relaunchedNativeApp) {
        addLine(L"已自动重新启动新版 Luqri");
    }
    if (summary.empty()) {
        addLine(L"已完成检查与清理，所有配置均已是最新格式。");
    }

    TASKDIALOGCONFIG tdc{};
    tdc.cbSize = sizeof(tdc);
    tdc.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_SIZE_TO_CONTENT;
    tdc.dwCommonButtons = TDCBF_OK_BUTTON;
    tdc.pszWindowTitle = L"Luqri 旧版清理与迁移工具";
    tdc.pszMainIcon = TD_INFORMATION_ICON;
    tdc.pszMainInstruction = L"旧版清理与配置迁移已完成";
    tdc.pszContent = summary.c_str();

    int pressed = 0;
    if (FAILED(TaskDialogIndirect(&tdc, &pressed, nullptr, nullptr))) {
        MessageBoxW(nullptr, summary.c_str(), tdc.pszWindowTitle, MB_OK | MB_ICONINFORMATION);
    }
}

MigrateOptions ParseCommandLineOptions() {
    MigrateOptions opts;

    std::wstring envAppData = ReadEnvWide(L"LUQRI_APPDATA_DIR");
    if (!envAppData.empty()) {
        opts.dataDir = std::filesystem::path(envAppData);
    } else {
        std::filesystem::path localAppData = KnownFolderOrEmpty(FOLDERID_LocalAppData);
        if (!localAppData.empty()) {
            opts.dataDir = localAppData / L"Luqri";
        }
    }

    std::wstring envStartup = ReadEnvWide(L"LUQRI_STARTUP_DIR");
    if (!envStartup.empty()) {
        opts.startupDir = std::filesystem::path(envStartup);
    } else {
        opts.startupDir = KnownFolderOrEmpty(FOLDERID_Startup);
    }

    std::wstring envRunReg = ReadEnvWide(L"LUQRI_RUN_REG_PATH");
    opts.runRegPath = envRunReg.empty() ? kDefaultRunRegPath : envRunReg;

    std::wstring envUninsReg = ReadEnvWide(L"LUQRI_UNINSTALL_REG_PATH");
    opts.uninstallRegPath = envUninsReg.empty() ? kDefaultUninstallRegPath : envUninsReg;

    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"--silent") == 0 || _wcsicmp(argv[i], L"-y") == 0) {
                opts.silent = true;
            } else if (_wcsicmp(argv[i], L"--no-system-scan") == 0) {
                opts.noSystemScan = true;
                if (envRunReg.empty()) opts.runRegPath.clear();
                if (envUninsReg.empty()) opts.uninstallRegPath.clear();
            } else if (_wcsicmp(argv[i], L"--dir") == 0 && i + 1 < argc) {
                opts.extraDirs.emplace_back(argv[++i]);
            } else if (_wcsicmp(argv[i], L"--data-dir") == 0 && i + 1 < argc) {
                opts.dataDir = std::filesystem::path(argv[++i]);
            } else if (_wcsicmp(argv[i], L"--startup-dir") == 0 && i + 1 < argc) {
                opts.startupDir = std::filesystem::path(argv[++i]);
            }
        }
        LocalFree(argv);
    }

    return opts;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    luqri::ComInitializer comInit(COINIT_APARTMENTTHREADED);

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_WIN95_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    MigrateOptions opts = ParseCommandLineOptions();
    InspectionPlan plan = BuildInspectionPlan(opts);

    if (!plan.HasAnyWork()) {
        if (!opts.silent) {
            ShowNothingToDoDialog();
        }
        return 0;
    }

    if (!opts.silent && !ConfirmWithUserDialog(plan)) {
        return 0;
    }

    ExecutionReport report = ExecuteMigrationPlan(opts, plan);

    if (!opts.silent) {
        ShowCompletionDialog(report);
    }
    return 0;
}
