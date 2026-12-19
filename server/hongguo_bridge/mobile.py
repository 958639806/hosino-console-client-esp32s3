"""Adapter for the optional local Hongguo mobile catalogue helper.

The process receives one series or episode identifier on stdin. The user's web
session and the watch pairing are never passed to it. URLs remain in memory.
"""
from __future__ import annotations

from collections import OrderedDict
from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import secrets
import subprocess
import threading
import time

from watch_player import configure as configure_player
from source import SID, MAX_EPISODES, SourceError, _allowed, _plain, clear_stream, save_video

FAILURES = frozenset(("unavailable", "retry", "protected", "restricted", "missing_sdk"))
PLAY_FIELDS = frozenset(("status", "series_id", "episode_id", "number", "url", "encrypted"))
EXPIRY_MARGIN = 10
MAX_UNIX_SECONDS = 253402300799  # End of year 9999. Reject millisecond stamps.


@dataclass(frozen=True)
class Entry:
    number: int
    remote_id: str
    eligible: bool


@dataclass(frozen=True)
class Index:
    sid: str
    title: str
    total: int
    items: tuple[Entry, ...]


@dataclass(frozen=True)
class Check:
    status: str
    ticket: str = ""
    url: str = field(default="", repr=False)
    until: float = 0
    expires_at: int | None = None


def index_from_reply(sid, data):
    """Reject a malformed batch rather than silently renumbering a series."""
    if (not isinstance(data, dict) or data.get("status") != "ready"
            or data.get("series_id") != sid or not SID.fullmatch(sid)):
        raise SourceError("unavailable")
    title = _plain(data.get("title"), 84)
    total = data.get("total")
    rows = data.get("items")
    if (not title or type(total) is not int or not 1 <= total <= MAX_EPISODES
            or not isinstance(rows, list) or not 0 < len(rows) <= total):
        raise SourceError("unavailable")
    by_number, seen = {}, set()
    for row in rows:
        if not isinstance(row, dict):
            raise SourceError("unavailable")
        number, eid, allowed = (row.get(k) for k in ("number", "episode_id", "playable"))
        if (type(number) is not int or not 1 <= number <= total or number in by_number
                or not isinstance(eid, str) or not SID.fullmatch(eid) or eid in seen
                or type(allowed) is not bool or row.get("series_id", sid) != sid):
            raise SourceError("unavailable")
        seen.add(eid)
        by_number[number] = Entry(number, eid, allowed)
    return Index(sid, title, total, tuple(by_number[n] for n in sorted(by_number)))


