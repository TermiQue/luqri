"""Render Luqri's v2 product film: minimalist line drawing, realistic proportions, 1080p/60.

Everything on screen is drawn as single-weight ink lines on paper. Devices and windows keep
real-world proportions, the translation window is traced from the real macOS screenshot and
then dissolves into it, and every sound effect is an acoustic recording (see README.md).
"""
import argparse
import ctypes.util
import math
import re
import subprocess
from functools import lru_cache
from pathlib import Path
from tempfile import TemporaryDirectory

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
DURATION = 56.5


def rgb(value):
    value = value.lstrip("#")
    return tuple(int(value[i:i + 2], 16) / 255 for i in (0, 2, 4))


PAPER, INK, SOFT = rgb("#F8F7F3"), rgb("#1D2522"), rgb("#5F6A65")
LINE, FAINT, GREEN = rgb("#A3ABA7"), rgb("#D8DCD8"), rgb("#247258")
SANS, MEDIUM, BOLD = "PingFangSC-Regular", "PingFangSC-Medium", "PingFangSC-Semibold"
LATIN, LATIN_BOLD, SERIF = "AvenirNext-Medium", "AvenirNext-DemiBold", "Didot"

# "Somewhere Sunny" runs at ~108 BPM with its first downbeat at 0.53 s; cuts land on bar lines.
BEAT = 60 / 108
BAR = 4 * BEAT


def bar(index):
    return 0.53 + index * BAR


S1, S2, S3, S4, S5, S6, S7 = bar(2), bar(6), bar(9), bar(12), bar(15), bar(17), bar(20)
MUSIC = "Somewhere Sunny · Kevin MacLeod (incompetech.com)"
MUSIC_LICENSE = "CC BY 4.0 · creativecommons.org/licenses/by/4.0/"

# --------------------------------------------------------------------------- timing helpers


def clamp(value, low=0.0, high=1.0):
    return min(high, max(low, value))


def smooth(value):
    value = clamp(value)
    return value * value * (3 - 2 * value)


def ease_out(value):
    value = clamp(value)
    return 1 - (1 - value) ** 3


def ease_io(value):
    value = clamp(value)
    return 4 * value ** 3 if value < 0.5 else 1 - (-2 * value + 2) ** 3 / 2


def linear(value):
    return clamp(value)


def prog(t, start, duration, curve=smooth):
    if duration <= 0:
        return float(t >= start)
    return curve((t - start) / duration)


def lerp(a, b, p):
    return a + (b - a) * p


def window(t, start, end, fade_in=0.4, fade_out=0.35):
    """Visibility that fades in at start and out before end."""
    return prog(t, start, fade_in) * (1 - prog(t, end - fade_out, fade_out))


# --------------------------------------------------------------------------- line geometry


class Shape:
    """Flattened polylines, so any stroke can be drawn partially with a moving pen tip."""

    def __init__(self, lines):
        self.lines = [line for line in lines if len(line) > 1]
        self.lengths = [sum(math.dist(a, b) for a, b in zip(line, line[1:])) for line in self.lines]
        self.total = sum(self.lengths) or 1


_scratch = cairo.Context(cairo.ImageSurface(cairo.FORMAT_A8, 4, 4))


def flatten(build, tolerance=0.06):
    context = _scratch
    context.new_path()
    context.identity_matrix()
    context.set_tolerance(tolerance)
    build(context)
    lines, current = [], None
    for kind, points in context.copy_path_flat():
        if kind == cairo.PATH_MOVE_TO:
            current = [tuple(points)]
            lines.append(current)
        elif kind == cairo.PATH_LINE_TO and current is not None:
            current.append(tuple(points))
        elif kind == cairo.PATH_CLOSE_PATH and current:
            current.append(current[0])
    context.new_path()
    return Shape(lines)


def trace(ctx, shape, x=0.0, y=0.0, s=1.0, p=1.0, mode="seq"):
    """Append the first p of a shape to the current path (seq = one pen, par = all at once)."""
    budget = shape.total * p
    for line, length in zip(shape.lines, shape.lengths):
        remain = length * p if mode == "par" else min(budget, length)
        if remain <= 1e-6:
            if mode == "seq":
                break
            continue
        ctx.move_to(x + line[0][0] * s, y + line[0][1] * s)
        for (ax, ay), (bx, by) in zip(line, line[1:]):
            segment = math.hypot(bx - ax, by - ay)
            if segment >= remain:
                f = remain / segment if segment else 1
                ctx.line_to(x + (ax + (bx - ax) * f) * s, y + (ay + (by - ay) * f) * s)
                break
            ctx.line_to(x + bx * s, y + by * s)
            remain -= segment
        if mode == "seq":
            budget -= length


ZOOM = [1.0]  # current camera zoom, used to keep ink weight natural while the camera moves


def lw(pixels):
    return pixels / ZOOM[0] ** 0.7


def stroke(ctx, shape, x=0.0, y=0.0, s=1.0, p=1.0, width=2.0, color=INK, alpha=1.0, mode="seq"):
    if p <= 0 or alpha <= 0:
        return
    ctx.new_path()
    trace(ctx, shape, x, y, s, clamp(p), mode)
    ctx.set_source_rgba(*color, alpha)
    ctx.set_line_width(width)
    ctx.set_line_cap(cairo.LINE_CAP_ROUND)
    ctx.set_line_join(cairo.LINE_JOIN_ROUND)
    ctx.stroke()


def fill(ctx, shape, x=0.0, y=0.0, s=1.0, color=PAPER, alpha=1.0):
    if alpha <= 0:
        return
    ctx.new_path()
    trace(ctx, shape, x, y, s, 1.0, "par")
    ctx.set_source_rgba(*color, alpha)
    ctx.fill()


def rr_path(c, x0, y0, x1, y1, r):
    r = min(r, (x1 - x0) / 2, (y1 - y0) / 2)
    c.move_to(x0 + r, y0)
    c.line_to(x1 - r, y0)
    c.arc(x1 - r, y0 + r, r, -math.pi / 2, 0)
    c.line_to(x1, y1 - r)
    c.arc(x1 - r, y1 - r, r, 0, math.pi / 2)
    c.line_to(x0 + r, y1)
    c.arc(x0 + r, y1 - r, r, math.pi / 2, math.pi)
    c.line_to(x0, y0 + r)
    c.arc(x0 + r, y0 + r, r, math.pi, 1.5 * math.pi)
    c.close_path()


@lru_cache(maxsize=None)
def rr(x0, y0, x1, y1, r):
    return flatten(lambda c: rr_path(c, x0, y0, x1, y1, r), 0.05)


@lru_cache(maxsize=None)
def seg(*points):
    def build(c):
        c.move_to(*points[:2])
        for i in range(2, len(points), 2):
            c.line_to(points[i], points[i + 1])
    return flatten(build)


@lru_cache(maxsize=None)
def circle(cx, cy, r, start=-math.pi / 2):
    return flatten(lambda c: c.arc(cx, cy, r, start, start + 2 * math.pi), 0.03)


def box(ctx, x0, y0, x1, y1, r, p=1.0, width=2.0, color=INK, alpha=1.0, paper=0.0):
    shape = rr(round(x0, 2), round(y0, 2), round(x1, 2), round(y1, 2), round(r, 2))
    if paper > 0:
        fill(ctx, shape, alpha=paper)
    stroke(ctx, shape, p=p, width=width, color=color, alpha=alpha)


def line(ctx, x0, y0, x1, y1, p=1.0, width=2.0, color=INK, alpha=1.0):
    stroke(ctx, seg(round(x0, 2), round(y0, 2), round(x1, 2), round(y1, 2)), p=p, width=width, color=color, alpha=alpha)


# --------------------------------------------------------------------------- lucide icons


