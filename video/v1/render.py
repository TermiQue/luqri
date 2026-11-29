"""Render Luqri's white-background product film at 1080p/60."""
import argparse
from bisect import bisect_right
from functools import lru_cache
import math
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

from PIL import Image, ImageDraw, ImageFont, ImageFilter

ROOT = Path(__file__).resolve().parent
ASSETS = ROOT / "assets"
WIDTH, HEIGHT, FPS = 1920, 1080, 60
DURATION = 42.5
SIZE = WIDTH, HEIGHT
WHITE, INK, MUTED, GREEN = "#ffffff", "#121d19", "#4d5a53", "#247258"
FONT_DIR = Path("/System/Library/Fonts")
PINGFANG = next(Path("/System/Library/AssetsV2").glob("com_apple_MobileAsset_Font*/*/AssetData/PingFang.ttc"), None)
COVER_END, DEMO_2, DEMO_3, LIGHT_START, PLATFORM_START = 3.1, 8.75, 14.0, 19.85, 26.1
WINDOWS_START, END_START = 29.75, 34.0
DEMO = (
    ("selection-translation.webp", "划词翻译", "选中文字，译文随即出现在浮窗里", 0.64, 5.62),
    ("screenshot-translation.webp", "截图翻译", "框选图片或页面，原文与译文一起显示", 0.42, 5.20),
    ("screenshot-copy.webp", "截图 OCR", "只截取框选区域，识别出的文字可直接粘贴", 0.42, 5.95),
)
PROVIDERS = (
    ("阿里云", "翻译 100 万字符/月", "OCR 200 次/月"),
    ("火山引擎", "翻译 200 万字符/月", "OCR 累计 5,000 次"),
)
MUSIC = "Light Thought var 1 · Kevin MacLeod (incompetech.com)"
MUSIC_LICENSE = "CC BY 4.0 · creativecommons.org/licenses/by/4.0/ · excerpt"


def clamp(value):
    return min(1, max(0, value))


def ease(value):
    value = clamp(value)
    return value * value * (3 - 2 * value)


def tween(start, end, progress):
    return start + (end - start) * progress


@lru_cache
def font(size, style):
    if style in ("latin", "latin-bold"):
        return ImageFont.truetype(str(FONT_DIR / "Avenir Next.ttc"), size, index=0 if style == "latin-bold" else 2)
    if PINGFANG:
        return ImageFont.truetype(str(PINGFANG), size, index=11 if style == "strong" else 3)
    return ImageFont.truetype(str(FONT_DIR / "STHeiti Medium.ttc"), size, index=1)


@lru_cache(maxsize=128)
def text_layer(words, size, color, style):
    face = font(size, style)
    left, top, right, bottom = face.getbbox(words)
    image = Image.new("RGBA", (right - left + 4, bottom - top + 4))
    ImageDraw.Draw(image).text((2 - left, 2 - top), words, font=face, fill=color)
    return image.crop(image.getchannel("A").getbbox())


def text(canvas, x, y, words, size, color=INK, style="regular", align="center", opacity=1):
    layer = text_layer(words, size, color, style)
    offset = {"left": 0, "center": layer.width / 2, "right": layer.width}[align]
    layer_on(canvas, layer, x - offset, y, opacity)


def layer_on(canvas, layer, x, y, opacity=1):
    if opacity <= 0:
        return
    alpha = layer.getchannel("A")
    if opacity < 1:
        alpha = alpha.point(lambda value: round(value * opacity))
    canvas.paste(layer, (round(x), round(y)), alpha)


@lru_cache
def asset(name):
    with Image.open(ASSETS / name) as image:
        return image.convert("RGBA")


@lru_cache(maxsize=48)
def fixed_size(name, width):
    source = asset(name)
    return source.resize((width, round(width * source.height / source.width)), Image.Resampling.LANCZOS)


