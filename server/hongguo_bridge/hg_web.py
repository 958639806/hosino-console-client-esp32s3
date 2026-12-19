"""Optional hongguo-web directory. Catalogue identities are never playback grants."""
from __future__ import annotations

from collections import OrderedDict
from dataclasses import dataclass
import json
import os
from pathlib import Path
import shutil
import subprocess
import threading
import time

from mobile import Check, Index
from source import MAX_EPISODES, SID, SourceError, _allowed, _plain


@dataclass(frozen=True)
class Listing:
    number: int
    remote_id: str
    # May ask the separate media provider to check this item, not play it.
    eligible = True


class WebIndex(Index):
    provider = "hongguo-web"


def _require(test):
    if not test:
        raise SourceError("unavailable")


def _directory(sid, data):
    _require(isinstance(data, dict) and data.get("status") == "ready" and data.get("series_id") == sid)
    rows, total = data.get("items"), data.get("total")
    title = _plain(data.get("title"), 84)
    _require(title and type(total) is int and 1 <= total <= MAX_EPISODES
             and isinstance(rows, list) and 0 < len(rows) <= total)
    entries, seen = {}, set()
    for row in rows:
        _require(isinstance(row, dict) and row.keys() == {"number", "episode_id", "duration_ms"})
        n, eid, ms = row["number"], row["episode_id"], row["duration_ms"]
        _require(type(n) is int and 1 <= n <= total and n not in entries
                 and isinstance(eid, str) and SID.fullmatch(eid) and eid not in seen
                 and type(ms) is int and 0 <= ms <= 2147483647)
        entries[n] = Listing(n, eid)
        seen.add(eid)
    return WebIndex(sid, title, total, tuple(entries[n] for n in sorted(entries)))


def _cards(data, limit):
    _require(isinstance(data, dict) and data.get("status") == "ready")
    rows = data.get("items")
    _require(isinstance(rows, list) and len(rows) <= limit)
    cards = {}
    for row in rows:
        _require(isinstance(row, dict))
        sid, total = row.get("id"), row.get("total")
        title, cover = _plain(row.get("title"), 84), row.get("cover")
        _require(isinstance(sid, str) and SID.fullmatch(sid) and sid not in cards and title
                 and type(total) is int and 0 <= total <= MAX_EPISODES)
        cards[sid] = dict(id=sid, title=title, total=total, author=_plain(row.get("author"), 64),
                          intro=_plain(row.get("intro"), 240), cover=cover if _allowed(cover, "image") else "")
    return tuple(cards.values())


def _has_headroom():
    # A cold Node query peaked at 83 MiB in the isolated Linux check.
    # Leave the encoder its working set and use the smaller original
    # provider when a constrained systemd service is already busy.
    try:
        group = next(line[3:] for line in Path("/proc/self/cgroup").read_text().splitlines()
                     if line.startswith("0::/"))
        if ".." in Path(group).parts:
            return True
        root = Path("/sys/fs/cgroup") / group.lstrip("/")
        limit = (root / "memory.max").read_text().strip()
        return limit == "max" or int(limit) - int((root / "memory.current").read_text()) >= 96 * 1024**2
    except (OSError, StopIteration, ValueError):
        return True