def _svg_path(c, d):
    tokens = re.findall(r"[MmLlHhVvCcSsQqTtAaZz]|[-+]?(?:\d*\.\d+|\d+\.?)(?:[eE][-+]?\d+)?", d)
    i, command = 0, None
    x = y = sx = sy = 0.0
    last_control = None

    def number():
        nonlocal i
        i += 1
        return float(tokens[i - 1])

    while i < len(tokens):
        if re.match(r"[A-Za-z]", tokens[i]):
            command = tokens[i]
            i += 1
        relative = command.islower()
        op = command.upper()
        ox, oy = (x, y) if relative else (0.0, 0.0)
        if op == "M":
            x, y = number() + ox, number() + oy
            sx, sy = x, y
            c.move_to(x, y)
            command = "l" if relative else "L"
            last_control = None
        elif op == "L":
            x, y = number() + ox, number() + oy
            c.line_to(x, y)
            last_control = None
        elif op == "H":
            x = number() + (x if relative else 0)
            c.line_to(x, y)
            last_control = None
        elif op == "V":
            y = number() + (y if relative else 0)
            c.line_to(x, y)
            last_control = None
        elif op in "CS":
            if op == "C":
                x1, y1 = number() + ox, number() + oy
            else:
                x1, y1 = (2 * x - last_control[0], 2 * y - last_control[1]) if last_control else (x, y)
            x2, y2 = number() + ox, number() + oy
            x, y = number() + ox, number() + oy
            c.curve_to(x1, y1, x2, y2, x, y)
            last_control = (x2, y2)
        elif op in "QT":
            if op == "Q":
                qx, qy = number() + ox, number() + oy
            else:
                qx, qy = (2 * x - last_control[0], 2 * y - last_control[1]) if last_control else (x, y)
            ex, ey = number() + ox, number() + oy
            c.curve_to(x + 2 / 3 * (qx - x), y + 2 / 3 * (qy - y), ex + 2 / 3 * (qx - ex), ey + 2 / 3 * (qy - ey), ex, ey)
            x, y = ex, ey
            last_control = (qx, qy)
        elif op == "A":
            rx, ry, phi = number(), number(), number()
            large, sweep = number(), number()
            ex, ey = number() + ox, number() + oy
            _svg_arc(c, x, y, rx, ry, phi, large, sweep, ex, ey)
            x, y = ex, ey
            last_control = None
        elif op == "Z":
            c.close_path()
            x, y = sx, sy
            last_control = None


def _svg_arc(c, x1, y1, rx, ry, phi, large, sweep, x2, y2):
    if rx == 0 or ry == 0:
        c.line_to(x2, y2)
        return
    phi = math.radians(phi)
    cos, sin = math.cos(phi), math.sin(phi)
    dx, dy = (x1 - x2) / 2, (y1 - y2) / 2
    x1p, y1p = cos * dx + sin * dy, -sin * dx + cos * dy
    rx, ry = abs(rx), abs(ry)
    scale = x1p ** 2 / rx ** 2 + y1p ** 2 / ry ** 2
    if scale > 1:
        rx, ry = rx * math.sqrt(scale), ry * math.sqrt(scale)
    num = rx ** 2 * ry ** 2 - rx ** 2 * y1p ** 2 - ry ** 2 * x1p ** 2
    den = rx ** 2 * y1p ** 2 + ry ** 2 * x1p ** 2
    coef = math.sqrt(max(0, num / den)) * (-1 if large == sweep else 1)
    cxp, cyp = coef * rx * y1p / ry, -coef * ry * x1p / rx
    cx = cos * cxp - sin * cyp + (x1 + x2) / 2
    cy = sin * cxp + cos * cyp + (y1 + y2) / 2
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


@lru_cache(maxsize=None)
def icon_shape(name):
    svg = (ASSETS / "icons" / f"{name}.svg").read_text()

    def build(c):
        for tag in re.finditer(r"<(path|rect|circle)\b([^>]*)/>", svg):
            attrs = dict(re.findall(r'(\w+)="([^"]*)"', tag.group(2)))
            if tag.group(1) == "path":
                _svg_path(c, attrs["d"])
            elif tag.group(1) == "circle":
                cx, cy, r = (float(attrs[k]) for k in ("cx", "cy", "r"))
                c.move_to(cx + r, cy)
                c.arc(cx, cy, r, 0, 2 * math.pi)
            else:
                x, y = float(attrs.get("x", 0)), float(attrs.get("y", 0))
                rr_path(c, x, y, x + float(attrs["width"]), y + float(attrs["height"]), float(attrs.get("rx", 0)))
    return flatten(build, 0.01)


def icon(ctx, name, cx, cy, size, p=1.0, color=INK, alpha=1.0, weight=2.0):
    stroke(ctx, icon_shape(name), cx - size / 2, cy - size / 2, size / 24, p, size / 24 * weight, color, alpha)


# --------------------------------------------------------------------------- text


@lru_cache(maxsize=None)
def extents(words, font, size):
    _scratch.select_font_face(font)
    _scratch.set_font_size(size)
    return _scratch.text_extents(words)


def text_width(words, font, size):
    return extents(words, font, size)[4]


def text(ctx, words, x, y, size, font=SANS, color=INK, alpha=1.0, anchor="l", mid=False):
    """Draw text at baseline y (or vertically centred on y when mid=True)."""
    if alpha <= 0 or not words:
        return
    advance = text_width(words, font, size)
    x -= {"l": 0, "c": advance / 2, "r": advance}[anchor]
    if mid:
        _, bearing, _, height, _, _ = extents("国", font, size)
        y -= bearing + height / 2
    ctx.select_font_face(font)
    ctx.set_font_size(size)
    ctx.move_to(x, y)
    ctx.set_source_rgba(*color, alpha)
    ctx.show_text(words)


def typed(words, p):
    return words[:round(len(words) * clamp(p))]


@lru_cache(maxsize=None)
def outline(words, font, size):
    def build(c):
        c.select_font_face(font)
        c.set_font_size(size)
        c.move_to(0, 0)
        c.text_path(words)
    return flatten(build, 0.05)


def drawn_text(ctx, words, x, y, size, font, draw, ink, color=INK, width=1.6, anchor="c"):
    """Pen traces the letter outlines, then the ink fills in."""
    x -= {"l": 0, "c": text_width(words, font, size) / 2, "r": text_width(words, font, size)}[anchor]
    shape = outline(words, font, size)
    if ink > 0:
        fill(ctx, shape, x, y, color=color, alpha=ink)
    stroke(ctx, shape, x, y, 1, draw, width, color, 1 - 0.6 * ink, mode="par")


def rise(t, start, duration=0.55, distance=16.0):
    p = prog(t, start, duration, ease_out)
    return p, distance * (1 - p)


# --------------------------------------------------------------------------- images


@lru_cache(maxsize=None)
def png(name):
    return cairo.ImageSurface.create_from_png(str(ASSETS / name))


def image(ctx, name, x, y, width, alpha=1.0):
    if alpha <= 0:
        return
    surface = png(name)
    s = width / surface.get_width()
    ctx.save()
    ctx.translate(x, y)
    ctx.scale(s, s)
    ctx.set_source_surface(surface, 0, 0)
    ctx.get_source().set_filter(cairo.FILTER_GOOD)
    ctx.paint_with_alpha(alpha)
    ctx.restore()


# --------------------------------------------------------------------------- props


def option_glyph(ctx, x, y, size, color=INK, alpha=1.0, width=2.0):
    for points in ((0, .22, .34, .22, .7, .82, 1, .82), (.6, .22, 1, .22)):
        stroke(ctx, seg(*points), x, y, size, width=width, color=color, alpha=alpha)


@lru_cache(maxsize=None)
def command_shape():
    def build(c):
        r, a, b = 0.17, 0.33, 0.67
        for cx, cy, start in ((a - r, a - r, 0), (b + r, a - r, 0.5), (b + r, b + r, 1), (a - r, b + r, 1.5)):
            c.new_sub_path()
            c.arc(cx, cy, r, (start + 0.5) * math.pi, (start + 2.0) * math.pi)
        for x0, y0, x1, y1 in ((a, a - r, a, b + r), (b, a - r, b, b + r), (a - r, a, b + r, a), (a - r, b, b + r, b)):
            c.move_to(x0, y0)
            c.line_to(x1, y1)
    return flatten(build, 0.002)


def keycap(ctx, x, y, w, h, kind, press=0.0, alpha=1.0):
    """A MacBook keycap seen slightly from the front: key well, raised top face, legend."""
    if alpha <= 0:
        return
    d = 5 * press
    box(ctx, x, y, x + w, y + h, 15, width=2, color=LINE, alpha=alpha)
    top = (x + 7, y + 5 + d, x + w - 7, y + h - 12 + 0.6 * d)
    box(ctx, *top, 11, width=2.4, color=INK, alpha=alpha, paper=alpha)
    if press > 0:
        fill(ctx, rr(*(round(v, 2) for v in top), 11), color=GREEN, alpha=0.12 * press * alpha)
    tx0, ty0, tx1, ty1 = top
    if kind == "option":
        option_glyph(ctx, tx1 - 36, ty0 + 12, 22, alpha=alpha, width=2.2)
        text(ctx, "option", tx0 + 14, ty1 - 14, 19, LATIN, INK, alpha)
    elif kind == "command":
        stroke(ctx, command_shape(), tx1 - 36, ty0 + 12, 22, width=2.1, alpha=alpha)
        text(ctx, "command", tx0 + 13, ty1 - 14, 19, LATIN, INK, alpha)
    else:
        text(ctx, kind, (tx0 + tx1) / 2, (ty0 + ty1) / 2, 38, LATIN, INK, alpha, "c", mid=True)


