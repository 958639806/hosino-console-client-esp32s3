"""Paired, single-owner short-video gateway. Only exported clip IDs can be streamed."""
from __future__ import annotations
import argparse
from collections import OrderedDict
from concurrent.futures import ThreadPoolExecutor
from contextlib import closing
import hashlib
import hmac
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
import json
import logging
import os
from pathlib import Path
import re
import socket
import tempfile
import threading
import time
from urllib.parse import urlsplit, parse_qs
from catalog import Catalog, Details, ID, MAX_MS, SEEDS, NotPlayable, clean
from transcode import probe_video, output_size, stream_flv, TranscodeError
from social import Library

LOG = logging.getLogger("dy")
PROFILES = {"standard": (20, 800), "lite": (15, 550), "clear": (24, 1100)}
MAX_CLIPS = 12
SEEK_TIMEOUT = 5.0
WAIT = {"status": "preparing"}
ACCOUNT_TABS = frozenset(("me", "my_posts", "my_likes", "my_favorites", "my_history"))
ACCOUNT_PAGE = 12
ACCOUNT_LIMIT = 120
ACCOUNT_ERRORS = frozenset(("login_required", "verification_required", "browser_busy",
                            "browser_timeout", "browser_unavailable", "history_disabled",
                            "section_unavailable", "profile_unavailable", "page_unavailable"))
_PRIVATE_TEXT = re.compile(
    r"(?i)(?:[a-z][a-z0-9+.-]*://|//|www\.)\S+|\b(?:bearer|basic)\s+\S+|"
    r"\b(?:authorization|cookie|set-cookie|sessionid(?:_ss)?|sid_guard|msToken|"
    r"access_token|refresh_token|device_token|token|password|api_key)\s*[:=]|"
    r"[A-Za-z0-9_-]{32,}"
)


def page(path, tab, query="", *, offset=None):
    req = {"tab": tab, "offset": offset} if tab in ACCOUNT_TABS else {"tab": tab, "query": query}
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
        s.settimeout(34)
        s.connect(path)
        s.sendall(json.dumps(req, ensure_ascii=False).encode() + b"\n")
        with s.makefile("rb") as f:
            return json.loads(f.readline(65536))


def error(code):
    return {"status": "error", "error": code}


def valid_account_offset(tab, offset):
    return (tab in ACCOUNT_TABS and type(offset) is int and 0 <= offset <= ACCOUNT_LIMIT
            and offset % ACCOUNT_PAGE == 0 and (tab != "me" or offset == 0))


def _text(value, budget):
    # Respect the watch's fixed UTF-8 buffers even for emoji and mixed scripts.
    value = clean(value, 512)
    if _PRIVATE_TEXT.search(value):
        return ""
    return value.encode("utf8")[:budget].decode("utf8", "ignore")


def _count(value, budget=31):
    if type(value) not in (int, str):
        return ""
    text = clean(str(value), 32).replace(",", "").replace(" ", "")
    if len(text.encode("utf8")) <= budget and re.fullmatch(r"[0-9]{1,12}(?:\.[0-9]{1,3})?[万亿wWkK]?\+?", text):
        return text
    return ""


