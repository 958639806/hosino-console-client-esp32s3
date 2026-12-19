"""Public Hongguo catalogue, official web episodes, previews and local MP4s.

The public catalogue never holds the paired account's choices or session.
The site's short <video> sample is a separate asset from the episode.
A video identifier in the catalogue is useful for an official phone link,
but on its own is never sufficient to construct a media URL.
"""
from __future__ import annotations

from collections import OrderedDict
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import hashlib
from html.parser import HTMLParser
from http.client import HTTPException, HTTPSConnection
import json
import os
from pathlib import Path
import re
import tempfile
import threading
import time
from urllib.error import HTTPError
from urllib.parse import urljoin, urlsplit, quote
from urllib.request import build_opener, HTTPRedirectHandler, ProxyHandler, Request

SITE = "https://hongguoduanju.com"
RANKS = {"hot": "hot-drama", "new": "new-drama", "real": "hot-real-drama",
         "comic": "hot-comic-drama", "ai": "hot-ai-drama", "prestige": "prestige-drama"}
SID = re.compile(r"[1-9][0-9]{18}")
# The board's episode record has 48 bytes including its terminating NUL.
# An oversized ID must never be truncated into an unrelated phone link.
VID = re.compile(r"[0-9A-Za-z_-]{6,47}")
SAMPLE = re.compile(r"/video/public/([0-9A-Za-z_-]{6,96})/360p\.mp4")
IMAGE_HOST = re.compile(r"p[0-9]{1,3}-(?:novel(?:-sign|-seo)?\.byteimg\.com|reading-sign\.fqnovelpic\.com)")
MAX_IMAGE = 3 * 1024 * 1024
MAX_VIDEO = 128 * 1024 * 1024
MAX_EPISODES = 4096
MAX_PAGE = 4 * 1024 * 1024
TRANSIENT = frozenset(("page_unavailable", "read_failed", "timeout"))
MISSING_CATALOGUE = TRANSIENT | {"not_found"}
LOCAL_EPISODE = re.compile(r"([0-9]{1,4})\.mp4")


class SourceError(RuntimeError):
    """Short public error code, without request URLs, paths or remote content."""


def _plain(value, size):
    if not isinstance(value, str):
        return ""
    text = re.sub(r"[\x00-\x1f\x7f-\x9f\u202a-\u202e\u2066-\u2069\ud800-\udfff]", " ", value[:1200])
    return " ".join(text.split())[:size]


def _integer(value, cap=MAX_EPISODES):
    if isinstance(value, str) and re.fullmatch("[0-9]{1,7}", value):
        value = int(value)
    return min(cap, max(value, 0)) if type(value) is int else 0


def _identifier(value):
    if not isinstance(value, str) or not SID.fullmatch(value):
        raise SourceError("bad_id")
    return value


def _episode_id(sid, number, *, retry=False):
    # Keep the original preview IDs stable. A retry cell must never hit an
    # already encoded sample, even when both describe the same episode.
    digest = hashlib.sha256(f"hongguo:{sid}:{number}".encode()).digest()
    if retry:
        # Separate from local files (90/91) and playable streams (93–95).
        return str(9200000000000000000 + int.from_bytes(digest[:8], "big") % 10**16)
    return str(10**18 + int.from_bytes(digest[:8], "big") % (8 * 10**18))


def _local_id(path, info=None):
    """Bind a cache key to a *generation* of a specific local episode."""
    if info is None:
        try:
            info = path.stat()
        except OSError:
            raise SourceError("not_found") from None
    # An atomic rename changes the file identity even when the replacement
    # preserves the size and mtime. Linux ctime also detects in-place edits.
    # On Windows stat and fstat can disagree about the meaning of ctime.
    changed = info.st_ctime_ns if os.name != "nt" else 0
    version = (f"local:{path.parent.name}:{path.stem}:{info.st_dev}:{info.st_ino}:"
               f"{info.st_size}:{info.st_mtime_ns}:{changed}")
    digest = hashlib.sha256(version.encode()).digest()
    # Keep 19 decimal digits and fit signed int64 on all clients.
    return str(9 * 10**18 + int.from_bytes(digest[:8], "big") % (2 * 10**17))


def _allowed(url, kind):
    if not isinstance(url, str) or len(url) > (8192 if kind=="stream" else 2048) or re.search(r"[\x00-\x20\x7f\\]", url):
        return False
    try:
        u = urlsplit(url)
        if (u.scheme != "https" or u.username is not None or u.password is not None
                or u.port not in (443, None) or u.fragment or not u.hostname):
            return False
        if kind == "stream":
            return bool(re.fullmatch(r"(?:[a-z0-9][a-z0-9-]{0,62}\.)+(?:qznovelvod|fqnovelvod|douyinvod)\.com",u.hostname))
        if kind == "episode":
            return u.hostname=="hongguoduanju.com" and not u.query and bool(
                re.fullmatch(r"/player/[1-9][0-9]{18}/[0-9A-Za-z_-]{6,47}",u.path))
        if kind == "image":
            return bool(IMAGE_HOST.fullmatch(u.hostname))
        if u.hostname != "hongguoduanju.com":
            return False
        if kind == "preview":
            return bool(SAMPLE.fullmatch(u.path)) and not u.query
        return bool(re.fullmatch(r"/(?:rank/[a-z-]+|detail|player/[1-9][0-9]{18}|search/[^/]+)", u.path))
    except ValueError:
        return False