def sprite(canvas, source, center_x, center_y, width, opacity=1):
    """Retain fractional positioning and scale throughout the window motion."""
    if opacity <= 0:
        return
    scale = width / source.width
    x = center_x - width / 2
    y = center_y - source.height * scale / 2
    left, top = math.floor(x) - 2, math.floor(y) - 2
    right = math.ceil(x + width) + 2
    bottom = math.ceil(y + source.height * scale) + 2
    layer = source.transform(
        (right - left, bottom - top),
        Image.Transform.AFFINE,
        (1 / scale, 0, (left - x) / scale, 0, 1 / scale, (top - y) / scale),
        Image.Resampling.BICUBIC,
    )
    layer_on(canvas, layer, left, top, opacity)


def blanc():
    return Image.new("RGB", SIZE, WHITE)


@lru_cache(maxsize=8)
def brand(width, type_size):
    icon = fixed_size("luqri-app-icon.png", width)
    word = text_layer("Luqri", type_size, INK, "latin-bold")
    gap = round(width * 0.16)
    mark_width = max(icon.width, word.width)
    canvas = Image.new("RGBA", (mark_width, icon.height + gap + word.height))
    canvas.alpha_composite(icon, ((mark_width - icon.width) // 2, 0))
    canvas.alpha_composite(word, ((mark_width - word.width) // 2, icon.height + gap))
    return canvas


def intro(time, canvas=None, departure=0):
    if canvas is None:
        canvas = blanc()
    mark = ease(time / 0.65)
    heading = ease((time - 0.16) / 0.62)
    sub = ease((time - 0.38) / 0.53)
    shift = -74 * departure
    opacity = 1 - departure
    logo = brand(136, 114)
    layer_on(canvas, logo, (WIDTH - logo.width) / 2, 238 + shift + (1 - mark) * 15, mark * opacity)
    text(canvas, 960, 558 + shift + (1 - heading) * 20, "翻译，就在眼前", 81, INK, "strong", opacity=heading * opacity)
    text(canvas, 960, 675 + shift + (1 - sub) * 14, "macOS 和 Windows 的轻量原生翻译工具", 32, MUTED, opacity=sub * opacity)
    return canvas


@lru_cache(maxsize=2)
def demo_timeline(name):
    frames, ends = [], []
    elapsed = 0
    with Image.open(ASSETS / name) as clip:
        for index in range(clip.n_frames):
            clip.seek(index)
            frame = clip.convert("RGBA")
            elapsed += clip.info["duration"] / 1000
            frames.append(frame)
            ends.append(elapsed)
    return frames, ends


@lru_cache(maxsize=8)
def capture_fixed(name, index):
    frames, _ = demo_timeline(name)
    return frames[index].resize((1440, 852), Image.Resampling.LANCZOS)


def capture_state(index, age):
    name, *_copy, source_start, source_end = DEMO[index]
    duration = (DEMO_2 - COVER_END, DEMO_3 - DEMO_2, LIGHT_START - DEMO_3)[index]
    source_time = tween(source_start, source_end, clamp(age / duration))
    frames, ends = demo_timeline(name)
    current = min(len(frames) - 1, bisect_right(ends, source_time))
    return name, current, frames[current]


def demo_caption(canvas, index, opacity=1, displacement=0):
    _, title, words, *_ = DEMO[index]
    title_layer = text_layer(title, 44, INK, "strong")
    body_layer = text_layer(words, 29, MUTED, "regular")
    gap = 34
    x = (WIDTH - title_layer.width - gap - body_layer.width) / 2
    center_y = 973 + displacement
    layer_on(canvas, title_layer, x, center_y - title_layer.height / 2, opacity)
    layer_on(canvas, body_layer, x + title_layer.width + gap, center_y - body_layer.height / 2, opacity)


def real_demo(index, age, lift=0, opacity=1, caption=True):
    canvas = blanc()
    name, current, raw = capture_state(index, age)
    # A short push toward the result, then a return to the common document framing.
    duration = (DEMO_2 - COVER_END, DEMO_3 - DEMO_2, LIGHT_START - DEMO_3)[index]
    follow = ease((age - 3.0) / 1.0) * (1 - ease((age - duration + 0.64) / 0.57))
    if follow == 0:
        layer_on(canvas, capture_fixed(name, current), 240, 61 + lift, opacity)
    else:
        sprite(canvas, raw, 960 - 23 * follow, 487 + lift, 1440 + 105 * follow, opacity)
    if caption:
        demo_caption(canvas, index, opacity, lift / 2)
    return canvas


def demo_wipe(old, new, progress):
    # Preserve the position of the document while the next action replaces it.
    fraction = ease(progress)
    feather = 145
    cut = round(WIDTH + feather - (WIDTH + 2 * feather) * fraction)
    first, last = max(0, cut - feather), min(WIDTH, cut + feather)
    canvas = old.copy()
    if last < WIDTH:
        box = (max(0, last), 0, WIDTH, HEIGHT)
        canvas.paste(new.crop(box), box)
    if first < last:
        width = last - first
        mask = Image.new("L", (width, 1))
        mask.putdata([round(255 * ease((x - (cut - feather)) / (2 * feather))) for x in range(first, last)])
        box = (first, 0, last, HEIGHT)
        canvas.paste(new.crop(box), box, mask.resize((width, HEIGHT)))
    return canvas


def next_demo(index, age, overlap):
    if age >= overlap:
        return real_demo(index, age)
    previous_age = (DEMO_2 - COVER_END, DEMO_3 - DEMO_2)[index - 1]
    old = real_demo(index - 1, previous_age, caption=False)
    new = real_demo(index, age, caption=False)
    canvas = demo_wipe(old, new, age / overlap)
    departure = ease(age / (overlap * 0.45))
    arrival = ease((age / overlap - 0.45) / 0.55)
    demo_caption(canvas, index - 1, 1 - departure, 16 * departure)
    demo_caption(canvas, index, arrival, 19 * (1 - arrival))
    return canvas


@lru_cache
def status_badge():
    canvas = Image.new("RGBA", (278, 90))
    haze = Image.new("L", canvas.size)
    ImageDraw.Draw(haze).rounded_rectangle((13, 20, 265, 78), radius=25, fill=39)
    shading = Image.new("RGBA", canvas.size, "#28473b")
    shading.putalpha(haze.filter(ImageFilter.GaussianBlur(12)))
    canvas.alpha_composite(shading)
    d = ImageDraw.Draw(canvas)
    d.rounded_rectangle((8, 9, 270, 72), radius=24, fill=WHITE, outline="#cfe2d8", width=2)
    canvas.alpha_composite(fixed_size("luqri-app-icon.png", 42), (19, 20))
    label = text_layer("macOS 菜单栏", 25, INK, "strong")
    canvas.alpha_composite(label, (76, (81 - label.height) // 2))
    return canvas


def lightweight(age):
    canvas = blanc()
    opening = ease(age / 0.68)
    closing = ease((age - 2.04) / 1.14)
    returning = ease((age - 5.32) / 0.72)
    text(canvas, 960, 118 + 20 * (1 - opening), "原生运行，按需响应", 73, INK, "strong", opacity=opening * (1 - returning))
    text(canvas, 960, 222, "低占用 · 快捷响应", 32, GREEN, opacity=opening * (1 - returning))
    badge = status_badge()
    badge_x = 960 + 313 * (1 - closing)
    badge_y = 323 + 122 * closing
    layer_on(canvas, badge, badge_x - badge.width / 2, badge_y, opening * (1 - returning))
    window_open = opening * (1 - closing)
    if window_open > 0:
        sprite(canvas, asset("macos-translate.png"), tween(badge_x, 960, window_open), tween(badge_y + 28, 571, window_open),
               tween(112, 500, window_open), window_open)
    settle = ease((age - 3.05) / 0.7)
    if settle > 0:
        progress = settle * (1 - returning)
        text(canvas, 960, 600 + 14 * (1 - settle), "轻量模式", 50, INK, "strong", opacity=progress)
        text(canvas, 960, 681, "关闭翻译窗口后，释放界面资源", 34, MUTED, opacity=progress)
    caption = opening * (1 - ease((age - 2.22) / 0.55))
    text(canvas, 960, 924, "平时驻留菜单栏，需要时才打开浮窗", 31, MUTED, opacity=caption)
    return canvas


def platforms(age, departure=0):
    canvas = blanc()
    mac = ease(age / 0.78)
    windows = ease((age - 0.12) / 0.8)
    text(canvas, 960, 119 + 15 * (1 - mac) - 40 * departure, "同样的快捷操作，两个原生平台", 65, INK, "strong", opacity=mac * (1 - departure))
    if mac == 1 and windows == 1 and departure == 0:
        for name, x, width in (("macos-translate.png", 619, 532), ("windows-translate.png", 1301, 522)):
            bitmap = fixed_size(name, width)
            layer_on(canvas, bitmap, x - width / 2, 561 - bitmap.height / 2)
    else:
        sprite(canvas, asset("macos-translate.png"), tween(960, 619, mac) - 190 * departure, 561 + 28 * departure,
               tween(320, 532, mac) - 96 * departure, mac * (1 - departure))
        sprite(canvas, asset("windows-translate.png"), tween(1074, 1301, windows) + 190 * departure, 561 + 28 * departure,
               tween(435, 522, windows) - 96 * departure, windows * (1 - departure))
    labels = ease((age - 0.4) / 0.52) * (1 - departure)
    text(canvas, 619 - 190 * departure, 867 + 12 * (1 - labels), "macOS", 36, INK, "latin-bold", opacity=labels)
    text(canvas, 1301 + 190 * departure, 867 + 12 * (1 - labels), "Windows", 36, INK, "latin-bold", opacity=labels)
    return canvas


def windows_views(age, canvas=None, departure=0):
    if canvas is None:
        canvas = blanc()
    show = ease((age - 0.16) / 0.55)
    text(canvas, 960, 84 + 15 * (1 - show) - 35 * departure, "Windows 原生界面", 66, INK, "strong", opacity=show * (1 - departure))
    for name, label, x, y, width, stagger, travel in (
        ("windows-ocr.png", "截图识别", 654, 553, 1020, 0.14, -99),
        ("windows-setting.png", "服务设置", 1473, 570, 620, 0.28, 91),
    ):
        arrival = ease((age - stagger) / 0.64)
        opacity = arrival * (1 - departure)
        center_y = y + 42 * (1 - arrival) + 37 * departure
        center_x = x + travel * (1 - arrival + departure)
        if arrival == 1 and departure == 0:
            bitmap = fixed_size(name, width)
            layer_on(canvas, bitmap, x - width / 2, center_y - bitmap.height / 2)
        else:
            sprite(canvas, asset(name), center_x, center_y, width * (0.94 + 0.06 * arrival - 0.07 * departure), opacity)
        captions = ease((age - stagger - 0.30) / 0.45) * (1 - departure)
        text(canvas, center_x, 949 + 10 * (1 - captions), label, 33, INK, "strong", opacity=captions)
    return canvas


@lru_cache(maxsize=48)
def star_mark(fill_amount):
    size, scale = 58, 4
    image = Image.new("RGBA", (size * scale, size * scale))
    d = ImageDraw.Draw(image)
    center = size * scale / 2
    points = []
    for index in range(10):
        angle = math.pi * index / 5 - math.pi / 2
        radius = scale * (22 if index % 2 == 0 else 10.4)
        points.append((center + radius * math.cos(angle), center + radius * math.sin(angle)))
    d.polygon(points, fill=(222, 172, 58, fill_amount))
    d.line(points + points[:1], fill="#9c6e13", width=round(2.2 * scale), joint="curve")
    return image.resize((size, size), Image.Resampling.LANCZOS)


def ending(age, canvas=None):
    if canvas is None:
        canvas = blanc()
    logo = brand(95, 88)
    name_in = ease(age / 0.69)
    cta_in = ease((age - 0.30) / 0.63)
    links_in = ease((age - 0.56) / 0.58)
    ask = "觉得好用，给 Luqri 点个 Star"
    label = text_layer(ask, 47, INK, "strong")
    star = star_mark(round(255 * ease((age - 0.83) / 0.48)))
    star = star.crop(star.getchannel("A").getbbox())
    gap = 16
    group_x = (WIDTH - label.width - star.width - gap) / 2
    layer_on(canvas, logo, (WIDTH - logo.width) / 2, 141 + 23 * (1 - name_in), name_in)
    cta_y = 409 + 17 * (1 - cta_in)
    layer_on(canvas, star, group_x, cta_y - star.height / 2, cta_in)
    layer_on(canvas, label, group_x + star.width + gap, cta_y - label.height / 2, cta_in)
    text(canvas, 960, 469, "github.com/TermiQue/luqri", 35, GREEN, "latin", opacity=links_in)
    reveal = ease((age - 1.10) / 0.66)
    text(canvas, 960, 598 + 14 * (1 - reveal), "服务供应商与免费额度", 39, INK, "strong", opacity=reveal)
    for x, (name, translation, ocr) in zip((680, 1240), PROVIDERS):
        text(canvas, x, 681, name, 41, INK, "strong", opacity=reveal)
        text(canvas, x, 746, translation, 35, MUTED, opacity=reveal)
        text(canvas, x, 800, ocr, 35, MUTED, opacity=reveal)
    return canvas


def video_frame(time):
    if time < COVER_END:
        return intro(time)
    if time < DEMO_2:
        age = time - COVER_END
        reveal = ease((age - 0.13) / 0.55)
        image = real_demo(0, age, 90 * (1 - reveal), reveal)
        return image if age >= 0.30 else intro(COVER_END, image, ease(age / 0.30))
    if time < DEMO_3:
        return next_demo(1, time - DEMO_2, 0.42)
    if time < LIGHT_START:
        return next_demo(2, time - DEMO_3, 0.44)
    if time < PLATFORM_START:
        age = time - LIGHT_START
        image = lightweight(age)
        departure = ease(age / 0.58)
        if departure < 1:
            last = real_demo(2, LIGHT_START - DEMO_3, -54 * departure)
            image = Image.blend(last, image, departure)
        return image
    if time < WINDOWS_START:
        return platforms(time - PLATFORM_START)
    if time < END_START:
        age = time - WINDOWS_START
        settle = ease(age / 0.54)
        background = platforms(WINDOWS_START - PLATFORM_START, settle) if settle < 1 else None
        return windows_views(age, background)
    age = time - END_START
    settle = ease(age / 0.66)
    background = windows_views(END_START - WINDOWS_START, departure=settle) if settle < 1 else None
    return ending(age, background)


def render(output):
    with TemporaryDirectory(prefix="luqri-render-", dir=ROOT) as directory:
        encoded = Path(directory) / output.name
        command = [
            "ffmpeg", "-hide_banner", "-loglevel", "warning", "-y",
            "-f", "rawvideo", "-pixel_format", "rgb24", "-video_size", f"{WIDTH}x{HEIGHT}",
            "-framerate", str(FPS), "-i", "-", "-i", str(ASSETS / "light-thought-var-1.mp3"),
            "-map", "0:v:0", "-map", "1:a:0",
            "-vf", "scale=out_color_matrix=bt709:out_range=limited,format=yuv420p",
            "-c:v", "libx264", "-preset", "veryfast", "-crf", "16",
            "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709",
            "-af", f"volume=-3dB,afade=t=in:d=0.35,afade=t=out:st={DURATION - 1.65}:d=1.65",
            "-c:a", "aac", "-b:a", "192k", "-t", str(DURATION), "-movflags", "+faststart",
            "-metadata", "title=Luqri | 划词翻译与截图识别",
            "-metadata", f"comment=Music: {MUSIC}. {MUSIC_LICENSE}.",
            str(encoded),
        ]
        with subprocess.Popen(command, stdin=subprocess.PIPE) as encoder:
            with encoder.stdin as stream:
                for index in range(round(DURATION * FPS)):
                    if index % (FPS * 5) == 0:
                        print(f"Rendering {index / FPS:05.2f}s", flush=True)
                    stream.write(video_frame(index / FPS).tobytes())
            if encoder.wait():
                raise RuntimeError("FFmpeg could not encode the film")
        encoded.replace(output)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stills", type=Path, help="Save representative frames for review")
    args = parser.parse_args()
    if args.stills:
        args.stills.mkdir(parents=True, exist_ok=True)
        for index, seconds in enumerate((1.6, 3.37, 6.1, 7.8, 8.98, 11.1, 13.4, 16.5, 18.7, 21.4, 22.5, 24.3, 28.4, 32.8, 38.0)):
            video_frame(seconds).save(args.stills / f"{index:02d}.png")
    else:
        render(ROOT / "luqri-promo.mp4")