def account_result(tab, offset, data):
    """Project the local browser's response onto the device's read-only schema."""
    if not isinstance(data, dict):
        return error("page_unavailable"), None
    if data.get("error"):
        reason = data["error"]
        return error(reason if reason in ACCOUNT_ERRORS else "page_unavailable"), None
    source = data.get("profile") or {}
    if not isinstance(source, dict) or data.get("offset", offset) != offset:
        return error("page_unavailable"), None
    profile = {"nickname": _text(source.get("nickname"), 111),
               "signature": _text(source.get("signature"), 335)}
    for key in ("following", "followers", "liked", "works"):
        profile[key] = _count(source.get(key))
    if tab == "me" and not profile["nickname"]:
        return error("profile_unavailable"), None
    identity = data.get("account_key")
    if not isinstance(identity, str) or not re.fullmatch(r"[a-fA-F0-9]{64}", identity):
        identity = hashlib.sha256(profile["nickname"].encode()).hexdigest() if profile["nickname"] else None
    # No public catalogue lookup here. Private/long works are still useful in
    # the list and a failed public lookup must not turn it into an empty page.
    rows = [] if tab == "me" else data.get("items")
    if not isinstance(rows, list):
        return error("section_unavailable"), None
    items, seen = [], set()
    for row in rows[:ACCOUNT_PAGE]:
        uid = row.get("id") if isinstance(row, dict) else None
        if not isinstance(uid, str) or not ID.fullmatch(uid) or uid in seen:
            continue
        seen.add(uid)
        ms = row.get("ms", 0)
        ms = ms if type(ms) is int and 0 <= ms <= 86400000 else 0
        playable = row.get("playable", True) is True and (not ms or 500 <= ms <= MAX_MS)
        items.append(dict(id=uid, title=_text(row.get("title"), 263), author=_text(row.get("author"), 111),
                          ms=ms, likes=_count(row.get("likes"), 15) or "0", playable=playable))
    if rows and not items:
        return error("section_unavailable"), None
    more = bool(items) and offset < ACCOUNT_LIMIT and (data.get("more") is True or len(rows) > ACCOUNT_PAGE)
    return dict(status="ready", tab=tab, profile=profile, items=items, more=more, offset=offset), identity