def shortcut(ctx, t, keys, show, downs, up, hide):
    """Keycaps in the lower right corner; downs holds one press time per key."""
    alpha = prog(t, show, 0.3) * (1 - prog(t, hide, 0.3))
    if alpha <= 0:
        return
    sizes = [150 if key in ("option", "command") else 104 for key in keys]
    gap = 18
    x = 1800 - sum(sizes) - gap * (len(keys) - 1)
    lift = 14 * (1 - prog(t, show, 0.35, ease_out))
    for key, size, down in zip(keys, sizes, downs):
        press = prog(t, down, 0.06) * (1 - prog(t, up, 0.1))
        keycap(ctx, x, 920 + lift, size, 104, key, press, alpha)
        x += size + gap


def arrow(ctx, x, y, scale=1.0, alpha=1.0):
    points = (0, 0, 0, 17.5, 4.2, 13.6, 7.1, 20.4, 9.9, 19.2, 7.0, 12.5, 12.6, 12.5, 0, 0)
    shape = seg(*points)
    fill(ctx, shape, x, y, scale, PAPER, alpha)
    stroke(ctx, shape, x, y, scale, width=1.6 * scale, alpha=alpha)


def ibeam(ctx, x, y, h=34, alpha=1.0):
    for points in ((x - 5, y - h / 2, x - 1.5, y - h / 2 + 2, x + 1.5, y - h / 2 + 2, x + 5, y - h / 2),
                   (x, y - h / 2 + 2, x, y + h / 2 - 2),
                   (x - 5, y + h / 2, x - 1.5, y + h / 2 - 2, x + 1.5, y + h / 2 - 2, x + 5, y + h / 2)):
        stroke(ctx, seg(*(round(v, 2) for v in points)), width=lw(2), alpha=alpha)


def crosshair(ctx, x, y, alpha=1.0):
    for points in ((x - 16, y, x - 4, y), (x + 4, y, x + 16, y), (x, y - 16, x, y - 4), (x, y + 4, x, y + 16)):
        stroke(ctx, seg(*(round(v, 2) for v in points)), width=lw(2), alpha=alpha)


def menu_glyphs(ctx, right, cy, size, alpha, p=1.0, clock="12月8日 周二 19:23", luqri_pulse=0.0):
    """macOS status items (Luqri, Wi-Fi, battery, clock) drawn right to left from `right`."""
    clock_width = text_width(clock, SANS, size)
    text(ctx, clock, right, cy, size, SANS, INK, alpha * p, "r", mid=True)
    x = right - clock_width - size * 1.6
    # battery
    box(ctx, x - size * 1.5, cy - size * 0.36, x, cy + size * 0.36, size * 0.16, p, lw(1.6) * size / 18, INK, alpha)
    box(ctx, x - size * 1.5 + 3, cy - size * 0.36 + 3, x - size * 0.45, cy + size * 0.36 - 3, size * 0.08, p, 0, INK, 0)
    fill(ctx, rr(round(x - size * 1.5 + 3.5, 1), round(cy - size * 0.36 + 3.5, 1), round(x - size * 0.5, 1),
                 round(cy + size * 0.36 - 3.5, 1), 2), color=INK, alpha=0.75 * alpha * p)
    line(ctx, x + 3, cy - size * 0.14, x + 3, cy + size * 0.14, p, lw(2) * size / 18, INK, alpha)
    x -= size * 3.0
    # wifi
    for k, radius in enumerate((size * 0.25, size * 0.55, size * 0.85)):
        shape = flatten(lambda c, r=radius: c.arc(x, cy + size * 0.42, r, -math.pi * 0.75, -math.pi * 0.25), 0.05)
        stroke(ctx, shape, p=p, width=lw(1.8) * size / 18, alpha=alpha)
    x -= size * 2.3
    icon(ctx, "languages", x, cy, size * 1.2, p, GREEN if luqri_pulse else INK, alpha)
    if luqri_pulse:
        r = size * (0.9 + 1.4 * luqri_pulse)
        stroke(ctx, circle(round(x, 1), round(cy, 1), round(r, 2)), width=lw(2), color=GREEN, alpha=alpha * (1 - luqri_pulse))
    return x


# --------------------------------------------------------------------------- translation window (traced from the real screenshot)

TW_IMAGE = "macos-translate.png"
TW_SOURCE = "Luqri - A lightweight translation tool"
TW_RESULT = "Luqri-一个轻量级的翻译工具"


def translation_window(ctx, ox, oy, s, t, source=TW_SOURCE, results=(TW_RESULT, TW_RESULT), alpha=1.0, close=0.0,
                       width=None, speak=0.0):
    """Line replica of the macOS translation window in screenshot pixel space (1064 × 1012)."""
    if alpha <= 0:
        return
    keep = 1 - close
    width = width or lw(2.2)
    fine = width * 0.75

    def X(v):
        return ox + v * s

    def Y(v):
        return oy + v * s

    def at(start, duration):
        return prog(t, start, duration) * keep

    frame = at(0, 0.6)
    box(ctx, X(113), Y(77), X(951), Y(863), 26 * s, frame, width, INK, alpha, paper=alpha * min(1, frame * 3))
    head = at(0.25, 0.4)
    text(ctx, "翻译", X(137), Y(127), 25 * s, BOLD, INK, alpha * head, mid=True)
    for name, cx in (("pin", 782), ("settings", 842), ("x", 902)):
        icon(ctx, name, X(cx), Y(126), 26 * s, head, INK, alpha, 1.6)
    box(ctx, X(137), Y(169), X(927), Y(407), 14 * s, at(0.3, 0.5), width, GREEN, alpha)
    text(ctx, source, X(163), Y(206), 28.8 * s, SANS, INK, alpha * at(0.55, 0.35), mid=True)
    tools = at(0.6, 0.4)
    for name, cx in (("volume-2", 178), ("copy", 236), ("clipboard-paste", 294)):
        icon(ctx, name, X(cx), Y(366), 26 * s, tools, INK, alpha, 1.6)
    box(ctx, X(812), Y(341), X(911), Y(391), 11 * s, tools, fine, GREEN, alpha)
    text(ctx, "翻译", X(861.5), Y(366), 23 * s, BOLD, GREEN, alpha * tools, "c", mid=True)
    for k, (label, glyph, result) in enumerate(zip(("火山引擎", "阿里云"), ("flame", "languages"), results)):
        dy = 216 * k
        card = at(0.65 + 0.12 * k, 0.45)
        box(ctx, X(137), Y(424 + dy), X(927), Y(623 + dy), 14 * s, card, fine, LINE, alpha)
        icon(ctx, glyph, X(170), Y(459 + dy), 26 * s, card, GREEN, alpha, 1.7)
        text(ctx, label, X(200), Y(459 + dy), 27 * s, BOLD, INK, alpha * card, mid=True)
        icon(ctx, "chevron-down", X(895), Y(457 + dy), 22 * s, card, SOFT, alpha, 1.6)
        line(ctx, X(157), Y(493 + dy), X(907), Y(493 + dy), card, fine * 0.8, LINE, alpha)
        words = typed(result, prog(t, 0.95 + 0.18 * k, 0.55, linear)) if keep >= 1 else result
        text(ctx, words, X(157), Y(528 + dy), 27.3 * s, SANS, INK, alpha * keep * min(1, card * 2), mid=True)
        for name, cx in (("volume-2", 182), ("copy", 240)):
            icon(ctx, name, X(cx), Y(581 + dy), 24 * s, card, INK, alpha, 1.6)
    if speak > 0:
        sound_waves(ctx, X(182) + 16 * s, Y(581), s, speak, alpha)


def sound_waves(ctx, x, y, s, phase, alpha=1.0):
    for k in range(3):
        local = (phase * 2.2 - k * 0.22) % 1.0
        if phase * 2.2 - k * 0.22 < 0:
            continue
        radius = (14 + 34 * local) * s
        shape = flatten(lambda c, r=radius: c.arc(x, y, r, -0.55, 0.55), 0.05)
        stroke(ctx, shape, width=lw(2.4), color=GREEN, alpha=alpha * (1 - local) * min(1, phase * 4))


# --------------------------------------------------------------------------- devices


def macbook(ctx, p, content_alpha=0.0, width=None):
    """Open MacBook seen from the front; the display spans (0, 0)–(1600, 1000) in local units."""
    width = width or lw(2.4)
    parts = (
        (rr(-34, -34, 1634, 1044, 44), INK, 1.0),
        (rr(0, 0, 1600, 1000, 10), LINE, 0.55),
        (notch_shape(), INK, 0.8),
        (base_shape(), INK, 1.0),
        (seg(-60, 1112, 1660, 1112), FAINT, 0.9),
    )
    for k, (shape, color, weight) in enumerate(parts):
        local = clamp((p - 0.12 * k) / 0.52)
        stroke(ctx, shape, p=local, width=width * weight, color=color)


