"""Optional, trusted-publisher delivery of licensed, clear MP4 episodes.

The content provider controls this read-only directory, not the watch. This
is a local delivery contract, not a Hongguo API or proof of rights by itself.
The bridge must separately enforce account status, including for cached FLV.

<directory>/<series_id>/license.json
    {"series_id":"<19 decimal digits>","device_stream":true,"revoked":false,
     "expires_at":<Unix UTC seconds>,"episodes":[{"number":1,"sha256":"..."}]}
<directory>/<series_id>/1.mp4

No manifest value is interpreted as a URL or filesystem path. Replacing the
manifest, even with the same content, invalidates the old distribution IDs.
"""
from __future__ import annotations

from collections import OrderedDict
from contextlib import contextmanager, ExitStack
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import tempfile
import threading
import time

from source import MAX_EPISODES, MAX_VIDEO, SID, SourceError

_ID = re.compile(r"95[0-9]{17}")
_SHA = re.compile(r"[0-9a-fA-F]{64}")
_MANIFEST = "license.json"
_MAX_MANIFEST = 1024 * 1024
_MAX_ISSUED = 8192


def _check(condition):
    if not condition:
        raise SourceError("license_invalid")


def _unambiguous(pairs):
    result = dict(pairs)
    _check(len(pairs) == len(result))
    return result


def _identity(info):
    # Windows reports creation time differently between stat and fstat.
    return (info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns,
            0 if os.name == "nt" else info.st_ctime_ns)


def _ordinary(path, directory=False):
    info = path.lstat()
    _check(not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)
    if directory:
        _check(stat.S_ISDIR(info.st_mode))
    else:
        _check(stat.S_ISREG(info.st_mode) and info.st_nlink == 1)
    return info


def _cancelled(event):
    if event is not None and event.is_set():
        raise SourceError("cancelled")


@dataclass(frozen=True)
class _Grant:
    series: str
    number: int
    digest: str
    expires: int
    manifest: tuple
    media: tuple

    def key(self):
        # Earlier source types use 10..89 and 90..91. The watch and all
        # bridge routes use decimal strings, including IDs over INT64_MAX.
        encoded = repr((self.series, self.number, self.digest, self.expires,
                        self.manifest, self.media)).encode("ascii")
        n = int.from_bytes(hashlib.sha256(encoded).digest()[:16], "big")
        return f"95{n % 10**17:017d}"


