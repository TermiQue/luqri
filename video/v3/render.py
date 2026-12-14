"""Render Luqri's v3 product demo video at 1920x1080 / 60 fps.

Uses the real macOS screen recordings (selection translation, screenshot translation,
screenshot OCR, and cloud usage settings) together with native macOS/Windows UI captures,
project-consistent seafoam-emerald / ocean-slate light styling, CC BY 4.0 music ("Inspired"
by Kevin MacLeod, 120 BPM), and CC0 sound effects sourced from Freesound.
"""
import argparse
from bisect import bisect_right
from concurrent.futures import ProcessPoolExecutor
import ctypes.util
from functools import lru_cache
import math
import os
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory

from PIL import Image, ImageFilter

_find_library = ctypes.util.find_library


def _find_cairo(name):
    if name in ("cairo", "cairo-2", "libcairo-2"):
        for candidate in ("/opt/homebrew/lib/libcairo.2.dylib", "/usr/local/lib/libcairo.2.dylib"):
            if Path(candidate).exists():
                return candidate
    return _find_library(name)


ctypes.util.find_library = _find_cairo
import cairocffi as cairo  # noqa: E402

ROOT = Path(__file__).resolve().parent
ASSETS = ROOT / "assets"
W, H, FPS = 1920, 1080, 60

# "Inspired" by Kevin MacLeod runs at 120.0 BPM (beat = 0.50s, bar = 2.00s, phase = 0.03s).
# Every scene boundary lands cleanly on a bar line; total length = 20 exact bars (40.0s).
DURATION = 40.0
T_INTRO = 0.0
T_DEMO1 = 4.0
T_DEMO2 = 10.0
T_DEMO3 = 16.0
T_USAGE = 22.0
T_LIGHT = 28.0
T_PLAT = 32.0
T_OUTRO = 36.0

MUSIC_FILE = "inspired.mp3"
MUSIC_TITLE = "Inspired"
MUSIC_CREDIT = "Music: “Inspired” by Kevin MacLeod (incompetech.com)"
MUSIC_LICENSE = "Licensed under CC BY 4.0 (creativecommons.org/licenses/by/4.0/)"


def rgb(hex_str):
    h = hex_str.lstrip("#")
    return tuple(int(h[i:i + 2], 16) / 255.0 for i in (0, 2, 4))


# Project-authentic Luqri palette (README badges, app icon, native macOS light UI)
BG_TOP = rgb("#F9FCFB")
BG_BOTTOM = rgb("#ECF4F0")
SURFACE = rgb("#FFFFFF")
SURFACE_SUBTLE = rgb("#F7FAF9")
INK = rgb("#13201B")
MUTED = rgb("#4E5E57")
SUBTLE = rgb("#82938C")
BORDER = rgb("#DCE5E1")
BORDER_STRONG = rgb("#C6D4CE")
GREEN = rgb("#2F745F")          # Luqri brand emerald (MIT / Release badge & icon)
GREEN_DARK = rgb("#1F5343")
GREEN_SOFT = rgb("#E8F3EE")
GREEN_BORDER = rgb("#C2DDD2")
SLATE = rgb("#426B80")          # Luqri platform ocean-slate blue
SLATE_SOFT = rgb("#EAF2F6")
SLATE_BORDER = rgb("#C8DCE6")
MAC_BLUE = rgb("#007AFF")       # Native macOS accent blue in real screenshots
GOLD = rgb("#E5AE32")
GOLD_STROKE = rgb("#A87611")

SANS = "PingFangSC-Regular"
MEDIUM = "PingFangSC-Medium"
BOLD = "PingFangSC-Semibold"
LATIN = "AvenirNext-Medium"
LATIN_BOLD = "AvenirNext-DemiBold"

# Real macOS WebP demo slices: (filename, src_start, src_end)
DEMO_SPECS = (
    ("selection-translation.webp", 0.50, 5.60),   # Demo 1: 划词翻译
    ("screenshot-translation.webp", 0.25, 5.95),  # Demo 2: 截图翻译
    ("screenshot-copy.webp", 0.25, 5.95),         # Demo 3: 截图 OCR
)
USAGE_SPEC = ("cloud-usage.webp", 0.45, 6.45)     # Demo 4: 云端用量

# --------------------------------------------------------------------------- easing & math


def clamp(v, lo=0.0, hi=1.0):
    return lo if v < lo else hi if v > hi else v


def lerp(a, b, p):
    return a + (b - a) * p


def smooth(v):
    v = clamp(v)
    return v * v * (3.0 - 2.0 * v)


def ease_out(v):
    v = clamp(v)
    return 1.0 - (1.0 - v) ** 3


def ease_out_quint(v):
    v = clamp(v)
    return 1.0 - (1.0 - v) ** 5


def ease_io(v):
    v = clamp(v)
    return 4.0 * v ** 3 if v < 0.5 else 1.0 - (-2.0 * v + 2.0) ** 3 / 2.0


def spring_out(v):
    """Subtle Apple-like critically-damped slight overshoot settle."""
    v = clamp(v)
    if v == 0.0 or v == 1.0:
        return v
    return 1.0 - math.exp(-6.2 * v) * math.cos(3.2 * v) * (1.0 - v)


def prog(t, start, dur, curve=ease_out):
    if dur <= 0:
        return 1.0 if t >= start else 0.0
    return curve((t - start) / dur)


def window(t, start, end, fi=0.35, fo=0.30):
    return prog(t, start, fi, smooth) * (1.0 - prog(t, end - fo, fo, smooth))


def rise(t, start, dur=0.52, dist=18.0):
    p = prog(t, start, dur, ease_out_quint)
    return p, dist * (1.0 - p)


def src_to_vid(src_t, scene_start, scene_dur, src_start, src_end):
    return scene_start + (src_t - src_start) / (src_end - src_start) * scene_dur


# --------------------------------------------------------------------------- cairo helpers


_scratch = cairo.Context(cairo.ImageSurface(cairo.FORMAT_A8, 4, 4))


def rr_path(ctx, x, y, w, h, r):
    r = min(r, w / 2.0, h / 2.0)
    ctx.new_sub_path()
    ctx.arc(x + w - r, y + r, r, -math.pi / 2, 0)
    ctx.arc(x + w - r, y + h - r, r, 0, math.pi / 2)
    ctx.arc(x + r, y + h - r, r, math.pi / 2, math.pi)
    ctx.arc(x + r, y + r, r, math.pi, 1.5 * math.pi)
    ctx.close_path()


def draw_shadow_box(ctx, x, y, w, h, r, fill_color=SURFACE, border_color=BORDER,
                    border_w=1.2, alpha=1.0, shadow=1.0):
    if alpha <= 0.001:
        return
    if shadow > 0:
        layers = (
            (0, 22 * shadow, 20 * shadow, 0.032),
            (0, 10 * shadow, 10 * shadow, 0.042),
            (0, 3 * shadow, 3 * shadow, 0.045),
        )
        for dx, dy, pad, a in layers:
            ctx.new_path()
            rr_path(ctx, x - pad + dx, y - pad * 0.5 + dy, w + 2 * pad, h + pad * 1.4, r + pad * 0.6)
            ctx.set_source_rgba(0.06, 0.14, 0.11, a * alpha)
            ctx.fill()
    ctx.new_path()
    rr_path(ctx, x, y, w, h, r)
    ctx.set_source_rgba(*fill_color, alpha)
    ctx.fill_preserve()
    if border_color and border_w > 0:
        ctx.set_source_rgba(*border_color, alpha)
        ctx.set_line_width(border_w)
        ctx.stroke()
    else:
        ctx.new_path()


@lru_cache(maxsize=2048)
def text_extents(words, font, size):
    _scratch.select_font_face(font)
    _scratch.set_font_size(size)
    return _scratch.text_extents(words)


def text_w(words, font, size):
    return text_extents(words, font, size)[4]


def draw_text(ctx, words, x, y, size, font=SANS, color=INK, alpha=1.0, anchor="l", mid=False):
    if alpha <= 0.001 or not words:
        return
    adv = text_w(words, font, size)
    x -= {"l": 0.0, "c": adv / 2.0, "r": adv}[anchor]
    if mid:
        _, y_bearing, _, h, _, _ = text_extents("国A", font, size)
        y -= y_bearing + h / 2.0
    ctx.select_font_face(font)
    ctx.set_font_size(size)
    ctx.move_to(x, y)
    ctx.set_source_rgba(*color, alpha)
    ctx.show_text(words)


# --------------------------------------------------------------------------- Lucide SVG vector icons


def _svg_arc(c, x1, y1, rx, ry, phi, large, sweep, x2, y2):
    if rx == 0 or ry == 0:
        c.line_to(x2, y2)
        return
    phi = math.radians(phi)
    cos_p, sin_p = math.cos(phi), math.sin(phi)
    dx, dy = (x1 - x2) / 2.0, (y1 - y2) / 2.0
    x1p = cos_p * dx + sin_p * dy
    y1p = -sin_p * dx + cos_p * dy
    rx, ry = abs(rx), abs(ry)
    lam = x1p ** 2 / rx ** 2 + y1p ** 2 / ry ** 2
    if lam > 1.0:
        s = math.sqrt(lam)
        rx *= s
        ry *= s
    num = max(0.0, rx ** 2 * ry ** 2 - rx ** 2 * y1p ** 2 - ry ** 2 * x1p ** 2)
    den = rx ** 2 * y1p ** 2 + ry ** 2 * x1p ** 2
    coef = math.sqrt(num / den) if den > 1e-12 else 0.0
    if large == sweep:
        coef = -coef
    cxp = coef * rx * y1p / ry
    cyp = -coef * ry * x1p / rx
    cx = cos_p * cxp - sin_p * cyp + (x1 + x2) / 2.0
    cy = sin_p * cxp + cos_p * cyp + (y1 + y2) / 2.0
    start = math.atan2((y1p - cyp) / ry, (x1p - cxp) / rx)
    end = math.atan2((-y1p - cyp) / ry, (-x1p - cxp) / rx)
    delta = end - start
    if sweep and delta < 0:
        delta += 2 * math.pi
    elif not sweep and delta > 0:
        delta -= 2 * math.pi
    c.save()
    c.translate(cx, cy)
    c.rotate(phi)
    c.scale(rx, ry)
    (c.arc if delta > 0 else c.arc_negative)(0, 0, 1, start, start + delta)
    c.restore()


