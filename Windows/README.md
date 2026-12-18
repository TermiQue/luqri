# Windows 技术要求

**简体中文** · [English](README.en.md)

[项目说明](../README.md) · [自动更新规范](../docs/auto-update.md) · [协作规范](../AGENTS.md)

## 平台与架构

- 最低系统版本为 Windows 10 1703（10.0.15063），支持 x64 和 ARM64。
- 使用 C++20、Win32、Direct2D 和 DirectWrite。构建环境为 Visual Studio 2022、目标架构的 C++ 生成工具、Windows SDK 和 CMake 3.20+。安装程序使用 Inno Setup 6。
- 常驻进程负责通知区域图标、全局快捷键和更新调度。翻译浮窗和设置由独立窗口进程承载，两个进程通过管道通信。轻量模式下，所有窗口关闭后应释放窗口进程。
- 配置与用量缓存保存在 `%LOCALAPPDATA%\Luqri`，密钥使用 DPAPI 保护。

## 翻译与识别

- 默认使用 bilibili 在线翻译和 Windows.Media.Ocr。取词使用 UI Automation，网络请求使用 WinHTTP，朗读使用 SAPI。
- 翻译允许同时启用多个供应商，OCR 每次只使用一个服务。图片翻译支持原生（阿里云、火山引擎）与拼接（本地 OCR + 文本翻译 + 原图重绘）两种模式。截图识别结果写入剪贴板，截图翻译在浮窗中显示原文与译文，图片翻译根据图像长宽自适应横向或竖向对比展示。
- 默认快捷键为划词翻译 `Alt + 1`、OCR 识别 `Alt + 2`、OCR 翻译 `Alt + 3`、图片翻译 `Alt + 4`，均可自定义。

## 构建与发布

[CMake 工程及版本宏](CMakeLists.txt)、[文件版本资源](Luqri.rc)、[应用清单](app.manifest) 和 [安装程序](Luqri.iss) 的主版本、次版本和修订号必须一致。

| 架构 | 独立程序 | 安装包 |
| --- | --- | --- |
| x64 | `Luqri-{version}-Windows-x64.exe` | `Luqri-{version}-Setup-Windows-x64.exe` |
| arm64 | `Luqri-{version}-Windows-arm64.exe` | `Luqri-{version}-Setup-Windows-arm64.exe` |

`{version}` 为不带 `v` 的正式版本号。`Setup` 位于版本号之后。两种架构均须构建独立程序与安装包。正式发布和自动更新仅使用 Setup，按应用编译架构匹配。托盘菜单须显示更新状态并提供「设置 → 关于」入口。覆盖安装须保留用户配置并在完成后重启应用。
