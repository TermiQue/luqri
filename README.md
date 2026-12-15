<p align="center">
  <img src="README.assets/cover.webp" alt="清澈海水下的珊瑚礁" width="100%">
</p>

<p align="center">
  <img src="README.assets/icon.png" alt="Luqri 图标" width="88" height="88">
</p>

<h1 align="center">Luqri</h1>

<p align="center">一款轻量级原生多平台识别翻译工具</p>


<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-MIT-2f745f?style=flat-square" alt="许可证：MIT"></a>
  <a href="#平台"><img src="https://img.shields.io/badge/Platform-macOS%20%7C%20Windows-426b80?style=flat-square" alt="平台：macOS 和 Windows"></a>
  <a href="https://github.com/TermiQue/luqri/releases/latest"><img src="README.assets/release.svg" alt="最新版本 v1.0.2"></a>
</p>

---

## 详细介绍

Luqri 用来在当前应用里翻译和提取文字。阅读网页、文档或聊天时，选中文字后使用快捷键即可翻译。遇到无法直接复制的文字，可以框选屏幕区域，将识别结果进行翻译或复制到剪贴板。浮窗也支持手动输入和翻译剪贴板内容。

## 功能特性

- **划词翻译：** 选中文字后直接查看译文，也可在浮窗中输入或粘贴原文。

  ![macOS 划词翻译演示：拖动鼠标选中英文，按下 ⌥D，浮窗先显示加载状态，再显示中文译文](README.assets/selection-translation.webp)

- **截图 OCR：** 框选屏幕区域，识别文字并复制到剪贴板。

  ![macOS 截图复制演示：按下 ⌥W 后框选文档中的英文，再按 ⌘V 将识别出的文字粘贴到 Note 窗口](README.assets/screenshot-copy.webp)

- **截图翻译：** 框选后在浮窗中同时显示识别出的原文和译文。

  ![macOS 截图翻译演示：按下 ⌥S 后框选文档中的英文，浮窗依次显示识别和翻译进度，最后显示中文译文](README.assets/screenshot-translation.webp)

- **云端用量：** 在设置中查看翻译和 OCR 用量。

  ![macOS 云端用量演示，指针依次悬停在翻译和 OCR 的用量环上，显示用量和额度](README.assets/cloud-usage.webp)
  
- 轻量模式：翻译窗口不会在内存驻留，即用即销。

## 快速开始

### 1 下载安装

从 [GitHub Releases](https://github.com/TermiQue/luqri/releases) 下载对应的安装包。

- **macOS**。打开通用 DMG，将 Luqri 拖入「应用程序」后启动。设置可从菜单栏打开。首次使用相关功能时，需依随指引完成权限授权。「由于主播没有米认证苹果开发者，是故需要自行允许软件运行」
- **Windows**。按处理器架构选择 x64 或 ARM64 安装包（或直接运行便携单文件版）。启动后左键点击通知区域的 Luqri 图标即可打开设置。

### 2 服务供应商 API 获取

- macOS 默认使用 Apple 翻译和 Apple Vision

- Windows 默认使用 bilibili 翻译和 Windows 原生 OCR（支持按需添加 OpenAI 兼容服务、Google 翻译、Edge 翻译、火山引擎与阿里云）

翻译可同时启用多个服务，OCR 单独选择一个服务。云端翻译会把待译文字发送给所选服务，云端 OCR 会发送框选的截图。

下表列出 Luqri 用于检查云端用量的免费额度。数据来自 2026 年 11 月 27 日。二者均需要创建账户并完成实名认证。

| 服务     | 阿里云 [配置教程](docs/aliyun.md) | 火山引擎 [配置教程](docs/volcengine.md) |
| -------- | ------------- | ------------- |
| 机器翻译 | 100 万字符/月 | 200 万字符/月 |
| OCR 识别 | 200 次/月     | 5,000 次（累计） |

## 项目架构

```text
macOS/
  Luqri/                 Swift 源码与原生资源
  Luqri.xcodeproj/        Xcode 工程
  scripts/               构建应用、生成 DMG 与公证
Windows/
  src/                   C++20 原生源码
  Icons/                 Lucide 矢量图标资源
  CMakeLists.txt         CMake 构建配置
  Luqri.iss              Inno Setup 安装定义
  scripts/               构建便携单文件与安装程序
```

## 技术栈

| 平台 | 界面与系统集成 | 翻译、识别与朗读 |
| --- | --- | --- |
| macOS | Swift、SwiftUI、AppKit、ScreenCaptureKit | Apple Translation、Vision、AVFoundation、火山引擎和阿里云 API |
| Windows | C++20、Win32、Direct2D / DirectWrite、WIC、DWM、UI Automation | Windows.Media.Ocr、WinHTTP、SAPI 离线朗读、bilibili / Google / Edge / OpenAI 兼容 / 火山引擎 / 阿里云 API |

## 平台

| 平台 | 系统要求与架构 |
| --- | --- |
| macOS | macOS 15.0 及以上 · Apple Silicon、Intel |
| Windows | Windows 10 (1703) 及以上 · x64、ARM64（100% 系统内置依赖） |

## 开发

**macOS** 使用 Xcode 16.3 或更新版本。可在 Xcode 中打开 `macOS/Luqri.xcodeproj`，也可在仓库根目录运行以下命令。

```sh
cd macOS
./scripts/build.sh
open .build/Luqri.app
./scripts/package.sh --local  # 生成通用 DMG 与 SHA-256 文件
```

正式分发时，设置 `LUQRI_SIGN_IDENTITY` 和 `LUQRI_NOTARY_PROFILE` 后运行 `./scripts/package.sh`，使用 Developer ID 签名并提交 Apple 公证。

**Windows** 使用 Visual Studio 2022（C++ x64 与 ARM64 生成工具）与 CMake 3.20+。构建脚本默认生成 x64 与 ARM64 的便携单文件与安装程序（打包安装程序需要 Inno Setup 6）。

```powershell
Set-Location Windows
.\scripts\build-windows.ps1
.\scripts\package-windows.ps1
```

Windows 打包时可用 `-Runtime win-arm64` 或 `-Runtime win-x64` 选择单个架构。

两端产物分别写入 `macOS/.build/` 和 `Windows/.build/`。

## 提交 Issus

项目很小，是故不接受 PR

- Question：如果在部署、使用、开发过程中遇到了一些问题，欢迎交流。
- Bug：如果你发现了什么 bug，欢迎提出。
- Feature：如果你认为项目需要增加什么功能，欢迎许愿（

## 许可证

Luqri 采用 [MIT 许可证](LICENSE)