def _svg_path(c, d):
    tokens = re.findall(r"[MmLlHhVvCcSsQqTtAaZz]|[-+]?(?:\d*\.\d+|\d+\.?)(?:[eE][-+]?\d+)?", d)
    i, cmd = 0, None
    x = y = sx = sy = 0.0
    last_ctrl = None

    def num():
        nonlocal i
        i += 1
        return float(tokens[i - 1])

    while i < len(tokens):
        if re.match(r"[A-Za-z]", tokens[i]):
            cmd = tokens[i]
            i += 1
        rel = cmd.islower()
        op = cmd.upper()
        ox, oy = (x, y) if rel else (0.0, 0.0)
        if op == "M":
            x, y = num() + ox, num() + oy
            sx, sy = x, y
            c.move_to(x, y)
            cmd = "l" if rel else "L"
            last_ctrl = None
        elif op == "L":
            x, y = num() + ox, num() + oy
            c.line_to(x, y)
            last_ctrl = None
        elif op == "H":
            x = num() + (x if rel else 0.0)
            c.line_to(x, y)
            last_ctrl = None
        elif op == "V":
            y = num() + (y if rel else 0.0)
            c.line_to(x, y)
            last_ctrl = None
        elif op in "CS":
            if op == "C":
                x1, y1 = num() + ox, num() + oy
            else:
                x1, y1 = (2 * x - last_ctrl[0], 2 * y - last_ctrl[1]) if last_ctrl else (x, y)
            x2, y2 = num() + ox, num() + oy
            x, y = num() + ox, num() + oy
            c.curve_to(x1, y1, x2, y2, x, y)
            last_ctrl = (x2, y2)
        elif op in "QT":
            if op == "Q":
                qx, qy = num() + ox, num() + oy
            else:
                qx, qy = (2 * x - last_ctrl[0], 2 * y - last_ctrl[1]) if last_ctrl else (x, y)
            ex, ey = num() + ox, num() + oy
            c.curve_to(x + 2 / 3 * (qx - x), y + 2 / 3 * (qy - y),
                       ex + 2 / 3 * (qx - ex), ey + 2 / 3 * (qy - ey), ex, ey)
            x, y = ex, ey
            last_ctrl = (qx, qy)
        elif op == "A":
            rx, ry, phi = num(), num(), num()
            large, sweep = num(), num()
            ex, ey = num() + ox, num() + oy
            _svg_arc(c, x, y, rx, ry, phi, large, sweep, ex, ey)
            x, y = ex, ey
            last_ctrl = None
        elif op == "Z":
            c.close_path()
            x, y = sx, sy
            last_ctrl = None


@lru_cache(maxsize=64)
def _icon_commands(name):
    svg = (ASSETS / "icons" / f"{name}.svg").read_text()
    items = []
    for tag in re.finditer(r"<(path|rect|circle|line|polyline)\b([^>]*)/>", svg):
        attrs = dict(re.findall(r'(\w+)="([^"]*)"', tag.group(2)))
        items.append((tag.group(1), attrs))
    return tuple(items)


def draw_icon(ctx, name, cx, cy, size, color=INK, alpha=1.0, weight=2.0):
    if alpha <= 0.001:
        return
    ctx.save()
    ctx.translate(cx - size / 2.0, cy - size / 2.0)
    scale = size / 24.0
    ctx.scale(scale, scale)
    ctx.new_path()
    for kind, attrs in _icon_commands(name):
        if kind == "path":
            _svg_path(ctx, attrs["d"])
        elif kind == "circle":
            rx, ry, r = float(attrs["cx"]), float(attrs["cy"]), float(attrs["r"])
            ctx.new_sub_path()
            ctx.arc(rx, ry, r, 0, 2 * math.pi)
        elif kind == "rect":
            x, y = float(attrs.get("x", 0)), float(attrs.get("y", 0))
            rr_path(ctx, x, y, float(attrs["width"]), float(attrs["height"]), float(attrs.get("rx", 0)))
        elif kind == "line":
            ctx.move_to(float(attrs["x1"]), float(attrs["y1"]))
            ctx.line_to(float(attrs["x2"]), float(attrs["y2"]))
    ctx.set_source_rgba(*color, alpha)
    ctx.set_line_width(weight)
    ctx.set_line_cap(cairo.LINE_CAP_ROUND)
    ctx.set_line_join(cairo.LINE_JOIN_ROUND)
    ctx.stroke()
    ctx.restore()


# --------------------------------------------------------------------------- Vector macOS modifier glyphs & keycaps


def draw_option_glyph(ctx, x, y, size, color=INK, alpha=1.0, width=1.9):
    ctx.save()
    ctx.translate(x, y)
    ctx.new_path()
    ctx.move_to(0.0, size * 0.22)
    ctx.line_to(size * 0.34, size * 0.22)
    ctx.line_to(size * 0.68, size * 0.80)
    ctx.line_to(size * 1.0, size * 0.80)
    ctx.move_to(size * 0.58, size * 0.22)
    ctx.line_to(size * 1.0, size * 0.22)
    ctx.set_source_rgba(*color, alpha)
    ctx.set_line_width(width)
    ctx.set_line_cap(cairo.LINE_CAP_ROUND)
    ctx.set_line_join(cairo.LINE_JOIN_ROUND)
    ctx.stroke()
    ctx.restore()


def draw_command_glyph(ctx, x, y, size, color=INK, alpha=1.0, width=1.8):
    ctx.save()
    ctx.translate(x, y)
    r, a, b = size * 0.165, size * 0.335, size * 0.665
    ctx.new_path()
    for cx, cy, s in ((a - r, a - r, 0.5), (b + r, a - r, 1.0), (b + r, b + r, 1.5), (a - r, b + r, 0.0)):
        ctx.new_sub_path()
        ctx.arc(cx, cy, r, s * math.pi, (s + 1.5) * math.pi)
    for x0, y0, x1, y1 in ((a, a - r, a, b + r), (b, a - r, b, b + r),
                           (a - r, a, b + r, a), (a - r, b, b + r, b)):
        ctx.move_to(x0, y0)
        ctx.line_to(x1, y1)
    ctx.set_source_rgba(*color, alpha)
    ctx.set_line_width(width)
    ctx.set_line_cap(cairo.LINE_CAP_ROUND)
    ctx.set_line_join(cairo.LINE_JOIN_ROUND)
    ctx.stroke()
    ctx.restore()


def draw_keycap_chip(ctx, x, cy, mod, letter, h=36, active=0.0, alpha=1.0):
    """Draw a compact native macOS shortcut keycap pair [⌥][D] or [⌘][V], returning total width."""
    if alpha <= 0.001:
        return 0.0
    kw = h * 1.08
    gap = 6.0
    total = kw * 2 + gap
    y = cy - h / 2.0 + 1.5 * active
    for idx, is_mod in enumerate((True, False)):
        kx = x + idx * (kw + gap)
        # Subtle key bevel beneath
        ctx.new_path()
        rr_path(ctx, kx, y + 2.5 - 1.5 * active, kw, h, 8)
        ctx.set_source_rgba(*(GREEN if active > 0.2 else BORDER_STRONG), 0.75 * alpha)
        ctx.fill()
        # Top cap face
        fill_c = tuple(lerp(a, b, active) for a, b in zip(SURFACE, GREEN_SOFT))
        bdr_c = tuple(lerp(a, b, active) for a, b in zip(BORDER_STRONG, GREEN))
        ink_c = tuple(lerp(a, b, active) for a, b in zip(INK, GREEN_DARK))
        ctx.new_path()
        rr_path(ctx, kx, y, kw, h, 8)
        ctx.set_source_rgba(*fill_c, alpha)
        ctx.fill_preserve()
        ctx.set_source_rgba(*bdr_c, alpha)
        ctx.set_line_width(1.3)
        ctx.stroke()
        if is_mod:
            gs = h * 0.44
            gx = kx + (kw - gs) / 2.0
            gy = y + (h - gs) / 2.0
            if mod == "option":
                draw_option_glyph(ctx, gx, gy, gs, ink_c, alpha, width=max(1.5, h * 0.052))
            else:
                draw_command_glyph(ctx, gx, gy, gs, ink_c, alpha, width=max(1.4, h * 0.048))
        else:
            draw_text(ctx, letter, kx + kw / 2.0, y + h / 2.0 + 0.5, h * 0.54, LATIN_BOLD, ink_c, alpha, "c", mid=True)
    return total


# --------------------------------------------------------------------------- Bitmap & WebP loaders


def pil_to_cairo_surface(im):
    """Convert PIL RGBA image into premultiplied BGRA Cairo ImageSurface."""
    rgba = im.convert("RGBA")
    premul = rgba.convert("RGBa")
    r, g, b, a = premul.split()
    bgra = Image.merge("RGBA", (b, g, r, a))
    buf = bytearray(bgra.tobytes())
    return cairo.ImageSurface.create_for_data(buf, cairo.FORMAT_ARGB32, rgba.width, rgba.height)


@lru_cache(maxsize=16)
def png_surface(name, target_w=None):
    with Image.open(ASSETS / name) as im:
        rgba = im.convert("RGBA")
        if target_w and target_w != rgba.width:
            th = round(rgba.height * target_w / rgba.width)
            rgba = rgba.resize((target_w, th), Image.Resampling.LANCZOS)
        return pil_to_cairo_surface(rgba)