@lru_cache(maxsize=None)
def notch_shape():
    def build(c):
        c.move_to(706, 0)
        c.line_to(706, 18)
        c.arc_negative(718, 18, 12, math.pi, math.pi / 2)
        c.line_to(882, 30)
        c.arc_negative(882, 18, 12, math.pi / 2, 0)
        c.line_to(894, 0)
        c.move_to(806, 15)
        c.arc(800, 15, 6, 0, 2 * math.pi)
    return flatten(build, 0.05)


@lru_cache(maxsize=None)
def base_shape():
    def build(c):
        c.move_to(-180, 1052)
        c.line_to(1780, 1052)
        c.curve_to(1786, 1052, 1788, 1058, 1786, 1064)
        c.curve_to(1778, 1086, 1760, 1092, 1730, 1092)
        c.line_to(-130, 1092)
        c.curve_to(-160, 1092, -178, 1086, -186, 1064)
        c.curve_to(-188, 1058, -186, 1052, -180, 1052)
        c.move_to(670, 1052)
        c.curve_to(690, 1066, 910, 1066, 930, 1052)
        c.move_to(-8, 1044)
        c.line_to(-8, 1052)
        c.move_to(1608, 1044)
        c.line_to(1608, 1052)
    return flatten(build, 0.05)


def monitor(ctx, x, y, w, h, p, width=2.2):
    """Desktop monitor on a stand; display spans (x, y)–(x + w, y + h)."""
    bezel = w * 0.022
    parts = (
        (rr(x - bezel, y - bezel, x + w + bezel, y + h + bezel * 2.6, bezel * 1.1), INK, 1.0),
        (rr(x, y, x + w, y + h, 4), LINE, 0.55),
        (seg(x + w / 2 - w * 0.07, y + h + bezel * 2.6, x + w / 2 - w * 0.085, y + h + w * 0.13,
             x + w / 2 + w * 0.085, y + h + w * 0.13, x + w / 2 + w * 0.07, y + h + bezel * 2.6), INK, 0.9),
        (rr(x + w / 2 - w * 0.2, y + h + w * 0.13, x + w / 2 + w * 0.2, y + h + w * 0.145, w * 0.007), INK, 1.0),
        (seg(x + w / 2 - w * 0.34, y + h + w * 0.16, x + w / 2 + w * 0.34, y + h + w * 0.16), FAINT, 0.9),
    )
    for k, (shape, color, weight) in enumerate(parts):
        stroke(ctx, shape, p=clamp((p - 0.12 * k) / 0.52), width=width * weight, color=color)


# --------------------------------------------------------------------------- desk scene (S1–S3)

DOC_HEADING = "About Luqri"
DOC_SENTENCE = TW_SOURCE
DOC_PARAGRAPH = ("Translate text while reading websites,", "documents, or messages.")
PHOTO = (220, 470, 980, 870)
PHOTO_TEXT = ("Read the world", "in your language.")
NOTES = (1090, 190, 1540, 650)
NOTES_LINES = ("Translate text while reading websites,", "documents, or messages.")

CAMERA = (
    (S1 + 0.0, (800, 540, 0.62)),
    (S1 + 1.9, (800, 540, 0.62)),
    (S1 + 3.1, (880, 440, 1.2)),
    (S2 - 0.55, (880, 440, 1.2)),
    (S2 + 0.75, (880, 610, 1.2)),
    (S3 - 0.5, (880, 610, 1.2)),
    (S3 + 0.7, (822, 440, 1.12)),
    (S4 + 1.0, (822, 440, 1.12)),
)


def desk_camera(t):
    for (t0, a), (t1, b) in zip(CAMERA, CAMERA[1:]):
        if t <= t1:
            p = ease_io((t - t0) / (t1 - t0)) if t > t0 else 0.0
            return tuple(lerp(u, v, p) for u, v in zip(a, b))
    return CAMERA[-1][1]


def photo_sketch(ctx, p, alpha=1.0):
    x0, y0, x1, y1 = PHOTO
    box(ctx, x0, y0, x1, y1, 12, p, lw(1.8), LINE, alpha)

    def P(*points):
        return seg(*(v + (x0 if i % 2 == 0 else y0) for i, v in enumerate(points)))
    sketch = (
        (P(0, 320, 120, 238, 182, 268, 302, 188, 392, 262, 472, 214, 582, 300, 662, 248, 760, 322), INK, 1.0),
        (P(282.5, 201, 292, 209, 300, 202, 309, 210, 317.8, 201), INK, 0.8),
        (P(0, 300, 70, 282, 150, 300, 230, 284, 330, 304, 430, 286, 520, 300, 600, 288, 700, 306, 760, 296), LINE, 0.8),
        (P(40, 346, 250, 346), LINE, 0.8), (P(300, 346, 520, 346), LINE, 0.8), (P(560, 346, 720, 346), LINE, 0.8),
        (P(110, 366, 380, 366), FAINT, 0.8), (P(430, 366, 650, 366), FAINT, 0.8),
        (P(520, 118, 530, 110, 540, 118, 550, 110, 560, 118), INK, 0.7),
        (P(572, 136, 579, 131, 586, 136, 593, 131, 600, 136), INK, 0.7),
    )
    for k, (shape, color, weight) in enumerate(sketch):
        stroke(ctx, shape, p=clamp((p - 0.04 * k) / 0.6), width=lw(1.8) * weight, color=color, alpha=alpha)
    stroke(ctx, circle(x0 + 652, y0 + 96, 34), p=clamp((p - 0.3) / 0.5), width=lw(1.8), color=GREEN, alpha=alpha)
    reveal = clamp((p - 0.5) / 0.5)
    text(ctx, PHOTO_TEXT[0], x0 + 46, y0 + 98, 50, SERIF, INK, alpha * reveal)
    text(ctx, PHOTO_TEXT[1], x0 + 46, y0 + 156, 50, SERIF, INK, alpha * reveal)


def document(ctx, t):
    frame = prog(t, S1 + 0.75, 0.8)
    box(ctx, 150, 100, 1050, 930, 16, frame, lw(2.2), INK)
    line(ctx, 150, 150, 1050, 150, prog(t, S1 + 1.0, 0.5), lw(1.4), LINE)
    for k, cx in enumerate((180, 206, 232)):
        stroke(ctx, circle(cx, 125, 7), p=prog(t, S1 + 1.05 + 0.06 * k, 0.3), width=lw(1.6), color=LINE)
    words = prog(t, S1 + 1.25, 0.5)
    text(ctx, "Luqri.txt", 600, 125, 18, MEDIUM, SOFT, words, "c", mid=True)
    text(ctx, DOC_HEADING, 220, 245, 46, BOLD, INK, words)
    text(ctx, DOC_SENTENCE, 220, 318, 31, SANS, INK, words)
    for k, words_line in enumerate(DOC_PARAGRAPH):
        text(ctx, words_line, 220, 380 + 38 * k, 26, SANS, SOFT, words)
    photo_sketch(ctx, prog(t, S1 + 1.15, 1.1, linear))


def selection_rect(ctx, x0, y0, x1, y1, p, alpha=1.0, label=True):
    """macOS-style capture rectangle: thin outline, corner ticks, size label."""
    x1 = lerp(x0, x1, p)
    y1 = lerp(y0, y1, p)
    if x1 - x0 < 2:
        return
    fill(ctx, rr(round(x0, 1), round(y0, 1), round(x1, 1), round(y1, 1), 1), color=GREEN, alpha=0.06 * alpha)
    box(ctx, x0, y0, x1, y1, 1, 1, lw(1.6), GREEN, alpha)
    tick = 14
    for cx, cy, sx, sy in ((x0, y0, 1, 1), (x1, y0, -1, 1), (x1, y1, -1, -1), (x0, y1, 1, -1)):
        stroke(ctx, seg(cx, cy + sy * tick, cx, cy, cx + sx * tick, cy), width=lw(3.2), color=GREEN, alpha=alpha)
    if label:
        words = f"{round((x1 - x0) * 1.2)} × {round((y1 - y0) * 1.2)}"
        text(ctx, words, x1 + 10, y1 + 26, 17, LATIN, SOFT, alpha)


def scan_sweep(ctx, x0, y0, x1, y1, p):
    if 0 < p < 1:
        y = lerp(y0, y1, ease_io(p))
        line(ctx, x0 + 4, y, x1 - 4, y, 1, lw(2.4), GREEN, math.sin(math.pi * p))


