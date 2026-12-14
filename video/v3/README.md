# Luqri 宣传演示视频 v3

中文横版产品演示短片，40.0 秒，1920 × 1080，60 fps。MP4 包含 H.264（BT.709 / yuv420p）视频、AAC 48 kHz 立体声（集成响度 -16.8 LUFS，真峰值 -1.8 dBFS）和屏幕文案。

- [演示视频 MP4](luqri-promo.mp4)

## 设计说明

- **真实 macOS 演示**：四个核心功能段落全部采用仓库实机录制的 macOS 动图（划词翻译、截图翻译、截图 OCR、云端用量设置），并搭配原生 macOS 顶部菜单栏状态图标反馈与双平台实机浮窗截图。
- **延续项目风格**：延续 Luqri 的浅色原生质感与品牌色系——主色海藻青绿（`#2F745F`，来自应用图标与 MIT / Release 徽章）、海洋灰蓝（`#426B80`，来自 Platform 徽章）与 macOS 原生强调蓝（`#007AFF`）；图标使用应用自带的 [Lucide](assets/icons/Lucide-LICENSE.txt) 线性图标与原生应用图标。
- **紧凑节奏**：配乐严格 120.0 BPM（每小节 2.0 秒），全部镜头切换对齐小节线，40 秒完整覆盖核心用法、快捷键记忆点、云端额度与双端特性。

## 分镜

| 起始时间 | 时长 | 画面内容 |
| --- | --- | --- |
| 00:00.0 | 4.0 s | 品牌开场：Luqri 原生图标、字标与核心功能标签 |
| 00:04.0 | 6.0 s | **01 划词翻译**：真实 macOS 划选英文、按下 `⌥D`、浮窗即时显示火山引擎与阿里云译文 |
| 00:10.0 | 6.0 s | **02 截图翻译**：同窗擦拭衔接，按下 `⌥S` 框选画面文字，依次完成识别与双引擎翻译 |
| 00:16.0 | 6.0 s | **03 截图 OCR**：按下 `⌥W` 框选提取文字，点击备忘录并按 `⌘V` 直接粘贴 |
| 00:22.0 | 6.0 s | **04 云端用量与多引擎**：真实 macOS 设置窗悬停查询翻译与 OCR 用量环，右侧同步高亮 Apple 原生与云端免费额度 |
| 00:28.0 | 4.0 s | **轻量模式**：浮窗从 macOS 菜单栏展开，点击关闭后折回图标并释放界面资源 |
| 00:32.0 | 4.0 s | **原生双平台**：并排展示 macOS（Swift / SwiftUI）与 Windows（.NET 10 / WPF）原生翻译浮窗 |
| 00:36.0 | 4.0 s | 片尾速查与收尾：MIT 开源说明、`⌥D / ⌥S / ⌥W` 快捷键速查、GitHub Star 邀请与音乐署名 |

快捷键与[源码默认值](../../macOS/Luqri/Input.swift)一致：`⌥D` 划词翻译，`⌥S` 截图翻译，`⌥W` 截图 OCR。片中免费额度沿用项目 [README 供应商说明](../../README.md#2-服务供应商-api-获取)。

## 配乐

配乐采用 Kevin MacLeod 的《Inspired》（ISRC `USUAN1600022`，120 BPM），以 CC BY 4.0 许可免费提供，允许商用并要求署名。成片取前 40.0 秒（恰好 20 小节）并做了响度平衡与结尾 1.65 秒平滑淡出，署名已写入片尾画面、MP4 元数据与下方文字中。

> Music: “Inspired” by Kevin MacLeod (incompetech.com). Licensed under CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/). Excerpt with level adjustment and fade-out.

- [作者发布的 MP3](https://incompetech.com/music/royalty-free/mp3-royaltyfree/Inspired.mp3)
- [CC BY 4.0 许可](https://creativecommons.org/licenses/by/4.0/)

## 音效

音效选取参考 `vibe-motion/sound` 的 Freesound 筛选标准（优先 CC0 许可、结合下载量、评分人数与录制描述，并通过 FFmpeg 测量起振与尾音后精准对齐每个实机交互帧）。所有音效均为 CC0（公有领域，可商用且无需署名）。

| 用途 | 文件 | Freesound 来源与指标 | 许可 |
| --- | --- | --- | --- |
| 鼠标按下 / 松开 / 点击 | `fs_678248_mouse_click.mp3` | [fs:678248](https://freesound.org/s/678248/) · Pixeliota · ↓28,962 ★4.7(649) | CC0 |
| MacBook 快捷键按键 | `fs_565645_macbook_keys.mp3` | [fs:565645](https://freesound.org/s/565645/) · khenshom（Apple MacBook Pro 2018 实录）· ↓2,450 ★4.9(36) | CC0 |
| 截图快门 | `fs_520684_shutter_contarex.mp3` | [fs:520684](https://freesound.org/s/520684/) · Tonik1105（Contarex 机械快门）· ↓8,161 ★4.8(126) | CC0 |
| 镜头轻柔过渡 | `fs_701104_whoosh_light.mp3` | [fs:701104](https://freesound.org/s/701104/) · xkeril · ↓3,506 ★4.6(58) | CC0 |
| 浮窗 / 卡片弹出 | `fs_824189_pop_in.mp3` | [fs:824189](https://freesound.org/s/824189/) · Sadiquecat · ↓2,096 ★4.9(32) | CC0 |
| 译文 / 粘贴完成提示 | `fs_380482_chime_notif.mp3` | [fs:380482](https://freesound.org/s/380482/) · Jofae · ↓7,850 ★4.9(67) | CC0 |
| 悬停与界面轻触 | `fs_528561_soft_ui_click.mp3` | [fs:528561](https://freesound.org/s/528561/) · Jummit · ↓5,037 ★4.8(84) | CC0 |
| 片尾 Star 点亮 | `fs_639429_crystal_twinkle.mp3` | [fs:639429](https://freesound.org/s/639429/) · LaurenPonder · ↓4,449 ★4.8(82) | CC0 |

## 重新渲染

需要 macOS、Python 3、FFmpeg、Pillow，以及 Homebrew 提供的 `cairo` 与 `cairocffi`。渲染使用系统自带的 PingFang SC 与 Avenir Next 字体。

```sh
python3 -B video/v3/render.py
```

调试参数：

- `--stills DIR [--at 秒 ...]`：导出指定时间点的检查静帧。
- `--audio FILE.wav`：仅导出混音文件。