@lru_cache(maxsize=6)
def webp_timeline(name, target_w, sharpen=False):
    """Decode all frames of a real macOS animated WebP once per process."""
    frames, ends = [], []
    elapsed = 0.0
    with Image.open(ASSETS / name) as clip:
        for i in range(clip.n_frames):
            clip.seek(i)
            clip.load()
            dur = clip.info.get("duration", 17) / 1000.0
            rgba = clip.convert("RGBA")
            if target_w and target_w != rgba.width:
                th = round(rgba.height * target_w / rgba.width)
                rgba = rgba.resize((target_w, th), Image.Resampling.LANCZOS)
                if sharpen:
                    # Gentle RGB-only unsharp so alpha shadows stay silky smooth
                    r, g, b, a = rgba.split()
                    rgb_sharp = Image.merge("RGB", (r, g, b)).filter(
                        ImageFilter.UnsharpMask(radius=0.75, percent=42, threshold=4)
                    )
                    rgba = Image.merge("RGBA", (*rgb_sharp.split(), a))
            frames.append(pil_to_cairo_surface(rgba))
            elapsed += dur
            ends.append(elapsed)
    return frames, ends


def webp_frame(name, target_w, src_t, sharpen=False):
    frames, ends = webp_timeline(name, target_w, sharpen)
    idx = min(len(frames) - 1, bisect_right(ends, src_t))
    return frames[idx]


def paint_surface(ctx, surf, cx, cy, scale=1.0, alpha=1.0):
    if alpha <= 0.001 or scale <= 0.001:
        return
    w, h = surf.get_width(), surf.get_height()
    ctx.save()
    ctx.translate(cx, cy)
    ctx.scale(scale, scale)
    ctx.translate(-w / 2.0, -h / 2.0)
    ctx.set_source_surface(surf, 0, 0)
    ctx.get_source().set_filter(cairo.FILTER_BEST)
    ctx.paint_with_alpha(alpha)
    ctx.restore()


# --------------------------------------------------------------------------- Shared visual components


def draw_backdrop(ctx, t):
    """Clean, airy Luqri light studio canvas with subtle seafoam & ocean-slate ambient light."""
    grad = cairo.LinearGradient(0, 0, 0, H)
    grad.add_color_stop_rgb(0.0, *BG_TOP)
    grad.add_color_stop_rgb(1.0, *BG_BOTTOM)
    ctx.set_source(grad)
    ctx.paint()

    # Slow breathing ambient seafoam-emerald glow (top-left)
    drift = math.sin(t * 0.45) * 35.0
    g1 = cairo.RadialGradient(340 + drift, 170, 20, 340 + drift, 170, 820)
    g1.add_color_stop_rgba(0.0, *GREEN, 0.055)
    g1.add_color_stop_rgba(1.0, *GREEN, 0.0)
    ctx.set_source(g1)
    ctx.paint()

    # Subtle ocean-slate ambient glow (bottom-right)
    g2 = cairo.RadialGradient(1600 - drift, 940, 20, 1600 - drift, 940, 780)
    g2.add_color_stop_rgba(0.0, *SLATE, 0.050)
    g2.add_color_stop_rgba(1.0, *SLATE, 0.0)
    ctx.set_source(g2)
    ctx.paint()


def draw_macos_menubar(ctx, alpha=1.0, luqri_pulse=0.0, spotlight=0.0, active_app="文本编辑"):
    """Authentic light macOS top menu bar with Luqri status icon."""
    if alpha <= 0.001:
        return 1678.0
    bar_h = 44.0
    ctx.rectangle(0, 0, W, bar_h)
    ctx.set_source_rgba(1.0, 1.0, 1.0, 0.86 * alpha)
    ctx.fill()
    ctx.move_to(0, bar_h)
    ctx.line_to(W, bar_h)
    ctx.set_source_rgba(*BORDER, 0.9 * alpha)
    ctx.set_line_width(1.0)
    ctx.stroke()

    # Left: clean app menu
    cy = bar_h / 2.0
    draw_icon(ctx, "languages", 34, cy, 18, GREEN, alpha, weight=2.1)
    x = 58.0
    draw_text(ctx, active_app, x, cy, 16.5, BOLD, INK, alpha, mid=True)
    x += text_w(active_app, BOLD, 16.5) + 26.0
    for item in ("文件", "编辑", "格式", "显示", "窗口", "帮助"):
        draw_text(ctx, item, x, cy, 16.0, SANS, MUTED, alpha, mid=True)
        x += text_w(item, SANS, 16.0) + 22.0

    # Right: clock, battery, Wi-Fi, Luqri status icon
    clock = "12月11日 周五  09:41"
    right = W - 26.0
    draw_text(ctx, clock, right, cy, 15.5, MEDIUM, INK, alpha, "r", mid=True)
    rx = right - text_w(clock, MEDIUM, 15.5) - 24.0

    # Battery
    bw, bh = 25.0, 12.0
    ctx.new_path()
    rr_path(ctx, rx - bw, cy - bh / 2.0, bw, bh, 3.0)
    ctx.set_source_rgba(*INK, 0.72 * alpha)
    ctx.set_line_width(1.3)
    ctx.stroke()
    ctx.new_path()
    rr_path(ctx, rx - bw + 2.5, cy - bh / 2.0 + 2.5, (bw - 5.0) * 0.84, bh - 5.0, 1.4)
    ctx.set_source_rgba(*INK, 0.78 * alpha)
    ctx.fill()
    ctx.new_path()
    ctx.move_to(rx + 2.2, cy - 2.6)
    ctx.line_to(rx + 2.2, cy + 2.6)
    ctx.set_line_width(1.8)
    ctx.set_line_cap(cairo.LINE_CAP_ROUND)
    ctx.stroke()
    rx -= bw + 24.0

    # Wi-Fi arcs
    for r_arc in (4.5, 8.5, 12.5):
        ctx.new_path()
        ctx.arc(rx, cy + 5.5, r_arc, -math.pi * 0.76, -math.pi * 0.24)
        ctx.set_source_rgba(*INK, 0.76 * alpha)
        ctx.set_line_width(1.5)
        ctx.set_line_cap(cairo.LINE_CAP_ROUND)
        ctx.stroke()
    rx -= 34.0

    # Luqri status bar item (interactive highlight & pulse ring)
    luqri_x = rx
    if spotlight > 0.01 or luqri_pulse > 0.01:
        pill_a = max(spotlight * 0.95, math.sin(math.pi * clamp(luqri_pulse)) * 0.9)
        ctx.new_path()
        rr_path(ctx, luqri_x - 19, cy - 14, 38, 28, 7)
        ctx.set_source_rgba(*GREEN_SOFT, pill_a * alpha)
        ctx.fill_preserve()
        ctx.set_source_rgba(*GREEN_BORDER, pill_a * alpha)
        ctx.set_line_width(1.2)
        ctx.stroke()
    icon_color = GREEN if (spotlight > 0.2 or luqri_pulse > 0.05) else INK
    draw_icon(ctx, "languages", luqri_x, cy, 19.5, icon_color, alpha, weight=2.1)
    if 0.0 < luqri_pulse < 1.0:
        ring_r = 12.0 + 26.0 * ease_out(luqri_pulse)
        ctx.new_path()
        ctx.arc(luqri_x, cy, ring_r, 0, 2 * math.pi)
        ctx.set_source_rgba(*GREEN, (1.0 - luqri_pulse) * 0.75 * alpha)
        ctx.set_line_width(2.0)
        ctx.stroke()
    return luqri_x


def draw_step_header(ctx, step_num, title, pre_text, mod, key_letter, post_text,
                     key_active=0.0, alpha=1.0, dy=0.0):
    """Clean top-center feature bar showing step badge + headline + live shortcut keycap."""
    if alpha <= 0.001:
        return
    cy = 104.0 + dy
    badge_txt = f"{step_num}  {title}"
    badge_w = text_w(badge_txt, BOLD, 21) + 34.0
    pre_w = text_w(pre_text, MEDIUM, 25) if pre_text else 0.0
    post_w = text_w(post_text, MEDIUM, 25) if post_text else 0.0
    chip_w = (36.0 * 1.08 * 2 + 6.0) if mod else 0.0
    gap_b = 22.0
    gap_k = 12.0 if mod else 0.0
    total = badge_w + gap_b + pre_w + (gap_k + chip_w + gap_k if mod else 0.0) + post_w
    x = (W - total) / 2.0

    # Emerald pill badge
    ctx.new_path()
    rr_path(ctx, x, cy - 21, badge_w, 42, 21)
    ctx.set_source_rgba(*GREEN_SOFT, alpha)
    ctx.fill_preserve()
    ctx.set_source_rgba(*GREEN_BORDER, alpha)
    ctx.set_line_width(1.3)
    ctx.stroke()
    draw_text(ctx, badge_txt, x + badge_w / 2.0, cy, 21, BOLD, GREEN_DARK, alpha, "c", mid=True)
    x += badge_w + gap_b

    if pre_text:
        draw_text(ctx, pre_text, x, cy, 25, MEDIUM, INK, alpha, mid=True)
        x += pre_w
    if mod:
        x += gap_k
        x += draw_keycap_chip(ctx, x, cy, mod, key_letter, h=36, active=key_active, alpha=alpha)
        x += gap_k
    if post_text:
        draw_text(ctx, post_text, x, cy, 25, MEDIUM, INK, alpha, mid=True)