def caption(ctx, t, title, body, start, end):
    alpha = window(t, start, end, 0.45, 0.35)
    if alpha <= 0:
        return
    p, dy = rise(t, start, 0.6, 18)
    out = prog(t, end - 0.35, 0.35)
    y = 1004 + dy - 10 * out
    text(ctx, title, 120, y, 44, BOLD, INK, alpha)
    x = 120 + text_width(title, BOLD, 44) + 28
    line(ctx, x, y - 32, x, y + 4, p, 2, LINE, alpha)
    text(ctx, body, x + 28, y - 3, 29, SANS, SOFT, alpha)


def caption_band(ctx, alpha):
    if alpha <= 0:
        return
    gradient = cairo.LinearGradient(0, 820, 0, 930)
    gradient.add_color_stop_rgba(0, *PAPER, 0)
    gradient.add_color_stop_rgba(1, *PAPER, 0.96 * alpha)
    ctx.rectangle(0, 820, W, 260)
    ctx.set_source(gradient)
    ctx.fill()


def desk(ctx, t):
    cx, cy, zoom = desk_camera(t)
    ZOOM[0] = zoom
    ctx.save()
    ctx.translate(W / 2, H / 2)
    ctx.scale(zoom, zoom)
    ctx.translate(-cx, -cy)
    macbook(ctx, prog(t, S1, 1.4, linear))
    bar_p = prog(t, S1 + 0.5, 0.7)
    line(ctx, 0, 34, 1600, 34, bar_p, lw(1.2), LINE)
    text(ctx, "文本编辑", 34, 17, 16, BOLD, INK, bar_p, mid=True)
    x = 34 + text_width("文本编辑", BOLD, 16) + 26
    for item in ("文件", "编辑", "格式", "显示", "窗口", "帮助"):
        text(ctx, item, x, 17, 16, SANS, INK, bar_p, mid=True)
        x += text_width(item, SANS, 16) + 24
    menu_glyphs(ctx, 1572, 17, 16, 1, bar_p)
    document(ctx, t)
    desk_selection_translate(ctx, t)
    desk_screenshot_translate(ctx, t)
    desk_screenshot_copy(ctx, t)
    ctx.restore()
    ZOOM[0] = 1.0
    caption_band(ctx, prog(t, S1 + 2.2, 0.8))
    caption(ctx, t, "划词翻译", "选中文字，译文就在原处", S1 + 2.6, S2 - 0.1)
    caption(ctx, t, "截图翻译", "框选图片里的文字，原文与译文一起显示", S2 + 0.1, S3 - 0.1)
    caption(ctx, t, "截图 OCR", "识别框选区域，文字直接粘贴", S3 + 0.1, S4 + 0.3)
    shortcut(ctx, t, *SHORTCUTS[0])
    shortcut(ctx, t, *SHORTCUTS[1])
    shortcut(ctx, t, *SHORTCUTS[2])
    shortcut(ctx, t, *SHORTCUTS[3])


SHORTCUTS = (
    (("option", "D"), S1 + 4.15, (S1 + 4.45, S1 + 4.63), S1 + 4.95, S1 + 6.6),
    (("option", "S"), S2 + 0.55, (S2 + 0.84, S2 + 1.0), S2 + 1.3, S2 + 2.6),
    (("option", "W"), S3 + 0.95, (S3 + 1.22, S3 + 1.37), S3 + 1.65, S3 + 2.8),
    (("command", "V"), S3 + 3.95, (S3 + 4.37, S3 + 4.52), S3 + 4.8, S3 + 5.9),
)


# Event times shared by animation and sound.
SEL_PRESS, SEL_RELEASE = S1 + 3.33, S1 + 4.23
POP1_OPEN, POP1_CLOSE = S1 + 4.75, S2 - 0.95
CAP2_PRESS, CAP2_RELEASE = S2 + 1.55, S2 + 2.35
POP2_OPEN, POP2_CLOSE = S2 + 2.9, S3 - 0.6
CAP3_PRESS, CAP3_RELEASE = S3 + 1.9, S3 + 2.6
NOTE_CLICK = S3 + 3.95
PASTE = S3 + 4.55


def desk_selection_translate(ctx, t):
    x0, base = 218, 318
    width = text_width(DOC_SENTENCE, SANS, 31) + 4
    drag = prog(t, SEL_PRESS, SEL_RELEASE - SEL_PRESS, ease_io)
    clear = prog(t, POP1_CLOSE, 0.45)
    if t >= SEL_PRESS and clear < 1:
        fill(ctx, rr(x0, base - 33, round(x0 + width * drag, 1), base + 10, 3), color=GREEN, alpha=0.16 * (1 - clear))
    cursor_alpha = window(t, SEL_PRESS - 0.45, POP1_OPEN + 0.2, 0.3, 0.3)
    if cursor_alpha > 0:
        ibeam(ctx, x0 + width * drag, base - 11, 40, cursor_alpha)
    if t >= POP1_OPEN:
        s = 0.6
        ox, oy = 1062 - 112 * s, 214 - 76 * s
        translation_window(ctx, ox, oy, s, t - POP1_OPEN, close=prog(t, POP1_CLOSE, 0.5, ease_io))


def desk_screenshot_translate(ctx, t):
    x0, y0 = PHOTO[0] + 26, PHOTO[1] + 38
    x1, y1 = PHOTO[0] + 470, PHOTO[1] + 182
    if CAP2_PRESS - 0.5 < t < POP2_CLOSE + 0.4:
        drag = prog(t, CAP2_PRESS, CAP2_RELEASE - CAP2_PRESS, ease_io)
        fade = 1 - prog(t, POP2_CLOSE, 0.4)
        if t >= CAP2_PRESS:
            selection_rect(ctx, x0, y0, x1, y1, drag, fade, label=t < CAP2_RELEASE + 0.3)
        scan_sweep(ctx, x0, y0, x1, y1, prog(t, CAP2_RELEASE + 0.05, 0.55, linear))
        cursor = window(t, CAP2_PRESS - 0.4, CAP2_RELEASE + 0.3, 0.25, 0.25)
        if cursor > 0:
            crosshair(ctx, lerp(x0, x1, drag), lerp(y0, y1, drag), cursor)
    if t >= POP2_OPEN:
        s = 0.6
        ox, oy = 1062 - 112 * s, 452 - 76 * s
        translation_window(ctx, ox, oy, s, t - POP2_OPEN, "Read the world in your language.",
                           ("用你的语言阅读世界。", "以你的语言，读懂世界。"), close=prog(t, POP2_CLOSE, 0.5, ease_io))


def desk_screenshot_copy(ctx, t):
    if t < S3 - 0.6:
        return
    nx0, ny0, nx1, ny1 = NOTES
    frame = prog(t, S3 - 0.1, 0.8)
    box(ctx, nx0, ny0, nx1, ny1, 16, frame, lw(2.2), INK, paper=min(1, frame * 3))
    line(ctx, nx0, ny0 + 50, nx1, ny0 + 50, prog(t, S3 + 0.2, 0.5), lw(1.4), LINE)
    for k in range(3):
        stroke(ctx, circle(nx0 + 30 + 26 * k, ny0 + 25, 7), p=prog(t, S3 + 0.3 + 0.06 * k, 0.3), width=lw(1.6), color=LINE)
    head = prog(t, S3 + 0.45, 0.4)
    text(ctx, "备忘录", (nx0 + nx1) / 2, ny0 + 25, 18, MEDIUM, SOFT, head, "c", mid=True)
    text(ctx, "12月8日 19:23", (nx0 + nx1) / 2, ny0 + 82, 15, SANS, LINE, head, "c", mid=True)
    for k in range(5):
        y = ny0 + 160 + 46 * k
        line(ctx, nx0 + 34, y, nx1 - 34, y, prog(t, S3 + 0.5 + 0.05 * k, 0.5), lw(1), FAINT)

    x0, y0 = 206, 350
    x1 = 220 + text_width(DOC_PARAGRAPH[0], SANS, 26) + 16
    y1 = 434
    if CAP3_PRESS - 0.5 < t < NOTE_CLICK + 0.6:
        drag = prog(t, CAP3_PRESS, CAP3_RELEASE - CAP3_PRESS, ease_io)
        fade = 1 - prog(t, NOTE_CLICK - 0.4, 0.4)
        if t >= CAP3_PRESS:
            selection_rect(ctx, x0, y0, x1, y1, drag, fade, label=t < CAP3_RELEASE + 0.3)
        scan_sweep(ctx, x0, y0, x1, y1, prog(t, CAP3_RELEASE + 0.05, 0.5, linear))
        cursor = window(t, CAP3_PRESS - 0.4, CAP3_RELEASE + 0.2, 0.25, 0.2)
        if cursor > 0:
            crosshair(ctx, lerp(x0, x1, drag), lerp(y0, y1, drag), cursor)
    toast = window(t, CAP3_RELEASE + 0.45, NOTE_CLICK + 0.1, 0.3, 0.35)
    if toast > 0:
        p, dy = rise(t, CAP3_RELEASE + 0.45, 0.4, 10)
        cx, cy = (x0 + x1) / 2, y1 + 44 + dy
        label = "已复制到剪贴板"
        half = (text_width(label, SANS, 20) + 64) / 2
        box(ctx, cx - half, cy - 22, cx + half, cy + 22, 22, 1, lw(1.6), GREEN, toast, paper=toast)
        icon(ctx, "copy", cx - half + 26, cy, 20, 1, GREEN, toast, 1.8)
        text(ctx, label, cx - half + 46, cy, 20, SANS, INK, toast, mid=True)
    # pointer travels to Notes and clicks into the body
    travel = prog(t, NOTE_CLICK - 0.55, 0.5, ease_io)
    pointer = window(t, NOTE_CLICK - 0.6, PASTE + 0.4, 0.2, 0.3)
    if pointer > 0:
        arrow(ctx, lerp(x1, nx0 + 60, travel), lerp(y1, ny0 + 140, travel), 1.25, pointer)
    for k, words in enumerate(NOTES_LINES):
        shown = typed(words, prog(t, PASTE + 0.12 + 0.22 * k, 0.4, linear))
        text(ctx, shown, nx0 + 36, ny0 + 150 + 46 * k, 22, SANS, INK)
    caret = window(t, NOTE_CLICK, PASTE + 0.1, 0.05, 0.1) * (0.5 + 0.5 * math.cos(t * 9))
    if caret > 0:
        line(ctx, nx0 + 37, ny0 + 128, nx0 + 37, ny0 + 156, 1, lw(2), GREEN, caret)