class _NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


def _media_edge(origin, target):
    """Only follow the player's one-hop HTTPS handoff for this exact asset."""
    if not _allowed(origin, "stream") or not isinstance(target, str) or len(target)>2048:
        return False
    try:
        src, dst = urlsplit(origin), urlsplit(target)
        return bool(re.fullmatch(r"v[0-9]{1,3}-hgweb\.qznovelvod\.com", src.hostname)
                    and re.fullmatch(r"https://[0-9a-f]{32}\.v\.smtcdns\.com/[^\x00-\x20\x7f\\#]+", target)
                    and src.path == dst.path and src.query and dst.query == src.query)
    except ValueError:
        return False


def _check(cancel, deadline):
    if cancel is not None and cancel.is_set():
        raise SourceError("cancelled")
    if time.monotonic() >= deadline:
        raise SourceError("timeout")


@contextmanager
def _open(url, kind, cancel=None):
    # No ambient credentials, redirects to arbitrary URLs, or tokens.
    opener = build_opener(ProxyHandler({}), _NoRedirect())
    deadline = time.monotonic() + (25 if kind == "stream" else 15 if kind == "preview" else 9)
    edge = False
    for attempt in range(3):
        _check(cancel, deadline)
        if not edge and not _allowed(url, kind):
            raise SourceError("bad_url")
        try:
            request = Request(url, headers={"User-Agent": "Mozilla/5.0", "Accept-Encoding": "identity"})
            response = opener.open(request, timeout=min(4.5, max(0.1, deadline - time.monotonic())))
        except HTTPError as exc:
            with exc:
                if exc.code in (301, 302, 303, 307, 308) and exc.headers.get("Location"):
                    if edge:
                        raise SourceError("bad_url")
                    try:
                        target = urljoin(url, exc.headers["Location"])
                    except ValueError:
                        raise SourceError("bad_url") from None
                    if kind in ("preview","episode") and urlsplit(url).path != urlsplit(target).path:
                        raise SourceError("bad_url")
                    edge = kind == "stream" and attempt == 0 and _media_edge(url,target)
                    url = target
                    continue
                if kind in ("page","episode"):
                    if exc.code in (403,429):
                        raise SourceError("verification_required") from None
                    if exc.code==401:
                        raise SourceError("account_required") from None
                raise SourceError("not_found" if exc.code == 404 else "page_unavailable") from None
        except (HTTPException, OSError, ValueError):
            raise SourceError("page_unavailable") from None
        with response:
            if response.getcode() != 200:
                raise SourceError("page_unavailable")
            yield response, deadline
        return
    raise SourceError("bad_url")


def _blocks(stream, maximum, cancel, deadline, length=None):
    if length is not None and (not length.isdecimal() or len(length) > 10 or int(length) > maximum):
        raise SourceError("too_large")
    size = 0
    try:
        while True:
            _check(cancel, deadline)
            block = stream.read(min(65536, maximum + 1 - size))
            if not block:
                break
            size += len(block)
            if size > maximum:
                raise SourceError("too_large")
            yield block
    except (OSError, HTTPException):
        raise SourceError("read_failed") from None
    if not size or length is not None and size != int(length):
        raise SourceError("read_failed")


def _fetch(url, kind="page"):
    with _open(url, kind) as (f, deadline):
        maximum = MAX_PAGE if kind == "page" else MAX_IMAGE
        return b"".join(_blocks(f, maximum, None, deadline, f.headers.get("Content-Length")))


def _page(html):
    match = re.search(r"(?:window\.)?_ROUTER_DATA\s*=\s*", html)
    if match:
        try:
            data = json.JSONDecoder().raw_decode(html, match.end())[0]["loaderData"]
            for key, value in data.items():
                if key.endswith("page") and isinstance(value, dict) and value.get("isSuccess") is not False:
                    return value
        except (KeyError, ValueError, TypeError, AttributeError, RecursionError):
            pass
    raise SourceError("page_unavailable")


def _player_data(html):
    # A missing SSR payload is a transient catalogue failure, not a negative
    # entitlement. Explicit sign-in / challenge pages must not be retried.
    try:
        return _page(html)
    except SourceError:
        if re.search(r"安全验证|人机验证|滑块验证|verify_center_decision_conf|captcha|访问过于频繁",html,re.I):
            raise SourceError("verification_required") from None
        if re.search(r'"isSuccess"\s*:\s*false',html):
            raise SourceError("official_only") from None
        raise


def _once_more(read, fallback=None):
    """At most one repeat for an unavailable page, never for an access denial."""
    try:
        return read()
    except SourceError as exc:
        if str(exc) not in TRANSIENT:
            raise
    time.sleep(.3)
    return (fallback or read)()


