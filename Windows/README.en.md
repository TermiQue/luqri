# Windows requirements

[简体中文](README.md) · **English**

[Overview](../README.en.md) · [Update specification](../docs/auto-update.en.md) · [Contribution guidelines](../AGENTS.en.md)

## Platform and architecture

- Support x64 and ARM64 on Windows 10 version 1703 (10.0.15063) or later.
- Use C++20, Win32, Direct2D, and DirectWrite. Builds require Visual Studio 2022 with C++ tools for the target architecture, the Windows SDK, and CMake 3.20 or later. Installers use Inno Setup 6.
- The background process owns the tray icon, global shortcuts, and update schedule. A separate process hosts the translation and settings windows. The two processes communicate through pipes. In lightweight mode, the window process should exit when the last window closes.
- Store preferences and cached usage data in `%LOCALAPPDATA%\Luqri`. Protect credentials with DPAPI.

## Translation and OCR

- Use bilibili online translation and Windows.Media.Ocr by default. Use UI Automation to read selections, WinHTTP for network requests, and SAPI for speech.
- Allow multiple translation providers at once and one OCR provider at a time. Screen OCR copies text to the clipboard. Screenshot translation displays both the source and translation in the floating window.
- Image translation supports two modes. Native mode (原生) uses Alibaba Cloud or Volcengine. Composite mode (拼接) recognizes text locally, translates it, and draws the translation over the original image. The comparison view places images side by side or stacks them according to their aspect ratio.
- All four shortcuts must be customizable. The defaults are `Alt + 1` for selection translation, `Alt + 2` for screen OCR, `Alt + 3` for screenshot translation, and `Alt + 4` for image translation.

## Builds and releases

The major, minor, and patch versions must match across the [CMake project and version macros](CMakeLists.txt), [version resources](Luqri.rc), [application manifest](app.manifest), and [installer](Luqri.iss).

| Architecture | Standalone executable | Installer |
| --- | --- | --- |
| x64 | `Luqri-{version}-Windows-x64.exe` | `Luqri-{version}-Setup-Windows-x64.exe` |
| arm64 | `Luqri-{version}-Windows-arm64.exe` | `Luqri-{version}-Setup-Windows-arm64.exe` |

Use the release number without a leading `v` for `{version}`. The `Setup` marker follows the version. Build both executables for each architecture. Only installers matching the app’s build architecture qualify for release and automatic updates.

The tray menu must show update status and provide access to Settings → About. An in-place upgrade must preserve user preferences and restart the app after installation.