# --------------------------------------------------------------------------- scenes


def opening(ctx, t):
    out = prog(t, S1 - 0.85, 0.6)
    lift = -24 * out
    alpha = 1 - out
    icon(ctx, "languages", 960, 330 + lift, 176, prog(t, 0.53, 1.2, linear), GREEN, alpha, 1.25)
    drawn_text(ctx, "Luqri", 960, 590 + lift, 150, LATIN_BOLD, prog(t, 1.05, 1.25, linear) * alpha,
               prog(t, 1.95, 0.6) * alpha, INK, 1.8)
    p, dy = rise(t, 2.45)
    text(ctx, "一款轻量级原生多平台识别翻译工具", 960, 676 + dy + lift, 36, SANS, SOFT, p * alpha, "c")
    line(ctx, 900, 724 + lift, 1020, 724 + lift, prog(t, 2.8, 0.6), 2, GREEN, alpha)


def multi_service(ctx, t):
    a = t - S4
    s, ox, oy = 0.78, 182, 150
    real = prog(a, 1.55, 0.85)
    translation_window(ctx, ox, oy, s, a, alpha=1 - prog(a, 1.95, 0.5), width=2.2, speak=0)
    image(ctx, TW_IMAGE, ox, oy, 1064 * s, real)
    speak = prog(a, 2.55, 1.6, linear)
    if 0 < speak < 1:
        sound_waves(ctx, ox + 198 * s, oy + 581 * s, s * 1.3, speak, 1)
    x = 1040
    p, dy = rise(a, 0.9)
    text(ctx, "一次划词，多家对照", x, 300 + dy, 60, BOLD, INK, p)
    p, dy = rise(a, 1.2)
    text(ctx, "多个翻译服务可同时启用，结果并排呈现", x, 360 + dy, 28, SANS, SOFT, p)
    for k, (name, label) in enumerate((("volume-2", "朗读原文与译文"), ("copy", "一键复制结果"), ("pin", "置顶浮窗，随用随看"))):
        start = 2.35 + 0.3 * k
        y = 470 + 68 * k
        icon(ctx, name, x + 18, y, 34, prog(a, start, 0.55, linear), GREEN, 1, 1.7)
        p, dy = rise(a, start + 0.15, 0.5, 10)
        text(ctx, label, x + 62, y + dy, 30, SANS, INK, p, mid=True)
    line(ctx, x, 680, x + 620, 680, prog(a, 3.5, 0.7), 1.6, FAINT)
    for k, (label, used) in enumerate((("翻译用量", 0.31), ("OCR 用量", 0.12))):
        cx, cy = x + 46 + 300 * k, 776
        start = 3.8 + 0.2 * k
        stroke(ctx, circle(cx, cy, 42), p=prog(a, start, 0.6), width=4.5, color=FAINT)
        stroke(ctx, circle(cx, cy, 42), p=used * prog(a, start + 0.4, 1.0, ease_out), width=4.5, color=GREEN)
        p, dy = rise(a, start + 0.3, 0.5, 10)
        text(ctx, label, cx + 66, cy - 8 + dy, 28, MEDIUM, INK, p)
        text(ctx, f"本月已用 {round(used * 100 * prog(a, start + 0.4, 1.0, ease_out))}%", cx + 66, cy + 28 + dy, 22, SANS, SOFT, p)


CLOSE_CLICK = S5 + 2.15


def lightweight(ctx, t):
    a = t - S5
    bar_p = prog(a, 0.0, 0.7)
    line(ctx, 0, 64, W, 64, bar_p, 1.6, LINE)
    text(ctx, "文本编辑", 60, 33, 22, BOLD, INK, bar_p, mid=True)
    x = 60 + text_width("文本编辑", BOLD, 22) + 34
    for item in ("文件", "编辑", "格式", "显示", "窗口", "帮助"):
        text(ctx, item, x, 33, 22, SANS, INK, bar_p, mid=True)
        x += text_width(item, SANS, 22) + 32
    pulse = prog(a, 2.75, 0.7, ease_out) if a > 2.75 and a < 3.45 else 0.0
    icon_x = menu_glyphs(ctx, 1872, 33, 22, 1, bar_p, luqri_pulse=pulse)
    # window drops from the status item, then folds back into it on close
    s = 0.5
    opening_p = prog(a, 0.45, 0.6, ease_out)
    closing_p = prog(a, 2.2, 0.55, ease_io)
    if opening_p > 0 and closing_p < 1:
        grow = opening_p * (1 - closing_p)
        scale = s * lerp(0.12, 1, grow)
        win_w = 838 * scale
        ox = icon_x - win_w / 2 - 113 * scale
        oy = 92 - 77 * scale
        translation_window(ctx, ox, oy, scale, a - 0.45 + 0.3, alpha=min(1, grow * 1.6), width=2.0,
                           close=closing_p * 0.6)
        pointer = window(a, 1.55, 2.3, 0.25, 0.2)
        if pointer > 0:
            target = (ox + 902 * scale, oy + 126 * scale)
            travel = prog(a, 1.55, 0.55, ease_io)
            arrow(ctx, lerp(target[0] - 160, target[0] - 4, travel), lerp(target[1] + 220, target[1] - 2, travel), 1.4, pointer)
    p, dy = rise(a, 0.8)
    text(ctx, "轻量模式", 180, 470 + dy, 80, BOLD, INK, p)
    line(ctx, 184, 520, 340, 520, prog(a, 1.1, 0.6), 2.4, GREEN)
    p, dy = rise(a, 1.15)
    text(ctx, "关闭浮窗即释放界面资源", 180, 590 + dy, 36, SANS, SOFT, p)
    p, dy = rise(a, 1.35)
    text(ctx, "平时只在菜单栏安静待命", 180, 644 + dy, 36, SANS, SOFT, p)
    memory_graph(ctx, a)


def memory_level(a):
    """Illustrative interface memory: idle, window open, released after close."""
    level = 0.16 + 0.58 * prog(a, 0.5, 0.45) - 0.58 * prog(a, 2.25, 0.5, ease_out)
    return level + 0.018 * math.sin(a * 11.0) * prog(a, 0.6, 0.3) * (1 - prog(a, 2.25, 0.3))


def memory_graph(ctx, a):
    x0, x1, top, bottom = 184, 904, 744, 884
    show = prog(a, 1.5, 0.5)
    if show <= 0:
        return
    line(ctx, x0, bottom, x1, bottom, show, 1.4, FAINT)
    text(ctx, "界面内存", x0, top - 16, 22, MEDIUM, SOFT, show)
    t0, t1 = 0.2, 4.2
    now = clamp((a - t0) / (t1 - t0))
    if now <= 0:
        return
    steps = max(2, int(160 * now))
    points = []
    for k in range(steps + 1):
        local = t0 + (t1 - t0) * now * k / steps
        points += [x0 + (x1 - x0) * now * k / steps, bottom - (bottom - top) * memory_level(local)]
    stroke(ctx, seg(*(round(v, 1) for v in points)), width=2.4, color=GREEN, alpha=show)
    tip_x, tip_y = points[-2], points[-1]
    fill(ctx, circle(round(tip_x, 1), round(tip_y, 1), 5), color=GREEN, alpha=show)
    released = prog(a, 2.85, 0.4)
    if released > 0:
        drop_x = x0 + (x1 - x0) * (2.5 - t0) / (t1 - t0)
        text(ctx, "已释放", drop_x + 18, top + 52, 22, MEDIUM, GREEN, released)


