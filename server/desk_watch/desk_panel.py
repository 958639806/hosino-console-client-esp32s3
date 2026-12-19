"""Opt-in metrics and a local allowlist of shortcuts for star-watch buttons."""
from __future__ import annotations

import ctypes as c
from ctypes import wintypes as w
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import secrets
import subprocess
import sys
import threading
import time

from desk_metrics import Monitor
from desk_voice import Speech


ICONS = dict(zip(
    "play pause prev next mute volup voldown stop mic camera video record screen home left right up down "
    "folder browser calc music monitor star light keyboard refresh copy check empty".split(),
    "播放 暂停 上一首 下一首 静音 音量加 音量减 停止 麦克风 相机 视频 录制 屏幕 首页 向左 向右 向上 向下 "
    "文件夹 浏览器 计算器 音乐 监控 星星 亮度 键盘 刷新 复制 对勾 空白".split()))
PAGES = ("影音", "办公", "桌面与直播")


@dataclass(frozen=True)
class Preset:
    label: str
    name: str
    icon: str
    keys: tuple = ()


PRESETS = {
    "prev": Preset("媒体 · 上一首", "上一首", "prev", (0xb1,)),
    "play": Preset("媒体 · 播放或暂停", "播放暂停", "play", (0xb3,)),
    "next": Preset("媒体 · 下一首", "下一首", "next", (0xb0,)),
    "vol_down": Preset("媒体 · 音量减", "音量减", "voldown", (0xae,)),
    "mute": Preset("媒体 · 系统静音切换", "静音", "mute", (0xad,)),
    "vol_up": Preset("媒体 · 音量加", "音量加", "volup", (0xaf,)),
    "stop": Preset("媒体 · 停止播放", "停止", "stop", (0xb2,)),
    "music": Preset("媒体 · 启动默认播放器", "音乐", "music", (0xb5,)),
    "calc": Preset("桌面 · 计算器", "计算器", "calc", (0xb7,)),
    "page_up": Preset("办公 · 上一页", "上一页", "left", (0x21,)),
    "slides": Preset("办公 · 开始放映 F5", "开始放映", "screen", (0x74,)),
    "page_down": Preset("办公 · 下一页", "下一页", "right", (0x22,)),
    "home": Preset("办公 · 跳到首页", "首页", "home", (0x24,)),
    "up": Preset("办公 · 向上", "向上", "up", (0x26,)),
    "end": Preset("办公 · 跳到末页", "末页", "down", (0x23,)),
    "back": Preset("浏览器 · 后退", "后退", "left", (0xa6,)),
    "down": Preset("办公 · 向下", "向下", "down", (0x28,)),
    "forward": Preset("浏览器 · 前进", "前进", "right", (0xa7,)),
    "folder": Preset("桌面 · 资源管理器", "我的电脑", "folder", (0x5b, 0x45)),
    "browser": Preset("浏览器 · 主页", "浏览器", "browser", (0xac,)),
    "tasks": Preset("桌面 · 任务管理器", "任务管理", "monitor", (0x11, 0x10, 0x1b)),
    "desktop": Preset("桌面 · 显示桌面", "显示桌面", "home", (0x5b, 0x44)),
    "switch": Preset("桌面 · 切换窗口", "切换窗口", "screen", (0x12, 0x09)),
    "obs_mic": Preset("OBS · 麦克风 F13", "切换静音", "mic", (0x7c,)),
    "obs_scene": Preset("OBS · 切换场景 F14", "直播场景", "video", (0x7d,)),
    "obs_pause": Preset("OBS · 暂停录制 F15", "暂停录制", "pause", (0x7e,)),
    "obs_record": Preset("OBS · 录制切换 F16", "录制开关", "record", (0x7f,)),
    "left": Preset("办公 · 左方向键", "向左", "left", (0x25,)),
    "right": Preset("办公 · 右方向键", "向右", "right", (0x27,)),
    "refresh": Preset("浏览器 · 刷新", "刷新", "refresh", (0xa8,)),
    "empty": Preset("不分配动作", "", "empty"),
}