class Helper:
    def __init__(self, binary, profile):
        self.binary = Path(binary).resolve(strict=True)
        self.profile = Path(profile).absolute()
        self.profile.parent.mkdir(parents=True, mode=0o700, exist_ok=True)
        if not self.binary.is_file() or not os.access(self.binary, os.X_OK):
            raise ValueError("mobile helper is not executable")
        if self.profile.parent.is_symlink() or self.profile.is_symlink():
            raise ValueError("refusing linked mobile state")

    def __call__(self, request):
        env = {k: os.environ[k] for k in ("SYSTEMROOT", "WINDIR") if k in os.environ}
        env.update(HONGGUO_MOBILE_PROFILE=str(self.profile), GOMAXPROCS="2",
                   GOMEMLIMIT="36MiB", HOME=str(self.profile.parent))
        try:
            result = subprocess.run([str(self.binary)], cwd=self.profile.parent,
                input=json.dumps(request, separators=(",", ":")).encode() + b"\n",
                env=env, shell=False, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                timeout=14, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
            if result.returncode or not 0 < len(result.stdout) <= 512 * 1024:
                raise SourceError("unavailable")
            data = json.loads(result.stdout)
        except (subprocess.TimeoutExpired, OSError):
            raise SourceError("retry") from None
        except (ValueError, RecursionError):
            raise SourceError("unavailable") from None
        if not isinstance(data, dict):
            raise SourceError("unavailable")
        if data.get("status") != "ready":
            code = data.get("error")
            raise SourceError(code if isinstance(code, str) and code in FAILURES else "unavailable")
        return data


class MobileSource:
    """One SDK instance at a time; metadata, media and failure TTLs differ."""
    def __init__(self, invoke, clock=time.monotonic, wall_clock=time.time, *, player=None):
        self.invoke = invoke
        self.clock = clock
        self.wall_clock = wall_clock
        self._jobs = threading.Lock()
        self._lock = threading.Lock()
        self._catalogues = OrderedDict()
        self._checks = OrderedDict()
        self._tickets = {}
        self._generation = 0
        self.player = player
        self._revoked = threading.Event()
        self._clips = OrderedDict()
        self._timer = None
        self._cleanup_at = 0.

    def index(self, sid):
        if not isinstance(sid, str) or not SID.fullmatch(sid):
            raise SourceError("bad_id")
        with self._jobs:
            prior = self._catalogues.get(sid)
            if prior and prior[0] > self.clock():
                return prior[1]
            try:
                result = index_from_reply(sid, self.invoke(dict(op="catalogue", series_id=sid)))
                ttl = 180
            except SourceError as exc:
                result = None
                ttl = 30 if str(exc) in ("restricted", "protected") else 6
                # A transient network outage can retain the display catalogue.
                # Explicit denial clears the old results, including media.
                if str(exc) == "retry" and prior and prior[2] > self.clock():
                    result = prior[1]
            now = self.clock()
            deadline = prior[2] if prior and result is prior[1] else now + 600
            self._catalogues[sid] = now + ttl, result, deadline
            self._catalogues.move_to_end(sid)
            while len(self._catalogues) > 12:
                self._catalogues.popitem(last=False)
            valid = {(sid, e.number, e.remote_id) for e in result.items if e.eligible} if result else set()
            with self._lock:
                for key in list(self._checks):
                    if key[0] == sid and key not in valid:
                        self._remove(key)
            return result

    def _schedule_cleanup(self):
        if not self._clips:
            return
        when = min(self._checks[k].until for k in self._clips)
        if self._timer is not None:
            if self._cleanup_at <= when:
                return
            self._timer.cancel()
        self._cleanup_at = when
        self._timer = threading.Timer(max(1.,when-self.clock()),self._cleanup)
        self._timer.daemon = True
        self._timer.start()

    def _cleanup(self):
        with self._lock:
            if threading.current_thread() is not self._timer:
                return
            self._timer = None
            for key in list(self._clips):
                self._current(key)
            self._schedule_cleanup()

    def _remove(self, key):
        clip = self._clips.pop(key,None)
        if clip is not None:
            clip.close()
        old = self._checks.pop(key, None)
        if old and old.ticket:
            self._tickets.pop(old.ticket, None)

    def _current(self, key):
        current = self._checks.get(key)
        # A correction to the system clock can retire a ticket early. Neither
        # a backward correction nor a cache hit can extend the original TTL.
        if current and (current.until <= self.clock() or
                        (current.expires_at is not None and
                         current.expires_at <= self.wall_clock() + EXPIRY_MARGIN)):
            self._remove(key)
            return None
        return current

    def peek(self, sid, item):
        with self._lock:
            return self._current((sid, item.number, item.remote_id))

    def lookup(self, sid, item):
        key = (sid, item.number, item.remote_id)
        if not item.eligible:
            return Check("restricted")
        with self._jobs:
            index = self._catalogues.get(sid)
            if not index or not index[1] or item not in index[1].items:
                return Check("unavailable")
            with self._lock:
                generation = self._generation
                revoked = self._revoked
                prior = self._current(key)
                if prior:
                    return prior
            clip = None
            try:
                if self.player is None:
                    check = self._direct(sid,item)
                else:
                    # The stock player rechecks the exact free episode. Its
                    # failure is final for this request, never try another identity.
                    clip = self.player.select(sid,item,revoked)
                    check = Check("full","96"+f"{secrets.randbelow(10**17):017d}",
                                  until=self.clock()+max(300,clip.seconds+120))
            except SourceError as exc:
                status = str(exc) if str(exc) in ("retry", "restricted", "protected") else "unavailable"
                check = Check(status, until=self.clock()+{"retry":2,"unavailable":15}.get(status, 600))
            with self._lock:
                if generation != self._generation:
                    if clip is not None:
                        clip.close()
                    return Check("retry")
                self._remove(key)
                self._checks[key] = check
                if check.ticket:
                    self._tickets[check.ticket] = key
                if clip is not None:
                    self._clips[key] = clip
                    # Bounded anonymous files, with no path in the media API.
                    while len(self._clips)>3:
                        self._remove(next(iter(self._clips)))
                    self._schedule_cleanup()
                while len(self._checks)>256:
                    self._remove(next(iter(self._checks)))
                return check

    def _direct(self, sid, item):
        request = dict(op="play", series_id=sid, number=item.number, episode_id=item.remote_id)
        reply = self.invoke(request)
        if (not isinstance(reply, dict) or reply.get("status") != "ready"
                or reply.get("series_id") != sid or reply.get("episode_id") != item.remote_id
                or type(reply.get("number")) is not int or reply["number"] != item.number
                or reply.get("encrypted") is not False
                or reply.keys() - {"expires_at"} != PLAY_FIELDS
                or not _allowed(reply["url"], "stream")):
            raise SourceError("unavailable")
        now = self.clock()
        expires_at = None
        ttl = 300
        if "expires_at" in reply:
            expires_at = reply["expires_at"]
            if type(expires_at) is not int or not 0 < expires_at <= MAX_UNIX_SECONDS:
                raise SourceError("unavailable")
            ttl = min(720, expires_at - self.wall_clock() - EXPIRY_MARGIN)
            if ttl <= 0:
                raise SourceError("unavailable")
        return Check("full", "96" + f"{secrets.randbelow(10**17):017d}",
                     reply["url"], now + ttl, expires_at)

    def valid(self, ticket):
        with self._lock:
            key = self._tickets.get(ticket)
            current = self._current(key) if key else None
            return bool(current and current.ticket == ticket)

    def download(self, ticket, path, cancel=None):
        with self._lock:
            key = self._tickets.get(ticket)
            current = self._current(key) if key else None
            clip = self._clips.get(key)
        if not current or current.ticket != ticket:
            raise SourceError("expired")
        try:
            if clip is not None:
                save_video(clip.read(),path,cancel)
            else:
                save_video(clear_stream(current.url,cancel),path,cancel)
            if not self.valid(ticket):
                raise SourceError("expired")
        except SourceError as exc:
            if str(exc) != "cancelled":
                with self._lock:
                    if ticket in self._tickets:
                        self._remove(key)
            raise

    def invalidate(self):
        with self._lock:
            self._generation += 1
            self._revoked.set()
            self._revoked = threading.Event()
            if self._timer is not None:
                self._timer.cancel()
                self._timer = None
            for key in list(self._clips):
                self._remove(key)
            self._checks.clear()
            self._tickets.clear()


def configured(cfg):
    """The official web account is never used to initialize this helper."""
    path = getattr(cfg, "mobile_helper", None)
    if path is None or getattr(cfg, "no_mobile", False):
        return None
    state = Path(cfg.state) / "mobile" / "profile.json"
    return MobileSource(Helper(path, state),player=configure_player(cfg))