class Authorized:
    def __init__(self, directory: Path):
        self.directory = Path(directory).absolute()
        self._lock = threading.Lock()
        self._issued = OrderedDict()

    @contextmanager
    def _open(self, sid, leaf, limit):
        """Open only a fixed child of one series in the provider directory."""
        folder = self.directory / sid
        path = folder / leaf
        _ordinary(self.directory, True)
        _ordinary(folder, True)
        before = _ordinary(path)
        _check(0 < before.st_size <= limit)
        with ExitStack() as stack:
            flags = os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_BINARY", 0)
            if os.open in os.supports_dir_fd and hasattr(os, "O_DIRECTORY"):
                root = os.open(self.directory, flags | os.O_DIRECTORY)
                stack.callback(os.close, root)
                parent = os.open(sid, flags | os.O_DIRECTORY, dir_fd=root)
                stack.callback(os.close, parent)
                fd = os.open(leaf, flags | os.O_NONBLOCK, dir_fd=parent)
            else:
                _check(path.resolve(strict=True).parent == self.directory.resolve(strict=True) / sid)
                fd = os.open(path, flags)
            stream = stack.enter_context(os.fdopen(fd, "rb"))
            identity = _identity(before)
            _check(_identity(os.fstat(fd)) == identity)
            yield stream, identity
            _check(_identity(os.fstat(fd)) == identity)
            _ordinary(self.directory, True)
            _ordinary(folder, True)
            _check(_identity(_ordinary(path)) == identity)

    def _manifest(self, sid):
        _check(isinstance(sid, str) and SID.fullmatch(sid))
        with self._open(sid, _MANIFEST, _MAX_MANIFEST) as (stream, identity):
            raw = stream.read(_MAX_MANIFEST + 1)
            _check(len(raw) == identity[2])
            doc = json.loads(raw.decode("utf8"), object_pairs_hook=_unambiguous)
        _check(type(doc) is dict and set(doc) == {
            "series_id", "device_stream", "revoked", "expires_at", "episodes"})
        _check(doc["series_id"] == sid and doc["device_stream"] is True and doc["revoked"] is False)
        expires = doc["expires_at"]
        _check(type(expires) is int and time.time() < expires <= 253402300799)
        items = doc["episodes"]
        _check(type(items) is list and len(items) <= MAX_EPISODES)
        digests = {}
        for item in items:
            _check(type(item) is dict and set(item) == {"number", "sha256"})
            n, digest = item["number"], item["sha256"]
            _check(type(n) is int and 1 <= n <= MAX_EPISODES and n not in digests)
            _check(isinstance(digest, str) and _SHA.fullmatch(digest))
            digests[n] = digest.lower()
        return identity, expires, digests

    @staticmethod
    def _verify(stream, grant, output=None, cancel=None):
        digest = hashlib.sha256()
        copied = 0
        while True:
            _cancelled(cancel)
            block = stream.read(128 * 1024)
            if not block:
                break
            if not copied:
                _check(len(block) >= 12 and block[4:8] == b"ftyp")
            copied += len(block)
            _check(copied <= MAX_VIDEO and copied <= grant.media[2])
            digest.update(block)
            if output is not None:
                output.write(block)
        _check(copied == grant.media[2] and digest.hexdigest() == grant.digest)

    def episodes(self, sid):
        """Offer only verified, currently licensed episodes, sorted by number."""
        try:
            stamp, expires, digests = self._manifest(sid)
            verified = {}
            for number, digest in sorted(digests.items()):
                try:
                    with self._open(sid, f"{number}.mp4", MAX_VIDEO) as (stream, media):
                        grant = _Grant(sid, number, digest, expires, stamp, media)
                        eid = grant.key()
                        with self._lock:
                            prior = self._issued.get(eid)
                        _check(prior is None or prior == grant)
                        if prior is None or os.name == "nt":
                            self._verify(stream, grant)
                    _check(eid not in verified)
                    verified[eid] = grant
                except (OSError, SourceError):
                    continue
            # The publisher may replace or revoke the manifest while hashing.
            _check(self._manifest(sid) == (stamp, expires, digests))
        except (OSError, SourceError, ValueError, RecursionError):
            return []
        with self._lock:
            for eid, grant in verified.items():
                self._issued[eid] = grant
                self._issued.move_to_end(eid)
            while len(self._issued) > _MAX_ISSUED:
                self._issued.popitem(last=False)
        return [dict(id=eid, number=g.number, title=f"第{g.number}集", playable=True,
                     preview=False, licensed=True, ms=0, vid="") for eid,g in verified.items()]

    def _current(self, eid):
        _check(isinstance(eid, str) and _ID.fullmatch(eid))
        with self._lock:
            grant = self._issued.get(eid)
        _check(grant is not None)
        stamp, expires, digests = self._manifest(grant.series)
        _check(stamp == grant.manifest and expires == grant.expires and
               digests.get(grant.number) == grant.digest)
        return grant

    def valid(self, eid):
        """Recheck the grant on every use, including before serving cached data."""
        try:
            grant = self._current(eid)
            with self._open(grant.series, f"{grant.number}.mp4", MAX_VIDEO) as (stream, media):
                _check(media == grant.media)
                if os.name == "nt":
                    self._verify(stream, grant)
            return time.time() < grant.expires
        except (OSError, SourceError, ValueError, RecursionError):
            return False

    def download(self, eid, path, cancel=None):
        """Atomically stage one verified licensed file for the FLV encoder."""
        _cancelled(cancel)
        out = Path(path)
        pending = None
        try:
            grant = self._current(eid)
            _check(not out.parent.resolve(strict=True).is_relative_to(self.directory.resolve(strict=True)))
            with self._open(grant.series, f"{grant.number}.mp4", MAX_VIDEO) as (stream, media):
                _check(media == grant.media)
                with tempfile.NamedTemporaryFile(mode="wb", dir=out.parent, delete=False,
                                                 prefix=".hg-authorized-") as f:
                    pending = Path(f.name)
                    self._verify(stream, grant, f, cancel)
            _cancelled(cancel)
            _check(self._current(eid) == grant)
            _cancelled(cancel)
            os.replace(pending, out)
            pending = None
        except (ValueError, RecursionError, FileNotFoundError):
            raise SourceError("license_invalid") from None
        except OSError:
            raise SourceError("read_failed") from None
        finally:
            if pending:
                pending.unlink(missing_ok=True)