def preset(key):
    entry = PRESETS[key]
    return dict(action=key, name=entry.name, icon=entry.icon)


def action_tag(action):
    raw = hashlib.sha256(action.encode("ascii")).digest()[:4]
    return (int.from_bytes(raw, "big") & 0x7fffffff) or 1


def defaults():
    return [preset(key) for key in list(PRESETS)[:27]]


# The PC editor alone can bind a pre-defined Windows application. Profiles
# store opaque action IDs, never filesystem paths, shell text, or arguments.
APPS = {
    "app_notes": ("记事本", "keyboard", ((0x25, "notepad.exe"),)),
    "app_paint": ("画图", "star", ((0x25, "mspaint.exe"),)),
    "app_edge": ("Edge", "browser", ((0x2a, r"Microsoft\Edge\Application\msedge.exe"),
                                    (0x26, r"Microsoft\Edge\Application\msedge.exe"))),
    "app_vlc": ("VLC", "video", ((0x26, r"VideoLAN\VLC\vlc.exe"), (0x2a, r"VideoLAN\VLC\vlc.exe"))),
    "app_obs": ("OBS", "record", ((0x26, r"obs-studio\bin\64bit\obs64.exe"),)),
}
for action, (title, symbol, _) in APPS.items():
    PRESETS[action] = Preset("打开应用 · " + title, title, symbol)


def local_app(action):
    if sys.platform != "win32" or action not in APPS:
        return None
    shell = c.WinDLL("shell32.dll", winmode=0x800)
    if shell.IsUserAnAdmin():
        return None
    for csidl, relative in APPS[action][2]:
        root = c.create_unicode_buffer(260)
        if shell.SHGetFolderPathW(None, csidl, None, 0, root):
            continue
        folder = Path(root.value)
        if not folder.is_absolute() or len(folder.drive) != 2 or folder.drive[1] != ":":
            continue
        exe = folder / relative
        try:
            if (exe.is_file() and exe.resolve(strict=True) == exe
                    and not any(getattr(p.stat(follow_symlinks=False), "st_file_attributes", 0) & 0x400
                                for p in (exe, *exe.parents))):
                return exe
        except OSError:
            continue
    return None


