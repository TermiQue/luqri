# macOS requirements

[简体中文](README.md) · **English**

[Overview](../README.en.md) · [Update specification](../docs/auto-update.en.md) · [Contribution guidelines](../AGENTS.en.md)

## Platform and architecture

- Require macOS 15.0 or later. Release builds target Apple silicon (arm64).
- Use Swift 6, AppKit, and SwiftUI with Xcode 16.3 or later.
- The background process owns the menu bar item, global shortcuts, and update schedule. A separate process hosts the translation and settings windows. The two processes communicate through pipes. In lightweight mode, the window process should exit when the last window closes.
- Request Accessibility permission when reading a selection and Screen Recording permission when capturing the screen. Denying a permission must leave unrelated features available. Configured shortcuts must work again when Accessibility access is restored.

## Translation and OCR

- Use Apple Translation and Vision by default, ScreenCaptureKit for screenshots, and AVFoundation for speech.
- Allow multiple translation providers at once and one OCR provider at a time. Screen OCR copies recognized text to the clipboard. Screenshot translation displays both the source and translation in the floating window.
- All three shortcuts must be customizable. The defaults are `⌥ D` for selection translation, `⌥ W` for screen OCR, and `⌥ S` for screenshot translation.

## Builds and releases

- In [Build.xcconfig](Build.xcconfig), `MARKETING_VERSION` must match the release version. `CURRENT_PROJECT_VERSION` is a separate build number.
- Releases must pass the [macOS tests](scripts/test-apple.sh) and checks for the app signature, target architecture, and disk image integrity.
- The release image must be named `Luqri-{version}-macOS-arm64.dmg` and contain `Luqri.app`. Omit the leading `v` from `{version}`. The updater may open only a verified image. The user replaces the app.