class Node:
    def __init__(self, root, state, binary):
        self.binary = Path(binary).resolve(strict=True)
        self.root = Path(root).resolve(strict=True)
        self.home = Path(state).resolve() / "hg-web"
        if (self.home.is_symlink() or self.home == self.root or self.home in self.root.parents
                or self.root in self.home.parents):
            raise ValueError("hongguo-web needs independent private state")
        self.home.mkdir(mode=0o700, parents=True, exist_ok=True)
        if os.name == "posix":
            st = self.home.stat()
            if st.st_uid != os.getuid() or st.st_mode & 0o077:
                raise ValueError("insecure hongguo-web state directory")

    def __call__(self, request):
        if os.name == "posix" and not _has_headroom():
            raise SourceError("retry")
        env = {k: os.environ[k] for k in ("SYSTEMROOT", "WINDIR") if k in os.environ}
        env["HOME"] = str(self.home)
        cmd = [self.binary, "--no-addons", "--no-global-search-paths", "--max-old-space-size=48",
               Path(__file__).resolve().with_name("hg_web.cjs"), self.root]
        try:
            result = subprocess.run(cmd, env=env, cwd=self.home, timeout=12, shell=False,
                                    input=json.dumps(request, ensure_ascii=False).encode() + b"\n",
                                    stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                    creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            _require(result.returncode == 0 and 0 < len(result.stdout) <= 512 * 1024)
            reply = json.loads(result.stdout)
        except (OSError, subprocess.TimeoutExpired):
            raise SourceError("retry") from None
        except (ValueError, RecursionError):
            raise SourceError("unavailable") from None
        _require(isinstance(reply, dict))
        if reply.get("status") != "ready":
            error = reply.get("error")
            raise SourceError(error if error in ("retry", "restricted", "bad_id") else "unavailable")
        return reply


class Directory:
    """Serialize the private guest profile. Only an explicit selection can check media."""
    def __init__(self, invoke, media=None, clock=time.monotonic):
        self.invoke, self.media, self.clock = invoke, media, clock
        self._jobs = threading.Lock()
        self._cache = OrderedDict()

    def _load(self, key, ttl, read):
        # One Node process at most. Don't let queued searches stall playback.
        if not self._jobs.acquire(timeout=2):
            return None
        try:
            old = self._cache.get(key)
            if old and self.clock() < old[0]:
                self._cache.move_to_end(key)
                return old[1]
            try:
                value = read()
            except SourceError as exc:
                ttl = 60 if str(exc) == "restricted" else 8
                value = None
            self._cache[key] = self.clock() + ttl, value
            self._cache.move_to_end(key)
            while len(self._cache) > 20:
                self._cache.popitem(last=False)
            return value
        finally:
            self._jobs.release()

    def _index(self, sid):
        if not isinstance(sid, str) or not SID.fullmatch(sid):
            raise SourceError("bad_id")
        return self._load(("series", sid), 240, lambda: _directory(
            sid, self.invoke(dict(op="catalogue", series_id=sid))))

    def index(self, sid):
        directory = self._index(sid)
        if directory is None and self.media:
            return self.media.index(sid)
        return directory

    def search(self, source, query, offset, limit):
        """Return None to keep the original site/local search path intact."""
        query = _plain(query, 49)
        if not query or len(query) > 48 or not 0 <= offset <= MAX_EPISODES or not 1 <= limit <= 40:
            raise SourceError("query")
        if SID.fullmatch(query):
            if source.has_manifest(query):
                return None
            index = self._index(query)
            if not index:
                return None
            return [] if offset else [dict(id=index.sid, title=index.title, total=index.total, author="红果短剧")]
        # The legacy search places matching user-owned local series before web results.
        if source.library and any(query.casefold() in (row["title"] + " " + row.get("author", "")).casefold()
                                  for row in source._library()):
            return None
        cards = self._load(("search", query, offset, limit), 90, lambda: _cards(
            self.invoke(dict(op="search", query=query, offset=offset, limit=limit)), limit))
        if cards is None or (not cards and offset == 0):
            return None
        source._remember([card for card in cards if card["cover"]])
        return [dict(row) for row in cards]

    def lookup(self, sid, item):
        if not self.media:
            return Check("unavailable")
        if isinstance(item, Listing):
            index = self.media.index(sid)
            if index is None:
                return Check("retry")
            if index.sid != sid:
                return Check("unavailable")
            matched = next((entry for entry in index.items if entry.number == item.number
                            and entry.remote_id == item.remote_id), None)
            if matched is None:
                return Check("unavailable")
            if not matched.eligible:
                return Check("restricted")
            item = matched
        return self.media.lookup(sid, item)

    def peek(self, sid, item):
        # MobileSource cache keys include the series, number and exact video id.
        return self.media.peek(sid, item) if self.media else None


def configured(cfg, media):
    if getattr(cfg, "no_hongguo_web", False) or getattr(cfg, "no_mobile", False):
        return None
    path = getattr(cfg, "hongguo_web_root", None) or Path(__file__).with_name("hongguo-web")
    binary = shutil.which("node")
    if not binary or not (Path(path) / "server/src/service/client.js").is_file():
        return None
    return Directory(Node(path, cfg.state, binary), media)
