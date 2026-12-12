#include "common.hpp"
#include "frontend_app.hpp"
#include "resident_app.hpp"
#include "updater.hpp"

#include <commctrl.h>
#include <cwchar>
#include <shellapi.h>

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
    if (DWORD tLen = GetEnvironmentVariableW(L"LUQRI_TEST_INSTANCE_ID", testInstanceId, 128);
        tLen > 0 && tLen < 128) {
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
