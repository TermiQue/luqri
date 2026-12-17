<p align="center">
  <img src="README.assets/cover.webp" alt="清澈海水下的珊瑚礁" width="100%">
</p>

<p align="center">
  <img src="README.assets/icon.png" alt="Luqri 图标" width="88" height="88">
</p>

<h1 align="center">Luqri</h1>

<p align="center"><strong>简体中文</strong> · <a href="README.en.md">English</a></p>

<p align="center">轻量的原生翻译与文字识别工具，常驻 macOS 菜单栏或 Windows 通知区域</p>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-MIT-2f745f?style=flat-square" alt="许可证：MIT"></a>
  <a href="#平台"><img src="https://img.shields.io/badge/Platform-macOS%20%7C%20Windows-426b80?style=flat-square" alt="平台：macOS 和 Windows"></a>
  <a href="https://github.com/TermiQue/luqri/releases/latest"><img src="https://img.shields.io/github/v/release/TermiQue/luqri?style=flat-square" alt="最新正式版"></a>
</p>

---

[平台与下载](#平台) · [配置服务](#服务配置) · [开发文档](#开发与反馈)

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

- **轻量模式**下，关闭浮窗后可释放窗口进程，菜单栏或托盘和快捷键继续工作。

## 平台

[最新正式版](https://github.com/TermiQue/luqri/releases/latest)

| 平台 | [v1.0.4 安装包](https://github.com/TermiQue/luqri/releases/tag/v1.0.4) | 设置入口 |
| --- | --- | --- |
| macOS 15.0 及以上，Apple Silicon | [Luqri-macOS-arm64.dmg](https://github.com/TermiQue/luqri/releases/download/v1.0.4/Luqri-macOS-arm64.dmg) | 菜单栏 Luqri 图标 |
| Windows 10 1703 及以上，x64 | [Luqri-Setup-Windows-x64.exe](https://github.com/TermiQue/luqri/releases/download/v1.0.4/Luqri-Setup-Windows-x64.exe) | 通知区域 Luqri 图标 |
| Windows 10 1703 及以上，ARM64 | [Luqri-Setup-Windows-arm64.exe](https://github.com/TermiQue/luqri/releases/download/v1.0.4/Luqri-Setup-Windows-arm64.exe) | 通知区域 Luqri 图标 |

从 **1.0.3** 升级需手动下载安装包。1.0.4 的 macOS 镜像使用临时签名，未经 Apple 公证。Windows 安装包未使用 Authenticode 签名。

## 默认快捷键

| 操作 | macOS | Windows |
| --- | --- | --- |
| 选中文字后翻译 | ⌥ D | Alt + 1 |
| 框选后识别并复制 | ⌥ W | Alt + 2 |
| 框选后识别并翻译 | ⌥ S | Alt + 3 |

快捷键可在设置中修改。macOS 取词和截图分别需要辅助功能和屏幕录制权限。Windows 原生 OCR 依赖已安装的识别语言。

## 服务配置

macOS 默认使用 Apple 翻译和 Vision，Windows 默认使用 bilibili 在线翻译和 Windows 原生 OCR。使用默认组合无需自行申请云服务密钥。

两端支持 OpenAI 兼容服务、bilibili、Google 翻译、Edge 翻译、[火山引擎](docs/volcengine.md)或[阿里云](docs/aliyun.md)。服务凭据在「设置 → 供应商」中配置。

- 「翻译服务」可同时启用多个服务。每个启用的在线服务都会收到待译文字，包括截图识别出的文字。
- 「OCR 服务」每次选择一个。系统 OCR 在本机识别，选择云端 OCR 会将框选图像发给对应供应商。
- 云端用量按客户端内置额度显示。查询可能有延迟，实际用量与收费请查阅供应商账单。

## 检查更新

「设置 → 关于」支持手动检查和关闭自动检查。后台检查只获取版本清单。确认更新后可查看进度或取消下载。安装包通过大小和 SHA-256 校验后才会打开，重启后核实版本。

- **macOS** 需要将镜像中的 Luqri 拖入「应用程序」替换旧版，退出并重新打开。若取词或截图权限失效，需重新授权。
- **Windows** 可从托盘菜单查看更新状态。安装版通过 Setup 覆盖安装并重启，独立 EXE 不参与自动更新。

## 开发与反馈

两端都由常驻进程处理快捷键和更新检查，窗口由独立进程管理。架构与打包要求见 [macOS 技术文档](macOS/README.md) 和 [Windows 技术文档](Windows/README.md)。发布前请核对[自动更新与清单规范](docs/auto-update.md)。

欢迎通过 [Issues](https://github.com/TermiQue/luqri/issues) 提问、反馈问题或提出建议。报告问题时请附系统版本、架构、Luqri 版本和复现步骤，隐去密钥及敏感内容。开发请遵循 [协作规范](AGENTS.md)，在对应系统的开发分支上按功能提交，通过 PR 合入 `main`。

## 许可证

Luqri 采用 [MIT 许可证](LICENSE)。Lucide 图标的许可随 [macOS](macOS/Luqri/Lucide-LICENSE.txt) 和 [Windows](Windows/Lucide-LICENSE.txt) 源码提供。
