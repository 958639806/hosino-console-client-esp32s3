"""Primary display capture and matching click geometry for the watch.

No capture, hooks or desktop input are installed at import. The visible PC
application creates a source only for the lifetime of a user-started session.
The bridge authenticates requests and owns the transmitted frame identifiers.
"""
from __future__ import annotations

from contextlib import contextmanager
import ctypes as ct
from ctypes import wintypes as wt
from dataclasses import dataclass, field
from io import BytesIO
import os
import sys
import threading
import time

from PIL import Image, ImageDraw, ImageGrab

WIDTH, HEIGHT = 480, 272
MAX_JPEG = 96 * 1024 - 12
MAX_SECONDS = 1800


class CaptureUnavailable(RuntimeError):
    """Deliberately excludes desktop contents and window names."""


@dataclass(frozen=True)
class Screen:
    width: int
    height: int
    identity: str = "primary"
    dpi: int = 96


@dataclass(frozen=True)
class FrameMap:
    screen: Screen
    source: tuple[int, int, int, int]  # left, top, width, height
    display: tuple[int, int, int, int]
    owner: object = field(default=None, repr=False)

    def desktop_point(self, x: int, y: int) -> tuple[int, int] | None:
        if type(x) is not int or type(y) is not int:
            return None
        ox, oy, w, h = self.display
        if not (ox <= x < ox + w and oy <= y < oy + h):
            return None
        left, top, sw, sh = self.source
        return left + _map(x - ox, w, sw), top + _map(y - oy, h, sh)

    def cursor_point(self, x: int, y: int) -> tuple[int, int] | None:
        left, top, sw, sh = self.source
        if not (left <= x < left + sw and top <= y < top + sh):
            return None
        ox, oy, w, h = self.display
        return ox + _map(x - left, sw, w), oy + _map(y - top, sh, h)


