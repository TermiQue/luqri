# Luqri 宣传片 v2

中文横版产品短片，56.5 秒，1920 × 1080，60 fps。MP4 包含 H.264 视频、AAC 立体声和屏幕文案。

- [宣传片 MP4](luqri-promo.mp4)
- [发布封面 PNG（16:9）](luqri-promo-thumbnail.png) · [4:3](luqri-promo-thumbnail-43.png)
- [片头截帧 JPG](luqri-promo-poster.jpg)

## 风格

v2 采用极简线条写实风格。画面只有纸色背景、单一粗细的墨线和品牌绿，不用渐变或插画填充。

- **线条**：MacBook、显示器、窗口、键帽和指针都按真实比例绘制，笔尖沿路径逐段画出。
- **写实**：翻译浮窗的线稿按 [macOS 实机截图](assets/macos-translate.png)逐像素描摹。线稿画完后溶解为截图本身，双平台段的屏幕里放的也是实机截图。
- **图标**：界面图标使用应用自带的 [Lucide](assets/icons/Lucide-LICENSE.txt) 线性图标，与线稿笔触一致。
- **节奏**：配乐约 108 BPM，镜头切换落在小节线上。乐曲在 54 秒处自然收尾，片尾不做硬切。

## 分镜

| 起始时间 | 画面 |
| --- | --- |
| 00:00.0 | 墨线画出 Luqri 图标，字标描边后填墨 |
| 00:05.0 | 画出 MacBook 与文本窗口，镜头推近。选中句子后按下 ⌥ D，浮窗线稿展开并逐字给出译文 |
| 00:13.9 | 镜头下移到文档里的线描配图。按下 ⌥ S 框选图中文字，扫描线经过后浮窗同时显示原文与译文 |
| 00:20.5 | 备忘录窗口画出。按下 ⌥ W 框选段落，提示已复制，再按 ⌘ V 把识别出的文字粘贴进备忘录 |
| 00:27.2 | 浮窗线稿溶解为实机截图，右侧依次列出多服务对照、朗读、复制、置顶，以及翻译和 OCR 用量环 |
| 00:33.9 | 浮窗从菜单栏图标展开，关闭后折回图标；示意曲线表现界面内存随之释放 |
| 00:38.3 | 线描 MacBook 与 Windows 显示器并排，屏幕中是两端的实机浮窗 |
| 00:45.0 | 开源与 MIT 许可、GitHub Star 邀请、服务供应商免费额度、配乐署名 |

快捷键与[源码默认值](../../macOS/Luqri/Input.swift)一致：⌥D 划词翻译，⌥S 截图翻译，⌥W 截图 OCR。轻量模式段落对应 [macOS](../../macOS/Luqri/App.swift) 与 [Windows](../../Windows/App.xaml.cs) 关闭浮窗后释放界面的实现。其中的内存曲线只是示意，不代表实测数值。

## 配乐

配乐为 Kevin MacLeod 的《Somewhere Sunny》（ISRC USUAN1100493），以 CC BY 4.0 免费许可使用，允许商用，要求署名。这首曲子是两把原声吉他的二重奏，没有合成器音色。成片使用曲目开头的 56.5 秒，并做了轻微的响度调整，结尾 1.2 秒淡出。片尾画面、MP4 元数据和下方文字都保留了署名。

> Music: “Somewhere Sunny” by Kevin MacLeod (incompetech.com). Licensed under CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/). Level adjusted, with a short fade-out.

- [曲目页面](https://incompetech.filmmusic.io/song/4390-somewhere-sunny/)
- [作者发布的 MP3](https://incompetech.com/music/royalty-free/mp3-royaltyfree/Somewhere%20Sunny.mp3)
- [CC BY 4.0 许可](https://creativecommons.org/licenses/by/4.0/)

## 音效

所有音效都是真实录音，没有任何合成器音效。素材均来自 Wikimedia Commons，许可为公有领域或 CC0，可以商用，也不需要署名。成片只截取片段并调整了音量、淡入淡出和高低通。

| 用途 | 文件 | 录音 | 许可 |
| --- | --- | --- | --- |
| 线条绘制 | `writing-with-feltpen.ogg` | [Writing with feltpen](https://commons.wikimedia.org/wiki/File:Writing_with_feltpen.ogg)（stephan） | 公有领域 |
| 线条绘制（细笔） | `writing-with-inkpen.ogg` | [Writing with inkpen](https://commons.wikimedia.org/wiki/File:Writing_with_inkpen.ogg)（stephan） | 公有领域 |
| 快捷键按键 | `soft-laptop-keyboard.wav` | [Soft laptop keyboard](https://commons.wikimedia.org/wiki/File:Soft_laptop_keyboard-wxA-2.wav)（Mrakash1） | CC0 |
| 鼠标按下与松开 | `computer-mouse-click.wav` | [Computer Mouse Click](https://commons.wikimedia.org/wiki/File:Computer_Mouse_Click.wav)（FlowgerWikiCommons） | CC0 |
| 截图快门 | `holga-shutter.ogg` | [Holga shuttersound](https://commons.wikimedia.org/wiki/File:Holga_shuttersound.ogg) | 公有领域 |
| 转场翻页 | `turning-a-page.ogg` | [Turning a page](https://commons.wikimedia.org/wiki/File:Turning_a_page.ogg)（planish） | 公有领域 |
| Star 点亮 | `retractable-pen-click.ogg` | [Retractable pen clicking](https://commons.wikimedia.org/wiki/File:Retractable_pen_clickin.ogg)（stilgar） | 公有领域 |

## 免费额度来源

片尾额度沿用项目的[供应商说明](../../README.md#2-服务供应商-api-获取)，数据截至 2026 年 11 月 27 日。开通云服务需要按供应商要求完成实名认证。

## 重新渲染

需要 macOS、Python 3、FFmpeg，以及 Homebrew 提供的 cairo 和 `cairocffi`。渲染使用系统自带的苹方、Avenir Next 和 Didot 字体。

```sh
brew install cairo ffmpeg
pip3 install cairocffi
```

在仓库根目录运行下面的命令，依次生成成片、封面和片头截帧。

```sh
python3 -B video/v2/render.py
python3 -B video/v2/render.py --covers
ffmpeg -y -ss 3.4 -i video/v2/luqri-promo.mp4 -frames:v 1 -q:v 2 -update 1 video/v2/luqri-promo-poster.jpg
```

调试用的参数如下。

- `--stills DIR [--at 秒 ...]`：导出指定时间点的静帧。
- `--audio FILE.wav`：只导出混音。
