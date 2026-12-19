"""Visible, user-started Windows companion for 星野投屏."""
from __future__ import annotations

import ctypes as ct
from datetime import datetime
from ipaddress import IPv4Address, IPv4Network
import os
from pathlib import Path
import queue
import random
from functools import lru_cache
import secrets
import socket
import subprocess
import sys
import threading
import time
import tkinter as tk
from tkinter import messagebox
from PIL import Image, ImageDraw, ImageFont, ImageTk

from windows_source import MAX_SECONDS, WindowsSource, enable_dpi_awareness
from desk_panel import (ICONS, PAGES, PRESETS, Panel, check_layout, defaults, preset, local_app,
                        APPS, TEMPLATES, DEFAULT_PROFILE, profile_name, load_profiles, save_profiles, template)

_PRIVATE = tuple(IPv4Network(net) for net in
                 ("10.0.0.0/8", "172.16.0.0/12", "192.168.0.0/16"))
_FILES = ("desk-watch.json", "server.crt", "server.key")


# The watch's cast_alpha mask from DeskSymbols.inc, one 24-pixel scanline per row.
# The standalone executable needs no project directory or external image files.
_CAST_ALPHA = bytes.fromhex(
    "000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000"
    "00001caceff7f7f7f7f7f7f7f7f7f7f7f7f7f7efac1c0000"
    "0009dafffbf7f7f7f7f7f7f7f7f7f7f7f7f7f7fbffda0900"
    "0059ffc00b00000000000000000000000000000bc0ff5900"
    "0077ff790000000000000000000000000000000079ff7700"
    "0078ff780000000000000000000000000000000078ff7800"
    "0046eb460000000000000000000000000000000078ff7800"
    "000000000000000000000000000000000000000078ff7800"
    "00009dd5b685320000000000000000000000000078ff7800"
    "0000cfffffffffc02f000000000000000000000078ff7800"
    "000004153276dafff9640000000000000000000078ff7800"
    "0000000000000477fbfe6400000000000000000078ff7800"
    "0000bbecc06304004bfbf930000000000000000078ff7800"
    "0000bbfbffffc6160078ffc0000000000000000078ff7800"
    "0000000342ccffc70404daff340000000000000079ff7700"
    "00000000000acdff640077ff860000000000000bc0ff5900"
    "00005ec74d0043ffc10035ffb80000bbf7f7f7fbffda0900"
    "0000dfffc70005fced0015ffd50000bbf7f7f7efac1c0000"
    "000072df5e0000bbbb0004cf9d0000000000000000000000"
    "000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000"
    "000000000000000000000000000000000000000000000000"
)