def draw_workflow_strip(ctx, active_idx, step_progress, alpha=1.0):
    """Subtle bottom 4-step workflow pill bar during the real macOS demos."""
    if alpha <= 0.001:
        return
    labels = ("划词翻译", "截图翻译", "截图 OCR", "云端用量")
    item_w = 136.0
    pad_x = 12.0
    bar_w = item_w * len(labels) + pad_x * 2
    bar_h = 44.0
    x0 = (W - bar_w) / 2.0
    y0 = 1012.0
    draw_shadow_box(ctx, x0, y0, bar_w, bar_h, 22, SURFACE, BORDER, 1.1, alpha, shadow=0.45)

    # Smooth active highlight pill
    px = x0 + pad_x + active_idx * item_w
    ctx.new_path()
    rr_path(ctx, px + 3, y0 + 5, item_w - 6, bar_h - 10, 17)
    ctx.set_source_rgba(*GREEN_SOFT, alpha)
    ctx.fill_preserve()
    ctx.set_source_rgba(*GREEN_BORDER, 0.9 * alpha)
    ctx.set_line_width(1.0)
    ctx.stroke()

    # Tiny live progress underline inside active pill
    prog_w = (item_w - 34) * clamp(step_progress)
    if prog_w > 1:
        ctx.move_to(px + 17, y0 + bar_h - 8.5)
        ctx.line_to(px + 17 + prog_w, y0 + bar_h - 8.5)
        ctx.set_source_rgba(*GREEN, 0.65 * alpha)
        ctx.set_line_width(2.0)
        ctx.set_line_cap(cairo.LINE_CAP_ROUND)
        ctx.stroke()

    for i, label in enumerate(labels):
        cx = x0 + pad_x + (i + 0.5) * item_w
        is_act = abs(i - active_idx) < 0.5
        c = GREEN_DARK if is_act else SUBTLE
        f = BOLD if is_act else MEDIUM
        draw_text(ctx, label, cx, y0 + bar_h / 2.0 - 0.5, 17.5, f, c, alpha, "c", mid=True)


def draw_macos_pointer(ctx, x, y, scale=1.0, alpha=1.0):
    """Crisp native macOS arrow cursor."""
    if alpha <= 0.001:
        return
    pts = ((0, 0), (0, 22), (5.2, 17.2), (8.9, 25.4), (12.2, 23.9), (8.6, 15.8), (15.6, 15.8))
    ctx.save()
    ctx.translate(x, y)
    ctx.scale(scale, scale)
    ctx.new_path()
    ctx.move_to(*pts[0])
    for px, py in pts[1:]:
        ctx.line_to(px, py)
    ctx.close_path()
    ctx.set_source_rgba(0.08, 0.11, 0.10, alpha)
    ctx.fill_preserve()
    ctx.set_source_rgba(1.0, 1.0, 1.0, alpha)
    ctx.set_line_width(1.8)
    ctx.set_line_join(cairo.LINE_JOIN_ROUND)
    ctx.stroke()
    ctx.restore()


# --------------------------------------------------------------------------- Scene 1: Brand Intro (0.0 - 4.0s)


def scene_intro(ctx, t):
    out = prog(t, T_DEMO1 - 0.50, 0.50, smooth)
    alpha = 1.0 - out
    lift = -26.0 * out

    # Expanding soft emerald aura ring on icon landing
    ring_p = prog(t, 0.25, 1.15, ease_out)
    if 0.0 < ring_p < 1.0:
        r = 72.0 + 145.0 * ring_p
        ctx.new_path()
        ctx.arc(W / 2.0, 298.0 + lift, r, 0, 2 * math.pi)
        ctx.set_source_rgba(*GREEN, 0.24 * (1.0 - ring_p) * alpha)
        ctx.set_line_width(2.2)
        ctx.stroke()

    # Real macOS Luqri app icon with soft squircle elevation shadow
    icon_p = prog(t, 0.06, 0.72, spring_out)
    icon_sc = lerp(0.76, 1.0, icon_p)
    icon_a = clamp(icon_p * 1.4) * alpha
    icon_cy = 298.0 + lift + 18.0 * (1.0 - clamp(icon_p))
    s_box = 166.0 * icon_sc
    draw_shadow_box(ctx, W / 2.0 - s_box / 2.0, icon_cy - s_box / 2.0, s_box, s_box, 38.0 * icon_sc,
                    SURFACE, BORDER, 1.0, icon_a, shadow=0.95)
    icon_surf = png_surface("luqri-app-icon.png", 174)
    paint_surface(ctx, icon_surf, W / 2.0, icon_cy, scale=icon_sc, alpha=icon_a)

    # Wordmark
    p_name, dy_name = rise(t, 0.34, 0.62, 22.0)
    draw_text(ctx, "Luqri", W / 2.0, 506.0 + dy_name + lift, 118, LATIN_BOLD, INK, p_name * alpha, "c")

    # Tagline
    p_sub, dy_sub = rise(t, 0.64, 0.58, 16.0)
    draw_text(ctx, "一款轻量级原生多平台识别翻译工具", W / 2.0, 578.0 + dy_sub + lift, 34, MEDIUM, MUTED, p_sub * alpha, "c")

    # Crisp emerald accent divider
    div_p = prog(t, 0.92, 0.50, ease_out)
    if div_p > 0:
        hw = 46.0 * div_p
        ctx.move_to(W / 2.0 - hw, 626.0 + lift)
        ctx.line_to(W / 2.0 + hw, 626.0 + lift)
        ctx.set_source_rgba(*GREEN, alpha)
        ctx.set_line_width(2.8)
        ctx.set_line_cap(cairo.LINE_CAP_ROUND)
        ctx.stroke()

    # Clean feature pills (teaching core capabilities upfront)
    chips = (
        ("languages", "划词翻译", GREEN, GREEN_SOFT, GREEN_BORDER),
        ("scan-text", "截图翻译", GREEN, GREEN_SOFT, GREEN_BORDER),
        ("copy", "截图 OCR", GREEN, GREEN_SOFT, GREEN_BORDER),
        ("lightbulb", "macOS · Windows", SLATE, SLATE_SOFT, SLATE_BORDER),
    )
    widths = [text_w(lbl, MEDIUM, 22) + 64.0 for _, lbl, *_ in chips]
    gap = 18.0
    total_w = sum(widths) + gap * (len(chips) - 1)
    x = (W - total_w) / 2.0
    for idx, ((ic, lbl, col, bg, bdr), cw) in enumerate(zip(chips, widths)):
        pc, dyc = rise(t, 1.05 + idx * 0.11, 0.52, 16.0)
        if pc > 0.001:
            cy = 696.0 + dyc + lift
            draw_shadow_box(ctx, x, cy - 24, cw, 48, 24, bg, bdr, 1.2, pc * alpha, shadow=0.35)
            draw_icon(ctx, ic, x + 26, cy, 20, col, pc * alpha, weight=2.0)
            draw_text(ctx, lbl, x + 44, cy, 22, MEDIUM, col if idx == 3 else GREEN_DARK, pc * alpha, mid=True)
        x += cw + gap


# --------------------------------------------------------------------------- Scenes 2-4: Real macOS Workflow (4.0 - 22.0s)


DEMO_HEADERS = (
    ("01", "划词翻译", "选中任意文字，按", "option", "D", "即刻浮窗对照译文"),
    ("02", "截图翻译", "按", "option", "S", "框选画面文字，识别与翻译一步到位"),
    ("03", "截图 OCR", "按", "option", "W", "框选提取文字，自动复制直接粘贴"),
)

DEMO_TIMINGS = (
    (T_DEMO1, 6.0, 2.877, 3.725),  # (start, dur, key_press_src, result_src)
    (T_DEMO2, 6.0, 0.935, 4.170),
    (T_DEMO3, 6.0, 0.935, 4.248),
)


def _demo_surface_and_cam(idx, age):
    name, s0, s1 = DEMO_SPECS[idx]
    _, dur, _, res_src = DEMO_TIMINGS[idx]
    src_t = lerp(s0, s1, clamp(age / dur))
    surf = webp_frame(name, 1360, src_t, sharpen=True)

    # Gentle focus zoom-in onto the floating translation window / Note paste result
    res_age = (res_src - s0) / (s1 - s0) * dur
    zoom_in = prog(age, res_age - 0.35, 0.95, ease_io)
    zoom_out = prog(age, dur - 0.55, 0.45, ease_io)
    focus = zoom_in * (1.0 - zoom_out)
    scale = 1.0 + 0.11 * focus
    pan_x = -68.0 * focus if idx < 2 else -54.0 * focus
    pan_y = -6.0 * focus
    return surf, src_t, scale, pan_x, pan_y


def _paint_demo_stage(ctx, idx, age, alpha=1.0, lift=0.0):
    surf, src_t, scale, pan_x, pan_y = _demo_surface_and_cam(idx, age)
    paint_surface(ctx, surf, W / 2.0 + pan_x, 574.0 + pan_y + lift, scale=scale, alpha=alpha)
    return src_t


