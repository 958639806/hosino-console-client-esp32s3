"""Public Douyin player metadata and bounded single-origin media downloads."""
from __future__ import annotations

import json
import re
import ssl
from http.client import HTTPException
import queue
from collections import OrderedDict
from concurrent.futures import FIRST_COMPLETED, ThreadPoolExecutor, wait
import threading
import time
import urllib.request as http
from pathlib import Path
from urllib.parse import urlsplit

ID = re.compile(r"[1-9][0-9]{18}")
UA = ("Mozilla/5.0 (iPhone; CPU iPhone OS 17_5 like Mac OS X) AppleWebKit/605.1.15 "
      "Version/17.5 Mobile/15E148 Safari/604.1")
SSR = re.compile(r"<script(?:\s[^>]*)?>\s*window\._SSR_DATA\s*=\s*")
MAX_SOURCE = 64 * 1024 * 1024
MAX_MS = 180000
DETAIL_BUDGET = 4.8
SEEDS = ("7711719786502094323", "7717234170564496674", "7706007105471827099",
         "7717528514447409097", "7686678883739780786", "7708571677428356537",
         "7507631614085664058", "7660872948165262579", "7718163832251088192")


class NotPlayable(Exception):
    pass


def clean(s, n):
    if not isinstance(s, str):
        return ""
    return " ".join(re.sub(r"[\x00-\x1f\x7f-\x9f\u202a-\u202e\u2066-\u2069]", " ", s[:1200])
                    .encode("utf8", "replace").decode().split())[:n]


def parse(document, uid):
    match = SSR.search(document)
    if not match:
        raise NotPlayable("page_unavailable")
    try:
        store = json.JSONDecoder().raw_decode(document, match.end())[0]["data"]["storeState"]
        row = store["detail"]["videoData"]["result"]
        model = json.loads(row["video_model"])
        if row["gid"] != uid or row["video_id"] != model["video_id"] or model["status"] != 10 or model["media_type"] != "video":
            raise NotPlayable("not_video")
        duration = int(float(model["video_duration"]) * 1000)
        if not 500 <= duration <= MAX_MS:
            raise NotPlayable("too_long")
        author = clean((row.get("media_user") or {}).get("screen_name"), 36)
        item = dict(id=uid, title=clean(row.get("title"), 96), author=author,
                    ms=duration, likes=str(row.get("digg_count") or 0)[:12])
        formats = []
        for entry in model["video_list"]:
            meta = entry.get("video_meta", {})
            width, height, size = (meta.get(k) for k in ("vwidth", "vheight", "size"))
            if (meta.get("vtype") != "mp4" or meta.get("codec_type") != "h264"
                    or any(type(x) is not int or x <= 0 for x in (width, height, size))
                    or max(width, height) > 4096 or width * height > 4200000 or size > MAX_SOURCE):
                continue
            backups = entry.get("backup_url", [])
            if not isinstance(backups, list):
                backups = [backups]
            for rank, addr in enumerate([entry.get("main_url", "")] + backups[:2]):
                if not isinstance(addr,str) or len(addr)>8192 or re.search(r"[\x00-\x20\\\x7f]",addr):
                    continue
                try:
                    url = urlsplit(addr)
                    if (url.scheme!="https" or url.port not in (None,443) or url.username is not None
                            or url.password is not None or not (url.hostname or "").endswith(".douyinvod.com")):
                        continue
                except ValueError:
                    continue
                formats.append((min(width,height)<240,size,rank,addr))
        if not formats:
            raise NotPlayable("no_source")
        related = []
        for alt in (store.get("user-page") or {}).get("videoList", {}).get("result", [])[:20]:
            vid = str(alt.get("gid", ""))
            if ID.fullmatch(vid) and vid != uid and 0.5 <= float(alt.get("duration") or 0) <= MAX_MS / 1000:
                related.append(dict(id=vid, author=author, title=clean(alt.get("title"), 96)))
        return item, list(dict.fromkeys(f[-1] for f in sorted(formats))), related
    except (AttributeError, KeyError, TypeError, ValueError, OverflowError, IndexError) as exc:
        raise NotPlayable("not_video") from exc


