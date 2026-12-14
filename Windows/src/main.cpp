#include "common.hpp"
#include "frontend_app.hpp"
#include "resident_app.hpp"
#include "updater.hpp"

#include <commctrl.h>
#include <cwchar>
#include <shellapi.h>

namespace {

std::wstring QueryProcessKernelImagePath(HANDLE process) {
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

bool StatExeSignature(const std::wstring& path, uint64_t& outWriteTime, uint64_t& outSize) noexcept {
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

bool TryRetireOutdatedResidentInstance() noexcept {
    HWND existingHost = FindWindowW(L"Luqri.ResidentHostWindow", L"LuqriResidentHost");
    if (!existingHost || !IsWindow(existingHost)) return false;

    DWORD existingPid = 0;
    GetWindowThreadProcessId(existingHost, &existingPid);
    if (existingPid == 0 || existingPid == GetCurrentProcessId()) return false;

    luqri::UniqueHandle existingProc(
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, existingPid));
    if (!existingProc.IsValid()) {
        existingProc.Reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, existingPid));
    }

    std::wstring existingImg = QueryProcessKernelImagePath(existingProc.Get());
    std::wstring selfImg = QueryProcessKernelImagePath(GetCurrentProcess());
    if (selfImg.empty()) return false;

    uint64_t existWt = 0, existSz = 0;
    uint64_t selfWt = 0, selfSz = 0;
    bool existStat = StatExeSignature(existingImg, existWt, existSz);
    bool selfStat = StatExeSignature(selfImg, selfWt, selfSz);

    bool sameBinary = !existingImg.empty() &&
                      (_wcsicmp(existingImg.c_str(), selfImg.c_str()) == 0) &&
                      existStat && selfStat &&
                      existWt == selfWt && existSz == selfSz;
    if (sameBinary) {
        return false;
    }

    // Existing resident process is an older/replaced binary (e.g. renamed .old/.prev or another folder):
    // ask it to exit gracefully so resident and frontend sessions never run mismatched versions.
    PostMessageW(existingHost, WM_CLOSE, 0, 0);

    DWORD accessCheck = WaitForSingleObject(existingProc.Get(), 0);
    if (existingProc.IsValid() && accessCheck != WAIT_FAILED) {
        WaitForSingleObject(existingProc.Get(), 5000);
    } else {
        for (int i = 0; i < 100 && IsWindow(existingHost); ++i) {
            Sleep(50);
        }
    }
    return true;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    luqri::ComInitializer comInit(COINIT_APARTMENTTHREADED);

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_WIN95_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    bool isWindowSession = false;
    bool isStartup = false;
    bool openSettings = false;
    bool notifyUpdated = false;
    DWORD waitPid = 0;

    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"--window-session") == 0) {
                isWindowSession = true;
            } else if (_wcsicmp(argv[i], L"--startup") == 0) {
                isStartup = true;
            } else if (_wcsicmp(argv[i], L"--settings") == 0) {
                openSettings = true;
            } else if (_wcsicmp(argv[i], L"--notify-updated") == 0) {
                notifyUpdated = true;
            } else if (_wcsicmp(argv[i], L"--wait-pid") == 0 && i + 1 < argc) {
                waitPid = static_cast<DWORD>(wcstoul(argv[++i], nullptr, 10));
            }
        }
        LocalFree(argv);
    }

    if (isWindowSession) {
        luqri::FrontendApp frontend;
        return frontend.Run();
    }

    if (waitPid != 0 && waitPid != GetCurrentProcessId()) {
        luqri::UniqueHandle oldProc(OpenProcess(SYNCHRONIZE, FALSE, waitPid));
        if (oldProc.IsValid()) {
            WaitForSingleObject(oldProc.Get(), 15000);
        }
    }

    std::wstring mutexName = L"Local\\Luqri.Windows";
    std::wstring eventName = L"Local\\Luqri.Windows.Settings";
    wchar_t testInstanceId[128]{};
    bool hasTestInstanceOverride = false;
    if (DWORD tLen = GetEnvironmentVariableW(L"LUQRI_TEST_INSTANCE_ID", testInstanceId, 128);
        tLen > 0 && tLen < 128) {
        hasTestInstanceOverride = true;
        mutexName += L".";
        mutexName.append(testInstanceId, tLen);
        eventName += L".";
        eventName.append(testInstanceId, tLen);
    }

    luqri::UniqueHandle settingsEvent(CreateEventW(nullptr, FALSE, FALSE, eventName.c_str()));
    luqri::UniqueHandle instanceMutex;
    DWORD mutexErr = 0;
    int maxAttempts = (waitPid != 0 || notifyUpdated) ? 25 : 1;
    for (int attempt = 0; attempt < maxAttempts; ++attempt) {
        instanceMutex.Reset(CreateMutexW(nullptr, FALSE, mutexName.c_str()));
        mutexErr = GetLastError();
        if (instanceMutex.IsValid() && mutexErr != ERROR_ALREADY_EXISTS) {
            break;
        }
        if (attempt + 1 < maxAttempts) {
            instanceMutex.Reset();
            Sleep(80);
        }
    }

    if (instanceMutex.IsValid() && mutexErr == ERROR_ALREADY_EXISTS && !hasTestInstanceOverride) {
        instanceMutex.Reset();
        if (TryRetireOutdatedResidentInstance()) {
            for (int attempt = 0; attempt < 40; ++attempt) {
                instanceMutex.Reset(CreateMutexW(nullptr, FALSE, mutexName.c_str()));
                mutexErr = GetLastError();
                if (instanceMutex.IsValid() && mutexErr != ERROR_ALREADY_EXISTS) {
                    if (!isStartup) {
                        openSettings = true;
                    }
                    break;
                }
                instanceMutex.Reset();
                Sleep(60);
            }
        }
    }

    if (!instanceMutex.IsValid() || mutexErr == ERROR_ALREADY_EXISTS) {
        if (!isStartup && settingsEvent.IsValid()) {
            SetEvent(settingsEvent.Get());
        }
        return 0;
    }

    luqri::CleanupUpdateArtifactsOnStartup();

    luqri::ResidentApp resident(settingsEvent.Get(), openSettings, notifyUpdated);
    return resident.Run();
}