def scene_real_demos(ctx, t):
    """Unified real macOS stage across Selection Translate -> Screenshot Translate -> Screenshot OCR."""
    enter = prog(t, T_DEMO1, 0.55, ease_out_quint)
    leave = prog(t, T_USAGE - 0.45, 0.45, smooth)
    stage_alpha = enter * (1.0 - leave)
    stage_lift = 36.0 * (1.0 - enter) - 24.0 * leave

    # Active demo index & local age
    if t < T_DEMO2:
        idx, age = 0, t - T_DEMO1
    elif t < T_DEMO3:
        idx, age = 1, t - T_DEMO2
    else:
        idx, age = 2, t - T_DEMO3

    # Compute menu bar Luqri pulse synced to exact key press inside the real WebP
    _, dur, key_src, _ = DEMO_TIMINGS[idx]
    _, s0, s1 = DEMO_SPECS[idx]
    key_vid = src_to_vid(key_src, (T_DEMO1, T_DEMO2, T_DEMO3)[idx], dur, s0, s1)
    pulse = prog(t, key_vid, 0.78, lambda v: clamp(v)) if 0.0 <= t - key_vid <= 0.78 else 0.0
    key_active = window(t, key_vid - 0.08, key_vid + 0.72, 0.10, 0.25)

    # Draw real macOS WebP stage with seamless horizontal feathered wipe between Demos 1 -> 2 -> 3
    wipe_dur = 0.44
    ctx.save()
    ctx.rectangle(0, 146, W, 860)
    ctx.clip()
    if idx > 0 and age < wipe_dur:
        p_w = ease_io(age / wipe_dur)
        cut_x = lerp(W + 120.0, -120.0, p_w)
        # Previous recording ending state
        prev_dur = DEMO_TIMINGS[idx - 1][1]
        _paint_demo_stage(ctx, idx - 1, prev_dur, alpha=stage_alpha, lift=stage_lift)
        # New recording revealed from right to left with smooth alpha feather
        ctx.push_group()
        _paint_demo_stage(ctx, idx, age, alpha=stage_alpha, lift=stage_lift)
        new_pat = ctx.pop_group()
        mask = cairo.LinearGradient(cut_x - 110.0, 0, cut_x + 110.0, 0)
        mask.add_color_stop_rgba(0.0, 0, 0, 0, 0.0)
        mask.add_color_stop_rgba(1.0, 0, 0, 0, 1.0)
        ctx.set_source(new_pat)
        ctx.mask(mask)
    else:
        _paint_demo_stage(ctx, idx, age, alpha=stage_alpha, lift=stage_lift)
    ctx.restore()

    # Subtle confirmation toast cleanly positioned inside open space below Note window
    if idx == 2:
        paste_vid = src_to_vid(4.248, T_DEMO3, 6.0, 0.25, 5.95)
        toast_a = window(t, paste_vid + 0.05, T_USAGE - 0.35, 0.32, 0.30) * stage_alpha
        if toast_a > 0.001:
            p_t, dy_t = rise(t, paste_vid + 0.05, 0.42, 12.0)
            msg = "已自动识别并粘贴到备忘录"
            tw = text_w(msg, MEDIUM, 20) + 58.0
            tx = 1175.0 - tw / 2.0
            ty = 786.0 + dy_t
            draw_shadow_box(ctx, tx, ty - 22, tw, 44, 22, GREEN_SOFT, GREEN_BORDER, 1.3, toast_a, shadow=0.55)
            draw_icon(ctx, "check", tx + 24, ty, 19, GREEN_DARK, toast_a, weight=2.4)
            draw_text(ctx, msg, tx + 42, ty, 20, MEDIUM, GREEN_DARK, toast_a, mid=True)

    # Top authentic macOS menu bar
    draw_macos_menubar(ctx, alpha=enter, luqri_pulse=pulse)

    # Step header (cross-transitions cleanly on demo switch)
    hdr_in = prog(age, 0.06, 0.42, ease_out_quint)
    hdr_out = prog(age, dur - 0.30, 0.28, smooth) if idx < 2 else leave
    if idx > 0 and age < 0.26:
        prev_out = 1.0 - prog(age, 0.0, 0.24, smooth)
        draw_step_header(ctx, *DEMO_HEADERS[idx - 1], key_active=0.0, alpha=prev_out * stage_alpha, dy=-10.0 * (1.0 - prev_out))
    draw_step_header(ctx, *DEMO_HEADERS[idx], key_active=key_active, alpha=hdr_in * (1.0 - hdr_out) * stage_alpha,
                     dy=12.0 * (1.0 - hdr_in))

    # Bottom workflow step indicator
    smooth_idx = idx
    if idx > 0 and age < 0.40:
        smooth_idx = lerp(idx - 1, idx, ease_io(age / 0.40))
    draw_workflow_strip(ctx, smooth_idx, age / dur, alpha=enter)


# --------------------------------------------------------------------------- Scene 5: Real Cloud Usage & Providers (22.0 - 28.0s)


def scene_usage(ctx, t):
    age = t - T_USAGE
    dur = 6.0
    enter = prog(age, 0.0, 0.55, ease_out_quint)
    leave = prog(age, dur - 0.45, 0.45, smooth)
    alpha = enter * (1.0 - leave)

    # Top macOS menu bar stays continuous from Demos 1-3!
    draw_macos_menubar(ctx, alpha=1.0 - leave * 0.0, active_app="Luqri")

    # Real macOS cloud-usage.webp (552x700 -> 620x786, practically native 1:1 sharpness)
    _, s0, s1 = USAGE_SPEC
    src_t = lerp(s0, s1, clamp(age / dur))
    surf = webp_frame(USAGE_SPEC[0], 620, src_t, sharpen=False)
    win_x = 486.0 - 28.0 * (1.0 - enter) - 18.0 * leave
    win_y = 532.0
    paint_surface(ctx, surf, win_x, win_y, scale=1.0, alpha=alpha)

    # Subtle live highlight synced with real cursor hovering on 火山引擎 & 阿里云 rings
    volc_hover = window(src_t, 1.35, 3.35, 0.25, 0.25)
    ali_hover = window(src_t, 4.15, 6.15, 0.25, 0.25)

    # Right column: structured provider & quota callout cards
    rx = 910.0
    p0, dy0 = rise(age, 0.08, 0.52, 16.0)
    badge = "04  云端用量与多引擎"
    bw = text_w(badge, BOLD, 21) + 34.0
    ctx.new_path()
    rr_path(ctx, rx, 148 + dy0, bw, 42, 21)
    ctx.set_source_rgba(*GREEN_SOFT, p0 * alpha)
    ctx.fill_preserve()
    ctx.set_source_rgba(*GREEN_BORDER, p0 * alpha)
    ctx.set_line_width(1.3)
    ctx.stroke()
    draw_text(ctx, badge, rx + bw / 2.0, 169 + dy0, 21, BOLD, GREEN_DARK, p0 * alpha, "c", mid=True)

    p1, dy1 = rise(age, 0.18, 0.54, 18.0)
    draw_text(ctx, "原生开箱即用，云端余量一目了然", rx, 252 + dy1, 48, BOLD, INK, p1 * alpha)
    p2, dy2 = rise(age, 0.28, 0.54, 14.0)
    draw_text(ctx, "可同时启用多个翻译引擎，悬停用量环即时查看免费额度", rx, 304 + dy2, 24, SANS, MUTED, p2 * alpha)

    cards = (
        ("languages", "Apple 翻译 & Vision", "macOS 原生默认 · 无需配置密钥", "系统内置", 0.0, SLATE, SLATE_SOFT, SLATE_BORDER),
        ("flame", "火山引擎", "机器翻译 200 万字符/月  ·  OCR 累计 5,000 次", "正在查看用量" if volc_hover > 0.35 else "免费额度",
         volc_hover, GREEN, GREEN_SOFT, GREEN_BORDER),
        ("settings", "阿里云", "机器翻译 100 万字符/月  ·  OCR 200 次/月", "正在查看用量" if ali_hover > 0.35 else "免费额度",
         ali_hover, GREEN, GREEN_SOFT, GREEN_BORDER),
    )
    cw, ch = 820.0, 142.0
    for i, (ic, name, desc, tag, hl, col, bg_t, bdr_t) in enumerate(cards):
        pc, dyc = rise(age, 0.42 + 0.14 * i, 0.56, 20.0)
        cy0 = 362.0 + i * 166.0 + dyc
        bdr = tuple(lerp(a, b, hl) for a, b in zip(BORDER, GREEN))
        bg = tuple(lerp(a, b, hl * 0.45) for a, b in zip(SURFACE, GREEN_SOFT))
        draw_shadow_box(ctx, rx, cy0, cw, ch, 18, bg, bdr, 1.3 + 1.1 * hl, pc * alpha, shadow=0.55 + 0.35 * hl)

        # Left icon badge
        ctx.new_path()
        rr_path(ctx, rx + 26, cy0 + 38, 66, 66, 16)
        ctx.set_source_rgba(*bg_t, pc * alpha)
        ctx.fill_preserve()
        ctx.set_source_rgba(*bdr_t, pc * alpha)
        ctx.set_line_width(1.2)
        ctx.stroke()
        draw_icon(ctx, ic, rx + 59, cy0 + 71, 30, col, pc * alpha, weight=2.0)

        # Card copy
        draw_text(ctx, name, rx + 116, cy0 + 54, 30, BOLD, INK, pc * alpha, mid=True)
        draw_text(ctx, desc, rx + 116, cy0 + 96, 22, SANS, MUTED, pc * alpha, mid=True)

        # Right status pill
        tw = text_w(tag, MEDIUM, 18) + 28.0
        tx = rx + cw - 26 - tw
        pill_bg = GREEN if hl > 0.35 else bg_t
        pill_txt = SURFACE if hl > 0.35 else (SLATE if i == 0 else GREEN_DARK)
        ctx.new_path()
        rr_path(ctx, tx, cy0 + 36, tw, 34, 17)
        ctx.set_source_rgba(*pill_bg, pc * alpha)
        ctx.fill()
        draw_text(ctx, tag, tx + tw / 2.0, cy0 + 53, 18, MEDIUM, pill_txt, pc * alpha, "c", mid=True)

    # Workflow strip stays continuous and slides smoothly to step 4 (index 3)
    smooth_idx = lerp(2.0, 3.0, ease_io(clamp(age / 0.42)))
    draw_workflow_strip(ctx, smooth_idx, age / dur, alpha=1.0 - leave)


# --------------------------------------------------------------------------- Scene 6: Lightweight Mode (28.0 - 32.0s)