class NoRedirect(http.HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


class Details:
    """Share a bounded in-memory set of public lookups across lists and playback."""
    def __init__(self, catalog):
        self.catalog = catalog
        self.lock = threading.Lock()
        self.pool = ThreadPoolExecutor(max_workers=3, thread_name_prefix="detail")
        self.recent = OrderedDict()

    def _resolve(self, uid):
        try:
            item, urls, related = self.catalog.lookup(uid)
            if not 500 <= item["ms"] <= MAX_MS:
                return "too_long"
            if not urls or item["id"] != uid:
                return "no_source"
            return item, urls, related
        except NotPlayable as exc:
            return str(exc)
        except Exception:
            return "page_unavailable"

    def _lookup(self, uid):
        with self.lock:
            now = time.monotonic()
            if uid in self.recent:
                when, future = self.recent[uid]
                if not future.done():
                    return future
                result = future.result()
                # A temporary upstream failure should recover quickly. Long
                # clips stay long. CDN URLs are transient and memory-only.
                ttl = 300 if result in ("too_long", "not_video") else 2 if isinstance(result, str) else 90
                if now - when < ttl:
                    self.recent.move_to_end(uid)
                    return future
            future = self.pool.submit(self._resolve, uid)
            self.recent[uid] = now, future
            self.recent.move_to_end(uid)
            while len(self.recent) > 192:
                self.recent.popitem(last=False)
            return future

    def lookup(self, uid):
        result = self._lookup(uid).result(timeout=8)
        if isinstance(result, str):
            raise NotPlayable(result)
        return result

    def playable(self, rows, on_first=None):
        start = time.monotonic()
        deadline = start + DETAIL_BUDGET
        candidates = {}
        for row in rows:
            uid = str(row.get("id", ""))
            ms = row.get("ms")
            if type(ms) is int and (ms > MAX_MS or 0 < ms < 500):
                continue
            if ID.fullmatch(uid):
                candidates.setdefault(uid, row)
            if len(candidates) >= 24:
                break
        todo = iter(candidates)
        found, pending = {}, {}
        primed = False
        # A slow page should never leave a queued batch behind the playback jobs.
        while time.monotonic() < deadline and len(found) < 16:
            while len(pending) < 3 and len(pending) + len(found) < 16:
                uid = next(todo, None)
                if uid is None:
                    break
                pending[self._lookup(uid)] = uid
            if not pending:
                break
            completed, _ = wait(pending, timeout=max(0,deadline-time.monotonic()), return_when=FIRST_COMPLETED)
            for future in completed:
                uid = pending.pop(future)
                result = future.result()
                if isinstance(result, str):
                    continue
                item = dict(result[0])
                for key, size in (("title",96),("author",36)):
                    if not item.get(key):
                        item[key] = clean(candidates[uid].get(key),size)
                found[uid] = item
            if on_first and not primed and found:
                # Commit to the first verified short clip. Its preparation
                # overlaps the remaining lookups rather than following them.
                head = next((found[k] for k in candidates if k in found and found[k]["ms"] <= 40000), None)
                if head:
                    primed = True
                    on_first(head)
            # Keep the original ceiling for sparse or failing pages. Once a
            # useful group exists, don't hold it behind a slow last detail.
            if len(found) >= 5:
                deadline = min(deadline, max(start + 1.3, time.monotonic() + .18))
        return [found[uid] for uid in candidates if uid in found][:16]

    def close(self):
        self.pool.shutdown(wait=True, cancel_futures=True)


class Catalog:
    def __init__(self):
        self.context = ssl.create_default_context()

    def get(self, address, referer=None):
        headers = {"User-Agent": UA}
        if referer:
            headers["Referer"] = referer
        opener = http.build_opener(http.ProxyHandler({}), NoRedirect(), http.HTTPSHandler(context=self.context))
        return opener.open(http.Request(address, headers=headers), timeout=2.5 if referer else 4)

    def lookup(self, uid):
        if not ID.fullmatch(uid):
            raise NotPlayable("bad_id")
        for attempt in range(2):
            try:
                with self.get("https://jingxuan.douyin.com/m/video/" + uid) as res:
                    return parse(res.read(2 * 1024 * 1024).decode("utf8", "ignore"), uid)
            except (OSError, HTTPException) as exc:
                if attempt or (getattr(exc,"code",0) in (401,403,404,429)):
                    raise NotPlayable("page_unavailable") from exc

    def _connect(self, uid, formats, cancel):
        # First usable response wins. Slower connections never download the
        # rest of the video and are closed by their own short-lived workers.
        results = queue.Queue()
        done = threading.Event()
        guard = threading.Lock()
        def race(addr):
            response = None
            try:
                if not done.is_set() and not cancel.is_set():
                    response = self.get(addr,"https://jingxuan.douyin.com/m/video/" + uid)
                    prefix = response.read(64)
                    declared = response.headers.get("Content-Length")
                    if (prefix[4:8] == b"ftyp" and (declared is None or 1024<=int(declared)<=MAX_SOURCE)):
                        with guard:
                            if not done.is_set() and not cancel.is_set():
                                done.set()
                                results.put((response,prefix,addr))
                                response = None
                                return
            except (OSError, ValueError, HTTPException):
                pass
            finally:
                if response is not None:
                    response.close()
            results.put(None)
        for url in formats:
            threading.Thread(target=race,args=(url,),daemon=True).start()
        deadline=time.monotonic()+6
        left=len(formats)
        while left and not cancel.is_set() and time.monotonic()<deadline:
            try:pair=results.get(timeout=.1)
            except queue.Empty:continue
            if pair:return pair
            left-=1
        with guard:
            done.set()
            while not results.empty():
                pair=results.get_nowait()
                if pair:pair[0].close()
        return None

    def download(self, uid, formats, destination, cancel):
        end = time.monotonic() + 25
        remaining=list(dict.fromkeys(formats[:4]))
        for _ in range(3):
            candidates=remaining[:2]
            if not candidates or cancel.is_set() or time.monotonic()>end:
                break
            pair=self._connect(uid,candidates,cancel)
            if not pair:
                remaining=remaining[2:]
                continue
            remaining.remove(pair[2])
            try:
                with pair[0] as res, Path(destination).open("wb") as out:
                    size=out.write(pair[1])
                    while block := res.read(65536):
                        if cancel.is_set() or time.monotonic() > end or size + len(block) > MAX_SOURCE:
                            raise NotPlayable("source_limit")
                        out.write(block)
                        size += len(block)
                    if size < 1024 or size != int(res.headers.get("Content-Length", size)):
                        raise ValueError("incomplete")
                    return
            except (OSError, ValueError, HTTPException):
                if cancel.is_set():
                    break
        raise NotPlayable("source_error")