def _map(n: int, src: int, dst: int) -> int:
    # Match the outermost pixels so even a maximized window's corner can be
    # reached. Work in physical primary-display pixels for both directions.
    if src <= 1:
        return (dst - 1) // 2
    return (n * (dst - 1) + (src - 1) // 2) // (src - 1)


def viewport(screen: Screen, z: int, cx: int, cy: int, owner=None) -> FrameMap:
    if not (type(z) is type(cx) is type(cy) is int and
            100 <= z <= 400 and 0 <= cx <= 10000 and 0 <= cy <= 10000):
        raise ValueError("invalid viewport")
    w, h = screen.width, screen.height
    if not (1 <= w <= 32768 and 1 <= h <= 32768):
        raise CaptureUnavailable("当前显示器不可用")
    scale = min(WIDTH / w, HEIGHT / h) * z / 100.0
    sw = min(w, max(1, round(WIDTH / scale)))
    sh = min(h, max(1, round(HEIGHT / scale)))
    left = min(w - sw, max(0, round(w * cx / 10000.0 - sw / 2)))
    top = min(h - sh, max(0, round(h * cy / 10000.0 - sh / 2)))
    dw = min(WIDTH, max(1, round(w * scale)))
    dh = min(HEIGHT, max(1, round(h * scale)))
    return FrameMap(screen, (left, top, sw, sh),
                    ((WIDTH - dw) // 2, (HEIGHT - dh) // 2, dw, dh), owner)


def render(frame: Image.Image, mapping: FrameMap, cursor=None) -> Image.Image:
    if frame.size != (mapping.screen.width, mapping.screen.height):
        raise CaptureUnavailable("显示器已变化，请重连")
    x, y, w, h = mapping.source
    ox, oy, dw, dh = mapping.display
    picture = frame.resize((dw, dh), resample=Image.Resampling.BILINEAR,
                           box=(x, y, x + w, y + h), reducing_gap=2.0)
    if cursor is not None:
        target = mapping.cursor_point(*cursor)
        if target is not None:
            # Draw into the picture before padding. A clipped pointer at the
            # edge must not suggest that the letterbox accepts input.
            px, py = target[0] - ox, target[1] - oy
            points = [(px + a, py + b) for a, b in
                      ((0, 0), (0, 14), (4, 10), (7, 16), (10, 14),
                       (7, 9), (13, 9))]
            ImageDraw.Draw(picture).polygon(points, fill="white", outline="black")
    if (dw, dh) == (WIDTH, HEIGHT) and picture.mode == "RGB":
        return picture
    canvas = Image.new("RGB", (WIDTH, HEIGHT), "black")
    canvas.paste(picture, (ox, oy))
    return canvas


def encode_jpeg(frame: Image.Image) -> bytes:
    if frame.size != (WIDTH, HEIGHT) or frame.mode != "RGB":
        raise ValueError("expected a 480 by 272 RGB frame")
    for quality in (75, 63, 50, 37, 24, 12):
        dst = BytesIO()
        frame.save(dst, "JPEG", quality=quality, progressive=False,
                   optimize=False, subsampling=2)
        if dst.tell() <= MAX_JPEG:
            return dst.getvalue()
    raise CaptureUnavailable("画面过大，请重试")


def enable_dpi_awareness():
    """Run before creating Tk widgets. Each capture thread also sets its DPI."""
    if sys.platform == "win32":
        user = ct.WinDLL("user32", use_last_error=True)
        try:
            user.SetProcessDpiAwarenessContext(ct.c_void_p(-4))
        except AttributeError:
            user.SetProcessDPIAware()


class _CursorInfo(ct.Structure):
    _fields_ = [("cbSize", wt.DWORD), ("flags", wt.DWORD),
                ("hCursor", wt.HANDLE), ("ptScreenPos", wt.POINT)]


class _Mouse(ct.Structure):
    _fields_ = [("dx", wt.LONG), ("dy", wt.LONG), ("mouseData", wt.DWORD),
                ("dwFlags", wt.DWORD), ("time", wt.DWORD), ("extra", ct.c_size_t)]


class _MouseInput(ct.Structure):
    # MOUSEINPUT is the largest INPUT union member on both Windows ABIs.
    _fields_ = [("kind", wt.DWORD), ("mouse", _Mouse)]


class _Desktop:
    def __init__(self):
        if sys.platform != "win32":
            raise CaptureUnavailable("需要 Windows 桌面")
        self.user = ct.WinDLL("user32", use_last_error=True)
        self.user.GetSystemMetrics.argtypes = [ct.c_int]
        self.user.GetCursorInfo.argtypes = [ct.POINTER(_CursorInfo)]
        self.user.MonitorFromPoint.argtypes = [wt.POINT, wt.DWORD]
        self.user.MonitorFromPoint.restype = wt.HANDLE
        self.user.WindowFromPoint.argtypes = [wt.POINT]
        self.user.WindowFromPoint.restype = wt.HWND
        self.user.GetWindowThreadProcessId.argtypes = [wt.HWND, ct.POINTER(wt.DWORD)]
        self.user.SendInput.argtypes = [wt.UINT, ct.POINTER(_MouseInput), ct.c_int]
        self.user.SendInput.restype = wt.UINT
        self._dpi = getattr(self.user, "SetThreadDpiAwarenessContext", None)
        if self._dpi is not None:
            self._dpi.argtypes = [ct.c_void_p]
            self._dpi.restype = ct.c_void_p

    @contextmanager
    def physical_pixels(self):
        previous = self._dpi(-4) if self._dpi is not None else None
        try:
            yield
        finally:
            if previous:
                self._dpi(previous)

    def screen(self):
        with self.physical_pixels():
            monitor = self.user.MonitorFromPoint(wt.POINT(0, 0), 1)
            if not monitor:
                raise CaptureUnavailable("主显示器未就绪")
            get_dpi = getattr(self.user, "GetDpiForSystem", None)
            return Screen(self.user.GetSystemMetrics(0), self.user.GetSystemMetrics(1),
                          str(monitor), get_dpi() if get_dpi else 96)

    def grab(self):
        with self.physical_pixels():
            return ImageGrab.grab(all_screens=False)

    def cursor(self):
        with self.physical_pixels():
            ci = _CursorInfo()
            ci.cbSize = ct.sizeof(ci)
            if self.user.GetCursorInfo(ct.byref(ci)) and ci.flags == 1:
                return ci.ptScreenPos.x, ci.ptScreenPos.y
            return None

    def click(self, x: int, y: int, right: bool, screen: Screen):
        with self.physical_pixels():
            if self.screen() != screen:
                return False
            # Source and consent UI share a process. A remote tap on its
            # window, including the pairing and keyboard buttons, is inert.
            window = self.user.WindowFromPoint(wt.POINT(x, y))
            pid = wt.DWORD()
            if (not window or not self.user.GetWindowThreadProcessId(window, ct.byref(pid))
                    or pid.value == os.getpid()):
                return False
            # One atomic mouse move/down/up batch on the primary monitor.
            # The bridge never accepts arbitrary virtual-key or command input.
            xabs = ((2 * x + 1) * 32768) // screen.width
            yabs = ((2 * y + 1) * 32768) // screen.height
            down, up = (8, 16) if right else (2, 4)
            batch = (_MouseInput * 3)(
                _MouseInput(0, _Mouse(xabs, yabs, 0, 0x8001, 0, 0)),
                _MouseInput(0, _Mouse(0, 0, 0, down, 0, 0)),
                _MouseInput(0, _Mouse(0, 0, 0, up, 0, 0)))
            return self.user.SendInput(3, batch, ct.sizeof(_MouseInput)) == 3


class WindowsSource:
    """One consent window, with independent read-only and expiry checks."""
    def __init__(self, *, allow_control=False, desktop=None, clock=time.monotonic):
        self._desktop = _Desktop() if desktop is None else desktop
        self._allow_control = allow_control is True
        self._clock = clock
        self._end = clock() + MAX_SECONDS
        self._gate = threading.Lock()
        self._stopped = threading.Event()
        self._owner = object()

    def _live(self):
        return not self._stopped.is_set() and self._clock() < self._end

    def capture(self, z: int, cx: int, cy: int) -> tuple[bytes, FrameMap]:
        if not self._live():
            raise CaptureUnavailable("投屏已结束")
        screen = self._desktop.screen()
        mapping = viewport(screen, z, cx, cy, self._owner)
        try:
            image = self._desktop.grab()
            cursor = self._desktop.cursor()
            if screen != self._desktop.screen():
                raise CaptureUnavailable("主显示器已变更")
            jpeg = encode_jpeg(render(image, mapping, cursor))
        except OSError as exc:
            raise CaptureUnavailable("桌面暂时无法读取") from exc
        if not self._live():
            raise CaptureUnavailable("投屏已结束")
        return jpeg, mapping

    def click(self, mapping: FrameMap, x: int, y: int, right: bool) -> bool:
        if (not self._allow_control or type(right) is not bool or
                not isinstance(mapping, FrameMap) or mapping.owner is not self._owner):
            return False
        point = mapping.desktop_point(x, y)
        if point is None:
            return False
        with self._gate:
            try:
                if not self._live() or mapping.screen != self._desktop.screen() or not self._live():
                    return False
                return bool(self._desktop.click(*point, right, mapping.screen))
            except (OSError, CaptureUnavailable):
                return False

    def stop(self):
        self._stopped.set()
        with self._gate:
            self._allow_control = False
