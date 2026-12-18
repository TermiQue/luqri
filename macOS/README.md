# macOS 技术要求

**简体中文** · [English](README.en.md)

[项目说明](../README.md) · [自动更新规范](../docs/auto-update.md) · [协作规范](../AGENTS.md)

## 平台与架构

- 最低系统版本为 macOS 15.0，正式发布架构为 Apple Silicon arm64。
- 使用 Swift 6、AppKit 和 SwiftUI，构建环境为 Xcode 16.3 或更高版本。
- 常驻进程负责菜单栏、全局快捷键和更新调度。翻译浮窗和设置由独立窗口进程承载，两个进程通过管道通信。轻量模式下，所有窗口关闭后应释放窗口进程。
- 取词按需申请辅助功能权限，截图按需申请屏幕录制权限。拒绝授权不得影响无关功能。恢复辅助功能授权后，已配置的快捷键应重新生效。

## 翻译与识别

- 默认使用 Apple Translation 和 Vision。截图使用 ScreenCaptureKit，朗读使用 AVFoundation。
- 翻译允许同时启用多个供应商，OCR 每次只使用一个服务。图片翻译支持原生（阿里云、火山引擎）与拼接（本地 OCR + 文本翻译 + 原图重绘）两种模式。截图识别结果写入剪贴板，截图翻译在浮窗中显示原文与译文，图片翻译根据图像长宽自适应横向或竖向对比展示。
- 默认快捷键为划词翻译 `⌥ D`、OCR 识别 `⌥ W`、OCR 翻译 `⌥ E`、图片翻译 `⌥ S`，均可自定义。

## 构建与发布

- [Build.xcconfig](Build.xcconfig) 中的 `MARKETING_VERSION` 必须与正式版本号一致，`CURRENT_PROJECT_VERSION` 为独立构建号。
- 发布前须通过 [macOS 测试](scripts/test-apple.sh)，核验应用签名、目标架构和镜像完整性。
- 正式安装包命名为 `Luqri-{version}-macOS-arm64.dmg`，其中 `{version}` 为不带 `v` 的正式版本号。镜像内包含 `Luqri.app`。更新时仅打开通过校验的镜像，由用户完成替换。
