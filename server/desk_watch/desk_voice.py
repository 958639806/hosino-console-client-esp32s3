"""Offline, opt-in voice rendering with an embedded local Windows helper."""
from __future__ import annotations

from pathlib import Path
import subprocess
import sys
import threading

MAX_PCM = 960000


def decode_text(raw):
    if type(raw) is not bytes or not 1 <= len(raw) <= 512:
        raise ValueError()
    text = raw.decode("utf8")
    if not text.strip() or any(ord(ch) < 32 and ch not in "\n\r\t" for ch in text):
        raise ValueError()
    return raw


class Speech:
    def __init__(self, executable=None):
        base = Path(getattr(sys, "_MEIPASS", Path(__file__).resolve().parent))
        self.executable = Path(executable) if executable else base / "DeskVoice.exe"
        self.gate = threading.Lock()
        self.active = None
        self.halt = threading.Event()

    def stop(self):
        self.halt.set()
        with self.gate:
            if self.active is not None:
                try:
                    self.active.kill()
                except OSError:
                    pass

    def speak(self, text, live):
        packet = decode_text(text)
        with self.gate:
            if self.halt.is_set() or not live():
                return 403, b""
            if self.active is not None:
                return 503, b""
            if sys.platform != "win32" or not self.executable.is_file() or self.executable.is_symlink():
                return 503, b""
            try:
                child = subprocess.Popen([str(self.executable)], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                         stderr=subprocess.DEVNULL, shell=False, close_fds=True,
                                         creationflags=subprocess.CREATE_NO_WINDOW)
            except OSError:
                return 503, b""
            self.active = child
        try:
            try:
                pcm, _ = child.communicate(packet, timeout=9)
            except (OSError, subprocess.TimeoutExpired):
                child.kill()
                child.communicate()
                return 503, b""
            if self.halt.is_set() or not live():
                return 403, b""
            if child.returncode or not 0 < len(pcm) <= MAX_PCM or len(pcm) % 2 or pcm[:4] == b"RIFF":
                return 503, b""
            return 200, pcm
        finally:
            with self.gate:
                self.active = None