def platforms(ctx, t):
    a = t - S6
    p, dy = rise(a, 0.0)
    text(ctx, "两个平台，同样顺手", 960, 170 + dy, 60, BOLD, INK, p, "c")
    # MacBook: display 680 × 425
    ms, mx, my = 0.425, 520 - 340, 300
    ctx.save()
    ctx.translate(mx, my)
    ctx.scale(ms, ms)
    macbook(ctx, prog(a, 0.2, 1.35, linear), width=2.2 / ms)
    bar_p = prog(a, 1.0, 0.6)
    line(ctx, 0, 40, 1600, 40, bar_p, 1.2 / ms, LINE)
    menu_glyphs(ctx, 1566, 20, 18, 1, bar_p)
    ctx.restore()
    p, dy = rise(a, 1.35, 0.7, 20)
    image(ctx, "macos-translate.png", mx + 680 / 2 - 165, my + 52 + dy, 330, p)
    # Windows monitor: display 680 × 425
    wx, wy, ww, wh = 1400 - 340, 300, 680, 425
    monitor(ctx, wx, wy, ww, wh, prog(a, 0.35, 1.35, linear))
    task = prog(a, 1.1, 0.6)
    line(ctx, wx, wy + wh - 30, wx + ww, wy + wh - 30, task, 1.2, LINE)
    for k in range(5):
        cx = wx + ww / 2 + (k - 2) * 30
        box(ctx, cx - 9, wy + wh - 24, cx + 9, wy + wh - 6, 4, task, 1.4, INK if k else GREEN)
    text(ctx, "19:23", wx + ww - 16, wy + wh - 15, 13, SANS, INK, task, "r", mid=True)
    p, dy = rise(a, 1.5, 0.7, 20)
    image(ctx, "windows-translate.png", wx + ww / 2 - 160, wy + 18 + dy, 320, p)
    for cx, name, detail, start in ((520, "macOS", "macOS 15+ · Apple Silicon / Intel", 1.9),
                                    (1400, "Windows", "x64 / ARM64 · 原生 WPF", 2.05)):
        p, dy = rise(a, start)
        text(ctx, name, cx, 890 + dy, 42, LATIN_BOLD, INK, p, "c")
        text(ctx, detail, cx, 940 + dy, 26, SANS, SOFT, p, "c")


STAR_FILL = S7 + 2.75


@lru_cache(maxsize=None)
def star_shape(cx, cy, r):
    points = []
    for k in range(11):
        angle = math.pi * k / 5 - math.pi / 2
        radius = r if k % 2 == 0 else r * 0.46
        points += [cx + radius * math.cos(angle), cy + radius * math.sin(angle)]
    return seg(*(round(v, 2) for v in points))


def ending(ctx, t):
    a = t - S7
    icon(ctx, "languages", 960, 214, 128, prog(a, 0.0, 1.1, linear), GREEN, 1, 1.3)
    drawn_text(ctx, "Luqri", 960, 404, 112, LATIN_BOLD, prog(a, 0.45, 1.1, linear), prog(a, 1.25, 0.55), INK, 1.6)
    p, dy = rise(a, 1.45)
    text(ctx, "开源 · 免费 · MIT 许可", 960, 466 + dy, 30, SANS, SOFT, p, "c")
    ask = "觉得好用，给 Luqri 点个 Star"
    ask_w = text_width(ask, BOLD, 42)
    group = ask_w + 64
    sx = 960 - group / 2 + 22
    star = star_shape(round(sx, 1), 596, 23)
    if a >= STAR_FILL - S7:
        fill(ctx, star, color=rgb("#E2B13C"), alpha=prog(a, STAR_FILL - S7, 0.3))
    stroke(ctx, star, p=prog(a, 2.0, 0.75, linear), width=2.4, color=rgb("#9C6E13"))
    p, dy = rise(a, 2.05)
    text(ctx, ask, sx + 42, 596 + dy, 42, BOLD, INK, p, mid=True)
    p, dy = rise(a, 2.35)
    text(ctx, "github.com/TermiQue/luqri", 960, 668 + dy, 32, LATIN, GREEN, p, "c")
    line(ctx, 700, 722, 1220, 722, prog(a, 3.0, 0.7), 1.6, FAINT)
    p, dy = rise(a, 3.3)
    text(ctx, "服务供应商免费额度", 960, 778 + dy, 28, MEDIUM, INK, p, "c")
    for k, (cx, name, first, second) in enumerate(((720, "阿里云", "翻译 100 万字符/月", "OCR 200 次/月"),
                                                   (1200, "火山引擎", "翻译 200 万字符/月", "OCR 累计 5,000 次"))):
        p, dy = rise(a, 3.5 + 0.15 * k)
        text(ctx, name, cx, 846 + dy, 32, BOLD, INK, p, "c")
        text(ctx, f"{first}  ·  {second}", cx, 892 + dy, 25, SANS, SOFT, p, "c")
    p, _ = rise(a, 4.0)
    text(ctx, "Music: “Somewhere Sunny” by Kevin MacLeod (incompetech.com) · Licensed under CC BY 4.0",
         960, 1040, 17, SANS, LINE, p, "c")


def layered(ctx, draw, t, alpha):
    if alpha <= 0:
        return
    if alpha >= 1:
        draw(ctx, t)
        return
    ctx.push_group()
    draw(ctx, t)
    ctx.pop_group_to_source()
    ctx.paint_with_alpha(alpha)


SCENES = ((0, S1, opening), (S1, S4, desk), (S4, S5, multi_service), (S5, S6, lightweight), (S6, S7, platforms),
          (S7, DURATION + 1, ending))
FADE = 0.5


def frame(t):
    surface = cairo.ImageSurface(cairo.FORMAT_ARGB32, W, H)
    ctx = cairo.Context(surface)
    ctx.set_source_rgb(*PAPER)
    ctx.paint()
    for index, (start, end, draw) in enumerate(SCENES):
        fade_in = FADE if index in (2, 3, 4, 5) else 0
        if t < start - fade_in / 2 or t >= end + (FADE / 2 if index in (1, 2, 3, 4) else 0):
            continue
        alpha = 1.0
        if fade_in:
            alpha *= prog(t, start - fade_in / 2, fade_in, linear)
        if index in (1, 2, 3, 4):
            alpha *= 1 - prog(t, end - FADE / 2, FADE, linear)
        layered(ctx, draw, t, alpha)
    out = prog(t, DURATION - 0.7, 0.7)
    if out > 0:
        ctx.set_source_rgba(*PAPER, out)
        ctx.paint()
    surface.flush()
    return surface


# --------------------------------------------------------------------------- sound

KEYS = "sfx/soft-laptop-keyboard.wav"
CLICK = "sfx/computer-mouse-click.wav"
SHUTTER = "sfx/holga-shutter.ogg"
PAGE = "sfx/turning-a-page.ogg"
FELT = "sfx/writing-with-feltpen.ogg"
INKPEN = "sfx/writing-with-inkpen.ogg"
PENCLICK = "sfx/retractable-pen-click.ogg"
KEY_HITS = (2.37, 3.44, 1.66, 2.20, 1.28, 0.10)


def cues():
    """(time, file, source start, length, gain, fade-in) for every recorded effect."""
    out = []

    def key(time, n, gain=1.6):
        out.append((time - 0.012, KEYS, KEY_HITS[n % len(KEY_HITS)] - 0.012, 0.16, gain, 0.004))

    def click(time, gain=1.1):
        out.append((time - 0.003, CLICK, 0.0, 0.5, gain, 0.002))

    def pen(time, length, source, level=-36.0, file=FELT):
        # pen beds are levelled to a target RMS (dBFS) so every stroke sits just under the guitars
        out.append((time, file, source, length, level, 0.12))

    pen(0.50, 1.25, 2.0, -38)
    pen(1.10, 1.25, 6.4, -42, INKPEN)
    pen(S1, 1.45, 9.0)
    pen(S1 + 0.8, 1.2, 12.5, -42, INKPEN)
    for n, (_keys, _show, downs, _up, _hide) in enumerate(SHORTCUTS):
        for k, down in enumerate(downs):
            key(down, 2 * n + k)
    click(SEL_PRESS)
    click(SEL_RELEASE, 0.9)
    click(CAP2_PRESS)
    click(CAP2_RELEASE, 0.85)
    out.append((CAP2_RELEASE + 0.02, SHUTTER, 0.26, 0.9, 0.6, 0.01))
    click(CAP3_PRESS)
    click(CAP3_RELEASE, 0.85)
    out.append((CAP3_RELEASE + 0.02, SHUTTER, 0.26, 0.9, 0.55, 0.01))
    click(NOTE_CLICK)
    out.append((S4 - 0.45, PAGE, 1.55, 1.3, 1.2, 0.15))
    pen(S4, 1.2, 4.0, -37)
    click(CLOSE_CLICK)
    out.append((S6 - 0.45, PAGE, 1.55, 1.3, 1.1, 0.15))
    pen(S6 + 0.2, 1.5, 14.0)
    pen(S7, 1.2, 16.4)
    pen(S7 + 0.45, 1.1, 15.0, -42, INKPEN)
    out.append((STAR_FILL - 0.03, PENCLICK, 3.97, 0.28, 0.45, 0.005))
    return out


