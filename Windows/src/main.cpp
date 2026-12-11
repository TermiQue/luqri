#include "common.hpp"
#include "frontend_app.hpp"
#include "resident_app.hpp"

#include <commctrl.h>
#include <shellapi.h>

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    luqri::ComInitializer comInit(COINIT_APARTMENTTHREADED);

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_WIN95_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);

    bool isWindowSession = false;
    bool isStartup = false;
    bool openSettings = false;

    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"--window-session") == 0) {
                isWindowSession = true;
            } else if (_wcsicmp(argv[i], L"--startup") == 0) {
                isStartup = true;
            } else if (_wcsicmp(argv[i], L"--settings") == 0) {
                openSettings = true;
            }
        }
        LocalFree(argv);
    }

    if (isWindowSession) {
        luqri::FrontendApp frontend;
        return frontend.Run();
    }

    luqri::UniqueHandle settingsEvent(CreateEventW(nullptr, FALSE, FALSE, L"Local\\Luqri.Windows.Settings"));
    luqri::UniqueHandle instanceMutex(CreateMutexW(nullptr, FALSE, L"Local\\Luqri.Windows"));
    DWORD mutexErr = GetLastError();

    if (!instanceMutex.IsValid() || mutexErr == ERROR_ALREADY_EXISTS) {
        if (!isStartup && settingsEvent.IsValid()) {
            SetEvent(settingsEvent.Get());
        }
        return 0;
    }

    luqri::ResidentApp resident(settingsEvent.Get(), openSettings);
    return resident.Run();
}