def scene_lightweight(ctx, t):
    age = t - T_LIGHT
    dur = 4.0
    enter = prog(age, 0.0, 0.48, ease_out_quint)
    leave = prog(age, dur - 0.45, 0.45, smooth)
    alpha = enter * (1.0 - leave)

    # Pulse on open (0.40s) and on close/release (2.55s)
    pulse_open = prog(age, 0.38, 0.65, clamp) if 0.38 <= age <= 1.03 else 0.0
    pulse_close = prog(age, 2.52, 0.85, clamp) if 2.52 <= age <= 3.37 else 0.0
    pulse = max(pulse_open, pulse_close)
    luqri_x = draw_macos_menubar(ctx, alpha=1.0 - leave, luqri_pulse=pulse, spotlight=alpha, active_app="Luqri")

    # Left side copy & live architecture status
    lx = 180.0
    p0, dy0 = rise(age, 0.08, 0.48, 16.0)
    badge = "轻量模式 · 即用即销"
    bw = text_w(badge, BOLD, 21) + 34.0
    ctx.new_path()
    rr_path(ctx, lx, 272 + dy0, bw, 42, 21)
    ctx.set_source_rgba(*GREEN_SOFT, p0 * alpha)
    ctx.fill_preserve()
    ctx.set_source_rgba(*GREEN_BORDER, p0 * alpha)
    ctx.set_line_width(1.3)
    ctx.stroke()
    draw_text(ctx, badge, lx + bw / 2.0, 293 + dy0, 21, BOLD, GREEN_DARK, p0 * alpha, "c", mid=True)

    p1, dy1 = rise(age, 0.18, 0.50, 20.0)
    draw_text(ctx, "原生运行，按需响应", lx, 386 + dy1, 60, BOLD, INK, p1 * alpha)
    p2, dy2 = rise(age, 0.30, 0.50, 16.0)
    draw_text(ctx, "平时静默驻留菜单栏，快捷键一触即发", lx, 456 + dy2, 28, SANS, MUTED, p2 * alpha)
    draw_text(ctx, "关闭翻译浮窗后立即释放界面资源，不驻留内存", lx, 502 + dy2, 28, SANS, MUTED, p2 * alpha)

    # Live state timeline card showing Idle -> Active -> Released
    p3, dy3 = rise(age, 0.45, 0.52, 16.0)
    card_y = 576.0 + dy3
    draw_shadow_box(ctx, lx, card_y, 680, 178, 20, SURFACE, BORDER, 1.2, p3 * alpha, shadow=0.55)
    draw_text(ctx, "界面进程状态", lx + 30, card_y + 38, 20, MEDIUM, SUBTLE, p3 * alpha, mid=True)

    if age < 0.42:
        st_lbl, st_col, st_bg, st_bdr, bar_frac = "菜单栏待命 · 零窗口占用", MUTED, SURFACE_SUBTLE, BORDER, 0.14
    elif age < 2.22:
        open_f = prog(age, 0.42, 0.45, ease_out)
        st_lbl, st_col, st_bg, st_bdr, bar_frac = "浮窗已唤起 · 即时翻译中", MAC_BLUE, rgb("#EAF4FF"), rgb("#B8D9FF"), lerp(0.14, 0.72, open_f)
    else:
        rel_f = prog(age, 2.22, 0.50, ease_out)
        st_lbl = "已关闭浮窗 · 界面资源已释放" if age >= 2.52 else "正在关闭并释放界面..."
        st_col, st_bg, st_bdr, bar_frac = GREEN_DARK, GREEN_SOFT, GREEN_BORDER, lerp(0.72, 0.12, rel_f)

    tw = text_w(st_lbl, BOLD, 20) + 42.0
    ctx.new_path()
    rr_path(ctx, lx + 30, card_y + 68, tw, 40, 20)
    ctx.set_source_rgba(*st_bg, p3 * alpha)
    ctx.fill_preserve()
    ctx.set_source_rgba(*st_bdr, p3 * alpha)
    ctx.set_line_width(1.2)
    ctx.stroke()
    ctx.new_path()
    ctx.arc(lx + 49, card_y + 88, 5.0, 0, 2 * math.pi)
    ctx.set_source_rgba(*st_col, p3 * alpha)
    ctx.fill()
    draw_text(ctx, st_lbl, lx + 64, card_y + 88, 20, BOLD, st_col, p3 * alpha, mid=True)

    # Clean bar gauge (illustrative lightweight UI footprint)
    gx, gy, gw, gh = lx + 30, card_y + 132, 620, 14
    ctx.new_path()
    rr_path(ctx, gx, gy, gw, gh, 7)
    ctx.set_source_rgba(*BORDER, 0.75 * p3 * alpha)
    ctx.fill()
    ctx.new_path()
    rr_path(ctx, gx, gy, max(16.0, gw * bar_frac), gh, 7)
    ctx.set_source_rgba(*(GREEN if age >= 2.35 else (MAC_BLUE if age >= 0.42 else SUBTLE)), p3 * alpha)
    ctx.fill()

    # Right side: real Retina macOS floating translation panel unfolding from menu bar icon & retracting!
    open_p = prog(age, 0.40, 0.56, spring_out)
    close_p = prog(age, 2.22, 0.48, ease_io)
    grow = clamp(open_p) * (1.0 - close_p)
    if grow > 0.005:
        win_surf = png_surface("macos-translate.png", 640)
        # Anchor between Luqri menu bar icon (luqri_x, 44) and settled center (1360, 535)
        cx = lerp(luqri_x, 1365.0, grow)
        cy = lerp(52.0, 535.0, grow)
        sc = lerp(0.10, 1.0, grow)
        paint_surface(ctx, win_surf, cx, cy, scale=sc, alpha=min(1.0, grow * 1.5) * alpha)

        # Native macOS pointer glides to the real `×` close button and clicks at age = 2.15s
        ptr_a = window(age, 1.48, 2.34, 0.22, 0.16) * alpha
        if ptr_a > 0.001:
            # Close button `×` in macos-translate.png (1064x1012) is at ~(902, 126) -> relative to center (+370, -380) * (640/1064)
            btn_x = 1365.0 + (902.0 - 532.0) * (640.0 / 1064.0)
            btn_y = 535.0 + (126.0 - 506.0) * (640.0 / 1064.0)
            tr = prog(age, 1.48, 0.58, ease_io)
            px = lerp(btn_x - 190.0, btn_x - 4.0, tr)
            py = lerp(btn_y + 210.0, btn_y - 3.0, tr)
            # Subtle click ring right at 2.15s
            clk = prog(age, 2.13, 0.25, ease_out)
            if 0.0 < clk < 1.0:
                ctx.new_path()
                ctx.arc(btn_x, btn_y, 8.0 + 22.0 * clk, 0, 2 * math.pi)
                ctx.set_source_rgba(*GREEN, (1.0 - clk) * 0.7 * alpha)
                ctx.set_line_width(2.0)
                ctx.stroke()
            draw_macos_pointer(ctx, px, py, scale=1.2, alpha=ptr_a)

    # Authentic macOS menu bar popover card anchored directly beneath Luqri status icon once closed
    if age > 2.52:
        rest_p = prog(age, 2.55, 0.42, ease_out_quint) * alpha
        pw, ph = 408.0, 118.0
        px = min(W - 44 - pw, luqri_x - pw * 0.72)
        py = 58.0 + 10.0 * (1.0 - rest_p)
        draw_shadow_box(ctx, px, py, pw, ph, 16, SURFACE, GREEN_BORDER, 1.3, rest_p, shadow=0.75)
        # Authentic macOS popover notch triangle pointing up to the menu bar icon
        ctx.new_path()
        ctx.move_to(luqri_x - 10, py + 1.5)
        ctx.line_to(luqri_x, py - 9.5)
        ctx.line_to(luqri_x + 10, py + 1.5)
        ctx.close_path()
        ctx.set_source_rgba(*SURFACE, rest_p)
        ctx.fill()
        ctx.new_path()
        ctx.move_to(luqri_x - 10, py + 0.5)
        ctx.line_to(luqri_x, py - 9.5)
        ctx.line_to(luqri_x + 10, py + 0.5)
        ctx.set_source_rgba(*GREEN_BORDER, rest_p)
        ctx.set_line_width(1.3)
        ctx.stroke()
        draw_icon(ctx, "check", px + 32, py + 41, 22, GREEN, rest_p, weight=2.4)
        draw_text(ctx, "浮窗已关闭，界面资源已释放", px + 56, py + 41, 22, BOLD, INK, rest_p, mid=True)
        draw_text(ctx, "菜单栏轻量待命 · 快捷键随时唤起", px + 56, py + 81, 19, SANS, MUTED, rest_p, mid=True)


# --------------------------------------------------------------------------- Scene 7: Dual Native Platforms (32.0 - 36.0s)


def scene_platforms(ctx, t):
    age = t - T_PLAT
    dur = 4.0
    enter = prog(age, 0.0, 0.50, ease_out_quint)
    leave = prog(age, dur - 0.45, 0.45, smooth)
    alpha = enter * (1.0 - leave)
    out_lift = -22.0 * leave

    p_h, dy_h = rise(age, 0.04, 0.50, 18.0)
    draw_text(ctx, "同样的快捷操作，两端原生体验", W / 2.0, 134 + dy_h + out_lift, 56, BOLD, INK, p_h * alpha, "c")
    p_s, dy_s = rise(age, 0.16, 0.50, 14.0)
    draw_text(ctx, "macOS 与 Windows 均采用系统原生框架构建，轻量流畅", W / 2.0, 194 + dy_s + out_lift, 26, SANS, MUTED, p_s * alpha, "c")

    specs = (
        ("macos-translate.png", 560.0, 560, "macOS", "Swift · SwiftUI · macOS 15+", GREEN, GREEN_SOFT, GREEN_BORDER, 0.18, -32.0),
        ("windows-translate.png", 1360.0, 540, "Windows", "C# · .NET 10 · 原生 WPF", SLATE, SLATE_SOFT, SLATE_BORDER, 0.30, 32.0),
    )
    for fname, cx, w_img, title, detail, col, bg_p, bdr_p, delay, dx0 in specs:
        pc = prog(age, delay, 0.62, ease_out_quint)
        if pc <= 0.001:
            continue
        a_card = pc * alpha
        shift_x = dx0 * (1.0 - pc)
        shift_y = 24.0 * (1.0 - pc) + out_lift

        # Subtle platform stage card behind real UI screenshot
        card_w, card_h = 680.0, 690.0
        draw_shadow_box(ctx, cx - card_w / 2.0 + shift_x, 250 + shift_y, card_w, card_h, 26,
                        SURFACE, BORDER, 1.2, a_card, shadow=0.7)

        # Real native screenshot
        surf = png_surface(fname, w_img)
        paint_surface(ctx, surf, cx + shift_x, 536 + shift_y, scale=lerp(0.95, 1.0, pc), alpha=a_card)

        # Platform label + badge pill
        draw_text(ctx, title, cx + shift_x, 848 + shift_y, 34, LATIN_BOLD, INK, a_card, "c")
        pw = text_w(detail, MEDIUM, 20) + 34.0
        ctx.new_path()
        rr_path(ctx, cx + shift_x - pw / 2.0, 872 + shift_y, pw, 36, 18)
        ctx.set_source_rgba(*bg_p, a_card)
        ctx.fill_preserve()
        ctx.set_source_rgba(*bdr_p, a_card)
        ctx.set_line_width(1.2)
        ctx.stroke()
        draw_text(ctx, detail, cx + shift_x, 890 + shift_y, 20, MEDIUM, col, a_card, "c", mid=True)