def open_local_app(action):
    exe = local_app(action)
    if exe is None:
        return False
    subprocess.Popen([str(exe)], cwd=str(exe.parent), shell=False, close_fds=True,
                     stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return True


TEMPLATES = {
    "经典九宫格": (),
    "影音优先": ("prev", "play", "next", "vol_down", "mute", "vol_up", "music", "stop", "switch"),
    "会议演示": ("home", "slides", "end", "page_up", "switch", "page_down", "vol_down", "mute", "vol_up"),
    "直播助手": ("obs_mic", "obs_scene", "obs_pause", "prev", "play", "next", "vol_down", "mute", "vol_up"),
}
MAX_PROFILES = 16
DEFAULT_PROFILE = "我的面板"


def template(name):
    keys = defaults()
    order = TEMPLATES[name]
    if order:
        remaining = [item for item in keys if item["action"] not in order]
        keys = [preset(k) for k in order] + remaining
    return check_layout(keys)


def profile_name(name):
    if (type(name) is not str or not re.fullmatch(r"[\u3400-\u9fffA-Za-z0-9 _+\-]{1,10}", name)
            or name != name.strip() or not name):
        raise ValueError("方案名限 1 至 10 个汉字、字母、数字或 + - _")
    return name


def check_layout(keys):
    if type(keys) is not list or len(keys) != 27:
        raise ValueError("需要三页各九个按键")
    result = []
    for item in keys:
        if type(item) is not dict or set(item) != {"action", "name", "icon"}:
            raise ValueError("无效按键配置")
        key, name, icon = item["action"], item["name"], item["icon"]
        if (not all(type(v) is str for v in (key, name, icon))
                or key not in PRESETS or icon not in ICONS):
            raise ValueError("未知动作或图标")
        if key == "empty":
            result.append(preset(key))
            continue
        if not re.fullmatch(r"[\u3400-\u9fffA-Za-z0-9 _+\-]{1,6}", name) or not name.strip():
            raise ValueError("按键名称限 1 至 6 个汉字、字母、数字或 + - _")
        if icon == "empty":
            raise ValueError("请为此按键选择图标")
        result.append(dict(action=key, name=name.strip(), icon=icon))
    return result


def layout_file(base):
    root = Path(base)
    file = root / "panel-layout.json"
    for item in (root, file):
        if item.is_symlink() or getattr(item, "is_junction", lambda: False)():
            raise OSError("无效的按键配置位置")
    return file


def validate_profiles(doc):
    if (type(doc) is not dict or set(doc) != {"version", "active", "profiles"}
            or type(doc["version"]) is not int or doc["version"] != 2
            or type(doc["profiles"]) is not dict or not 1 <= len(doc["profiles"]) <= MAX_PROFILES):
        raise ValueError("方案文件无效，最多保存 16 份")
    current = profile_name(doc["active"])
    entries = {profile_name(k): check_layout(v) for k, v in doc["profiles"].items()}
    if current not in entries:
        raise ValueError("未找到当前方案")
    return current, entries


def load_profiles(base):
    path = layout_file(base)
    try:
        with path.open("rb") as f:
            data = f.read(65537)
    except FileNotFoundError:
        return DEFAULT_PROFILE, {DEFAULT_PROFILE: defaults()}
    if len(data) > 65536:
        raise ValueError("配置文件过大")
    doc = json.loads(data)
    if isinstance(doc, list):
        return DEFAULT_PROFILE, {DEFAULT_PROFILE: check_layout(doc)}
    return validate_profiles(doc)


def save_profiles(base, current, profiles):
    path = layout_file(base)
    current, profiles = validate_profiles({"version": 2, "active": current, "profiles": profiles})
    packet = json.dumps(dict(version=2, active=current, profiles=profiles),
                        ensure_ascii=False, separators=(",", ":")).encode("utf8")
    if len(packet) > 65536:
        raise ValueError("配置文件过大")
    path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    tmp = path.with_name("panel-" + secrets.token_hex(12) + ".tmp")
    try:
        with tmp.open("xb") as f:
            f.write(packet)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, path)
    finally:
        tmp.unlink(missing_ok=True)


def load_layout(base):
    current, profiles = load_profiles(base)
    return profiles[current]


def save_layout(base, keys):
    current, profiles = load_profiles(base)
    profiles[current] = keys
    save_profiles(base, current, profiles)


class KeyInput(c.Structure):
    _fields_ = [("key", w.WORD), ("scan", w.WORD), ("flags", w.DWORD), ("time", w.DWORD),
                ("extra", c.c_size_t)]


class Events(c.Union):
    # Include full MOUSEINPUT size for the native INPUT union.
    _fields_ = [("keyboard", KeyInput), ("unused", c.c_byte * (32 if c.sizeof(c.c_void_p) == 8 else 24))]


class Input(c.Structure):
    _fields_ = [("kind", w.DWORD), ("event", Events)]


def send_key(action):
    if action in APPS:
        return open_local_app(action)
    keys = PRESETS[action].keys
    if not keys:
        return False
    user = c.WinDLL("user32.dll", winmode=0x800)
    user.GetForegroundWindow.restype = w.HWND
    user.GetWindowThreadProcessId.argtypes = [w.HWND, c.POINTER(w.DWORD)]
    user.GetAsyncKeyState.restype = c.c_short
    user.SendInput.argtypes = [w.UINT, c.POINTER(Input), c.c_int]
    user.SendInput.restype = w.UINT
    foreground, pid = user.GetForegroundWindow(), w.DWORD()
    if not foreground or not user.GetWindowThreadProcessId(foreground, c.byref(pid)):
        return False
    if pid.value == os.getpid() and action in ("page_up", "page_down", "slides", "home", "up",
                                              "end", "down", "left", "right"):
        return False
    # Ignore a press while a local modifier is held. This avoids combinations
    # the local operator did not choose. No typing, command or process API.
    if any(user.GetAsyncKeyState(key) & 0x8000 for key in (0x10, 0x11, 0x12, 0x5b, 0x5c)):
        return False
    batch = (Input * (2*len(keys)))()
    for i, vk in enumerate(keys + keys[::-1]):
        extended = 0x21 <= vk <= 0x28 or 0xa6 <= vk <= 0xb7 or vk == 0x5b
        batch[i].kind = 1
        batch[i].event.keyboard = KeyInput(vk, 0, int(extended) | (2 if i >= len(keys) else 0), 0, 0)
    sent = user.SendInput(len(batch), batch, c.sizeof(Input))
    if 0 < sent < len(batch):
        # Release only keys previously inserted as down events, never replay.
        held = min(sent, len(batch)-sent)
        release = (Input * held)(*batch[-held:])
        user.SendInput(held, release, c.sizeof(Input))
    return sent == len(batch)


