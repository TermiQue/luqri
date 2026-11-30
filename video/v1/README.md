# Luqri 宣传片

中文横版产品短片，42.5 秒，1920 × 1080，60 fps。MP4 包含 H.264 视频、AAC 立体声和屏幕文案。

- [宣传片 MP4](luqri-promo.mp4)
- [发布封面 PNG](luqri-promo-thumbnail.png)
- [片头截帧 JPG](luqri-promo-poster.jpg)

## 分镜

| 起始时间 | 画面 |
| --- | --- |
| 00:00.0 | 白底品牌开场 |
| 00:03.1 | 划词后，译文出现在原窗口上方的浮窗里 |
| 00:08.8 | 同构图擦拭切入截图翻译，展示选区、原文和译文 |
| 00:14.0 | 延续文档构图，框选文字并将识别结果粘贴到笔记 |
| 00:19.9 | 用浮窗收回菜单栏的动画说明轻量模式和按需响应 |
| 00:26.1 | 并排展示 macOS 和 Windows 的原生翻译浮窗 |
| 00:29.8 | 展示 Windows 截图识别与服务设置 |
| 00:34.0 | GitHub Star 邀请、服务供应商及免费额度 |

三个功能段落使用仓库已有的 macOS 实机录制。轻量段以动画说明 [macOS 按需打开窗口及关闭后的界面资源释放机制](../../macOS/Luqri/App.swift)。截图段展示框选区域的处理，相关实现见 [macOS 截图代码](../../macOS/Luqri/Screenshot.swift)与 [Windows 截图代码](../../Windows/ScreenCapture.cs)。

## 素材与配乐

应用图标从 `macOS/Luqri/LuqriAppIcon.icns` 提取。演示和平台截图来自 `README.assets/`，其中三张 Windows 截图已按窗体圆角裁切，并使用与 macOS 截图一致的透明阴影样式。制作所需的素材位于 `assets/`。

配乐为 Kevin MacLeod 的《Light Thought var 1》（ISRC USUAN1200006），以 CC BY 4.0 免费许可使用，允许商用并要求署名。成片节选了开头并调整响度、加入淡入淡出。署名保存在 MP4 元数据和下方发布用署名中。

> Music: “Light Thought var 1” by Kevin MacLeod (incompetech.com). Licensed under CC BY 4.0 (https://creativecommons.org/licenses/by/4.0/). Excerpt with fades and a level adjustment.

- [曲目来源](https://incompetech.com/wordpress/2012/02/light-thought-in-two-tempos/)
- [作者发布的 MP3](https://incompetech.com/music/royalty-free/mp3-royaltyfree/Light%20Thought%20var%201.mp3)
- [CC BY 4.0 许可](https://creativecommons.org/licenses/by/4.0/)

## 免费额度来源

片尾额度沿用项目的[供应商说明](../../README.md#服务供应商-api-获取)。开通云服务需根据供应商要求完成实名认证。

- 阿里云 [机器翻译](https://help.aliyun.com/zh/machine-translation/product-overview/pricing-of-machine-translation) · [OCR](https://help.aliyun.com/zh/ocr/product-overview/free-quota)
- 火山引擎 [机器翻译](https://docs.volcengine.com/docs/machine-translation/product-billing?lang=zh) · [多语种 OCR](https://docs.volcengine.com/docs/large-model-of-image-generation/ability-to-introduce-1?lang=zh)

## 重新渲染

在装有 Python 3、Pillow 和 FFmpeg 的 macOS 上，从仓库根目录运行下面的命令。渲染使用 macOS 自带字体。

```sh
python3 -B video/v1/render.py
ffmpeg -y -ss 1.6 -i video/v1/luqri-promo.mp4 -frames:v 1 -q:v 2 -update 1 video/v1/luqri-promo-poster.jpg
```