# --------------------------------------------------------------------------- Scene 8: Outro & Quick Start (36.0 - 40.0s)


def draw_star(ctx, cx, cy, r, fill_alpha, stroke_alpha):
    ctx.new_path()
    for k in range(10):
        ang = math.pi * k / 5.0 - math.pi / 2.0
        rad = r if k % 2 == 0 else r * 0.46
        px, py = cx + rad * math.cos(ang), cy + rad * math.sin(ang)
        if k == 0:
            ctx.move_to(px, py)
        else:
            ctx.line_to(px, py)
    ctx.close_path()
    if fill_alpha > 0.001:
        ctx.set_source_rgba(*GOLD, fill_alpha)
        ctx.fill_preserve()
    ctx.set_source_rgba(*GOLD_STROKE, stroke_alpha)
    ctx.set_line_width(2.4)
    ctx.set_line_join(cairo.LINE_JOIN_ROUND)
    ctx.stroke()


def scene_outro(ctx, t):
    age = t - T_OUTRO
    enter = prog(age, 0.0, 0.50, ease_out_quint)

    # Real macOS Luqri icon + wordmark with balanced breathing room
    p_icon = prog(age, 0.05, 0.60, spring_out)
    icon_sc = lerp(0.8, 1.0, p_icon)
    icon_a = clamp(p_icon * 1.4)
    icon_cy = 196.0 + 14.0 * (1.0 - clamp(p_icon))
    s_box = 128.0 * icon_sc
    draw_shadow_box(ctx, W / 2.0 - s_box / 2.0, icon_cy - s_box / 2.0, s_box, s_box, 30.0 * icon_sc,
                    SURFACE, BORDER, 1.0, icon_a, shadow=0.85)
    icon_surf = png_surface("luqri-app-icon.png", 134)
    paint_surface(ctx, icon_surf, W / 2.0, icon_cy, scale=icon_sc, alpha=icon_a)

    p_name, dy_n = rise(age, 0.16, 0.52, 16.0)
    draw_text(ctx, "Luqri", W / 2.0, 366 + dy_n, 92, LATIN_BOLD, INK, p_name, "c")

    p_lic, dy_l = rise(age, 0.28, 0.48, 12.0)
    draw_text(ctx, "开源  ·  免费  ·  MIT 许可", W / 2.0, 424 + dy_l, 27, MEDIUM, MUTED, p_lic, "c")

    # Quick-start shortcut reference pills (helps users remember how to use it immediately)
    shortcuts = (
        ("option", "D", "划词翻译"),
        ("option", "S", "截图翻译"),
        ("option", "W", "截图 OCR"),
    )
    pill_w, pill_h, gap = 256.0, 66.0, 24.0
    start_x = (W - (pill_w * 3 + gap * 2)) / 2.0
    for i, (mod, key_l, label) in enumerate(shortcuts):
        ps, dys = rise(age, 0.42 + 0.10 * i, 0.52, 16.0)
        if ps <= 0.001:
            continue
        px = start_x + i * (pill_w + gap)
        py = 478.0 + dys
        draw_shadow_box(ctx, px, py, pill_w, pill_h, 18, SURFACE, BORDER, 1.2, ps, shadow=0.5)
        cw = draw_keycap_chip(ctx, px + 22, py + pill_h / 2.0, mod, key_l, h=34, active=0.0, alpha=ps)
        draw_text(ctx, label, px + 22 + cw + 16, py + pill_h / 2.0, 24, BOLD, INK, ps, mid=True)

    # GitHub Star CTA row
    p_cta, dy_c = rise(age, 0.85, 0.54, 16.0)
    ask = "觉得好用，给 Luqri 点个 Star"
    ask_w = text_w(ask, BOLD, 42)
    star_r = 22.0
    group_w = star_r * 2 + 18.0 + ask_w
    sx = W / 2.0 - group_w / 2.0 + star_r
    cta_y = 656.0 + dy_c

    star_fill = prog(age, 1.25, 0.42, ease_out)
    star_pop = 1.0 + 0.22 * math.sin(math.pi * prog(age, 1.25, 0.46, clamp))
    # Subtle golden halo when star blooms
    if 0.0 < star_fill < 1.0:
        ctx.new_path()
        ctx.arc(sx, cta_y, star_r * (1.2 + 1.3 * star_fill), 0, 2 * math.pi)
        ctx.set_source_rgba(*GOLD, 0.45 * (1.0 - star_fill))
        ctx.set_line_width(2.2)
        ctx.stroke()
    draw_star(ctx, sx, cta_y, star_r * star_pop, star_fill * p_cta, p_cta)
    draw_text(ctx, ask, sx + star_r + 18.0, cta_y, 42, BOLD, INK, p_cta, mid=True)

    # Repo URL pill
    p_url, dy_u = rise(age, 1.05, 0.50, 12.0)
    url = "github.com/TermiQue/luqri"
    uw = text_w(url, LATIN_BOLD, 30) + 52.0
    uy = 718.0 + dy_u
    draw_shadow_box(ctx, W / 2.0 - uw / 2.0, uy, uw, 54, 27, GREEN_SOFT, GREEN_BORDER, 1.3, p_url, shadow=0.35)
    draw_text(ctx, url, W / 2.0, uy + 27, 30, LATIN_BOLD, GREEN_DARK, p_url, "c", mid=True)

    # Discreet open-source audio credits at bottom
    p_cred = prog(age, 1.35, 0.50, smooth)
    draw_text(ctx, f"{MUSIC_CREDIT} · CC BY 4.0 · SFX: Freesound (CC0)",
              W / 2.0, 1038.0, 17.5, SANS, SUBTLE, p_cred * enter, "c")


# --------------------------------------------------------------------------- Master frame composer


def render_frame(t):
    surface = cairo.ImageSurface(cairo.FORMAT_ARGB32, W, H)
    ctx = cairo.Context(surface)
    draw_backdrop(ctx, t)

    if t < T_DEMO1 + 0.05:
        scene_intro(ctx, t)
    if T_DEMO1 - 0.05 <= t < T_USAGE + 0.05:
        scene_real_demos(ctx, t)
    if T_USAGE - 0.05 <= t < T_LIGHT + 0.05:
        scene_usage(ctx, t)
    if T_LIGHT - 0.05 <= t < T_PLAT + 0.05:
        scene_lightweight(ctx, t)
    if T_PLAT - 0.05 <= t < T_OUTRO + 0.05:
        scene_platforms(ctx, t)
    if t >= T_OUTRO - 0.05:
        scene_outro(ctx, t)

    # Clean breath-out dissolve to airy light studio canvas on final 0.55s
    end_fade = prog(t, DURATION - 0.55, 0.55, smooth)
    if end_fade > 0.001:
        ctx.set_source_rgba(*BG_TOP, end_fade)
        ctx.paint()

    surface.flush()
    return surface


# --------------------------------------------------------------------------- Audio mixing (CC BY 4.0 Music + Freesound CC0 SFX)

SFX_CLICK = "sfx/fs_678248_mouse_click.mp3"        # mouse down @0.380s, up @0.470s
SFX_KEYS = "sfx/fs_565645_macbook_keys.mp3"        # Apple MacBook Pro 2018 single keystrokes
SFX_SHUTTER = "sfx/fs_520684_shutter_contarex.mp3" # crisp mechanical shutter @0.810..0.920s
SFX_WHOOSH = "sfx/fs_701104_whoosh_light.mp3"      # stereo light transition @0.310..0.630s
SFX_POP = "sfx/fs_824189_pop_in.mp3"               # snappy UI pop-in @0.145..0.215s
SFX_CHIME = "sfx/fs_380482_chime_notif.mp3"        # pleasant 0.28s UI chime @0.000..0.300s
SFX_TICK = "sfx/fs_528561_soft_ui_click.mp3"       # soft 60ms UI hover tick @0.000..0.075s
SFX_STAR = "sfx/fs_639429_crystal_twinkle.mp3"     # warm star sparkle @0.180..1.550s

# Clean isolated single MacBook Pro keystrokes verified via ffmpeg envelope scan
MAC_KEY_HITS = (14.840, 25.360, 26.370, 35.400, 3.740, 20.180, 30.510, 38.850)