def decode_panel(raw):
    def unique(items):
        doc = dict(items)
        if len(doc) != len(items):
            raise ValueError()
        return doc
    value = json.loads(raw.decode("utf8"), object_pairs_hook=unique)
    if type(value) is not dict:
        raise ValueError()
    if value.get("op") in ("layout", "stats") and len(value) == 1:
        return value
    if (value.get("op") != "press" or set(value) != {"op", "page", "slot", "rev", "id"}
            or type(value["id"]) is not str or not re.fullmatch(r"[0-9a-f]{16}", value["id"])):
        raise ValueError()
    for name, lo, hi in (("page", 0, 2), ("slot", 0, 8), ("rev", 1, 2147483647)):
        if type(value[name]) is not int or not lo <= value[name] <= hi:
            raise ValueError()
    return value


class Panel:
    """An immutable layout and fresh session revision prevent stale shortcuts."""
    def __init__(self, address, *, metrics=False, layout=None, allow_keys=False, monitor_factory=Monitor,
                 sender=send_key, clock=time.monotonic, speech=False):
        self.monitor = monitor_factory(address) if metrics is True else None
        self.keys = check_layout(layout) if layout is not None else None
        self.allow = self.keys is not None and allow_keys is True
        self.voice = Speech() if speech is True else None
        self.revision = secrets.randbelow(2147483647) + 1
        self.clock, self.sender = clock, sender
        self.lock = threading.Lock()
        self.stopped = threading.Event()
        self._last = float("-inf")
        self._seen = {}
        self.presses = self.reads = 0

    def start(self):
        if self.monitor:
            self.monitor.start()

    def stop(self):
        self.stopped.set()
        if self.voice:
            self.voice.stop()
        if self.monitor:
            self.monitor.stop()

    def handle(self, data, live):
        if self.stopped.is_set() or not live():
            return 403, None
        if data["op"] == "stats":
            if not self.monitor:
                return 403, None
            self.reads += 1
            return 200, self.monitor.snapshot()
        if self.keys is None:
            return 403, None
        if data["op"] == "layout":
            self.reads += 1
            return 200, dict(rev=self.revision, enabled=self.allow,
                             keys=[dict(name=k["name"], icon=k["icon"], tag=action_tag(k["action"]))
                                   for k in self.keys])
        if not self.allow:
            return 403, None
        with self.lock:
            if self.stopped.is_set() or not live():
                return 403, None
            if data["rev"] != self.revision:
                return 409, None
            index = data["page"]*9 + data["slot"]
            action = self.keys[index]["action"]
            if action == "empty":
                return 422, None
            token = data["id"]
            if token in self._seen:
                slot, code = self._seen[token]
                if index != slot:
                    return 409, None
                return (200, {"ok": True}) if code == 200 else (code, None)
            now = self.clock()
            if now-self._last < .135 or len(self._seen) >= 14000:
                return 429, None
            self._last = now
            try:
                ok = self.sender(action) is True
            except Exception:
                ok = False
            self._seen[token] = (index, 200 if ok else 503)
            if ok:
                self.presses += 1
                return 200, {"ok": True}
            return 503, None