class _Samples(HTMLParser):
    def __init__(self):
        super().__init__()
        self.found = {}

    def handle_starttag(self, tag, attrs):
        if tag == "video":
            address = dict(attrs).get("src", "")
            if isinstance(address, str):
                match = SAMPLE.fullmatch(address.removeprefix(SITE))
                if match:
                    self.found[match[1]] = SITE + match[0]


def _episode_count(detail):
    # The web catalogue uses the listed length only for a missing total.
    # This never supplies an access count or fills a hole in the list.
    count = detail.get("episode_cnt")
    ids = detail.get("vid_list")
    if count is None and isinstance(ids, list):
        return min(len(ids), MAX_EPISODES)
    return _integer(count)


def _row(raw):
    if not isinstance(raw, dict):
        raise SourceError("not_found")
    sid = _identifier(raw.get("seriesId") or raw.get("series_id"))
    title = _plain(raw.get("title") or raw.get("series_name") or raw.get("series_title"), 84)
    if not title:
        raise SourceError("not_found")
    raw_tags = raw.get("tags") or raw.get("category_list") or []
    tags = []
    if isinstance(raw_tags, list):
        for val in raw_tags[:6]:
            tag = _plain(val.get("name") if isinstance(val, dict) else val, 16)
            if tag and tag not in tags:
                tags.append(tag)
    cover = raw.get("cover") or raw.get("series_cover")
    return dict(id=sid, title=title, author=" · ".join(tags[:2]) or "短剧",
                intro=_plain(raw.get("description") or raw.get("series_intro") or raw.get("video_desc"), 240),
                total=(_integer(raw["episodeCount"]) if raw.get("episodeCount") is not None
                       else _episode_count(raw)),
                cover=cover if _allowed(cover, "image") else "",
                score=_plain(raw.get("scoreText"), 12),
                heat=_plain(raw.get("heatText") or raw.get("primaryMetricText"), 16),
                open_count=_integer(raw.get("openEpisodeCount") or raw.get("accessible_episode_cnt")))


def _image(data):
    if not (data.startswith((b"\xff\xd8\xff", b"\x89PNG\r\n\x1a\n")) or
            data.startswith(b"RIFF") and data[8:12] == b"WEBP"):
        raise SourceError("bad_image")
    return data


# Public web playback contract as observed in PublicEpisodeSource.java,
# OOIUa/hongguo-android at 7b2d4547a788e5f9a9481da38fbdc5f0adbfd075.
# The website must explicitly allow this exact episode for a guest. There
# are no app signatures, device IDs, content keys or account cookies here.
def _public_choice(page, sid, vid, number):
    detail=page.get("seriesDetail")
    req=page.get("req")
    if (not isinstance(detail,dict) or not isinstance(req,dict) or
            page.get("isSuccess") is not True or page.get("series_id")!=sid or
            detail.get("series_id")!=sid or page.get("vid")!=vid or
            req.get("pcLoginRequired") is not False or req.get("pcAuthenticatedPlayback") is not False):
        return False
    vids=detail.get("vid_list")
    if (not isinstance(vids,list) or not 1<=number<=min(len(vids),_episode_count(detail),
                                                       _integer(detail.get("accessible_episode_cnt")))
            or vids[number-1]!=vid):
        return False
    seo=page.get("publicVideoSeo")
    if isinstance(seo,dict) and seo.get("available") is True:
        return seo.get("itemId")==vid and seo.get("seriesId")==sid
    return True


def _direct_location(vid):
    if not VID.fullmatch(vid):
        raise SourceError("bad_id")
    conn=HTTPSConnection("hongguoduanju.com",timeout=5)
    try:
        body=json.dumps({"item_id":vid},separators=(",",":")).encode()
        conn.request("POST","/api/video/protected/fallback-play-info",body,
                     {"Content-Type":"application/json","Accept":"application/json",
                      "Accept-Encoding":"identity","User-Agent":"Mozilla/5.0"})
        with conn.getresponse() as res:
            if res.status!=200:raise SourceError("official_only")
            raw=res.read(65537)
            if len(raw)>65536:raise SourceError("bad_video")
            data=json.loads(raw)
        return _validated_location(data)
    except (OSError,HTTPException,ValueError,TypeError,RecursionError):
        raise SourceError("page_unavailable") from None
    finally:
        conn.close()


def _validated_location(data):
    try:
        if not isinstance(data,dict):raise SourceError("bad_video")
        base=data.get("base_resp") or {}
        if not isinstance(base,dict) or str(base.get("StatusCode",data.get("code")))!="0":
            raise SourceError("official_only")
        if any(data.get(k) for k in ("encrypted","drm","key_seed","spade_a","is_encrypt")):
            raise SourceError("official_only")
        target=data.get("main_url")
        if not _allowed(target,"stream"):raise SourceError("bad_url")
        if "url_expire" in data and not float(data["url_expire"])>time.time()+5:
            raise SourceError("expired")
        return target
    except (OSError,HTTPException,ValueError,TypeError,RecursionError):
        raise SourceError("page_unavailable") from None