def audio_cues():
    """Build millisecond-synced Freesound CC0 SFX cues: (time, file, src_start, length, gain, fade_in, fade_out, hp, lp)."""
    out = []
    key_idx = [0]

    def add(time, file, src_start, length, gain=1.0, fi=0.005, fo=0.025, hp=90, lp=None):
        if 0.0 <= time < DURATION - 0.05:
            out.append((time, file, src_start, length, gain, fi, fo, hp, lp))

    def keystroke(t_hit, gain=2.2):
        hit = MAC_KEY_HITS[key_idx[0] % len(MAC_KEY_HITS)]
        key_idx[0] += 1
        add(t_hit - 0.014, SFX_KEYS, hit - 0.014, 0.11, gain=gain, fi=0.003, fo=0.03, hp=140, lp=9500)

    def shortcut_keys(t_press, gain=2.1):
        keystroke(t_press - 0.065, gain * 0.92)
        keystroke(t_press, gain)

    def mouse_down(t_hit, gain=2.3):
        add(t_hit - 0.015, SFX_CLICK, 0.365, 0.085, gain=gain, fi=0.003, fo=0.02, hp=120)

    def mouse_up(t_hit, gain=1.8):
        add(t_hit - 0.012, SFX_CLICK, 0.458, 0.085, gain=gain, fi=0.003, fo=0.02, hp=120)

    def mouse_full(t_hit, gain=2.1):
        add(t_hit - 0.015, SFX_CLICK, 0.365, 0.175, gain=gain, fi=0.003, fo=0.025, hp=120)

    def shutter(t_hit, gain=1.75):
        add(t_hit - 0.025, SFX_SHUTTER, 0.785, 0.18, gain=gain, fi=0.004, fo=0.04, hp=110)

    def whoosh(t_mid, gain=0.62):
        add(t_mid - 0.19, SFX_WHOOSH, 0.30, 0.42, gain=gain, fi=0.06, fo=0.14, hp=160, lp=7000)

    def pop_in(t_hit, gain=0.38):
        add(t_hit - 0.018, SFX_POP, 0.142, 0.095, gain=gain, fi=0.003, fo=0.025, hp=120, lp=8500)

    def chime(t_hit, gain=0.40):
        add(t_hit, SFX_CHIME, 0.0, 0.31, gain=gain, fi=0.004, fo=0.06, hp=180, lp=10000)

    def tick(t_hit, gain=0.72):
        add(t_hit, SFX_TICK, 0.0, 0.08, gain=gain, fi=0.002, fo=0.02, hp=160)

    # Scene 1: Intro icon pop
    pop_in(0.18, 0.32)

    # Scene 2: Real macOS Demo 1 — 划词翻译
    whoosh(T_DEMO1 + 0.08, 0.58)
    mouse_down(src_to_vid(1.060, T_DEMO1, 6.0, 0.50, 5.60))
    mouse_up(src_to_vid(2.093, T_DEMO1, 6.0, 0.50, 5.60))
    shortcut_keys(src_to_vid(2.877, T_DEMO1, 6.0, 0.50, 5.60))
    pop_in(src_to_vid(3.007, T_DEMO1, 6.0, 0.50, 5.60), 0.38)
    chime(src_to_vid(3.725, T_DEMO1, 6.0, 0.50, 5.60), 0.38)

    # Scene 3: Real macOS Demo 2 — 截图翻译
    whoosh(T_DEMO2 + 0.16, 0.62)
    shortcut_keys(src_to_vid(0.935, T_DEMO2, 6.0, 0.25, 5.95))
    tick(src_to_vid(1.060, T_DEMO2, 6.0, 0.25, 5.95), 0.65)
    mouse_down(src_to_vid(1.310, T_DEMO2, 6.0, 0.25, 5.95))
    shutter(src_to_vid(2.723, T_DEMO2, 6.0, 0.25, 5.95), 1.85)
    pop_in(src_to_vid(2.793, T_DEMO2, 6.0, 0.25, 5.95), 0.34)
    chime(src_to_vid(4.170, T_DEMO2, 6.0, 0.25, 5.95), 0.38)

    # Scene 4: Real macOS Demo 3 — 截图 OCR
    whoosh(T_DEMO3 + 0.16, 0.62)
    shortcut_keys(src_to_vid(0.935, T_DEMO3, 6.0, 0.25, 5.95))
    tick(src_to_vid(1.060, T_DEMO3, 6.0, 0.25, 5.95), 0.65)
    mouse_down(src_to_vid(1.310, T_DEMO3, 6.0, 0.25, 5.95))
    shutter(src_to_vid(2.723, T_DEMO3, 6.0, 0.25, 5.95), 1.80)
    mouse_full(src_to_vid(3.474, T_DEMO3, 6.0, 0.25, 5.95), 2.1)
    shortcut_keys(src_to_vid(4.138, T_DEMO3, 6.0, 0.25, 5.95))
    chime(src_to_vid(4.248, T_DEMO3, 6.0, 0.25, 5.95), 0.40)

    # Scene 5: Real macOS Demo 4 — 云端用量与多引擎
    whoosh(T_USAGE + 0.10, 0.60)
    tick(src_to_vid(1.167, T_USAGE, 6.0, 0.45, 6.45), 0.78)
    pop_in(src_to_vid(1.606, T_USAGE, 6.0, 0.45, 6.45), 0.30)
    tick(src_to_vid(3.981, T_USAGE, 6.0, 0.45, 6.45), 0.78)
    pop_in(src_to_vid(4.420, T_USAGE, 6.0, 0.45, 6.45), 0.30)

    # Scene 6: 轻量模式
    whoosh(T_LIGHT + 0.08, 0.56)
    pop_in(T_LIGHT + 0.42, 0.40)
    mouse_full(T_LIGHT + 2.13, 2.2)
    whoosh(T_LIGHT + 2.40, 0.46)
    chime(T_LIGHT + 2.58, 0.32)

    # Scene 7: 原生双平台
    whoosh(T_PLAT + 0.08, 0.56)
    pop_in(T_PLAT + 0.24, 0.30)
    pop_in(T_PLAT + 0.36, 0.26)

    # Scene 8: Outro & Star bloom
    whoosh(T_OUTRO + 0.08, 0.52)
    add(T_OUTRO + 1.24, SFX_STAR, 0.17, 1.45, gain=0.68, fi=0.015, fo=0.45, hp=240, lp=12000)
    return out


def mix_audio(wav_path):
    """Mix Kevin MacLeod's Inspired (CC BY 4.0) with millisecond-aligned Freesound CC0 SFX."""
    inputs = ["-i", str(ASSETS / MUSIC_FILE)]
    chains = [
        f"[0:a]aresample=48000,aformat=sample_fmts=fltp:channel_layouts=stereo,"
        f"atrim=0:{DURATION},asetpts=PTS-STARTPTS,"
        f"volume=-4.0dB,afade=t=in:d=0.25,afade=t=out:st={DURATION - 1.65}:d=1.65[music]"
    ]
    labels = ["[music]"]
    for idx, (t_cue, name, src_s, length, gain, fi, fo, hp, lp) in enumerate(audio_cues(), start=1):
        inputs += ["-i", str(ASSETS / name)]
        delay = max(0, round(t_cue * 1000))
        lp_part = f",lowpass=f={lp}" if lp else ""
        fo_start = max(0.0, length - fo)
        chains.append(
            f"[{idx}:a]atrim={src_s:.4f}:{src_s + length:.4f},asetpts=PTS-STARTPTS,"
            f"aresample=48000,aformat=sample_fmts=fltp:channel_layouts=stereo,"
            f"highpass=f={hp}{lp_part},"
            f"afade=t=in:d={fi:.3f},afade=t=out:st={fo_start:.3f}:d={fo:.3f},"
            f"volume={gain:.3f},adelay={delay}|{delay}[s{idx}]"
        )
        labels.append(f"[s{idx}]")

    graph = ";".join(chains) + ";" + "".join(labels) + (
        f"amix=inputs={len(labels)}:normalize=0:dropout_transition=0,"
        f"aresample=192000,alimiter=limit=0.80:attack=5:release=50:level=disabled,"
        f"aresample=48000,atrim=0:{DURATION}[mix]"
    )
    subprocess.run(
        ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", *inputs,
         "-filter_complex", graph, "-map", "[mix]", "-c:a", "pcm_s16le", str(wav_path)],
        check=True,
    )


# --------------------------------------------------------------------------- Parallel frame rendering & encoding


def _render_chunk(indices):
    out = bytearray()
    for idx in indices:
        surf = render_frame(idx / FPS)
        out.extend(surf.get_data())
    return bytes(out)


def render_video(output_path):
    total_frames = round(DURATION * FPS)
    workers = max(1, min(os.cpu_count() or 4, 6))
    chunk_size = 12
    chunks = [list(range(i, min(i + chunk_size, total_frames))) for i in range(0, total_frames, chunk_size)]

    with TemporaryDirectory(prefix="luqri-v3-", dir=ROOT) as tmpdir:
        tmp = Path(tmpdir)
        audio_wav = tmp / "mix.wav"
        print("Mixing audio...", flush=True)
        mix_audio(audio_wav)

        encoded = tmp / output_path.name
        cmd = [
            "ffmpeg", "-hide_banner", "-loglevel", "warning", "-y",
            "-f", "rawvideo", "-pixel_format", "bgra", "-video_size", f"{W}x{H}",
            "-framerate", str(FPS), "-i", "-",
            "-i", str(audio_wav), "-map", "0:v:0", "-map", "1:a:0",
            "-vf", "noise=alls=1:allf=u,scale=out_color_matrix=bt709:out_range=limited,format=yuv420p",
            "-c:v", "libx264", "-preset", "medium", "-crf", "16",
            "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709",
            "-c:a", "aac", "-b:a", "192k", "-t", f"{DURATION:.3f}", "-movflags", "+faststart",
            "-metadata", "title=Luqri | 划词翻译与截图识别（v3）",
            "-metadata", f"comment={MUSIC_CREDIT}. {MUSIC_LICENSE}. SFX: CC0 clips from Freesound.",
            str(encoded),
        ]
        print(f"Rendering {total_frames} frames ({DURATION:.1f}s @ {FPS}fps) on {workers} workers...", flush=True)
        with subprocess.Popen(cmd, stdin=subprocess.PIPE) as encoder:
            with ProcessPoolExecutor(max_workers=workers) as pool:
                done = 0
                for raw_chunk in pool.map(_render_chunk, chunks):
                    encoder.stdin.write(raw_chunk)
                    done += chunk_size
                    if done % (FPS * 4) < chunk_size:
                        print(f"  {min(done, total_frames) / FPS:05.2f}s / {DURATION:.2f}s", flush=True)
            encoder.stdin.close()
            if encoder.wait() != 0:
                raise RuntimeError("FFmpeg encoding failed")
        encoded.replace(output_path)
        print(f"Done -> {output_path}", flush=True)


STILLS = (1.8, 5.2, 6.8, 8.6, 11.4, 14.8, 17.8, 20.8, 23.8, 26.5, 29.4, 30.8, 34.0, 38.0)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--stills", type=Path, help="Export representative PNG stills for visual inspection")
    ap.add_argument("--at", type=float, nargs="*", help="Timestamps (seconds) for --stills")
    ap.add_argument("--audio", type=Path, help="Export only the mixed WAV audio")
    args = ap.parse_args()

    if args.audio:
        mix_audio(args.audio)
    elif args.stills:
        args.stills.mkdir(parents=True, exist_ok=True)
        for sec in args.at or STILLS:
            render_frame(sec).write_to_png(str(args.stills / f"{sec:05.2f}.png"))
        print(f"Saved {len(args.at or STILLS)} stills to {args.stills}")
    else:
        render_video(ROOT / "luqri-promo.mp4")
