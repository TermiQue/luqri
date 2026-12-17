<p align="center">
  <img src="README.assets/cover.webp" alt="Coral reef beneath clear water" width="100%">
</p>

<p align="center">
  <img src="README.assets/icon.png" alt="Luqri icon" width="88" height="88">
</p>

<h1 align="center">Luqri</h1>

<p align="center"><a href="README.md">简体中文</a> · <strong>English</strong></p>

<p align="center">Lightweight, native translation and OCR for the macOS menu bar and Windows system tray</p>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-MIT-2f745f?style=flat-square" alt="MIT License"></a>
  <a href="#downloads"><img src="https://img.shields.io/badge/Platform-macOS%20%7C%20Windows-426b80?style=flat-square" alt="macOS and Windows"></a>
  <a href="https://github.com/TermiQue/luqri/releases/latest"><img src="https://img.shields.io/github/v/release/TermiQue/luqri?style=flat-square" alt="Latest release"></a>
</p>

---

[Downloads](#downloads) · [Services](#services) · [Development and feedback](#development-and-feedback)

Translate text without leaving the app you’re using. Select a passage in a document, web page, or chat and press a shortcut. If you can’t select the text, draw a rectangle around it to copy or translate it. You can also type or paste text into the translation window.

## Features

- **Translate a selection.** View the translation in a floating window and edit the source text there.

  ![On macOS, selecting English text and pressing Option D opens a window with the Chinese translation.](README.assets/selection-translation.webp)

- **Copy text from the screen.** Optical character recognition (OCR) extracts text from the area you select and copies it to the clipboard.

  ![On macOS, Option W starts area selection. Command V pastes the recognized text into a note.](README.assets/screenshot-copy.webp)

- **Translate a screenshot.** Compare the recognized text and translation in the same window.

  ![On macOS, Option S starts area selection. The window shows recognition progress and then the translation.](README.assets/screenshot-translation.webp)

- **Check cloud usage.** Hover over the usage indicators in Settings to see translation and OCR totals and limits.

  ![Translation and OCR usage indicators in macOS settings.](README.assets/cloud-usage.webp)

- **Lightweight mode.** When the last window closes, Luqri can release the window process. The menu bar or tray icon and global shortcuts stay available.

## Downloads

[Latest stable release](https://github.com/TermiQue/luqri/releases/latest)

| System | [v1.0.4 downloads](https://github.com/TermiQue/luqri/releases/tag/v1.0.4) | Settings |
| --- | --- | --- |
| macOS 15.0 or later, Apple silicon | [Luqri-macOS-arm64.dmg](https://github.com/TermiQue/luqri/releases/download/v1.0.4/Luqri-macOS-arm64.dmg) | Luqri menu bar icon |
| Windows 10 version 1703 or later, x64 | [Luqri-Setup-Windows-x64.exe](https://github.com/TermiQue/luqri/releases/download/v1.0.4/Luqri-Setup-Windows-x64.exe) | Luqri tray icon |
| Windows 10 version 1703 or later, ARM64 | [Luqri-Setup-Windows-arm64.exe](https://github.com/TermiQue/luqri/releases/download/v1.0.4/Luqri-Setup-Windows-arm64.exe) | Luqri tray icon |

Upgrading from **1.0.3** requires a manual download. The 1.0.4 macOS disk image has an ad hoc signature and has not been notarized by Apple. The Windows installers have no Authenticode signature.

## Default shortcuts

| Action | macOS | Windows |
| --- | --- | --- |
| Translate selected text | ⌥ D | Alt + 1 |
| Copy text from a screen region | ⌥ W | Alt + 2 |
| Translate text in a screen region | ⌥ S | Alt + 3 |

Shortcuts are customizable in Settings (设置). On macOS, reading selected text requires Accessibility permission and capturing the screen requires Screen Recording permission. Windows OCR uses the recognition languages installed on your system.

## Services

macOS uses Apple Translation and Vision by default. Windows uses bilibili online translation and Windows OCR. Neither default configuration requires your own API key.

Both platforms support OpenAI-compatible services, bilibili, Google Translate, Edge translation, [Volcengine](docs/volcengine.en.md), and [Alibaba Cloud](docs/aliyun.en.md). Credentials are managed under Settings → Providers (设置 → 供应商).

- **Translation (翻译服务)** supports multiple providers at once. Each enabled online provider receives the text to translate, including text extracted from screenshots.
- **OCR (OCR 服务)** uses one provider at a time. System OCR runs locally. Cloud OCR sends the selected image to the provider.
- **Usage** reflects the limits built into Luqri. Reports can be delayed. Check your provider’s billing records for actual usage and charges.

## Updates

Settings → About (设置 → 关于) lets you check manually or turn off automatic checks. Background checks fetch only the manifest. Once you approve a download, you can follow its progress or cancel it. Luqri verifies the file size and SHA-256 digest before opening the package and checks the running version after restart.

- **macOS** — Drag Luqri from the disk image into Applications to replace the previous copy, then quit and reopen Luqri. If selection or screen capture stops working, grant the relevant permissions again.
- **Windows** — The tray menu shows update status. Setup upgrades the installed app and restarts it. Standalone executables do not update automatically.

## Development and feedback

A background process handles shortcuts and update checks. A separate process manages windows. See the [macOS requirements](macOS/README.en.md), [Windows requirements](Windows/README.en.md), and [update specification](docs/auto-update.en.md).

[GitHub Issues](https://github.com/TermiQue/luqri/issues) is open for questions, bug reports, and suggestions. Include your OS version, architecture, Luqri version, and steps to reproduce. Remove credentials and sensitive content. Follow the [contribution guidelines](AGENTS.en.md) and submit changes to `main` through a pull request.

## License

Luqri uses the [MIT License](LICENSE). Lucide icon licenses are included with the [macOS](macOS/Luqri/Lucide-LICENSE.txt) and [Windows](Windows/Lucide-LICENSE.txt) sources.