def programme_icon():
    """Match the 64px watch launcher's RGB565 color ramps and rounded alpha."""
    tile = Image.new("RGBA", (64, 64))
    pixels = tile.load()
    for y in range(64):
        for x in range(64):
            ax, ay = max(0, 15 - x, x - 48), max(0, 15 - y, y - 48)
            edge = min(255, max(0, (241 - ax*ax - ay*ay) * 9))
            k = x + y
            rgb = (60 + 87*k//126, 118 - 43*k//126, 255 - 17*k//126)
            if 8 <= x < 56 and 8 <= y < 56:
                ink = _CAST_ALPHA[((y-8)//2)*24 + (x-8)//2]
                rgb = tuple(c + (255-c)*ink//255 for c in rgb)
            r, g, b = rgb
            pixels[x, y] = ((r >> 3)*255//31, (g >> 2)*255//63, (b >> 3)*255//31, edge)
    return tile


def is_lan(address):
    if type(address) is not str:
        return False
    try:
        ip = IPv4Address(address)
    except (TypeError, ValueError):
        return False
    return any(ip in network and ip not in (network.network_address, network.broadcast_address)
               for network in _PRIVATE)


def addresses():
    # Use only this Windows machine's own addresses. No external probes.
    try:
        rows = socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET, socket.SOCK_STREAM)
    except OSError:
        return []
    return sorted({a[4][0] for a in rows if is_lan(a[4][0])}, key=IPv4Address)


def _ordinary(path):
    return not path.is_symlink() and not getattr(path, "is_junction", lambda: False)()


def newest_pair(root: Path, address: str):
    if not is_lan(address):
        return None
    base = root / address
    if not _ordinary(root) or not base.is_dir() or not _ordinary(base):
        return None
    completed = []
    for folder in base.glob("pair-*"):
        if not folder.is_dir() or not _ordinary(folder):
            continue
        if all((folder / f).is_file() and _ordinary(folder / f) for f in _FILES):
            completed.append(folder)
    return max(completed, key=lambda p: p.name, default=None)


def new_pair(root, address, factory):
    if not is_lan(address):
        raise ValueError("invalid network")
    base = root / address
    if not _ordinary(root) or not _ordinary(base):
        raise ValueError("invalid directory")
    base.mkdir(mode=0o700, parents=True, exist_ok=True)
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    folder = base / f"pair-{stamp}-{secrets.token_hex(3)}"
    watch_file = factory(address, folder)
    if (watch_file != folder / _FILES[0] or not _ordinary(folder)
            or not all((folder / f).is_file() and _ordinary(folder / f) for f in _FILES)):
        raise OSError("pairing incomplete")
    return folder


def _system_directory():
    path = ct.create_unicode_buffer(32768)
    length = ct.WinDLL("kernel32").GetWindowsDirectoryW(path, len(path))
    if not 0 < length < len(path):
        raise OSError("Windows directory unavailable")
    return Path(path.value)


def open_keyboard():
    # Local button only. No path, command or program argument from the watch.
    os.startfile(str(_system_directory() / "System32" / "osk.exe"))


def _reveal(file: Path):
    subprocess.Popen([str(_system_directory() / "explorer.exe"), "/select,", str(file)])


def remaining(seconds):
    left = max(0, MAX_SECONDS - int(seconds))
    return f"{left // 60:02d}:{left % 60:02d}"


class Session:
    """The UI owns all transitions. Server callbacks never access Tk."""
    def __init__(self, server_factory, source_factory=WindowsSource, clock=time.monotonic):
        self.server_factory = server_factory
        self.source_factory = source_factory
        self.clock = clock
        self.server = None
        self.source = None
        self.started = 0
        self.control = False
        self.panel = None
        self.sharing_screen = False

    def start(self, address, folder, *, allow_control=False, screen=True, panel=None):
        if self.server is not None or not is_lan(address) or not folder:
            raise ValueError("not ready")
        if not screen and panel is None:
            raise ValueError("no content selected")
        value = allow_control is True and screen is True
        source = self.source_factory(allow_control=value) if screen else None
        server = None
        try:
            kw = {"panel": panel} if panel is not None else {}
            server = self.server_factory(address, folder, source, allow_control=value, **kw)
            server.start()
        except Exception:
            if source:
                source.stop()
            if panel:
                panel.stop()
            if server:
                server.stop()
            raise
        self.started = self.clock()
        self.control = value
        self.source = source
        self.server = server
        self.panel = panel
        self.sharing_screen = bool(screen)

    def snapshot(self):
        if self.server is None:
            return None
        stats = dict(self.server.stats())
        stats["seconds"] = max(0, int(self.clock() - self.started), int(stats.get("seconds", 0)))
        stats["active"] = bool(stats.get("active")) and stats["seconds"] < MAX_SECONDS
        return stats

    def revoke(self):
        if self.source is not None:
            self.source.stop()
        if self.panel:
            self.panel.stop()
        server = self.server
        self.source = self.server = self.panel = None
        self.control = False
        self.sharing_screen = False
        return server


BACKGROUND, INK, MUTED = "#101325", "#f2f5ff", "#aab2d2"
BLUE, TEAL, RED = "#5569f4", "#83eed1", "#ff9a9e"
WIDTH, HEIGHT = 584, 609


@lru_cache(maxsize=40)
def _type(size, bold):
    # Use the local font installation. The executable contains no font files.
    for name in (("msyhbd.ttc", "Dengb.ttf", "simhei.ttf", "segoeuib.ttf") if bold else
                 ("msyh.ttc", "Deng.ttf", "simsun.ttc", "segoeui.ttf")):
        try:
            return ImageFont.truetype(name, size * 2)
        except OSError:
            pass
    return ImageFont.load_default(size=size * 2)


def _gradient(size, colors, horizontal=False):
    ramp = Image.new("RGB", (1, 256))
    palette = []
    for start, end in zip(colors, colors[1:]):
        low = tuple(bytes.fromhex(start[1][1:]))
        high = tuple(bytes.fromhex(end[1][1:]))
        for i in range(start[0], end[0]):
            ratio = (i - start[0]) / (end[0] - start[0])
            palette.append(tuple(round(a + (b-a)*ratio) for a, b in zip(low, high)))
    ramp.putdata(palette)
    if horizontal:
        ramp = ramp.transpose(Image.Transpose.ROTATE_90)
    return ramp.resize(size, Image.Resampling.BILINEAR)


def _rounded_paste(base, image, point, radius):
    mask = Image.new("L", image.size)
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, image.width-1, image.height-1), radius, fill=255)
    base.paste(image, point, mask)


def _halo(image, xy, size, color, strength):
    mask = Image.radial_gradient("L").point(lambda i: round(max(0, 1-i/208)**2 * strength))
    mask = mask.resize(size, Image.Resampling.BILINEAR)
    image.paste(color, (xy[0]-size[0]//2, xy[1]-size[1]//2,
                        xy[0]-size[0]//2+size[0], xy[1]-size[1]//2+size[1]), mask)


def _nightfall():
    """Original mountain panorama for both devices. All artwork is local."""
    image = _gradient((416, 242), [(0, "#2c2776"), (60, "#685ddf"), (112, "#e088b1"),
                                 (148, "#ffbf91"), (167, "#f99895"), (256, "#414d99")])
    _halo(image, (229, 135), (320, 230), "#ffdc98", 202)
    brush = ImageDraw.Draw(image, "RGBA")
    randomizer = random.Random(309)
    for _ in range(85):
        x, y = randomizer.randrange(416), randomizer.randrange(90)
        brush.ellipse((x, y, x+1, y+1), fill=(253, 236, 221, randomizer.randrange(80, 210)))
    for x, y, w in [(110, 69, 46), (133, 73, 55), (258, 98, 44), (281, 96, 40),
                    (61, 107, 80), (24, 87, 68), (315, 76, 65), (350, 78, 29)]:
        brush.rounded_rectangle((x, y, x+w, y+2), 1, fill=(255, 223, 204, 84))
    brush.ellipse((203, 94, 255, 146), fill="#fff1b4")
    for y in (128, 134, 139):
        brush.line((202, y, 257, y), (254, 186, 143, 220), 2)
    brush.polygon([(0, 125), (95, 95), (163, 133), (194, 117), (235, 148), (262, 122),
                   (273, 133), (341, 89), (387, 120), (416, 99), (416, 168), (0, 168)], "#9a639f")
    brush.polygon([(0, 143), (56, 110), (105, 135), (138, 123), (203, 159), (243, 155),
                   (286, 132), (299, 141), (350, 111), (407, 131), (416, 136),
                   (416, 172), (0, 172)], "#704f9b")
    brush.polygon([(0, 166), (0, 93), (34, 109), (58, 107), (145, 152), (175, 159),
                   (196, 170)], "#403f85")
    brush.polygon([(416, 174), (416, 85), (390, 96), (332, 139), (278, 154),
                   (264, 165), (234, 170)], "#443f7e")
    for i in range(140):
        y = randomizer.randint(171, 240)
        x = randomizer.randint(12, 410)
        brush.line((x, y, x+randomizer.randint(6, 45), y), fill=(255, 197, 199, 40), width=1)
    for y in range(173, 226, 3):
        dx = randomizer.randrange(-12, 12)
        w = randomizer.randrange(5, 32)
        brush.line((230+dx-w, y, 230+dx+w, y), (255, 208, 151, 150), 2)
    for edge, sign in [(0, 1), (416, -1)]:
        level = 144 if edge else 134
        for i in range(115):
            x = edge + i * sign
            y = int(level + i * .47)
            h = randomizer.randint(8, 40) * (120-i)//120
            brush.polygon([(x-3, y+4), (x, y-h), (x+3, y+4)], fill="#232457")
        brush.polygon([(edge, 242), (edge, level), (edge+sign*114, level+53),
                       (edge+sign*170, 207), (edge+129*sign, 214), (edge+sign*138, 231),
                       (edge+167*sign, 242)], "#232457")
        brush.polygon([(edge, 242), (edge, level+32), (edge+102*sign, 214),
                       (edge+133*sign, 242)], "#141b42")
    return image


@lru_cache(maxsize=1)
def _backdrop():
    image = Image.new("RGB", (WIDTH*2, HEIGHT*2), BACKGROUND)
    sky = _gradient((WIDTH*2, 372), [(0, "#181c41"), (102, "#2a285a"), (256, BACKGROUND)])
    _halo(sky, (844, 135), (1220, 790), "#7451de", 238)
    _halo(sky, (584, 12), (770, 548), "#415dde", 167)
    _halo(sky, (1100, 245), (518, 320), "#a65a97", 123)
    b = ImageDraw.Draw(sky, "RGBA")
    rng = random.Random(117)
    for _ in range(164):
        x, y = rng.randrange(WIDTH*2), rng.randrange(302)
        if x < 489 and 18 < y < 298:
            continue
        r = rng.choice([1, 1, 1, 2])
        b.ellipse((x, y, x+r, y+r), (220, 228, 255, rng.randint(58, 190)))
    for x, y, r in [(551, 170, 7), (1070, 61, 8), (645, 40, 5), (1112, 189, 5),
                    (497, 59, 4), (441, 237, 4), (597, 292, 5)]:
        b.polygon([(x, y-r), (x+1, y-1), (x+r, y), (x+1, y+1),
                   (x, y+r), (x-1, y+1), (x-r, y), (x-1, y-1)], "#c3d8fc")
    for i in range(3):
        b.arc((334+i*22, 30+i*20, 1328-i*22, 499-i*20), 219, 344,
              (174, 184, 255, 76-i*17), width=2)
    b.ellipse((576, 57, 583, 64), fill="#c7d9ff")
    b.line((579, 61, 656, 24), fill=(190, 219, 255, 110), width=2)
    b.ellipse((571, 288, 1105, 324), fill=(8, 10, 35, 56))
    b.polygon([(772, 245), (827, 245), (833, 284), (766, 284)], "#7c89bd")
    b.rounded_rectangle((733, 280, 870, 288), 4, fill="#c7d5fa")
    b.rounded_rectangle((601, 53, 1002, 264), 18, fill="#535e9a")
    b.rounded_rectangle((601, 47, 1002, 258), 18, fill="#b7c8f3", outline="#e0eaff", width=2)
    b.rounded_rectangle((606, 52, 997, 253), 14, fill="#151a42")
    art = _nightfall()
    _rounded_paste(sky, art.resize((375, 185), Image.Resampling.LANCZOS), (614, 60), 9)
    b.rounded_rectangle((949, 95, 1043, 326), 24, fill="#5464b3", outline="#8d9de7", width=3)
    b.rounded_rectangle((958, 97, 1034, 324), 20, fill="#394a96")
    for i in range(6):
        y = 107+i*6
        b.line((963, y, 1028, y), "#5666ac", 2)
    b.rounded_rectangle((1056, 165, 1077, 195), 6, fill="#c0caff")
    b.rounded_rectangle((925, 139, 1069, 285), 38, fill="#515fa2")
    b.rounded_rectangle((925, 133, 1069, 279), 38, fill="#d5dfff", outline="#eeefff", width=2)
    b.rounded_rectangle((931, 139, 1063, 273), 34, fill="#111635")
    _rounded_paste(sky, art.crop((109, 0, 351, 242)).resize((116, 118), Image.Resampling.LANCZOS),
                   (939, 147), 28)
    for x, y in ((961, 308), (978, 308), (995, 308), (1012, 308), (1029, 308)):
        b.ellipse((x-3, y-3, x+3, y+3), "#1a285c")
    # Melt the horizon into the darker controls without a hard edge.
    fade = Image.new("L", (1, sky.height), 255)
    for row in range(330, sky.height):
        fade.putpixel((0, row), (sky.height-1-row)*255//41)
    image.paste(sky, (0, 0), fade.resize(sky.size))
    d = ImageDraw.Draw(image)
    d.text((64, 108), "星野工作台", font=_type(33, True), fill=INK, anchor="lm")
    d.text((65, 192), "投屏  ·  监控  ·  快捷键  ·  中文朗读", font=_type(15, False), fill="#cbcfee", anchor="lm")
    d.text((64, 400), "连接手表", font=_type(19, True), fill=INK, anchor="lm")
    d.text((64, 599), "只将 desk-watch.json 复制到 TF 卡根目录", font=_type(14, False), fill=MUTED, anchor="lm")
    d.text((64, 644), "在手表「星野投屏」中导入配对", font=_type(14, False), fill=MUTED, anchor="lm")
    for y in (699, 902):
        d.line((64, y, 1104, y), fill="#2a304b", width=2)
    return image


def _symbol(d, name, x, y, color):
    """Stroke icons use one shared grid. The surrounding native buttons retain focus."""
    def line(*points):
        d.line([(x+i, y+j) for i, j in points], fill=color, width=3, joint="curve")
    if name == "combo":
        d.arc((x-19, y-11, x+19, y+27), 221, 319, fill=color, width=3)
        d.arc((x-12, y-4, x+12, y+20), 221, 319, fill=color, width=3)
        d.ellipse((x-3, y+4, x+3, y+10), color)
    elif name == "refresh":
        d.arc((x-13, y-13, x+13, y+13), 5, 310, fill=color, width=3)
        line((0, -4), (12, -5), (11, -17))
    elif name == "pair":
        d.rounded_rectangle((x-12, y-12, x+12, y+12), 7, outline=color, width=3)
        line((-7, -11), (-6, -18), (6, -18), (7, -11))
        line((-7, 11), (-6, 18), (6, 18), (7, 11))
        line((-5, 0), (5, 0))
        line((0, -5), (0, 5))
    elif name == "reveal":
        line((-15, 11), (-15, -12), (-5, -12), (0, -7), (15, -7), (15, 11), (-15, 11))
        line((-15, -2), (14, -2))
    elif name == "keyboard":
        d.rounded_rectangle((x-18, y-12, x+18, y+12), 4, outline=color, width=3)
        for i in (-10, -3, 4, 11):
            line((i, -5), (i, -3))
            line((i, 0), (i, 2))
        line((-7, 6), (7, 6))
    elif name == "stop":
        d.rounded_rectangle((x-13, y-13, x+13, y+13), 4, fill=color)
    elif name == "start":
        line((-18, -1), (-18, -14), (18, -14), (18, 12), (3, 12))
        d.arc((x-36, y-3, x, y+33), 270, 360, fill=color, width=3)
        d.arc((x-28, y+5, x-8, y+25), 270, 360, fill=color, width=3)
        d.ellipse((x-20, y+11, x-15, y+16), color)
    elif name == "time":
        d.ellipse((x-13, y-13, x+13, y+13), outline=color, width=3)
        line((0, -8), (0, 0), (6, 4))
    elif name == "cursor":
        line((-11, -15), (15, 3), (3, 5), (-3, 16), (-11, -15))
    elif name == "panel":
        for dx in (-17, 3):
            for dy in (-17, 3):
                d.rounded_rectangle((x+dx,y+dy,x+dx+13,y+dy+13),3,outline=color,width=3)


def _piece(name, base, value, state, focused, hover):
    """Render a single tile only when its visual state changes."""
    tile = base.copy()
    d = ImageDraw.Draw(tile)
    w, h = tile.size
    y = h//2
    disabled = state == "disabled"
    fg = "#8590af" if disabled else INK
    edge = "#a2baff" if focused else "#52659b" if hover else "#363e61"

    def label(text, x, size, ink, bold=False, align="l", available=None):
        font = _type(size, bold)
        if available and d.textlength(text, font=font) > available:
            font = _type(size-2, bold)
        d.text((x, y-1), text, font=font, fill=ink, anchor=align+"m")

    def box(bg, outline, radius=21):
        d.rounded_rectangle((1, 1, w-2, h-2), radius, fill=bg, outline=outline, width=2)

    if name == "badge":
        color = TEAL if value == "仅观看" else RED if value == "允许点击" else "#d6dafa"
        box({"仅观看":"#173e48","允许点击":"#512541"}.get(value, "#313563"), None, 28)
        d.ellipse((23, y-6, 35, y+6), color)
        label(value, (w+28)//2, 14, color, True, "m")
    elif name == "pair_status":
        color = TEAL if value == "已有配对文件" else MUTED
        label(value, w-2, 14, color, False, "r")
    elif name == "combo":
        box("#1f2540" if hover else "#1a2039", edge)
        _symbol(d, name, 46, y, "#93adff" if not disabled else MUTED)
        label(value or "选择电脑的局域网地址", 82, 16 if value else 14, fg if value else MUTED, bool(value))
        d.line([(w-57, y-5), (w-46, y+6), (w-35, y-5)], fill=MUTED, width=3)
    elif name in ("refresh", "pair", "keyboard", "reveal", "panel"):
        high = name == "pair" and value == "生成配对" and not disabled
        if high:
            bg = "#4552b2" if hover else "#354189"
            fg = "#f2f4ff"
        else:
            bg = "#1a1e35" if disabled else "#2b355d" if hover else "#202642"
            fg = fg if disabled else "#c2d2ff"
        box(bg, edge if not disabled else "#282d49")
        left = (w - int(d.textlength(value, font=_type(14, True))) - 51)//2
        _symbol(d, name, left+20, y, fg)
        label(value, left+52, 14, fg, True)
    elif name == "check":
        if focused:
            box(BACKGROUND, edge)
        _symbol(d, "cursor", 18, y, "#a8beff")
        label("允许手表点击鼠标", 56, 17, INK, True)
        track = "#7865ff" if value else "#3a4265"
        d.rounded_rectangle((365, y-24, 453, y+24), 25, fill=track,
                            outline="#b8c8ff" if hover else None, width=2)
        thumb = 429 if value else 389
        d.ellipse((thumb-17, y-17, thumb+17, y+17), fill="#c5cff6" if disabled else INK)
    elif name == "privacy":
        if isinstance(value, tuple):
            label(value[0], 0, 14, RED if value[1] else TEAL, available=w-12)
        else:
            label(("已允许左键和右键点击，请避免输入敏感信息。" if value == "active" else
                   "开始投屏时需确认本次控制权限。主屏上的通知也会共享。") if value else
                  "默认仅观看。主屏上的通知和其他窗口也会显示在手表上。",
                  0, 14, RED if value else MUTED)
    elif name == "main":
        stop = value in ("停止投屏", "停止共享")
        if disabled:
            box("#252b48", "#343b5e", 28)
            fg = "#929bbb"
        else:
            a, b = (("#d64569", "#c43e52") if stop else ("#456df8", "#8558ee"))
            if hover:
                a, b = (("#ed567c", "#d54c63") if stop else ("#557bff", "#9669ff"))
            _rounded_paste(tile, _gradient(tile.size, [(0, a), (256, b)], True), (0, 0), 28)
            if focused:
                box(None, INK, 28)
        left = (w-int(d.textlength(value, font=_type(18, True)))-60)//2
        _symbol(d, "stop" if stop else "start", left+20, y, fg)
        label(value, left+60, 18, fg, True)
    elif name == "meter":
        label(value, 0, 14, TEAL if value.startswith("已发送") else MUTED, available=w-6)
    elif name == "counter":
        _symbol(d, "time", w-int(d.textlength(value, font=_type(14, True)))-36, y, "#a8bafe")
        label(value, w-2, 14, INK, True, "r")
    elif name == "foot":
        color = "#ffc6a1" if any(word in value for word in ("失败", "无法", "异常", "未找到", "已变化")) else MUTED
        label(value, w//2, 14, color, align="m", available=w-8)
    return tile


_PANEL_COLORS = dict(zip(ICONS, (
    "#55e7c4", "#55e7c4", "#7eb5ff", "#7eb5ff", "#ffab79", "#bf9dff", "#bf9dff", "#ff9288",
    "#f693bd", "#7eb5ff", "#53d8f1", "#ff9288", "#55e7c4", "#ffad6b", "#7eb5ff", "#7eb5ff",
    "#bf9dff", "#bf9dff", "#ffc478", "#5edbf3", "#9ce283", "#f88ac3", "#7eb5ff", "#55e7c4",
    "#fde295", "#7eb5ff", "#bf9dff", "#75deea", "#55e7c4", "#a7b3cd")))


@lru_cache(maxsize=32)
def _panel_icon(icon):
    """Draw shortcut faces on the same 36-unit icon grid as the watch."""
    from math import cos, sin, radians
    image = Image.new("RGBA", (72, 72))
    d = ImageDraw.Draw(image)
    color = _PANEL_COLORS[icon]

    def line(*points, width=3):
        coords = list(zip(points[::2], points[1::2]))
        d.line([(2*x, 2*y) for x,y in coords], width=width*2, fill=color, joint="curve")
        for x,y in (coords[0], coords[-1]):
            d.ellipse((2*x-width,2*y-width,2*x+width,2*y+width), fill=color)

    def rect(x,y,w,h,r,solid=False):
        d.rounded_rectangle((x*2,y*2,(x+w)*2-1,(y+h)*2-1),radius=r*2,
                            fill=color if solid else None,outline=color,width=6)

    def tri(*coords):
        d.polygon([2*x for x in coords],fill=color)

    def arc(x,y,r,a=0,b=360):
        d.arc(((x-r)*2,(y-r)*2,(x+r)*2,(y+r)*2),a,b,fill=color,width=6)

    if icon == "play":
        tri(9,4,32,18,9,32)
    elif icon in ("prev", "next"):
        a = 7 if icon == "prev" else 29
        tri(36-a,5,a+(4 if a==7 else -4),18,36-a,31)
        line(a,6,a,30,width=4)
    elif icon == "pause":
        for x in (7,21):
            rect(x,5,8,26,3,True)
    elif icon == "stop":
        rect(5,5,26,26,6,True)
    elif icon in ("mute", "volup", "voldown"):
        rect(2,13,11,11,2,True)
        tri(6,18,18,6,18,30)
        if icon == "mute":
            line(24,14,32,22)
            line(32,14,24,22)
        else:
            line(23,18,33,18)
            if icon == "volup":
                line(28,13,28,23)
    elif icon == "music":
        line(12,25,12,9,29,5,29,22)
        rect(2,22,11,9,5,True)
        rect(19,18,11,9,5,True)
    elif icon == "mic":
        rect(12,2,13,21,7)
        arc(18,17,13,0,180)
        line(18,29,18,33)
    elif icon == "camera":
        rect(2,9,32,23,6)
        rect(11,5,14,5,2,True)
        arc(18,20,7)
    elif icon == "video":
        rect(2,7,22,23,6)
        tri(20,18,33,9,33,27)
    elif icon == "record":
        arc(18,18,16)
        rect(10,10,17,17,9,True)
    elif icon == "home":
        line(3,16,18,4,33,16)
        line(7,14,7,30,14,30,14,22,22,22,22,30,29,30,29,14)
    elif icon in ("left", "right"):
        sign = -1 if icon == "left" else 1
        line(18-sign*13,18,18+sign*13,18)
        line(18+sign*2,7,18+sign*13,18,18+sign*2,29)
    elif icon in ("up", "down"):
        sign = -1 if icon == "up" else 1
        line(18,18-sign*13,18,18+sign*13)
        line(7,18+sign*2,18,18+sign*13,29,18+sign*2)
    elif icon == "folder":
        rect(2,9,32,22,5)
        rect(3,5,13,7,3,True)
        line(9,16,26,16,width=2)
    elif icon == "browser":
        arc(18,18,16)
        line(4,18,32,18,width=2)
        line(18,4,12,13,12,23,18,32,24,23,24,13,18,4,width=2)
    elif icon == "calc":
        rect(6,2,25,32,5)
        line(12,9,24,9)
        for y in (16,23):
            for x in (11,17,23):
                rect(x,y,4,4,1,True)
    elif icon in ("monitor", "screen"):
        rect(1,4,34,23,5)
        line(18,26,18,32)
        line(12,32,24,32)
        if icon == "screen":
            tri(14,9,24,15,14,21)
        else:
            line(7,17,12,17,16,10,20,21,23,14,28,14,width=2)
    elif icon == "light":
        arc(18,18,9)
        for a in range(0,360,45):
            x,y=cos(radians(a)),sin(radians(a))
            line(18+12*x,18+12*y,18+16*x,18+16*y)
    elif icon == "keyboard":
        rect(1,7,34,23,4)
        line(12,24,24,24,width=2)
        for y in (12,17):
            for x in (6,11,16,21,26):
                rect(x,y,3,3,1,True)
    elif icon == "refresh":
        arc(18,18,15,48,326)
        tri(32,5,32,16,21,14)
    elif icon == "copy":
        rect(3,3,21,21,5)
        rect(12,12,21,21,5)
    elif icon == "check":
        line(5,19,14,28,31,8)
    elif icon == "empty":
        line(9,18,27,18,width=2)
        line(18,9,18,27,width=2)
    else:
        pts=[(18+15*cos(radians(a)),18+15*sin(radians(a))) for a in range(-90,631,144)]
        line(*(v for xy in pts for v in xy),width=2)
    return image.resize((46,46),Image.Resampling.LANCZOS)


class PanelEditor:
    """The local layout editor never obtains a listener or an input device."""
    def __init__(self, app):
        self.app, self.n = app, app.n
        self.view = tk.Frame(app.root, bg=BACKGROUND)
        self.view.place(x=0, y=0, relwidth=1, relheight=1)
        self.view.lift()
        self.page = self.index = 0
        self.buttons, self.rects = {}, {}
        self.metrics, self.deck, self.allow_keys, self.screen, self.speech = True, True, False, False, False
        self.name = tk.StringVar(app.root, "")
        self.feedback = "点选按键来编辑，或点「换位」在任意两页之间交换。"
        self.swap_from = self.sheet = None
        self.history = []
        self._painting = False
        self._broken = False
        try:
            self.profile, self.profiles = load_profiles(app.pair_root)
        except (ValueError, OSError, RecursionError):
            self.profile, self.profiles = DEFAULT_PROFILE, {DEFAULT_PROFILE: defaults()}
            self._broken = True
            self.feedback = "无法读取原方案，保存前将询问是否替换损坏的文件。"
        self.layout = check_layout(self.profiles[self.profile])
        self.saved = self.profile
        self.apps = {key for key in APPS if local_app(key)}
        self.icons_at = {}
        bg = Image.new("RGB", (WIDTH*2, HEIGHT*2), BACKGROUND)
        sky = _gradient((WIDTH*2, 147), [(0, "#242c61"), (256, BACKGROUND)])
        _halo(sky, (988, -31), (860, 397), "#7747d6", 159)
        bg.paste(sky, (0, 0))
        d = ImageDraw.Draw(bg)
        d.text((147, 65), "监控与快捷面板", fill=INK, font=_type(19, True), anchor="lm")
        d.line((44, 371, 1124, 371), fill="#293555", width=2)
        d.rounded_rectangle((608, 474, 1127, 954), 34, fill="#171e36", outline="#27304d", width=2)
        for y, title in ((254, "执行动作"), (316, "按键图标"), (378, "显示名称 · 最多 6 个字")):
            d.text((637, y*2), title, fill=MUTED, font=_type(13, False), anchor="lm")
        self.layer = bg
        self.background = ImageTk.PhotoImage(bg.resize((self.n(WIDTH), self.n(HEIGHT)), Image.Resampling.LANCZOS),
                                             master=self.view)
        tk.Label(self.view, image=self.background, bg=BACKGROUND, bd=0, padx=0, pady=0).place(x=0,y=0)
        self._add("back", 19, 11, 44, 43, self.close)
        self.profile_menu = self._menu("profile", 230, 12, 167, 41)
        self._add("save", 405, 12, 67, 41, self.save)
        self.tools = self._menu("tools", 480, 12, 85, 41)
        self._menus()
        for i,key in enumerate(("metrics", "deck", "screen", "allow_keys")):
            self._add(key, 21+(i%2)*276, 66+(i//2)*47, 266, 41, lambda k=key:self.toggle(k))
        self._add("note", 21, 156, 542, 26)
        for i in range(3):
            self._add("page"+str(i), 21+i*183, 194, 176, 35, lambda p=i:self.turn(p))
        for i in range(9):
            self._add("slot"+str(i), 21+(i%3)*93, 237+(i//3)*82, 87, 76,
                      lambda pos=i:self.tile(self.page*9+pos))
        self.actions = self._menu("action", 317, 267, 234, 34)
        self.icons = self._menu("icon", 317, 329, 234, 34)
        # Use short cascades. A single forty-entry menu cannot fit on laptops.
        self.actions.add_command(label=PRESETS["prev"].label,command=lambda:self.replace("prev"))
        self.actions.add_command(label=PRESETS["play"].label,command=lambda:self.replace("play"))
        self.actions.add_separator()
        options = {}
        for key, item in PRESETS.items():
            if key in APPS or key == "empty":
                continue
            category, name = item.label.split(" · ",1)
            if category not in options:
                options[category] = self._popup(self.actions)
                self.actions.add_cascade(label=category,menu=options[category])
            options[category].add_command(label=name, command=lambda k=key:self.replace(k))
        apps = self._popup(self.actions)
        for key, (name, _, _) in APPS.items():
            apps.add_command(label=name if key in self.apps else name+"（不可用）",
                             state="normal" if key in self.apps else "disabled",
                             command=lambda k=key:self.replace(k))
        self.actions.add_cascade(label="打开本机应用", menu=apps)
        self.actions.add_separator()
        self.actions.add_command(label="不分配动作", command=lambda:self.replace("empty"))
        for i,(key,label) in enumerate(ICONS.items()):
            if key != "empty":
                small = _panel_icon(key).resize((self.n(19), self.n(19)), Image.Resampling.LANCZOS)
                self.icons_at[key] = ImageTk.PhotoImage(small, master=self.view)
                self.icons.add_command(label="  "+label, image=self.icons_at[key],compound="left",
                                       columnbreak=(i in (10,20)), command=lambda k=key:self.change_icon(k))
        self.entry = tk.Entry(self.view, bg="#202843", fg=INK, insertbackground=INK,
                              disabledbackground="#1a2039", disabledforeground=MUTED, relief="flat", bd=0,
                              font=("Microsoft YaHei UI", -self.n(15)), textvariable=self.name,
                              highlightthickness=1, highlightbackground="#424c73", highlightcolor="#8d94ff",
                              validate="key", validatecommand=(self.view.register(lambda v:len(v)<=6), "%P"))
        self.entry.place(x=self.n(317), y=self.n(391), width=self.n(234), height=self.n(34))
        self._add("swap", 317, 434, 113, 34, self.swap)
        self._add("undo", 438, 434, 113, 34, self.undo)
        self._add("speech", 21, 494, 258, 55, lambda:self.toggle("speech"))
        self._add("start", 288, 494, 275, 55, self.start)
        self._add("footer", 13, 552, 558, 50)
        self.name.trace_add("write", self._rename)
        self.choose(0)
        self.buttons["back"].focus_set()

    def _add(self, name, x, y, width, height, callback=None, menu=False):
        opts = dict(bg=BACKGROUND, bd=0, padx=0, pady=0, highlightthickness=0)
        if callback or menu:
            opts.update(activebackground=BACKGROUND, relief="flat", cursor="hand2", takefocus=1)
        if menu:
            obj = tk.Menubutton(self.view, **opts, indicatoron=False)
        elif callback:
            obj = tk.Button(self.view, **opts, command=callback)
        else:
            obj = tk.Label(self.view, **opts)
        obj.place(x=self.n(x), y=self.n(y), width=self.n(width), height=self.n(height))
        if callback or menu:
            obj.bind("<FocusIn>", lambda e:self._focus(name, True))
            obj.bind("<FocusOut>", lambda e:self._focus(name, False))
            obj.bind("<Enter>", lambda e:self._focus(name, True))
            obj.bind("<Leave>", lambda e:self._focus(name, False))
        self.buttons[name] = obj
        self.rects[name] = (x, y, width, height)
        return obj

    def _focus(self, key, on):
        if self.view.winfo_exists():
            self.buttons[key]._highlight = on
            self.draw()

    def _menu(self, name, x, y, width, height):
        obj = self._add(name, x, y, width, height, menu=True)
        menu = tk.Menu(obj, bg="#1b2340", fg=INK, activebackground=BLUE, activeforeground=INK,
                       font=("Microsoft YaHei UI", -self.n(14)), tearoff=False)
        obj.configure(menu=menu)
        return menu

    def _popup(self, widget):
        return tk.Menu(widget, bg="#1b2340", fg=INK, activebackground=BLUE, activeforeground=INK,
                       font=("Microsoft YaHei UI", -self.n(14)), tearoff=False)

    def _menus(self):
        self.profile_menu.delete(0, "end")
        for key in self.profiles:
            self.profile_menu.add_command(label=("●  " if key == self.profile else "     ")+key,
                                          command=lambda k=key:self.switch(k))
        self.profile_menu.add_separator()
        self.profile_menu.add_command(label="另存为新方案…", command=self.save_as)
        self.tools.delete(0,"end")
        self.tools.add_command(label="另存为…", command=self.save_as)
        self.tools.add_command(label="重命名…", command=lambda:self.save_as(rename=True))
        self.tools.add_command(label="删除当前方案", state="normal" if len(self.profiles)>1 else "disabled",
                               command=self.delete)
        self.tools.add_separator()
        self.tools.add_command(label="恢复当前页预设",command=self.restore_page)
        for name in TEMPLATES:
            self.tools.add_command(label="套用 · "+name, command=lambda title=name:self.apply_template(title))
        self.tools.add_separator()
        self.tools.add_command(label="清空当前页", command=lambda:self.restore_page(clear=True))

    def _remember(self):
        self.history.append((self.index,[dict(row) for row in self.layout]))
        del self.history[:-36]

    def _rename(self, *_):
        if self._painting or self.layout[self.index]["name"]==self.name.get():
            return
        if not self.typing:
            self._remember()
        self.typing=True
        self.layout[self.index]["name"]=self.name.get()
        self.draw()

    def choose(self, index):
        self.typing=False
        self.index,self.page=index,index//9
        self._painting=True
        self.name.set(self.layout[index]["name"])
        self._painting=False
        self.draw()

    def turn(self,page):
        self.choose(page*9+(self.index%9 if self.swap_from is not None else 0))

    def tile(self,index):
        if self.swap_from is not None:
            start,self.swap_from=self.swap_from,None
            if start!=index:
                self._remember()
                self.layout[index],self.layout[start]=self.layout[start],self.layout[index]
                self.feedback="已交换两个按键。点「撤销」可恢复原位置。"
            else:
                self.feedback="已取消换位。"
        self.choose(index)

    def swap(self):
        if self.swap_from is None:
            self.swap_from=self.index
            self.feedback="选择另一个格子交换位置，也可以切到其他页。"
        else:
            self.swap_from=None
            self.feedback="已取消换位。"
        self.draw()

    def undo(self):
        self.swap_from=None
        if self.history:
            index,self.layout=self.history.pop()
            self.feedback="已撤销上一次编辑。"
            self.choose(index)
        else:
            self.feedback="当前方案没有可撤销的修改。"
            self.draw()

    def replace(self, key):
        if key in APPS and key not in self.apps:
            self.feedback="应用未安装到标准目录，或当前程序具有管理员权限。"
            self.draw()
            return
        self.swap_from=None
        self._remember()
        self.layout[self.index]=preset(key)
        self.choose(self.index)

    def change_icon(self, key):
        if self.layout[self.index]["action"]!="empty":
            self.swap_from=None
            self._remember()
            self.layout[self.index]["icon"]=key
            self.choose(self.index)

    def apply_template(self,title):
        self.swap_from=None
        self._remember()
        self.layout=template(title)
        self.feedback="已套用「"+title+"」，点撤销恢复，或另存为新方案。"
        self.choose(0)

    def restore_page(self,clear=False):
        self.swap_from=None
        self._remember()
        base=self.page*9
        self.layout[base:base+9]=[preset("empty") for _ in range(9)] if clear else defaults()[base:base+9]
        self.feedback="当前页已清空。可撤销。" if clear else "当前页已恢复为经典预设。可撤销。"
        self.choose(base)

    def switch(self,name):
        if name==self.profile:
            return
        if self.layout!=self.profiles[self.profile] and not messagebox.askokcancel(
                "放弃当前编辑？","切换方案后会放弃没有保存的修改。",parent=self.app.root,default="cancel"):
            return
        self.profile=name
        self.layout=check_layout(self.profiles[name])
        self.history.clear()
        self.swap_from=None
        self.allow_keys=False
        self.feedback="已切换方案。点「保存」可设为下次默认方案。"
        self._menus()
        self.choose(0)

    def back(self):
        if self.sheet is not None:
            self.dismiss()
        elif self.swap_from is not None:
            self.swap()
        elif self.layout==self.profiles[self.profile] or messagebox.askokcancel(
                "放弃当前编辑？","当前方案有未保存的修改。确定返回？",parent=self.app.root,default="cancel"):
            self.close()

    def close(self):
        if self.sheet is not None:
            self.dismiss()
        self.app.editor=None
        self.view.destroy()
        for obj in self.app._locked_widgets:
            obj.configure(takefocus=1)
        (self.app.main_button if self.app.session.server else self.app.panel_button).focus_set()

    def _commit(self,name,profiles,feedback):
        try:
            if self._broken and not messagebox.askokcancel(
                    "替换无法读取的配置？","原布局文件无法读取。继续会用当前方案替换原文件。",
                    parent=self.app.root,default="cancel"):
                return False
            save_profiles(self.app.pair_root,name,profiles)
            self.profiles,self.profile,self.saved=profiles,name,name
            self.feedback=feedback
            self._broken=False
            self._menus()
            return True
        except (OSError,ValueError) as e:
            self.feedback=str(e) if isinstance(e,ValueError) else "保存失败，请检查配对目录。"
            return False

    def save(self):
        try:
            clean=check_layout(self.layout)
            if self._commit(self.profile, {**self.profiles,self.profile:clean},
                            "已保存「"+self.profile+"」。控制权限仅本次有效。"):
                self.layout=check_layout(clean)
                self.history.clear()
                self.swap_from=None
                self.choose(self.index)
                return
        except ValueError as e:
            self.feedback=str(e)
        self.draw()

    def delete(self):
        if len(self.profiles)<=1:
            return
        if not messagebox.askokcancel("删除方案？","从这台电脑移除「"+self.profile+"」及其未保存的修改？",
                                      parent=self.app.root,default="cancel"):
            return
        other={k:v for k,v in self.profiles.items() if k!=self.profile}
        first=self.saved if self.saved in other else next(iter(other))
        if self._commit(first,other,"已切换到「"+first+"」。"):
            self.layout=check_layout(other[first])
            self.history.clear()
            self.swap_from=None
            self.allow_keys=False
            self.choose(0)
        else:
            self.draw()

    def save_as(self,rename=False):
        if self.sheet is not None:
            return
        self.swap_from=None
        self.draw()
        n=self.n
        layer=self.sheet=tk.Frame(self.view,bg="#1d2546",highlightthickness=1,
                                  highlightbackground="#596db0")
        layer.place(x=n(74), y=n(175), width=n(436), height=n(234))
        pad=n(24)
        tk.Label(layer,text="重命名方案" if rename else "另存为新方案",bg="#1d2546",fg=INK,
                 font=("Microsoft YaHei UI",-n(20),"bold")).place(x=pad,y=n(20))
        self.sheet_name=tk.StringVar(layer,self.profile if rename else "")
        field=tk.Entry(layer,textvariable=self.sheet_name,relief="flat",bg="#101831",fg=INK,
                       font=("Microsoft YaHei UI",-n(16)),insertbackground=INK,
                       highlightthickness=1,highlightcolor="#879afa",highlightbackground="#4a61a1")
        field.place(x=pad,y=n(67),width=n(387),height=n(40))
        helper=tk.Label(layer,text="最多 10 个字。布局和名称只保存在这台电脑。",fg=MUTED,
                        bg="#1d2546",font=("Microsoft YaHei UI",-n(13)))
        helper.place(x=pad,y=n(115))
        def accept():
            try:
                self.save_named(self.sheet_name.get(),rename=rename)
            except ValueError as e:
                helper.configure(fg="#ffb3a0",text=str(e))
                return
            self.dismiss()
        for i,(caption,callback) in enumerate((("取消",self.dismiss),("保存方案",accept))):
            button=tk.Button(layer,text=caption,command=callback,font=("Microsoft YaHei UI",-n(15),"bold"),
                             bd=0,bg=BLUE if i else "#303d69",fg=INK,activebackground="#4154a4",
                             activeforeground=INK,relief="flat",cursor="hand2",takefocus=1)
            button.place(x=n(24+198*i),y=n(165),width=n(189),height=n(43))
        field.bind("<Return>",lambda e:accept())
        self.sheet_field=field
        if layer.winfo_viewable():
            layer.grab_set()
        else:
            layer.after_idle(lambda:layer.grab_set() if layer.winfo_viewable() else None)
        field.focus_set()
        if rename:
            field.selection_range(0,"end")

    def dismiss(self):
        if self.sheet is not None:
            self.sheet.grab_release()
            self.sheet.destroy()
            self.sheet=None
            self.buttons["profile"].focus_set()

    def save_named(self,title,rename=False):
        name=profile_name(title.strip())
        if name in self.profiles and not (rename and name==self.profile):
            raise ValueError("此名称已被使用，请另选名称。")
        clean=check_layout(self.layout)
        profiles={k:v for k,v in self.profiles.items() if not rename or k!=self.profile}
        profiles[name]=clean
        if not self._commit(name,profiles,"已保存「"+name+"」。权限不会写入方案。"):
            raise ValueError(self.feedback)
        self.history.clear()
        self.layout=check_layout(clean)
        self.choose(self.index)

    def toggle(self, key):
        if key == "allow_keys" and not self.deck:
            self.deck = True
        setattr(self, key, not getattr(self, key))
        if key=="speech":
            self.feedback = ("只有在手表确认朗读后，当前回复才会发至这台电脑。"
                             if self.speech else "本次不允许本机合成朗读。")
        if not self.deck:
            self.allow_keys = False
        self.draw()

    def start(self):
        if self.sheet is not None:
            return
        if self.swap_from is not None:
            self.feedback="请先选择另一个按键，或点「取消换位」。"
            self.draw()
            return
        if not (self.metrics or self.deck or self.speech):
            self.feedback = "请选择监控、快捷面板或朗读，单独投屏可返回首页。"
            self.draw()
            return
        try:
            panel = Panel(self.app.address.get(), metrics=self.metrics, layout=self.layout if self.deck else None,
                          allow_keys=self.allow_keys, speech=self.speech)
        except ValueError as e:
            self.feedback = str(e)
            self.draw()
            return
        if self.screen or self.allow_keys or self.speech:
            detail = ("• 共享主屏幕，桌面通知和其他窗口也会显示。\n" if self.screen else "")
            if self.speech:
                detail += ("• 仅当你在手表上点「电脑朗读」并确认，回复文字才会发送到这台电脑。"
                           "Windows 在本机合成语音并传回手表，不把文字写入日志。\n")
            if self.allow_keys:
                detail += ("• 手表可执行「"+self.profile+"」当前三页的按键。请检查前台程序与 OBS 热键设置。\n")
                programs=[APPS[k][0] for k in APPS if any(item["action"]==k for item in panel.keys)]
                if programs:
                    detail += "• 还可以启动以下本机应用\n    "+"、".join(programs)+"\n"
            if not messagebox.askokcancel("确认本次共享权限", detail+"\n仅本次有效，最长 30 分钟。",
                                          parent=self.app.root, default="cancel"):
                return
        if self.app.start(panel=panel, screen=self.screen):
            self.close()
        else:
            self.feedback = self.app.feedback.get()
            self.draw()

    def draw(self):
        if self._painting:
            return
        self._painting=True
        try:
            item=self.layout[self.index]
            self.entry.configure(state="disabled" if item["action"]=="empty" else "normal")
            dirty=self.profiles[self.profile]!=self.layout
            layout_title=self.profile+("  •" if dirty else "")
            note="桌面已选择共享" if self.screen else "不共享电脑桌面"
            note += "   ·   "+("按键可执行" if self.allow_keys else "面板只读" if self.deck else "快捷面板关闭")
            note += "   ·   "+("已允许朗读" if self.speech else "朗读关闭")
            captions=dict(back="返回",save="保存",profile=layout_title,tools="管理",metrics="性能监控",
                           deck="快捷面板",screen="同时共享桌面",allow_keys="允许执行快捷键",
                           note=note,action=PRESETS[item["action"]].label,icon=ICONS[item["icon"]],
                           swap="取消换位" if self.swap_from is not None else "换位",
                           undo="撤销",speech="允许本机合成朗读",start="开始共享",footer=self.feedback)
            classic=self.layout==defaults()
            for i,page in enumerate(PAGES):
                captions["page"+str(i)]=page if classic else f"第 {i+1} 页"
            for i in range(9):
                captions["slot"+str(i)]=self.layout[self.page*9+i]["name"] or "未设置"
            for name,obj in self.buttons.items():
                x,y,w,h=self.rects[name]
                toggle=name in ("metrics","deck","allow_keys","screen","speech")
                selected=(getattr(self,name) if toggle else name=="slot"+str(self.index%9) or name=="page"+str(self.page))
                hot=getattr(obj,"_highlight",False)
                value=captions[name]
                label=""
                source=False
                if name.startswith("slot"):
                    pos=self.page*9+int(name[-1])
                    label=self.layout[pos]["icon"]
                    source=pos==self.swap_from
                cache=(selected,value,hot,label,source,self.page if name.startswith(("page","slot")) else None,
                       self.allow_keys if name=="note" else None,
                       bool(self.history) if name=="undo" else None,item["icon"] if name=="icon" else None,
                       dirty if name=="save" else None)
                if getattr(obj,"_key",None)==cache:
                    continue
                pix=self.layer.crop((2*x,2*y,2*(x+w),2*(y+h)))
                d=ImageDraw.Draw(pix)
                bg,edge="#202943","#3b4669"
                if name in ("note","footer"):
                    shade=RED if (self.allow_keys and name=="note" or "失败" in value) else MUTED
                    size=13 if d.textlength(value,font=_type(13,False))<2*w-14 else 12
                    d.text((w,h),value,font=_type(size,False),fill=shade,anchor="mm")
                elif name=="start":
                    pix=_piece("main",pix,value,"normal",hot,False)
                elif name.startswith("slot"):
                    accent="#ffe1a3" if source else _PANEL_COLORS[label]
                    active=source or (selected and self.swap_from is None)
                    color=tuple(int(accent[i:i+2],16) for i in (1,3,5))
                    base=tuple(int(b*(1-t)+f*t) for f,b,t in zip(color,(21,30,53),[.22 if active else .085]*3))
                    d.rounded_rectangle((1,1,2*w-2,2*h-2),27,fill=base,
                                        outline=accent if active else "#899bdd" if hot else "#2e3956",
                                        width=3 if active else 2)
                    if active:
                        d.ellipse((2*w-27,12,2*w-15,24),fill=accent)
                    art=_panel_icon(label)
                    pix.paste(art,(w-art.width//2,12),art)
                    d.text((w,2*h-37),value,font=_type(13 if len(value)<6 else 12,True),fill=INK,anchor="mm")
                elif name.startswith("page"):
                    tone=("#85caff","#c6adff","#6de6c6")[int(name[-1])]
                    if selected or hot:
                        d.rounded_rectangle((1,1,2*w-2,2*h-2),21,fill="#222f51" if selected else "#19213a")
                    d.text((w,h-1),value,font=_type(15,True),fill=tone if selected else MUTED,anchor="mm")
                    if selected:
                        d.rounded_rectangle((w-24,2*h-6,w+24,2*h-2),2,fill=tone)
                else:
                    if name=="swap" and self.swap_from is not None:
                        bg,edge="#4b3d3a","#e8b97a"
                    if name=="save" and dirty:
                        bg,edge="#4153bc","#879bff"
                    if toggle and selected:
                        bg,edge=("#40273d","#7b3753") if name in ("screen","allow_keys") else ("#1a2d45","#35536f")
                    d.rounded_rectangle((1,1,2*w-2,2*h-2),21,fill=bg,outline="#9cb5ff" if hot else edge,width=2)
                    if toggle:
                        sym={"metrics":"monitor","deck":"keyboard","screen":"screen",
                             "allow_keys":"check","speech":"mic"}[name]
                        icon=_panel_icon(sym).resize((45,45),Image.Resampling.LANCZOS)
                        pix.paste(icon,(18,h-23),icon)
                        d.text((76,h),value,font=_type(14,True),fill=INK,anchor="lm")
                        d.rounded_rectangle((2*w-99,h-20,2*w-22,h+20),20,
                                            fill=("#d7627e" if name in ("allow_keys","screen") else "#5975f8")
                                            if selected else "#404d6d")
                        tx=2*w-(42 if selected else 79)
                        d.ellipse((tx-14,h-14,tx+14,h+14),fill=INK)
                    elif name in ("action","icon","profile","tools"):
                        left=20
                        if name=="icon":
                            art=_panel_icon(item["icon"]).resize((43,43),Image.Resampling.LANCZOS)
                            pix.paste(art,(16,h-22),art)
                            left=71
                        font=_type(13,name in ("profile","tools"))
                        if d.textlength(value,font=font)>2*w-left-61:
                            font=_type(11,False)
                        d.text((left,h),value,font=font,fill=INK,anchor="lm")
                        d.line([(2*w-46,h-5),(2*w-36,h+5),(2*w-26,h-5)],fill=MUTED,width=3)
                    elif name=="back":
                        d.line([(w+7,h-13),(w-6,h),(w+7,h+13)],fill=INK,width=4)
                    elif name in ("swap","undo"):
                        tint=MUTED if name=="undo" and not self.history else INK
                        sx=w-(int(d.textlength(value,font=_type(14,True)))+42)//2+14
                        if name=="swap":
                            d.line([(sx-12,h-7),(sx+12,h-7),(sx+4,h-15)],fill=tint,width=3)
                            d.line([(sx+12,h+7),(sx-12,h+7),(sx-4,h+15)],fill=tint,width=3)
                        else:
                            d.line([(sx-3,h-15),(sx-13,h-6),(sx-3,h+3)],fill=tint,width=3)
                            d.line([(sx-13,h-6),(sx+4,h-6),(sx+13,h+2),(sx+13,h+9)],fill=tint,width=3)
                        d.text((sx+26,h),value,font=_type(14,True),fill=tint,anchor="lm")
                    else:
                        d.text((w,h),value,font=_type(14,True),fill=INK,anchor="mm")
                photo=ImageTk.PhotoImage(pix.resize((self.n(w),self.n(h)),Image.Resampling.LANCZOS),master=self.view)
                obj.configure(image=photo,text=str(value))
                obj._image,obj._key=photo,cache
        finally:
            self._painting=False


class Desktop:
    def __init__(self, root, pair_root, pair_factory, server_factory, *,
                 source_factory=WindowsSource, address_fn=addresses):
        self.root, self.pair_root, self.pair_factory = root, pair_root, pair_factory
        self.session = Session(server_factory, source_factory)
        self.address_fn = address_fn
        self.events = queue.SimpleQueue()
        self.folder = None
        self.closing = self.stopping = False
        self.timer = None
        self.editor = None
        self.address = tk.StringVar(root, "")
        self.allow = tk.BooleanVar(root, False)
        self.status = tk.StringVar(root, "未共享")
        self.pair_status = tk.StringVar(root, "")
        self.feedback = tk.StringVar(root, "")
        self.counter = tk.StringVar(root, "单次最多 30 分钟")
        self.meter = tk.StringVar(root, "尚未开始")
        root.title("星野工作台  ·  电脑端")
        self.window_icon = ImageTk.PhotoImage(programme_icon(), master=root)
        root.iconphoto(True, self.window_icon)
        root.configure(bg=BACKGROUND)
        root.resizable(False, False)
        self.scale = min(max(0.85, root.winfo_fpixels("1i") / 96),
                         2.0, (root.winfo_screenheight() - 110) / HEIGHT,
                         (root.winfo_screenwidth() - 38) / WIDTH)
        self._make_screen()
        root.protocol("WM_DELETE_WINDOW", self.close)
        root.bind("<Escape>", lambda _event: self.editor.back() if self.editor else self.stop())
        self.refresh()
        self.timer = root.after(200, self._tick)

    def n(self, value):
        return int(value * self.scale + 0.5)

    def _make_screen(self):
        self.parts = {}
        self.focused = self.hot = None
        canvas = tk.Frame(self.root, width=self.n(WIDTH), height=self.n(HEIGHT), bg=BACKGROUND)
        canvas.pack()
        self.base = _backdrop()
        self.background = ImageTk.PhotoImage(
            self.base.resize((self.n(WIDTH), self.n(HEIGHT)), Image.Resampling.LANCZOS), master=self.root)
        tk.Label(canvas, bg=BACKGROUND, image=self.background, bd=0, padx=0, pady=0).place(x=0, y=0)

        def add(name, x, y, w, h, text=None, callback=None):
            bounds = x, y, x+w, y+h
            coords = [self.n(v) for v in bounds]
            options = dict(highlightthickness=0, bd=0, padx=0, pady=0, relief="flat", bg=BACKGROUND)
            if text:
                options.update(text=text, activebackground=BACKGROUND, cursor="hand2", takefocus=1)
            if name == "combo":
                widget = tk.Menubutton(canvas, **options, indicatoron=False)
                self.menu = tk.Menu(widget, tearoff=False, bg="#1a2039", fg=INK,
                                    activebackground=BLUE, activeforeground=INK,
                                    font=("Microsoft YaHei UI", -self.n(16)))
                widget.configure(menu=self.menu)
            elif name == "check":
                widget = tk.Checkbutton(canvas, variable=self.allow, command=self._mode,
                                        indicatoron=False, selectcolor=BACKGROUND, **options)
            elif callback:
                widget = tk.Button(canvas, command=callback, **options)
            else:
                widget = tk.Label(canvas, **options)
            if text:
                for event, field, on in (("Enter", "hot", True), ("Leave", "hot", False),
                                         ("FocusIn", "focused", True), ("FocusOut", "focused", False)):
                    widget.bind("<"+event+">", lambda e, k=field, v=name if on else None: self._mark(k, v))
            widget.place(x=coords[0], y=coords[1], width=coords[2]-coords[0], height=coords[3]-coords[1])
            if text:
                # Tk dims disabled image buttons a second time on Windows.
                # Keep the inactive artwork legible and the control disabled.
                widget._cover = tk.Label(canvas, bd=0, padx=0, pady=0, highlightthickness=0)
            self.parts[name] = (widget, self.base.crop(tuple(i*2 for i in bounds)), coords)
            return widget

        add("badge", 32, 124, 105, 30)
        add("pair_status", 328, 185, 224, 30)
        self.combo = add("combo", 32, 228, 277, 45, "选择电脑的局域网地址")
        self.refresh_button = add("refresh", 319, 228, 92, 45, "刷新", self.refresh)
        self.pair_button = add("pair", 421, 228, 131, 45, "生成配对", self.pair)
        self.reveal_button = add("reveal", 395, 289, 157, 42, "定位配对文件", self.reveal)
        self.check = add("check", 32, 364, 241, 43, "允许手表点击鼠标")
        self.keyboard = add("keyboard", 395, 364, 157, 42, "打开屏幕键盘", self._keyboard)
        add("privacy", 32, 410, 520, 28)
        add("meter", 32, 462, 345, 33)
        add("counter", 380, 462, 172, 33)
        self.main_button = add("main", 32, 505, 251, 56, "开始投屏", self.start)
        self.panel_button = add("panel", 295, 505, 257, 56, "监控与快捷面板", self.open_panel)
        add("foot", 20, 566, 544, 36)
        self.render_job = None
        for field in (self.address, self.status, self.allow, self.pair_status, self.meter, self.counter, self.feedback):
            field.trace_add("write", self._schedule)
        self._schedule()

    def _choose(self, value):
        if self.session.server or self.stopping or self.editor:
            return
        self.address.set(value)
        self.select()

    def _mark(self, key, value):
        setattr(self, key, value)
        self._schedule()

    def _schedule(self, *_):
        if self.render_job is None:
            self.render_job = self.root.after_idle(self._paint)

    def _paint(self):
        self.render_job = None
        labels = {"badge": self.status.get(), "pair_status": self.pair_status.get(),
                  "combo": self.address.get(), "check": self.allow.get(),
                  "privacy": "active" if self.session.control else self.allow.get(),
                  "meter": self.meter.get(), "counter": self.counter.get(), "foot": self.feedback.get()}
        panel = self.session.panel
        if panel:
            items = ["已共享桌面" if self.session.sharing_screen else "未共享桌面"]
            if panel.monitor:
                items.append("性能监控")
            if panel.voice:
                items.append("本机朗读")
            if panel.keys is not None:
                items.append("快捷键已授权" if panel.allow else "面板只读")
            labels["privacy"] = ("  ·  ".join(items), panel.allow)
        for name, (widget, tile, coords) in self.parts.items():
            value = labels[name] if name in labels else widget.cget("text")
            state = "disabled" if widget.cget("state") == "disabled" else "normal"
            key = (value, state, name == self.focused, state == "normal" and name == self.hot)
            if getattr(widget, "_key", None) == key:
                continue
            size = coords[2]-coords[0], coords[3]-coords[1]
            pixmap = _piece(name, tile, *key).resize(size, Image.Resampling.LANCZOS)
            photo = ImageTk.PhotoImage(pixmap, master=self.root)
            widget.configure(image=photo)
            if hasattr(widget, "_cover"):
                if state == "disabled":
                    widget._cover.configure(image=photo)
                    widget._cover.place(x=coords[0], y=coords[1], width=size[0], height=size[1])
                    widget._cover.lift()
                else:
                    widget._cover.place_forget()
                    widget._cover.configure(image="")
            widget._key, widget._image = key, photo

    def _mode(self):
        self._schedule()

    def open_panel(self):
        if not self.editor and self.folder and not self.session.server and not self.stopping:
            self._locked_widgets = [w for w,_,_ in self.parts.values() if hasattr(w,"_cover")]
            for widget in self._locked_widgets:
                widget.configure(takefocus=0)
            self.editor = PanelEditor(self)

    def _keyboard(self):
        if self.editor:
            return
        try:
            open_keyboard()
        except OSError:
            self.feedback.set("无法打开。可在本机按 Win + Ctrl + O 切换屏幕键盘。")

    def refresh(self):
        if self.session.server or self.stopping or self.editor:
            return
        ips = self.address_fn()
        self.menu.delete(0, "end")
        for value in ips:
            self.menu.add_command(label=value, command=lambda ip=value: self._choose(ip))
        self.combo.configure(state="normal" if ips else "disabled")
        if self.address.get() not in ips:
            self.address.set("")
        self.select()
        if not ips:
            self.feedback.set("未找到局域网地址，请检查电脑网络后刷新。")

    def select(self):
        ip = self.address.get()
        if not is_lan(ip):
            self.address.set("")
            self.folder = None
            self.pair_status.set("等待选择网卡")
            self.feedback.set("选择地址后才能建立配对。")
        else:
            try:
                self.folder = newest_pair(self.pair_root, ip)
            except OSError:
                self.folder = None
            self.pair_status.set("已有配对文件" if self.folder else "此地址尚未配对")
            self.feedback.set("手表与电脑需在同一局域网内。")
        self.pair_button.configure(text="更换配对" if self.folder else "生成配对",
                                   state="normal" if self.address.get() else "disabled")
        self.reveal_button.configure(state="normal" if self.folder else "disabled")
        self.main_button.configure(state="normal" if self.folder else "disabled")
        self.panel_button.configure(state="normal" if self.folder else "disabled", text="监控与快捷面板")

    def pair(self):
        ip = self.address.get()
        if self.stopping or self.session.server or self.editor or not is_lan(ip):
            return
        if self.folder and not messagebox.askokcancel(
                "更换手表配对", "更换后需要重新导入新的 desk-watch.json。旧配对文件会保留在电脑上，"
                "此界面将使用新的配对。", parent=self.root, default="cancel"):
            return
        try:
            new_pair(self.pair_root, ip, self.pair_factory)
        except (ValueError, OSError, RuntimeError):
            self.feedback.set("配对文件创建失败，请检查本机目录权限。")
            return
        self.select()
        self.feedback.set("配对已生成。只复制 desk-watch.json，勿复制私钥。")

    def reveal(self):
        if not self.folder or self.editor:
            return
        try:
            _reveal(self.folder / _FILES[0])
        except OSError:
            self.feedback.set("无法打开资源管理器，请检查本机配对文件。")

    def start(self, *, panel=None, screen=True):
        if self.stopping or self.session.server or not self.folder or (self.editor and not panel):
            return
        ip = self.address.get()
        if ip not in self.address_fn():
            self.refresh()
            self.feedback.set("网卡地址已变化，请重新选择。")
            return
        control = self.allow.get() if panel is None else False
        if control and not messagebox.askokcancel(
                "允许本次鼠标控制？", "本次共享期间，已配对的手表可在主显示器执行左键和右键点击。"
                "仅在信任这台手表时继续。停止后将恢复为仅观看。", parent=self.root, default="cancel"):
            return
        try:
            self.session.start(ip, self.folder, allow_control=control, screen=screen, panel=panel)
        except Exception:
            self.feedback.set("启动失败。请核对配对文件、网卡和端口 8756。")
            return
        for w in (self.combo, self.pair_button, self.refresh_button, self.reveal_button, self.check, self.panel_button):
            w.configure(state="disabled")
        self.main_button.configure(text="停止共享" if panel else "停止投屏", command=self.stop)
        if panel:
            self.allow.set(False)
            self.status.set("含桌面" if screen else "共享中")
            self.panel_button.configure(text="快捷键已授权" if panel.allow else "只读共享")
        else:
            self.status.set("允许点击" if control else "仅观看")
        self.counter.set("剩余 " + remaining(0))
        self.meter.set("等待手表连接")
        self.feedback.set("关闭窗口或在本窗口按 Esc 即可停止。")
        return True

    def stop(self, why="共享已停止，鼠标控制已关闭。"):
        if self.stopping:
            return
        server = self.session.revoke()
        if not server:
            if self.closing:
                self._destroy()
            return
        self.stopping = True
        self.allow.set(False)
        self._mode()
        self.status.set("正在停止")
        self.main_button.configure(state="disabled", text="正在停止…")

        def finish():
            try:
                server.stop()
            except Exception:
                self.events.put("停止连接时出现异常。已禁止采集及控制，请退出程序。")
            else:
                self.events.put(why)

        threading.Thread(target=finish, name="desk-watch-stop", daemon=True).start()

    def _tick(self):
        try:
            done = self.events.get_nowait()
        except queue.Empty:
            done = None
        if done:
            self.stopping = False
            if self.closing:
                self._destroy()
                return
            self.combo.configure(state="normal")
            self.refresh_button.configure(state="normal")
            self.check.configure(state="normal")
            self.status.set("未共享")
            self.main_button.configure(text="开始投屏", command=self.start)
            self.select()
            self.counter.set("单次最多 30 分钟")
            self.meter.set("尚未开始")
            self.feedback.set(done)
        if self.session.server:
            try:
                stats = self.session.snapshot()
                if not stats["active"]:
                    self.stop("已到 30 分钟，本次共享结束。" if stats["seconds"] >= MAX_SECONDS
                              else "连接已停止，请检查电脑和手表。")
                else:
                    frames, clicks = stats["frames"], stats["clicks"]
                    if self.session.panel:
                        self.meter.set(f"查询 {stats.get('reads',0):,} 次   快捷键 {stats.get('presses',0):,} 次"
                                       + (f"   {frames:,} 帧" if self.session.sharing_screen else ""))
                    elif stats.get("connected", bool(frames)):
                        self.meter.set(f"已发送 {frames:,} 帧　点击 {clicks:,} 次")
                    else:
                        self.meter.set("手表已断开，等待重连" if frames else "等待手表连接")
                    self.counter.set("剩余 " + remaining(stats["seconds"]))
                    self.feedback.set(stats.get("error") or "关闭窗口或在本窗口按 Esc 即可停止。")
            except Exception:
                self.stop("连接异常，共享已停止。")
        self.timer = self.root.after(250, self._tick)

    def close(self):
        self.closing = True
        self.stop()

    def _destroy(self):
        if self.timer:
            self.root.after_cancel(self.timer)
            self.timer = None
        if self.render_job is not None:
            self.root.after_cancel(self.render_job)
        self.root.destroy()


def self_test():
    """No device, private state, screen reading, input or listening socket."""
    from io import BytesIO
    from PIL import Image
    from bridge import MAX_JPEG, PORT, SESSION
    from windows_source import Screen, render, encode_jpeg, viewport
    if PORT != 8756 or SESSION != MAX_SECONDS:
        raise RuntimeError("投屏协议版本不匹配")
    sample = Image.new("RGB", (1280, 720), "#173552")
    mapping = viewport(Screen(*sample.size), 200, 6500, 3500)
    data = encode_jpeg(render(sample, mapping, (790, 235)))
    with Image.open(BytesIO(data)) as jpeg:
        jpeg.load()
        if jpeg.size != (480, 272) or len(data) > MAX_JPEG:
            raise RuntimeError("画面自检失败")
    root = tk.Tk()
    root.withdraw()
    try:
        app = Desktop(root, Path("."), None, None, address_fn=lambda: [])
        root.update_idletasks()
        if app.session.server or app.allow.get() or app.address.get():
            raise RuntimeError("窗口状态自检失败")
        root.after_cancel(app.timer)
    finally:
        root.destroy()


def main():
    if sys.platform != "win32":
        raise SystemExit("请在 Windows 的图形桌面中运行。")
    enable_dpi_awareness()
    if sys.argv[1:] == ["--self-test"]:
        self_test()
        return
    if sys.argv[1:] == ["--self-test-voice"]:
        from desk_voice import Speech
        source = Speech()
        code, pcm = source.speak("星野，早上好。".encode("utf8"), lambda: True)
        if code != 200 or len(pcm) < 6400 or not any(pcm):
            raise SystemExit(2)
        return
    from bridge import create_pairing, Serve
    root = tk.Tk()
    private_dir = Path(os.environ["LOCALAPPDATA"]) / "Hosino" / "DeskWatch"
    app = Desktop(root, private_dir, create_pairing, Serve)
    try:
        root.mainloop()
    finally:
        server = app.session.revoke()
        if server:
            server.stop()


if __name__ == "__main__":
    main()