@lru_cache(maxsize=None)
def segment_rms(name, start, length):
    raw = subprocess.run(["ffmpeg", "-v", "error", "-ss", str(start), "-t", str(length), "-i", str(ASSETS / name),
                          "-ac", "1", "-ar", "16000", "-af", "highpass=f=160,lowpass=f=7500", "-f", "s16le", "-"],
                         capture_output=True, check=True).stdout
    samples = memoryview(raw).cast("h")
    power = sum(v * v for v in samples) / max(1, len(samples))
    return 10 * math.log10(max(power, 1) / 32768 ** 2)


def mix_audio(path, music_gain="-0.5dB"):
    inputs, chains, labels = ["-i", str(ASSETS / "somewhere-sunny.mp3")], [], []
    chains.append(f"[0:a]aresample=48000,aformat=sample_fmts=fltp:channel_layouts=stereo,volume={music_gain},"
                  f"atrim=0:{DURATION},afade=t=out:st={DURATION - 1.2}:d=1.2[music]")
    labels.append("[music]")
    for index, (time, name, start, length, gain, fade_in) in enumerate(cues(), start=1):
        inputs += ["-i", str(ASSETS / name)]
        drawing = name in (FELT, INKPEN)  # pen-on-paper beds get gentle edges and less hiss
        if drawing:
            gain = round(10 ** ((gain - segment_rms(name, start, length)) / 20), 3)
        fade = 0.3 if drawing else min(0.08, length / 4)
        delay = max(0, round(time * 1000))
        chains.append(
            f"[{index}:a]atrim={start}:{start + length},asetpts=PTS-STARTPTS,aresample=48000,"
            f"aformat=sample_fmts=fltp:channel_layouts=stereo,highpass=f={160 if drawing else 90}"
            f"{',lowpass=f=7500' if drawing else ''},"
            f"afade=t=in:d={fade_in:.3f},afade=t=out:st={length - fade:.3f}:d={fade:.3f},volume={gain},"
            f"adelay={delay}|{delay}[s{index}]")
        labels.append(f"[s{index}]")
    graph = ";".join(chains) + ";" + "".join(labels) + \
        f"amix=inputs={len(labels)}:normalize=0:dropout_transition=0,alimiter=limit=0.89,atrim=0:{DURATION}[mix]"
    subprocess.run(["ffmpeg", "-hide_banner", "-loglevel", "error", "-y", *inputs, "-filter_complex", graph,
                    "-map", "[mix]", "-c:a", "pcm_s16le", str(path)], check=True)


# --------------------------------------------------------------------------- output


def render(output):
    with TemporaryDirectory(prefix="luqri-v2-", dir=ROOT) as directory:
        audio = Path(directory) / "mix.wav"
        mix_audio(audio)
        encoded = Path(directory) / output.name
        command = [
            "ffmpeg", "-hide_banner", "-loglevel", "warning", "-y",
            "-f", "rawvideo", "-pixel_format", "bgra", "-video_size", f"{W}x{H}", "-framerate", str(FPS), "-i", "-",
            "-i", str(audio), "-map", "0:v:0", "-map", "1:a:0",
            "-vf", "scale=out_color_matrix=bt709:out_range=limited,format=yuv420p",
            "-c:v", "libx264", "-preset", "slow", "-crf", "17", "-tune", "animation",
            "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709",
            "-c:a", "aac", "-b:a", "192k", "-t", str(DURATION), "-movflags", "+faststart",
            "-metadata", "title=Luqri | 划词翻译与截图识别（v2）",
            "-metadata", f"comment=Music: {MUSIC}. {MUSIC_LICENSE}. Sound effects: public domain / CC0 recordings "
                         "from Wikimedia Commons.",
            str(encoded),
        ]
        with subprocess.Popen(command, stdin=subprocess.PIPE) as encoder:
            with encoder.stdin as stream:
                for index in range(round(DURATION * FPS)):
                    if index % (FPS * 5) == 0:
                        print(f"Rendering {index / FPS:05.2f}s", flush=True)
                    stream.write(bytes(frame(index / FPS).get_data()))
            if encoder.wait():
                raise RuntimeError("FFmpeg could not encode the film")
        encoded.replace(output)


def cover(width):
    """Release thumbnail: wordmark beside (16:9) or above (4:3) a drawn MacBook with the real window."""
    surface = cairo.ImageSurface(cairo.FORMAT_ARGB32, width, H)
    ctx = cairo.Context(surface)
    ctx.set_source_rgb(*PAPER)
    ctx.paint()
    wide = width > 1600
    if wide:
        icon(ctx, "languages", 300, 300, 120, color=GREEN, weight=1.3)
        drawn_text(ctx, "Luqri", 236, 520, 150, LATIN_BOLD, 0, 1, INK, anchor="l")
        text(ctx, "划词翻译 · 截图翻译 · 截图 OCR", 242, 602, 38, SANS, SOFT)
        line(ctx, 244, 652, 364, 652, 1, 2.4, GREEN)
        text(ctx, "macOS · Windows · 开源免费", 242, 712, 30, SANS, LINE)
        s, x, y = 0.5, 975, 300
    else:
        icon(ctx, "languages", width / 2 - 196, 168, 92, color=GREEN, weight=1.3)
        drawn_text(ctx, "Luqri", width / 2 + 52, 214, 120, LATIN_BOLD, 0, 1, INK)
        text(ctx, "划词翻译 · 截图翻译 · 截图 OCR", width / 2, 300, 36, SANS, SOFT, anchor="c")
        s, x, y = 0.6, width / 2 - 480, 385
    ctx.save()
    ctx.translate(x, y)
    ctx.scale(s, s)
    macbook(ctx, 1, width=2.4 / s)
    line(ctx, 0, 34, 1600, 34, 1, 1.3 / s, LINE)
    menu_glyphs(ctx, 1572, 17, 16, 1)
    box(ctx, 150, 100, 1050, 930, 16, 1, 2.2 / s, INK)
    line(ctx, 150, 150, 1050, 150, 1, 1.4 / s, LINE)
    text(ctx, DOC_HEADING, 220, 245, 46, BOLD, INK)
    fill(ctx, rr(218, 285, round(222 + text_width(DOC_SENTENCE, SANS, 31), 1), 328, 3), color=GREEN, alpha=0.16)
    text(ctx, DOC_SENTENCE, 220, 318, 31, SANS, INK)
    for k, words in enumerate(DOC_PARAGRAPH):
        text(ctx, words, 220, 380 + 38 * k, 26, SANS, SOFT)
    ZOOM[0] = 1 / s
    photo_sketch(ctx, 1)
    ZOOM[0] = 1.0
    image(ctx, TW_IMAGE, 1000 - 112 * 0.66, 170 - 76 * 0.66, 1064 * 0.66)
    ctx.restore()
    surface.flush()
    return surface


STILLS = (2.6, 6.0, 8.0, 9.0, 11.6, 12.6, 15.0, 16.4, 18.6, 21.4, 23.3, 23.9, 26.2, 28.0, 29.6, 31.5, 34.8, 36.2,
          40.0, 42.5, 46.0, 49.5, 54.0)

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--stills", type=Path, help="save representative frames for review")
    parser.add_argument("--at", type=float, nargs="*", help="times for --stills (seconds)")
    parser.add_argument("--audio", type=Path, help="only write the audio mix to this WAV file")
    parser.add_argument("--covers", action="store_true", help="write the 16:9 and 4:3 release thumbnails")
    args = parser.parse_args()
    if args.audio:
        mix_audio(args.audio)
    elif args.covers:
        cover(W).write_to_png(str(ROOT / "luqri-promo-thumbnail.png"))
        cover(1440).write_to_png(str(ROOT / "luqri-promo-thumbnail-43.png"))
    elif args.stills:
        args.stills.mkdir(parents=True, exist_ok=True)
        for seconds in args.at or STILLS:
            frame(seconds).write_to_png(str(args.stills / f"{seconds:05.2f}.png"))
    else:
        render(ROOT / "luqri-promo.mp4")