class Clip:
    def __init__(self, directory, uid, profile):
        self.path = directory / (uid + "-" + profile + ".flv")
        self.uid, self.profile = uid, profile
        self.cancel = threading.Event()
        self.ready = threading.Event()
        self.meta = WAIT
        self.end = False
        self.written = self.readers = self.failed_at = 0
        self.updated = time.monotonic()
        self.condition = threading.Condition()

    def read(self, *, seek_pending=None):
        offset = 0
        with self.path.open("rb") as f:
            while True:
                with self.condition:
                    timeout = 25
                    if seek_pending and seek_pending[0]:
                        timeout = seek_pending[0] - time.monotonic()
                        if timeout <= 0:
                            raise TimeoutError()
                    if not self.condition.wait_for(lambda: self.end or self.written > offset, timeout=timeout):
                        raise TimeoutError()
                    if self.failed_at:
                        raise ConnectionAbortedError()
                    if self.end and offset == self.written:
                        return
                    count = min(32768, self.written-offset)
                data = f.read(count)
                if not data:
                    raise ConnectionAbortedError()
                offset += len(data)
                yield data

    def seek(self, start_ms):
        # Every MJPEG picture is independently decodable. Start at the frame
        # covering the requested instant, and trim the crossing PCM packet to
        # the same boundary. Keep the cached FLV immutable for other readers.
        fps = self.meta["fps"]
        origin = round((start_ms * fps // 1000) * 1000 / fps)
        pending = [time.monotonic() + SEEK_TIMEOUT]
        buf, result = bytearray(), bytearray()
        header = True
        tracks = set()
        for block in self.read(seek_pending=pending):
            buf.extend(block)
            pos = 0
            if header:
                if len(buf) < 13:
                    continue
                if buf[:13] != b"FLV\x01\x05\0\0\0\x09\0\0\0\0":
                    raise ConnectionAbortedError()
                result.extend(buf[:13])
                pos, header = 13, False
            while len(buf)-pos >= 11:
                n = int.from_bytes(buf[pos+1:pos+4], "big")
                if n > 256*1024 or n < 1:
                    raise ConnectionAbortedError()
                if len(buf)-pos < n+15:
                    break
                kind = buf[pos]
                pts = int.from_bytes(buf[pos+4:pos+7], "big") | buf[pos+7] << 24
                start = pos + 11
                pos += n+15
                if kind == 18:
                    # Keep the encoder's geometry and codec metadata at t=0.
                    pts = origin
                elif kind == 8 and pts < origin:
                    skip = round((origin-pts)*22050/1000)*2
                    if skip >= n-1:
                        continue
                    start += skip
                    n -= skip
                    pts = origin
                elif pts < origin-1:
                    continue
                if kind in (8,9):
                    tracks.add(kind)
                pts = max(0, pts-origin)
                result += bytes([kind]) + n.to_bytes(3,"big") + (pts & 0xffffff).to_bytes(3,"big")
                result += bytes([pts >> 24,0,0,0])
                if kind == 8:
                    result += b"\x3a" + buf[start+1:pos-4]
                else:
                    result += buf[start:pos-4]
                result += (11+n).to_bytes(4,"big")
                if len(tracks) == 2 and (pending[0] or len(result) >= 16384):
                    pending[0] = None
                    yield bytes(result)
                    result.clear()
                elif pending[0] and len(result)>96*1024:
                    raise ConnectionAbortedError()
            del buf[:pos]
        if pending[0] or buf:
            raise ConnectionAbortedError()
        if result:
            yield bytes(result)


class Gateway:
    # Subclasses may serve longer programmes on their own isolated instance.
    max_duration_ms = 181_000
    max_encoded_bytes = 48 * 1024 * 1024
    resolution_error = output_error = "too_long"

    def __init__(self, cfg):
        self.cfg, self.catalog = cfg, Catalog()
        self.details = Details(self.catalog)
        self.lib = Library(cfg.state)
        self.directory = cfg.state / "media"
        self.directory.mkdir(exist_ok=True, mode=0o700)
        for f in self.directory.iterdir():
            if re.fullmatch(r"[0-9]{19}-(standard|lite|clear)\.flv|src-[\w-]+\.mp4", f.name):
                f.unlink()
        self.lock = threading.RLock()
        self.pages, self.jobs, self.known = OrderedDict(), OrderedDict(), OrderedDict()
        self.account_identity = None
        self.account_only = set()
        self.account_epoch = 0
        self.hot = None
        self.hot_refresh = False
        self.play_generation = 0
        self.readers = ThreadPoolExecutor(max_workers=1, thread_name_prefix="catalog")
        self.work = ThreadPoolExecutor(max_workers=2, thread_name_prefix="clip")
        # Reserve a second slot for the next clip. The service's CPU and
        # memory limits apply to both processes together. One long current
        # clip must not block a swipe until its final frame is encoded.
        self.encoder = threading.BoundedSemaphore(2)
        self.demand = set()
        self.seed_index = 0
        self.remember([{"id": uid} for uid in SEEDS] + self.lib.list("saved") + self.lib.list("history"))

    def remember(self, items):
        with self.lock:
            for item in items:
                uid = item["id"]
                self.account_only.discard(uid)
                self.known[uid] = {**self.known.get(uid, {}), **item}
                self.known.move_to_end(uid)
            while len(self.known) > 480:
                uid, _ = self.known.popitem(last=False)
                self.account_only.discard(uid)

    def _clear_account(self, *, forget=False):
        # Called under self.lock. Keep outstanding tickets in the queue budget,
        # but do not let a reader from an earlier generation refill the cache.
        self.account_epoch += 1
        for key in list(self.pages):
            if key[0] in ACCOUNT_TABS and self.pages[key][0] is not WAIT:
                del self.pages[key]
        if forget:
            self.account_identity = None
            for uid in self.account_only:
                self.known.pop(uid, None)
            self.account_only.clear()

    def _browse_account(self, key, epoch):
        started = time.monotonic()
        tab, offset = key
        with self.lock:
            if self.account_epoch != epoch:
                self.pages.pop(key, None)
                return
        try:
            # MaxConnections=1: the previous one-shot worker may have
            # replied just before systemd releases its socket slot. Retry
            # only a reset of this read-only call, never a platform error.
            delays = (0, .20, .45, .80)
            for attempt, delay in enumerate(delays):
                if delay:
                    time.sleep(delay)
                    with self.lock:
                        if self.account_epoch != epoch:
                            self.pages.pop(key, None)
                            return
                try:
                    raw = page(self.cfg.page_socket, tab, offset=offset)
                    break
                except (ConnectionResetError, BrokenPipeError):
                    if attempt + 1 == len(delays):
                        raise
            value, identity = account_result(tab, offset, raw)
        except Exception as exc:
            LOG.info("account tab=%s error=%s", tab, type(exc).__name__)
            value, identity = error("page_unavailable"), None
        with self.lock:
            if self.account_epoch != epoch:
                self.pages.pop(key, None)
                return
            if value.get("error") in ("login_required", "verification_required", "profile_unavailable"):
                self._clear_account(forget=True)
            elif identity:
                if self.account_identity and self.account_identity != identity:
                    self._clear_account(forget=True)
                self.account_identity = identity
            # Keep private titles and profile fields out of the shared public
            # catalogue. Preparation still resolves real public media by ID.
            for row in value.get("items", ()):
                uid = row["id"]
                if row["playable"] and uid not in self.known:
                    self.remember([{"id": uid}])
                    self.account_only.add(uid)
            self.pages[key] = (value, time.monotonic() + (20 if value.get("status") == "ready" else 3))
        LOG.info("feed tab=%s total_ms=%d result=%s", tab, (time.monotonic()-started)*1000, value["status"])

    def _browse(self, key, profile=None, generation=None):
        tab, query = key
        started = time.monotonic()
        page_done = started
        lead = None

        def warm(row):
            nonlocal lead
            with self.lock:
                if (generation != self.play_generation or profile not in PROFILES or
                        any(not job.end for job in self.jobs.values())):
                    return
                # A verified item is already part of this batch. Never add
                # unpublished IDs to the set that the HTTP API can stream.
                job = self._start(row["id"], profile, speculative=True)
                if job:
                    lead = row["id"]
        try:
            if tab == "author":
                info, _, rows = self.details.lookup(query)
                data = {"items": [info] + rows}
            elif tab == "search" and ID.fullmatch(query):
                data = {"items": [{"id":query}]}
            else:
                data = page(self.cfg.page_socket, tab, query)
            page_done = time.monotonic()
            items = data.get("items") or []
            if tab != "comments":
                items = [i for i in items if isinstance(i, dict) and ID.fullmatch(str(i.get("id","")))]
                if tab in ("recommend","following","search","hot") and (items or not data.get("error")):
                    hint = warm if tab == "hot" and profile in PROFILES else None
                    items = self.details.playable(items, on_first=hint)
                    if not items:
                        data = {"error":"no_short_videos"}
                    elif tab == "hot":
                        # Put the first two quick starts up front while
                        # preserving the order within each group.
                        short = [row for row in items if row.get("ms",0) <= 40000][:2]
                        items = short + [row for row in items if row not in short]
                        if lead:
                            items.sort(key=lambda row: row["id"] != lead)
                self.remember(items[:16])
            value = {"status":"ready","tab":tab,"items":items[:16]} if items else error(data.get("error") or "empty")
        except Exception as exc:
            LOG.info("browse=%s error=%s", tab, type(exc).__name__)
            value = error("page_unavailable")
        with self.lock:
            if tab == "hot":
                self.hot_refresh = False
            self.pages[key] = (value, time.monotonic() + (90 if value.get("items") else 12))
            if tab == "hot" and value.get("items"):
                self.hot = (value, time.monotonic())
            if tab == "recommend" and value.get("items"):
                # Only warm the first item when a user has entered the feed.
                if not self.demand:
                    self._start(value["items"][0]["id"], profile or "standard")
        LOG.info("feed tab=%s page_ms=%d total_ms=%d primed=%d result=%s", tab,
                 (page_done-started)*1000, (time.monotonic()-started)*1000, int(bool(lead)), value["status"])

    def feed(self, tab, query="", refresh=False, offset=0, profile=None):
        account = tab in ACCOUNT_TABS
        if account and (query or not valid_account_offset(tab, offset)):
            return error("query")
        if tab == "hot":
            query = ""
        profile = profile if profile in PROFILES else None
        key = tab, offset if account else query
        with self.lock:
            if tab in ("saved","history"):
                rows = self.lib.list(tab)
                self.remember(rows)
                return dict(status="ready",tab=tab,items=rows[offset:offset+16],more=len(rows)>offset+16)
            if tab == "picks":
                if refresh:
                    self.seed_index = (self.seed_index + 3) % len(SEEDS)
                seq = SEEDS[self.seed_index:]+SEEDS[:self.seed_index]
                return {"status":"ready","tab":"picks","items":[self.known.get(uid,{"id":uid}) for uid in seq]}
            if not account and tab not in ("recommend","following","hot","search","author","comments"):
                return error("bad_tab")
            if tab in ("author","comments") and (not ID.fullmatch(query) or query not in self.known):
                return error("not_found")
            if tab == "search" and not 1 <= len(query) <= 48:
                return error("query")
            now = time.monotonic()
            prior = self.pages.get(key)
            stale = (tab == "hot" and not refresh and self.hot and now-self.hot[1] < 12*3600)
            if stale and self.hot_refresh and prior and prior[0] is WAIT:
                return self.hot[0]
            if prior and (prior[0] is WAIT or (not refresh and now < prior[1])):
                return prior[0]
            if sum(item[0] is WAIT for item in self.pages.values()) >= 3:
                return self.hot[0] if stale else error("browser_busy")
            if account and refresh:
                self._clear_account()
            for k in list(self.pages):
                if len(self.pages) < 28:
                    break
                if self.pages[k][0] is not WAIT:
                    del self.pages[k]
            self.pages[key] = WAIT, now
            if account:
                self.readers.submit(self._browse_account, key, self.account_epoch)
                return WAIT
            if tab == "hot":
                self.hot_refresh = bool(stale)
            self.readers.submit(self._browse, key, None if stale else profile, self.play_generation)
            if stale:
                self.remember(self.hot[0]["items"])
                return self.hot[0]
            return WAIT

    def _encode(self, job):
        uid = job.uid
        fps, kbps = PROFILES[job.profile]
        start = time.monotonic()
        try:
            if job.cancel.is_set():
                raise NotPlayable("cancelled")
            item, urls, _ = self.details.lookup(uid)
            if not getattr(job, "speculative", False):
                self.remember([item])
            with tempfile.TemporaryDirectory(dir=self.directory) as tmpdir:
                video = Path(tmpdir)/"source.mp4"
                self.catalog.download(uid, urls, video, job.cancel)
                info = probe_video(video, self.cfg.ffprobe)
                if info.duration_ms > self.max_duration_ms:
                    raise NotPlayable("too_long")
                if info.width*info.height > 4200000:
                    raise NotPlayable(self.resolution_error)
                width,height = output_size(info)
                meta = dict(item,status="ready",w=width,h=height,ms=info.duration_ms,
                            fps=fps,pcm=22050,profile=job.profile)
                with self.encoder, job.path.open("wb",buffering=0) as out:
                    chunks = stream_flv(video,info,self.cfg.ffmpeg,fps=fps,video_kbps=kbps,
                                        cancel=job.cancel,native_flv=not self.cfg.stock)
                    with closing(chunks):
                        for block in chunks:
                            if job.written+len(block) > self.max_encoded_bytes:
                                raise NotPlayable(self.output_error)
                            out.write(block)
                            with job.condition:
                                job.written += len(block)
                                if not job.ready.is_set() and job.written >= (49152 if type(self) is Gateway else 96000):
                                    job.meta = meta
                                    job.ready.set()
                                    LOG.info("first_buffer profile=%s elapsed_ms=%d", job.profile,
                                             (time.monotonic()-start)*1000)
                                job.condition.notify_all()
                    job.meta = meta
        except Exception as exc:
            job.failed_at = time.monotonic()
            code = str(exc) if isinstance(exc, NotPlayable) else "encoder" if isinstance(exc, TranscodeError) else "source_error"
            LOG.info("clip profile=%s error=%s cause=%s",job.profile,code,type(exc).__name__)
            job.meta = error(code)
            job.path.unlink(missing_ok=True)
        finally:
            with self.lock, job.condition:
                # A switch can race the successful encoder's last yield.
                # A complete, valid file remains usable even if the caller
                # stopped waiting for it a moment before EOF.
                if not job.failed_at and job.meta.get("status") == "ready":
                    job.cancel.clear()
                job.end = True
                job.ready.set()
                job.condition.notify_all()
            LOG.info("clip profile=%s bytes=%d elapsed_ms=%d result=%s",job.profile,
                     job.written, (time.monotonic()-start)*1000, job.meta["status"])

    def _start(self, uid, profile, speculative=False):
        key = (uid, profile)
        job = self.jobs.get(key)
        if job and job.end and job.failed_at and (time.monotonic()-job.failed_at > 2 or job.cancel.is_set()):
            del self.jobs[key]
            job = None
        if not job:
            for k in list(self.jobs):
                if len(self.jobs) < MAX_CLIPS:
                    break
                old = self.jobs[k]
                if old.end and not old.readers and k not in self.demand:
                    old.path.unlink(missing_ok=True)
                    del self.jobs[k]
            if len(self.jobs) >= MAX_CLIPS:
                return None
            job = self.jobs[key] = Clip(self.directory,uid,profile)
            job.speculative = speculative
            self.work.submit(self._encode, job)
        self.jobs.move_to_end(key)
        return job

    def prepare(self, uid, profile, following):
        with self.lock:
            if profile not in PROFILES or uid not in self.known:
                return error("not_found")
            self.play_generation += 1
            self.demand = {(uid,profile)}
            if following and following != uid and following in self.known:
                self.demand.add((following,profile))
            for key, item in self.jobs.items():
                if key not in self.demand and not item.end and not item.readers:
                    item.cancel.set()
            job = self._start(uid,profile)
            if not job:
                return error("busy")
            if len(self.demand)>1:
                self._start(following,profile)
        if not job.ready.wait(.65) or job.cancel.is_set():
            return WAIT
        return dict(job.meta,saved=self.lib.is_saved(uid))

    def close(self):
        with self.lock:
            for item in self.jobs.values():
                item.cancel.set()
        self.readers.shutdown(wait=True,cancel_futures=True)
        self.work.shutdown(wait=True,cancel_futures=True)
        self.details.close()


class Server(ThreadingHTTPServer):
    daemon_threads = True
    def handle_error(self,*args):
        LOG.warning("request interrupted")


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    record_seeks = False
    def log_message(self,*args):
        pass

    def reply(self,code,result):
        data=json.dumps(result,separators=(",",":"),ensure_ascii=False).encode()
        self.send_response(code)
        self.send_header("Content-Type","application/json; charset=utf-8")
        self.send_header("Content-Length",str(len(data)))
        self.send_header("Cache-Control","no-store")
        self.end_headers()
        self.wfile.write(data)

    def send_stream(self, uid, profile, start_ms=0):
        app=self.server.gateway
        with app.lock:
            clip=app.jobs.get((uid,profile))
            if (not clip or clip.cancel.is_set() or clip.meta.get("status")!="ready" or
                    (getattr(clip,"speculative",False) and uid not in app.known)):
                return self.reply(404,error("not_ready"))
            if start_ms >= clip.meta["ms"]:
                return self.reply(416,error("position"))
            clip.readers+=1
        blocks = clip.seek(start_ms) if start_ms else clip.read()
        check = getattr(app,"stream_guard",None) if clip.meta.get("licensed") else None
        try:
            try:
                first = next(blocks)
            except (TimeoutError, FileNotFoundError, ConnectionAbortedError, StopIteration):
                return self.reply(503,error("not_ready"))
            if check and not check(uid):
                return self.reply(403,error("license_invalid"))
            next_check = time.monotonic()+1
            self.send_response(200)
            self.send_header("Content-Type","video/x-flv")
            self.send_header("Cache-Control","private, no-store")
            self.send_header("Accept-Ranges","none")
            self.send_header("Connection","close")
            self.close_connection=True
            if clip.end and not start_ms:
                self.send_header("Content-Length",str(clip.written))
            self.end_headers()
            self.wfile.write(first)
            if not start_ms or self.record_seeks:
                try:
                    app.lib.seen(clip.meta)
                except Exception as exc:
                    # Once headers and media have been sent a history failure
                    # must not tear down the stream or emit a second response.
                    LOG.warning("history unavailable: %s", type(exc).__name__)
            for block in blocks:
                if check and time.monotonic()>=next_check:
                    if not check(uid):
                        self.close_connection=True
                        return
                    next_check=time.monotonic()+1
                self.wfile.write(block)
        finally:
            blocks.close()
            with app.lock:
                clip.readers-=1

    def dispatch(self):
        self.connection.settimeout(18)
        app=self.server.gateway
        if self.path=="/v1/health" and self.command=="GET":
            return self.reply(200,dict(ok=True,version=1))
        key=hashlib.sha256(self.headers.get("Authorization","").encode()).digest()
        if not hmac.compare_digest(key,self.server.auth):
            self.close_connection=True
            return self.reply(401,error("unpaired"))
        if len(self.path)>1024 or self.headers.get("Content-Length","0")!="0" or self.headers.get("Transfer-Encoding"):
            self.close_connection=True
            return self.reply(400,error("request"))
        u=urlsplit(self.path)
        args=parse_qs(u.query,max_num_fields=6)
        q=lambda n,default="":args.get(n,[default])[0]
        if self.command=="GET":
            if u.path=="/v1/feed":
                if any(tab in ACCOUNT_TABS for tab in args.get("tab", ())):
                    fields = parse_qs(u.query, keep_blank_values=True, max_num_fields=6)
                    if (set(fields) - {"tab", "q", "fresh", "offset"}
                            or any(len(v) != 1 for v in fields.values()) or fields.get("q", [""]) != [""]
                            or q("fresh", "0") not in ("0", "1") or not re.fullmatch(r"[0-9]{1,3}", q("offset", "0"))):
                        return self.reply(400, error("query"))
                    offset = int(q("offset", "0"))
                    if not valid_account_offset(q("tab"), offset):
                        return self.reply(400, error("query"))
                    return self.reply(200, app.feed(q("tab"), "", q("fresh") == "1", offset))
                params = (q("tab","recommend"),clean(q("q"),49),q("fresh")=="1",
                          max(0,min(int(q("offset","0")),120)))
                if params[0] in ("hot","recommend") and q("profile") in PROFILES:
                    return self.reply(200,app.feed(*params, profile=q("profile")))
                return self.reply(200,app.feed(*params))
            m=re.fullmatch(r"/v1/prepare/([1-9][0-9]{18})",u.path)
            if m:
                return self.reply(200,app.prepare(m[1],q("profile","standard"),q("next")))
            m=re.fullmatch(r"/v1/streams/([1-9][0-9]{18})-(standard|lite|clear)(?:-([0-9]{1,9}))?\.flv",u.path)
            if m and not u.query:
                return self.send_stream(m[1],m[2],int(m[3] or "0"))
        elif self.command=="POST":
            m=re.fullmatch(r"/v1/saved/([1-9][0-9]{18})/(add|remove)",u.path)
            if m and m[1] in app.known:
                return self.reply(200,dict(status="ready",saved=app.lib.mark(app.known[m[1]],m[2]=="add")))
            if u.path=="/v1/history/clear":
                app.lib.clear_history()
                return self.reply(200,dict(status="ready"))
        return self.reply(404,error("route"))

    def do_GET(self):
        try:
            self.dispatch()
        except (ConnectionError,TimeoutError):
            self.close_connection=True
        except ValueError:
            self.reply(400,error("bad_request"))
    do_POST=do_GET


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--port",type=int,default=18796)
    parser.add_argument("--token-file",type=Path,required=True)
    parser.add_argument("--state",type=Path,required=True)
    parser.add_argument("--ffmpeg",default="ffmpeg")
    parser.add_argument("--ffprobe",default="ffprobe")
    parser.add_argument("--stock",action="store_true")
    parser.add_argument("--page-socket",default="/run/hosino-dy-page.sock")
    cfg=parser.parse_args()
    os.umask(0o077)
    logging.basicConfig(level=logging.INFO)
    cfg.state.mkdir(mode=0o700,parents=True,exist_ok=True)
    token=cfg.token_file.read_text("utf8").strip()
    if not re.fullmatch(r"[!-~]{24,192}",token):
        raise SystemExit("Invalid device pairing")
    with Server(("127.0.0.1",cfg.port),Handler) as server:
        server.auth=hashlib.sha256(("Bearer "+token).encode()).digest()
        server.gateway=Gateway(cfg)
        try:
            server.serve_forever()
        finally:
            server.gateway.close()


if __name__=="__main__":
    main()