class Source:
    def __init__(self, library=None, *, public_episodes=False):
        self.public_episodes=public_episodes
        self.web=None
        # Keep the final path component so a linked library root cannot silently
        # select another directory. Resolve only the configured parent.
        root = Path(os.path.abspath(library)) if library else None
        self.library = root.parent.resolve() / root.name if root else None
        self._lock = threading.RLock()
        self._cache = OrderedDict()
        self._cards = OrderedDict()
        self._episodes = OrderedDict()
        self._dedupe = [threading.Lock() for _ in range(32)]
        self._search_lock = threading.Lock()

    def _cached(self, key, ttl, load):
        # A striped lock coalesces screen redraws without serialising all posters.
        # Searching may request a detail or several rankings on worker threads.
        # Never hold a page stripe while waiting for those nested operations.
        lock = self._search_lock if key[0] == "search" else self._dedupe[hash(key) % len(self._dedupe)]
        with lock:
            with self._lock:
                recent = self._cache.get(key)
                if recent and recent[0] > time.monotonic():
                    self._cache.move_to_end(key)
                    return recent[1]
            result = load()
            with self._lock:
                self._cache[key] = (time.monotonic() + ttl, result)
                self._cache.move_to_end(key)
                while len(self._cache) > 96:
                    self._cache.popitem(last=False)
            return result

    def _remember(self, rows):
        with self._lock:
            for row in rows:
                self._cards[row["id"]] = dict(row)
                self._cards.move_to_end(row["id"])
            while len(self._cards) > 720:
                self._cards.popitem(last=False)

    def _ranking(self, category, page):
        def load():
            url = SITE + "/rank/" + RANKS[category] + (f"?page={page}" if page > 1 else "")
            data = _page(_fetch(url).decode("utf8", "replace"))
            content = data.get("content")
            if not isinstance(content, dict) or not isinstance(content.get("rankList"), list):
                raise SourceError("page_unavailable")
            if data.get("pageNum", page) != page:
                return []
            rows = []
            for entry in content["rankList"][:20]:
                try:
                    rows.append(_row(entry))
                except SourceError:
                    continue
            self._remember(rows)
            return rows
        return self._cached(("rank", category, page), 300, load)

    def _directory(self, sid):
        if self.library:
            directory = self.library / _identifier(sid)
            if (not self.library.is_symlink() and not directory.is_symlink()
                    and directory.is_dir() and directory.resolve() == directory):
                return directory
        return None

    @staticmethod
    def _file(path):
        try:
            return (not path.is_symlink() and path.is_file() and path.resolve() == path
                    and path.stat().st_nlink == 1)
        except (OSError, RuntimeError):
            return False

    def _episode_files(self, root, only=None):
        # 6.mp4, 06.mp4 and 006.mp4 denote the same slot. An ambiguous
        # slot has no local source, regardless of directory iteration order.
        episodes, seen = {}, set()
        for path in root.iterdir():
            match = LOCAL_EPISODE.fullmatch(path.name)
            if not match:
                continue
            number = int(match[1])
            if not 1 <= number <= MAX_EPISODES or (only is not None and only != number):
                continue
            if number in seen:
                episodes.pop(number, None)
                continue
            seen.add(number)
            if self._file(path):
                episodes[number] = path
        return episodes

    def _has_manifest(self, root):
        info = root / "series.json"
        if not info.exists() and not info.is_symlink():
            return False
        if not self._file(info):
            # A linked or malformed standalone library must never become an overlay.
            raise SourceError("bad_library")
        return True

    def has_manifest(self, sid):
        root = self._directory(sid)
        return bool(root and self._has_manifest(root))

    def _local(self, sid):
        root = self._directory(sid)
        if not root:
            return None, {}
        episodes = self._episode_files(root)
        info = root / "series.json"
        if not self._has_manifest(root):
            return None, episodes
        try:
            with info.open("rb") as f:
                data = f.read(65537)
            if len(data) > 65536:
                raise ValueError
            src = json.loads(data)
            title = _plain(src.get("title"), 84)
            if not title:
                raise ValueError
            return dict(id=sid, title=title, author=_plain(src.get("author"), 36) or "本地片库",
                        intro=_plain(src.get("intro"), 240), cover="", local=True,
                        total=max(_integer(src.get("total")), max(episodes, default=0)),
                        open_count=len(episodes), score="", heat=""), episodes
        except (ValueError, OSError, AttributeError, RecursionError):
            raise SourceError("bad_library") from None

    def _library(self):
        if (not self.library or self.library.is_symlink() or not self.library.is_dir()
                or self.library.resolve() != self.library):
            return []
        rows = []
        for path in sorted(self.library.iterdir()):
            if SID.fullmatch(path.name):
                try:
                    card, files = self._local(path.name)
                    if card and files:
                        rows.append(card)
                except (SourceError, OSError):
                    continue
        return rows

    def _search(self, query):
        if SID.fullmatch(query):
            try:
                return [{k: v for k, v in self.detail(query).items() if k != "episodes"}]
            except SourceError as e:
                if str(e) == "not_found":
                    return []
                raise
        needle = query.casefold()
        hits = {}

        def add(rows):
            for item in rows:
                if needle in (item["title"] + " " + item["author"]).casefold():
                    hits.setdefault(item["id"], item)

        add(self._library())
        try:
            html = _fetch(SITE + "/search/" + quote(query, safe="")).decode("utf8", "replace")
            page = _page(html)
            if page.get("query") == query and isinstance(page.get("searchList"), list):
                for entry in page["searchList"][:60]:
                    if not isinstance(entry, dict):
                        continue
                    try:
                        card = _row(entry.get("video_data"))
                        hits.setdefault(card["id"], card)
                    except SourceError:
                        continue
                if hits:
                    self._remember(hits.values())
                    return list(hits.values())
        except SourceError:
            pass
        # Clients may receive an unrendered search page. Only inspect the
        # cached catalogue and the first page of each visible ranking.
        def front(key):
            try:
                return self._ranking(key, 1)
            except SourceError:
                return []
        with ThreadPoolExecutor(max_workers=3) as pool:
            for rows in pool.map(front, RANKS):
                add(rows)
        with self._lock:
            add(self._cards.values())
            if not self._cards and not hits:
                raise SourceError("page_unavailable")
        return list(hits.values())

    def home(self, category="hot", query="", offset=0, limit=16):
        if type(offset) is not int or type(limit) is not int or offset < 0 or not 1 <= limit <= 64:
            raise SourceError("bad_page")
        text = _plain(query, 100)
        if text:
            rows = self._cached(("search", text), 90, lambda: self._search(text))
            return [dict(item) for item in rows[offset:offset+limit]]
        if category == "local":
            return self._library()[offset:offset+limit]
        if category not in RANKS:
            raise SourceError("bad_category")
        rows = []
        for page in range(offset // 20 + 1, min(5, (offset + limit - 1) // 20 + 1) + 1):
            rows.extend(self._ranking(category, page))
        return [dict(row) for row in rows[offset % 20:offset % 20 + limit]]

    def _online(self, sid):
        # Catalogue counts never grant access. Some landing pages also carry
        # a separate, complete first-episode player, checked below.
        def load():
            try:
                html = _fetch(SITE + "/player/" + sid).decode("utf8", "replace")
                page = _player_data(html)
                if page.get("series_id") != sid or not isinstance(page.get("seriesDetail"), dict):
                    raise SourceError("not_found")
            except SourceError as exc:
                if str(exc) in ("verification_required","account_required","official_only"):
                    raise
                html = ""
                page = _player_data(_fetch(SITE + "/detail?series_id=" + sid).decode("utf8", "replace"))
            detail = page.get("seriesDetail")
            card = _row(detail)
            if card["id"] != sid:
                raise SourceError("not_found")
            self._remember([card])
            vids = detail.get("vid_list")
            if not isinstance(vids, list):
                vids = []
            upper = min(card["total"], card["open_count"], len(vids))
            valid = {n: v for n, v in enumerate(vids[:upper], 1)
                     if isinstance(v, str) and VID.fullmatch(v)}
            if (self.public_episodes and html and 1 in valid
                    and _public_choice(page, sid, valid[1], 1)):
                # Only a short-lived, public decision for this exact video.
                # Do not enter a second cache stripe while loading a catalogue.
                with self._lock:
                    self._cache[("landing", sid, valid[1])] = (time.monotonic() + 15, True)
            samples = _Samples()
            samples.feed(html)
            seo = page.get("publicVideoSeo")
            preview = {}
            if (isinstance(seo, dict) and seo.get("available") is True
                    and seo.get("seriesId") == sid and seo.get("itemId") == page.get("vid")):
                for n, vid in valid.items():
                    if vid == seo.get("itemId") and vid in samples.found:
                        preview[n] = samples.found[vid]
            return card, valid, preview
        return self._cached(("detail", sid), 240, load)

    def _public(self,sid,n,vid):
        if not SID.fullmatch(sid) or not VID.fullmatch(vid):return False
        def load():
            raw=_fetch(SITE+"/player/"+sid+"/"+vid,"episode")
            return _public_choice(_player_data(raw.decode("utf8","replace")),sid,vid,n)
        def retry():
            # The exact episode route can return an empty HTML shell while
            # the guest landing page still embeds the complete first player.
            # Never promote catalogue counts or a different episode to a grant.
            if n != 1:
                return load()
            with self._lock:
                landing = self._cache.pop(("landing", sid, vid), None)
            if landing and landing[0] > time.monotonic():
                return True
            raw = _fetch(SITE + "/player/" + sid, "page")
            page = _player_data(raw.decode("utf8", "replace"))
            if page.get("vid") != vid or not isinstance(page.get("req"), dict):
                raise SourceError("page_unavailable")
            return _public_choice(page, sid, vid, n)
        # _cached only stores successful returns. Never pin a failed request
        # as a denial for the next 90 seconds.
        return self._cached(("public",sid,n,vid),90,lambda: _once_more(load, retry))

    def _account_page(self,sid,vid="",*,catalogue=False):
        if not self.web:
            raise SourceError("account_required")
        _identifier(sid)
        try:
            if catalogue:
                read = getattr(self.web, "catalogue_page", None)
                raw = read(sid) if callable(read) else self.web.read_official("/detail?series_id=" + sid)
            elif callable(getattr(self.web,"player_page",None)):
                raw=self.web.player_page(sid,vid)
            elif vid:
                raw=self.web.episode_html(sid,vid)
            else:
                raw=self.web.read_official("/player/"+sid)
        except RuntimeError as exc:
            code=str(exc)
            raise SourceError(code if code in ("account_required","verification_required","bad_id")
                              else "page_unavailable") from None
        except (HTTPException,OSError,ValueError,TypeError):
            raise SourceError("page_unavailable") from None
        if not raw:
            raise SourceError("page_unavailable")
        return _player_data(raw.decode("utf8","replace"))

    def _web_page(self,sid,n,vid):
        if not self.web:return False
        return _public_choice(self._account_page(sid,vid),sid,vid,n)

    def _checked_web_page(self,sid,n,vid):
        def retry():
            # The show landing player may itself carry the complete player
            # response for episode 1. A catalogue or a different vid cannot
            # substitute for an exact player response.
            if n!=1 or not callable(getattr(self.web,"read_official",None)):
                return self._web_page(sid,n,vid)
            page=self._account_page(sid)
            if page.get("vid")!=vid or not isinstance(page.get("req"),dict):
                raise SourceError("page_unavailable")
            return _public_choice(page,sid,vid,n)
        return _once_more(lambda:self._web_page(sid,n,vid),retry)

    def _public_alternative(self, sid, n, vid, guest_vids=None):
        """Recheck one independently listed public player after a web timeout."""
        try:
            if guest_vids is None:
                _, guest_vids, _ = self._online(sid)
            return guest_vids.get(n)==vid and self._public(sid,n,vid)
        except SourceError as exc:
            if str(exc) in ("verification_required","account_required"):
                raise
            return False

    def _owner_catalogue(self,sid,*,catalogue=False):
        """Session-scoped only. Never insert this in _cards or _cache."""
        page=self._account_page(sid,catalogue=catalogue)
        detail=page.get("seriesDetail")
        # /detail identifies its series inside seriesDetail. /player also
        # carries a top-level ID, which must independently match.
        if (page.get("series_id",sid if catalogue else None)!=sid or
                page.get("isSuccess") is not True or not isinstance(detail,dict)
                or detail.get("series_id")!=sid):
            raise SourceError("official_only")
        ids=detail.get("vid_list")
        total=_episode_count(detail)
        if not isinstance(ids,list):
            raise SourceError("page_unavailable")
        end=min(total,len(ids),_integer(detail.get("accessible_episode_cnt")))
        return detail,{i+1:v for i,v in enumerate(ids[:end]) if isinstance(v,str) and VID.fullmatch(v)}

    def _read_owner_catalogue(self,sid):
        # An empty HTML shell can be specific to the player endpoint. Use
        # the same signed-in site's catalogue for the one permitted retry.
        return _once_more(lambda:self._owner_catalogue(sid),
                          lambda:self._owner_catalogue(sid,catalogue=callable(getattr(self.web,"read_official",None))))

    def _owner_choices(self,sid,total,guest):
        if not self.web:return {}
        try:
            detail,ids=self._read_owner_catalogue(sid)
            if _episode_count(detail)!=total:
                return {}
            end=min(total,len(detail["vid_list"]),_integer(detail.get("accessible_episode_cnt")))
            if any(i<=end and ids.get(i)!=v for i,v in guest.items()):return {}
            return ids
        except SourceError as exc:
            if str(exc) in TRANSIENT or str(exc) in ("verification_required","account_required"):
                raise
            return {}

    def detail(self, series_id, *, page_offset=0, locate=0, signed=False, catalogue_numbers=()):
        sid = _identifier(series_id)
        row, local = self._local(sid)
        try:
            return self._detail(sid, row, local, page_offset, locate, signed, catalogue_numbers)
        except SourceError as exc:
            if row or not local or str(exc) not in MISSING_CATALOGUE:
                raise
            # Losing the web catalogue cannot revoke independent local files.
            # Register the same generation-bound IDs, never cached web playback data.
            with self._lock:
                known = self._cards.get(sid, {})
            fallback = dict(id=sid, title=known.get("title") or f"本地补集 · {sid}",
                            author=known.get("author") or "自有片库", intro="", cover="",
                            total=known.get("total", 0), web_visible=[], web_unavailable=True,
                            web_pending=str(exc) in TRANSIENT)
            return self._assemble(sid, fallback, local, {}, {}, set(), set(), set())

    def _detail(self, sid, row, local, page_offset, locate, signed, catalogue_numbers):
        vids, samples = {}, {}
        owner={}
        owner_unavailable=False
        if not row:
            try:
                row, vids, samples = self._online(sid)
            except SourceError as exc:
                if not (signed and self.public_episodes and self.web and str(exc) in TRANSIENT):
                    raise
                # Both guest catalogue pages were unavailable. The user's
                # verified official page may supply metadata, never a grant.
                detail,owner=self._read_owner_catalogue(sid)
                row=_row(detail)
                if row["id"]!=sid or row["total"]!=_episode_count(detail):
                    raise SourceError("not_found")
                row["cover"]=""
            else:
                if signed and self.public_episodes:
                    try:
                        owner=self._owner_choices(sid,row["total"],vids)
                    except SourceError as exc:
                        if str(exc) not in TRANSIENT:
                            raise
                        # The public catalogue may still contain usable full
                        # episodes. It cannot confirm an owner's missing grant.
                        owner_unavailable=True
        # Keep the independently published IDs separate. An account-only ID
        # must never be used to construct a guest request.
        guest_vids=vids
        vids={**vids,**owner}
        # Probe only the requested page, never an entire show. Row offsets
        # include sparse local episodes and may differ from episode numbers.
        public,transient,account_streams=set(),set(),set()
        # A timeout while rechecking an account player is inconclusive.
        # Keep this separate from a guest timeout after an explicit denial.
        owner_pending = {}
        if self.public_episodes and vids:
            # Additional catalogue slots affect the final page boundary only.
            # They do not authorize a web request for any additional vid.
            ordered=sorted(set(vids)|set(local)|set(catalogue_numbers))
            if locate or page_offset>=len(ordered):
                page_offset=(ordered.index(locate)//15*15 if locate in ordered else 0)
            choices=[n for n in ordered[page_offset:page_offset+15] if n in vids and n not in local]
            if choices:
                def check(n):
                    # Only the verified catalogue selects the account path.
                    # A cached guest denial says nothing about that session.
                    try:
                        ok=(self._checked_web_page(sid,n,vids[n]) if n in owner
                            else self._public(sid,n,vids[n]))
                        if ok:
                            return "account" if n in owner else "allowed"
                        return "transient" if owner_unavailable else "denied"
                    except SourceError as exc:
                        if str(exc) in ("verification_required","account_required"):
                            raise
                        # Only an inconclusive account read may use the separate
                        # public player. Require matching series, number and vid
                        # there, with its own positive playback decision. Never
                        # retry explicit denials, or label this an account grant.
                        if str(exc) in TRANSIENT and n in owner:
                            if self._public_alternative(sid,n,vids[n],guest_vids):
                                return "public_after_owner_timeout"
                            return "owner_timeout"
                        return "transient" if owner_unavailable or str(exc) in TRANSIENT else "denied"
                with ThreadPoolExecutor(max_workers=2) as pool:
                    outcomes=list(pool.map(check,choices))
                for n,outcome in zip(choices,outcomes):
                    if owner_unavailable or outcome in ("owner_timeout", "public_after_owner_timeout"):
                        owner_pending[n] = vids[n]
                    if outcome in ("allowed","account","public_after_owner_timeout"):public.add(n)
                    if outcome=="account":account_streams.add(n)
                    if outcome in ("transient", "owner_timeout"):transient.add(n)
                if (not signed and len(transient)==len(choices) and not any(n in samples for n in choices)
                        and not any(n in local for n in ordered[page_offset:page_offset+15])):
                    raise SourceError("page_unavailable")
        result = self._assemble(sid, row, local, vids, samples, public, transient, account_streams)
        if owner:result["web_visible"]=sorted(owner)
        if owner_unavailable:result["web_pending"]=True
        if owner_pending:result["_owner_pending"]=owner_pending
        return result

    def _assemble(self, sid, row, local, vids, samples, public, transient, account_streams):
        local_ids = {n: _local_id(path) for n, path in local.items()}
        episodes = []
        with self._lock:
            for n in sorted(set(vids) | set(local)):
                eid = local_ids[n] if n in local else _episode_id(sid, n, retry=n in transient)
                target = None if n in transient else local.get(n) or samples.get(n)
                if n in public:
                    # A preview and a full stream may share a vid, but must
                    # never share a transcode cache key or bookmark duration.
                    digest=hashlib.sha256(f"public:{sid}:{n}:{vids[n]}".encode()).digest()
                    eid=str(9300000000000000000+int.from_bytes(digest[:8],"big")%100000000000000000)
                    if n in account_streams:
                        eid="94"+eid[2:]
                        target=(sid,n,vids[n],"account")
                    else:
                        target=(sid,n,vids[n])
                preview = bool(target and n not in local and n not in public)
                episodes.append(dict(id=eid, number=n, title=f"第{n}集" + (" · 试看" if preview else ""),
                                     ms=10000 if preview else 0, playable=bool(target), preview=preview,
                                     vid=vids.get(n, "")))
                if n in transient:
                    episodes[-1]["retryable"]=True
                self._episodes[eid] = (sid, n, target)
                self._episodes.move_to_end(eid)
            while len(self._episodes) > 8192:
                self._episodes.popitem(last=False)
        result=dict(row, episodes=episodes, total=max(row["total"], max(local, default=0)),
                    open_count=len(episodes))
        return result

    @staticmethod
    def account_cover(url):
        # Account posters are fetched via the existing isolated image path.
        # Never insert an owner's list or its signed URLs into public search.
        if not _allowed(url, "image"):
            raise SourceError("no_cover")
        return _image(_fetch(url, "image"))

    def cover(self, series_id):
        sid = _identifier(series_id)
        directory = self._directory(sid)
        if directory:
            for name in ("cover.jpg", "cover.png", "cover.webp"):
                cover = directory / name
                if self._file(cover):
                    with cover.open("rb") as f:
                        return _image(b"".join(_blocks(f, MAX_IMAGE, None, time.monotonic() + 5)))
            if self._file(directory / "series.json"):
                raise SourceError("no_cover")
        with self._lock:
            card = self._cards.get(sid)
        url = (card or self.detail(sid))["cover"]
        if not url:
            raise SourceError("no_cover")
        return _image(_fetch(url, "image"))

    def resolve(self, episode_id):
        with self._lock:
            entry = self._episodes.get(_identifier(episode_id))
        if entry is None:
            raise SourceError("not_found")
        sid, n, target = entry
        if not target:
            raise SourceError("official_only")
        if isinstance(target, Path):
            directory = self._directory(sid)
            if (not directory or self._episode_files(directory, n).get(n) != target
                    or _local_id(target) != episode_id):
                raise SourceError("not_found")
        return target

    @contextmanager
    def _video(self, target, cancel, episode_id):
        if isinstance(target,tuple):
            sid,n,vid=target[:3]
            if not self.public_episodes:raise SourceError("official_only")
            if len(target)>3:
                try:
                    if not self._checked_web_page(sid,n,vid):raise SourceError("account_required")
                except SourceError as exc:
                    # The player can go offline between listing and preparation.
                    # Retain the session checks on this ticket even when a
                    # separately confirmed, matching public copy is available.
                    if str(exc) not in TRANSIENT or not self._public_alternative(sid,n,vid):
                        raise
                    url=_direct_location(vid)
                else:
                    raw=self.web.episode_info(vid)
                    if not raw:raise SourceError("official_only")
                    try:url=_validated_location(json.loads(raw))
                    except (TypeError,ValueError,RecursionError):raise SourceError("bad_video") from None
            else:
                if not self._public(sid,n,vid):raise SourceError("official_only")
                url=_direct_location(vid)
            with clear_stream(url,cancel) as chunks:
                yield chunks
        elif isinstance(target, Path):
            with target.open("rb") as f:
                before = os.fstat(f.fileno())
                if before.st_nlink != 1 or _local_id(target, before) != episode_id:
                    raise SourceError("not_found")
                yield _blocks(f, MAX_VIDEO, cancel, time.monotonic()+25, str(before.st_size))
                # Cover replacement between resolve/open as well as edits
                # during the copy. Never publish mixed or mismatched media.
                if (_local_id(target, os.fstat(f.fileno())) != episode_id or
                        self.resolve(episode_id) != target):
                    raise SourceError("not_found")
        else:
            with _open(target, "preview", cancel) as (f, deadline):
                if f.headers.get_content_type() != "video/mp4":
                    raise SourceError("bad_video")
                yield _blocks(f, 8 * 1024 * 1024, cancel, deadline, f.headers.get("Content-Length"))

    def download(self, episode_id, path, cancel=None):
        """Copy one selected, validated MP4; never publish partial downloads."""
        target = self.resolve(episode_id)
        save_video(self._video(target,cancel,episode_id),path,cancel)


@contextmanager
def clear_stream(url, cancel):
    """Read an unprotected, vetted media URL without any account headers."""
    with _open(url,"stream",cancel) as (f,deadline):
        if f.headers.get_content_type() not in ("video/mp4","application/octet-stream","video/quicktime"):
            raise SourceError("bad_video")
        yield _blocks(f,MAX_VIDEO,cancel,deadline,f.headers.get("Content-Length"))


def save_video(stream, path, cancel):
    """Keep partial or invalid downloads out of the encoder."""
    out = Path(path)
    pending = None
    try:
        with stream as chunks, tempfile.NamedTemporaryFile(
                mode="wb", dir=out.parent, delete=False, prefix=".hg-") as f:
            pending = Path(f.name)
            for i, block in enumerate(chunks):
                if i == 0 and block[4:8] != b"ftyp":
                    raise SourceError("bad_video")
                if cancel is not None and cancel.is_set():
                    raise SourceError("cancelled")
                f.write(block)
            if not f.tell():
                raise SourceError("bad_video")
        if cancel is not None and cancel.is_set():
            raise SourceError("cancelled")
        os.replace(pending, out)
    except OSError:
        raise SourceError("read_failed") from None
    finally:
        if pending:
            pending.unlink(missing_ok=True)
