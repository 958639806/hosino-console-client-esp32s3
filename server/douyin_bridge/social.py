"""Per-installation bookmarks and history. Never write to the upstream account."""
import json
import os
from pathlib import Path
import re
import tempfile
import threading


_LIMIT = {"saved": 80, "history": 120}
_ID = re.compile(r"[1-9][0-9]{18}")
# One process serves one paired device. Reread under the same lock so overlapping
# requests and multiple Library handles in this process cannot lose updates.
_LOCK = threading.Lock()
_PRIVATE = re.compile(
    r"(?i)(?:[a-z][a-z0-9+.-]*://|//|www\.)\S+"
    r"|(?:\b(?:authorization|cookie|bearer|(?:access_|device_)?token|password|signature|api_key)\b"
    r"\s*[:=]?\s*)\S+|[A-Za-z0-9_-]{32,}"
)


def _public_text(text, length):
    if not isinstance(text, str):
        return ""
    text = text.encode("utf-8", "replace").decode()
    return " ".join(_PRIVATE.sub(" ", text).split())[:length]


def _item(value):
    uid = value.get("id") if isinstance(value, dict) else None
    if not isinstance(uid, str) or not _ID.fullmatch(uid):
        raise ValueError("invalid video id")
    ms = value.get("ms")
    likes = str(value.get("likes", "0"))
    return {
        "id": uid,
        "title": _public_text(value.get("title"), 120),
        "author": _public_text(value.get("author"), 40),
        "ms": ms if type(ms) is int and 0 <= ms <= 86_400_000 else 0,
        "likes": likes if re.fullmatch(r"[0-9]{1,12}", likes) else "0",
    }


class Library:
    def __init__(self, state_dir: Path):
        directory = Path(state_dir)
        directory.mkdir(parents=True, exist_ok=True, mode=0o700)
        self.path = directory / "library.json"

    def _load(self):
        if self.path.is_symlink():
            raise ValueError("invalid library file")
        try:
            with self.path.open("rb") as file:
                raw = file.read(256 * 1024 + 1)
        except FileNotFoundError:
            return {tab: [] for tab in _LIMIT}
        if len(raw) > 256 * 1024:
            raise ValueError("library too large")
        data = json.loads(raw)
        if not isinstance(data, dict) or not all(isinstance(data.get(tab), list) for tab in _LIMIT):
            raise ValueError("invalid library")
        result = {}
        for tab, limit in _LIMIT.items():
            unique = {}
            for row in data[tab]:
                item = _item(row)
                unique.setdefault(item["id"], item)
                if len(unique) == limit:
                    break
            result[tab] = list(unique.values())
        return result

    def _write(self, data):
        file = tempfile.NamedTemporaryFile(dir=self.path.parent, prefix=".library-", suffix=".tmp",
                                           mode="w", encoding="utf-8", delete=False)
        try:
            with file:
                json.dump(data, file, ensure_ascii=False, separators=(",", ":"))
                file.flush()
                os.fsync(file.fileno())
            os.replace(file.name, self.path)
        finally:
            Path(file.name).unlink(missing_ok=True)

    def _update(self, tab, item, keep):
        row = _item(item)
        with _LOCK:
            data = self._load()
            rows = [old for old in data[tab] if old["id"] != row["id"]]
            if keep:
                rows.insert(0, row)
            rows = rows[:_LIMIT[tab]]
            if rows != data[tab]:
                data[tab] = rows
                self._write(data)

    def mark(self, item, saved: bool) -> bool:
        if type(saved) is not bool:
            raise ValueError("saved must be a boolean")
        self._update("saved", item, saved)
        return saved

    def seen(self, item) -> None:
        self._update("history", item, True)

    def is_saved(self, uid) -> bool:
        return any(item["id"] == uid for item in self.list("saved"))

    def list(self, tab) -> list[dict]:
        if tab not in _LIMIT:
            raise ValueError("invalid library tab")
        with _LOCK:
            return self._load()[tab]

    def clear_history(self) -> None:
        with _LOCK:
            data = self._load()
            if data["history"]:
                data["history"] = []
                self._write(data)
