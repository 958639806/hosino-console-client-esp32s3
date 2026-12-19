"""Owner-initiated Hongguo website sign-in, without a browser or SMS.

Protocol reference: OOIUa/hongguo-android, commit
7b2d4547a788e5f9a9481da38fbdc5f0adbfd075, WebLogin.kt / ProtocolModels.kt.
The official site issues the QR image, confirms consent and verifies
the session. No external QR generator or token exchange is involved.
"""
from __future__ import annotations

import base64
import binascii
from html.parser import HTMLParser
from http.client import HTTPSConnection
from http.cookiejar import Cookie, CookieJar
import json
import os
from pathlib import Path
import re
import stat
import struct
import tempfile
import threading
import time
from urllib.parse import urlencode, urljoin, urlsplit
from urllib.request import Request


HOST = "hongguoduanju.com"
BASE = "https://" + HOST
HOME = BASE + "/"
INFO = "/passport/account/info/v2/"
QR = "/passport/web/get_qrcode/"
CHECK = "/passport/web/check_qrconnect/"
LIFETIME = 140
INTERVAL = 1.7
STALE = 45
MAX_FILE = 96 * 1024
MAX_PAGE = 4 * 1024 * 1024
SESSION = "official-session-v1.json"
SID = re.compile(r"[1-9][0-9]{18}")
PAGE = re.compile(r"/(?:detail\?series_id=|player/)[1-9][0-9]{18}")
LIBRARY = {"favorites": "/api/pc/bookshelf-list", "likes": "/api/pc/liked-list",
           "history": "/api/pc/watch-history"}
MAX_ROWS = 120
VID = re.compile(r"[A-Za-z0-9_-]{6,47}")
COVER_HOST = re.compile(r"p[0-9]{1,3}-(?:novel(?:-sign|-seo)?\.byteimg\.com|reading-sign\.fqnovelpic\.com)")
PARAMS = dict(aid="513755", account_sdk_source="web", language="zh",
              is_from_ttaccountsdk="1", passport_jssdk_type="normal", passport_jssdk_version="3.4.10")
UA = ("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
      "(KHTML, like Gecko) Chrome/141.0.0.0 Safari/537.36")


class _Stop(Exception):
    """Only fixed public state names may escape the worker."""


def _target(link, prior=HOME):
    if not isinstance(link, str) or not link or len(link) > 8192 or re.search(r"[\x00-\x20\x7f\\]", link):
        raise _Stop("unavailable")
    u = urlsplit(urljoin(prior, link))
    if u.scheme != "https" or u.netloc.lower() not in (HOST, HOST + ":443"):
        raise _Stop("unavailable")
    path = u.path or "/"
    if not path.startswith("/") or path.startswith("//"):
        raise _Stop("unavailable")
    return path + (("?" + u.query) if u.query else "")


def _cookies(jar, url=HOME):
    req = Request(url)
    jar.add_cookie_header(req)
    result = req.get_header("Cookie", "")
    if len(result) > 65536 or re.search(r"[\x00-\x1f\x7f]", result):
        raise _Stop("unavailable")
    return result


def _session(jar):
    return bool(re.search(r"(?:^|;\s*)sessionid(?:_ss)?=[^;\s]+", _cookies(jar)))


def _get(jar, path, *, api=False, redirect=False, timeout=6, item_id=None):
    # Use a fixed TLS peer, with no proxy, ambient browser state or automatic
    # redirects. The only redirect chain allowed is the user's login callback.
    path = _target(path)
    req = Request(BASE + path)
    hdr = {"User-Agent": UA, "Referer": HOME, "Accept-Encoding": "identity"}
    cookie = _cookies(jar, req.full_url)
    if cookie:
        hdr["Cookie"] = cookie
    if path.partition("?")[0] in LIBRARY.values():
        hdr.update({"X-Xs-From-Web": "1", "Content-Type": "application/json",
                    "Accept": "application/json", "Referer": BASE + "/library"})
    if api:
        hdr.update(Origin=BASE, Accept="application/json, text/javascript")
        csrf = re.search(r"(?:^|;\s*)passport_csrf_token=([^;\s]+)", cookie)
        if csrf is None:
            csrf = re.search(r"(?:^|;\s*)passport_csrf_token_default=([^;\s]+)", cookie)
        if csrf:
            hdr["x-tt-passport-csrf-token"] = csrf[1]
    conn = HTTPSConnection(HOST, timeout=timeout)
    try:
        if item_id is not None:
            if path!="/api/video/protected/fallback-play-info" or not re.fullmatch(r"[A-Za-z0-9_-]{6,47}",item_id):
                raise _Stop("unavailable")
            hdr.update({"Content-Type":"application/json","Accept":"application/json","Origin":BASE})
            conn.request("POST",path,body=json.dumps({"item_id":item_id}).encode(),headers=hdr)
        else:
            conn.request("GET", path, headers=hdr)
        with conn.getresponse() as reply:
            jar.extract_cookies(reply, req)
            if reply.status in (301, 302, 303, 307, 308) and redirect:
                return b"", _target(reply.getheader("Location"), req.full_url)
            if reply.status == 403 or (reply.status == 429 and path.startswith("/player/")):
                raise _Stop("verification")
            if reply.status == 401:
                raise _Stop("expired")
            if reply.status != 200 or reply.getheader("Content-Encoding", "identity") != "identity":
                raise _Stop("unavailable")
            limit = 65536 if item_id else 1536 * 1024 if api else MAX_PAGE
            body = reply.read(limit + 1)
            if len(body) > limit:
                raise _Stop("unavailable")
            return body, None
    finally:
        conn.close()


def _call(jar, path, **kwargs):
    raw, _ = _get(jar, path + "?" + urlencode({**PARAMS, **kwargs}), api=True)
    obj = json.loads(raw)
    if not isinstance(obj, dict):
        raise _Stop("unavailable")
    data = obj.get("data")
    for row in (obj, data):
        if not isinstance(row, dict):
            continue
        code = str(row.get("error_code", 0))
        if "verify_center_decision_conf" in row or code == "1105":
            raise _Stop("verification")
        if code in ("13", "1003"):
            raise _Stop("expired")
        if code not in ("0", ""):
            raise _Stop("unavailable")
    if path == INFO and "data" not in obj and obj.get("message") == "success":
        return {"message": "success", "data": obj}
    if obj.get("message") != "success" or not isinstance(data, dict):
        raise _Stop("unavailable")
    return obj


def _confirm(jar):
    if not _session(jar):
        raise _Stop("expired")
    reply = _call(jar, INFO)
    data = reply["data"]
    rows = [data] + [data[k] for k in ("user_info", "user") if isinstance(data.get(k), dict)]
    flags = [r["has_login"] for r in rows if "has_login" in r]
    if "has_login" not in data and "has_login" in reply:
        flags.append(reply["has_login"])
    if not _session(jar) or 0 in flags:
        raise _Stop("expired")
    if any(type(v) not in (bool, float, int) or v != 1 for v in flags):
        raise _Stop("unavailable")
    if not flags and not any(re.fullmatch(r"[1-9][0-9]{0,23}", str(r.get(k, "")))
                             for r in rows for k in ("uid", "user_id", "uid_str", "user_id_str")):
        raise _Stop("unavailable")


def _image(data):
    value = data.get("qrcode")
    if not isinstance(value, str) or len(value) > 1024 * 1024:
        raise _Stop("unavailable")
    encoded = re.sub(r"[\t\r\n ]", "", value.removeprefix("data:image/png;base64,"))
    blob = base64.b64decode(encoded + "=" * (-len(encoded) % 4), validate=True)
    if (not blob.startswith(b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR") or
            not blob.endswith(b"\x00\x00\x00\x00IEND\xaeB\x60\x82") or len(blob) < 45):
        raise _Stop("unavailable")
    width, height, *_ = struct.unpack_from(">IIBBBBB", blob, 16)
    if not 21 <= width == height <= 2048 or binascii.crc32(blob[12:29]) != int.from_bytes(blob[29:33], "big"):
        raise _Stop("unavailable")
    return blob


def _library_cover(value):
    if not isinstance(value, str) or len(value) > 2048 or re.search(r"[\x00-\x20\x7f\\]", value):
        return ""
    try:
        u = urlsplit(value)
        if (u.scheme == "https" and u.hostname and COVER_HOST.fullmatch(u.hostname)
                and u.port in (443, None) and u.username is None and u.password is None and not u.fragment):
            return value
    except ValueError:
        pass
    return ""


def _library_number(value, maximum):
    if isinstance(value, str) and re.fullmatch(r"[0-9]{1,10}", value):
        value = int(value)
    return value if type(value) is int and 0 < value <= maximum else 0


def _library_text(value, limit):
    if not isinstance(value, str):
        return ""
    return " ".join(re.sub(r"[\x00-\x1f\x7f-\x9f\u202a-\u202e\u2066-\u2069\ud800-\udfff]",
                           " ", value[:600]).split())[:limit]


def _library_row(tab, item):
    if not isinstance(item, dict):
        return None
    detail = item if tab == "favorites" else item.get("series_detail")
    if not isinstance(detail, dict):
        return None
    sid = str(detail.get("series_id", ""))
    if not SID.fullmatch(sid) or str(item.get("series_id", sid)) != sid:
        return None
    title = _library_text(detail.get("series_title") or detail.get("series_name"), 72)
    if not title:
        return None
    cover = _library_cover(detail.get("series_cover_url") or detail.get("series_cover"))
    tags = detail.get("tags")
    names = [_library_text(t, 12) for t in tags[:2]] if isinstance(tags, list) else []
    author = " · ".join(filter(None, names)) or "红果短剧"
    vids = detail.get("vid_list")
    vids = vids[:4096] if isinstance(vids, list) else []
    total = _library_number(detail.get("episode_cnt"), 4096) or len(vids)
    vid = str(item.get("item_id", ""))
    if not VID.fullmatch(vid):
        vid = ""
    number = ms = 0
    if vid and vid in vids:
        number = vids.index(vid) + 1
    if tab == "history":
        watched = _library_number(item.get("watched_episode"), 4096)
        if item.get("clamped_to_max_episode") or (vids and not number):
            # The website can clamp a later watched episode to an earlier
            # available link. Never seek into that other episode by mistake.
            number, vid = watched, ""
        else:
            number = number or watched
            if number:
                ms = _library_number(item.get("current_play_position"), 86400000)
    if total and number > total:
        number, ms, vid = 0, 0, ""
    return dict(id=sid, title=title, cover=cover, author=author, total=total,
                number=number, ms=ms, vid=vid)


def _library_fetch(jar, tab, cursor):
    # The PC library uses the web app's aid, distinct from the Passport SDK.
    path = LIBRARY[tab] + "?" + urlencode(dict(aid=8662, offset=cursor, count=20))
    raw, _ = _get(jar, path)
    result = json.loads(raw)
    if not isinstance(result, dict):
        raise _Stop("unavailable")
    if result.get("reason") == "unauthenticated":
        raise _Stop("expired")
    data = result.get("data")
    if result.get("isSuccess") is not True or not isinstance(data, dict):
        raise _Stop("unavailable")
    items, more, following = data.get("items"), data.get("has_more"), data.get("next_offset")
    if (not isinstance(items, list) or len(items) > 100 or type(more) is not bool or
            (more and not (type(following) is int and cursor < following <= 10000))):
        raise _Stop("unavailable")
    return items, following if more else None


def _encode(jar):
    rows = [[c.name, c.value, c.path, c.expires] for c in jar
            if c.domain.lstrip(".") == HOST and not c.is_expired() and c.value is not None]
    blob = json.dumps({"v": 1, "cookies": rows}, separators=(",", ":")).encode("ascii")
    if len(blob) > MAX_FILE:
        raise _Stop("unavailable")
    return blob


def _decode(blob):
    data = json.loads(blob)
    if data.get("v") != 1 or not isinstance(data.get("cookies"), list) or len(data["cookies"]) > 192:
        raise _Stop("unavailable")
    jar = CookieJar()
    for name, value, path, expires in data["cookies"]:
        if (not re.fullmatch(r"[A-Za-z0-9_.-]{1,160}", name) or
                not re.fullmatch(r"[\x20-\x3a\x3c-\x7e]{0,16384}", value) or
                not re.fullmatch(r"/[^\x00-\x1f\\]{0,1023}", path) or
                (expires is not None and type(expires) is not int)):
            raise _Stop("unavailable")
        cookie = Cookie(0, name, value, None, False, HOST, False, False, path, True,
                        True, expires, False, None, None, {})
        if not cookie.is_expired():
            jar.set_cookie(cookie)
    return jar


def _prepare(profile):
    if profile.is_symlink():
        raise _Stop("unavailable")
    profile.mkdir(mode=0o700, exist_ok=True, parents=True)
    if not profile.is_dir() or (hasattr(os, "getuid") and profile.stat().st_uid != os.getuid()):
        raise _Stop("unavailable")
    if os.name == "posix":
        profile.chmod(0o700)
    file = profile / SESSION
    if file.is_symlink():
        raise _Stop("unavailable")
    return file


def _load(profile):
    file = _prepare(profile)
    try:
        fd = os.open(file, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0) | getattr(os, "O_NONBLOCK", 0))
    except FileNotFoundError:
        return None
    with os.fdopen(fd, "rb") as stream:
        meta = os.fstat(fd)
        if (not stat.S_ISREG(meta.st_mode) or meta.st_nlink != 1 or meta.st_size > MAX_FILE or
                (os.name == "posix" and (meta.st_uid != os.getuid() or meta.st_mode & 0o077))):
            raise _Stop("unavailable")
        return _decode(stream.read(MAX_FILE + 1))


def _save(profile, blob):
    file = _prepare(profile)
    if not _session(_decode(blob)):
        raise _Stop("unavailable")
    if file.is_file() and file.read_bytes() == blob:
        return
    fd, name = tempfile.mkstemp(prefix=".hg-", dir=profile)
    try:
        with os.fdopen(fd, "wb") as output:
            if os.name == "posix":
                os.fchmod(fd, 0o600)
            output.write(blob)
            output.flush()
            os.fsync(fd)
        os.replace(name, file)
        if os.name == "posix":
            dfd = os.open(profile, os.O_RDONLY | os.O_DIRECTORY)
            try:
                os.fsync(dfd)
            finally:
                os.close(dfd)
    finally:
        Path(name).unlink(missing_ok=True)


class _Visible(HTMLParser):
    """Conservatively count only explicit links in the static detail page."""
    def __init__(self, sid):
        super().__init__()
        self.link = re.compile(r"/player/" + sid + r"(?:/[A-Za-z0-9_-]{6,47})?")
        self.links, self.totals = set(), set()
        self.text = None

    def handle_starttag(self, tag, attrs):
        if tag == "a":
            href = dict(attrs).get("href") or ""
            self.text = "" if self.link.fullmatch(href) else None
        elif tag in ("img", "svg"):
            self.text = None

    def handle_data(self, data):
        if self.text is not None:
            self.text += data
        m = re.fullmatch(r"\s*共\s*([1-9][0-9]{0,3})\s*集\s*[·•]?\s*", data)
        if m:
            self.totals.add(int(m[1]))

    def handle_endtag(self, tag):
        if tag == "a":
            if self.text is not None and re.fullmatch(r"\s*[1-9][0-9]{0,3}\s*", self.text):
                self.links.add(int(self.text))
            self.text = None


class WebAccount:
    def __init__(self, profile: Path | None = None):
        self._profile = Path(profile) if profile else None
        self._state = "opening" if profile else "unconfigured"
        self._lock = threading.Condition()
        self._job = self._thread = self._qr = self._session_blob = None
        self._closed = self._want_qr = False
        self._deadline = self._last = 0.0
        self._library_lock = threading.Lock()
        self._libraries = {}

    def _snapshot(self):
        return {"state": self._state, "checking": self._job is not None and self._state != "pending"}

    def _start(self, prompt):
        if self._profile is None or self._closed:
            return
        self._want_qr |= prompt
        if self._job is not None:
            return
        self._job = threading.Event()
        if self._state != "signed_in":
            self._state = "opening"
        self._thread = threading.Thread(target=self._run, args=(self._job,), daemon=True, name="hg-web-login")
        self._thread.start()

    def status(self, refresh=False):
        with self._lock:
            if (self._job is None and self._state not in ("verification", "expired") and
                    (refresh or not self._last or time.monotonic() - self._last >= STALE)):
                self._start(False)
            if refresh and self._job is not None and self._state != "pending":
                self._lock.wait_for(lambda: self._job is None or self._state == "pending", timeout=0.65)
            return self._snapshot()

    def begin(self):
        with self._lock:
            if self._state not in ("pending", "verification", "signed_in"):
                self._start(True)
            return self._snapshot()

    def qr_png(self):
        with self._lock:
            if self._state == "pending" and time.monotonic() < self._deadline:
                return self._qr
            return None

    def cancel(self):
        with self._lock:
            if self._state in ("opening", "pending", "verification", "expired"):
                if self._job is not None:
                    self._job.set()
                self._job = self._qr = None
                self._want_qr = False
                self._state = "guest"
                self._last = time.monotonic()
                self._lock.notify_all()
            return self._snapshot()

    def close(self):
        with self._lock:
            self._closed = True
            if self._job is not None:
                self._job.set()
            self._job = self._qr = self._session_blob = None
            self._libraries.clear()
            self._state = "unavailable" if self._profile else "unconfigured"
            self._lock.notify_all()
        if self._thread and self._thread.is_alive():
            self._thread.join(timeout=7)

    def _check(self, job):
        if job.is_set() or time.monotonic() >= self._deadline:
            raise _Stop("expired")

    def _scan(self, job):
        jar = CookieJar()
        data = _call(jar, QR, next=HOME)["data"]
        token = data.get("token")
        if not isinstance(token, str) or not 1 <= len(token.strip()) <= 4096:
            raise _Stop("unavailable")
        seconds = int(data.get("expire_time", LIFETIME))
        if seconds >= 10**12:
            seconds //= 1000
        if seconds >= 10**9:
            seconds -= int(time.time())
        image = _image(data)
        with self._lock:
            if job is not self._job:
                raise _Stop("expired")
            self._deadline = time.monotonic() + min(seconds, LIFETIME)
            self._check(job)
            self._state, self._qr = "pending", image
            self._lock.notify_all()
        while True:
            job.wait(max(0, min(INTERVAL, self._deadline - time.monotonic())))
            self._check(job)
            answer = _call(jar, CHECK, token=token, next=HOME)["data"]
            self._check(job)
            state = str(answer.get("status", "")).lower()
            if state in ("expired", "5", "cancelled", "canceled"):
                raise _Stop("expired")
            if state in ("verification", "verify"):
                raise _Stop("verification")
            if state not in ("3", "confirmed"):
                continue
            callback = answer.get("redirect_url")
            for _ in range(5):
                if not callback:
                    break
                self._check(job)
                _, callback = _get(jar, _target(callback), redirect=True)
            if callback:
                raise _Stop("unavailable")
            if _session(jar):
                self._check(job)
                _confirm(jar)
                self._check(job)
                return jar

    def _run(self, job):
        result, blob, prompt = "unavailable", None, False
        try:
            jar = _load(self._profile)
            result = "guest" if jar is None else "expired"
            if jar is not None:
                try:
                    _confirm(jar)
                    result = "signed_in"
                except _Stop as exc:
                    if exc.args != ("expired",):
                        raise
            with self._lock:
                if job is not self._job:
                    return
                prompt = self._want_qr and result != "signed_in"
            if prompt:
                jar = self._scan(job)
                result = "signed_in"
            if result == "signed_in":
                blob = _encode(jar)
        except _Stop as exc:
            result = exc.args[0]
        except Exception:
            result = "unavailable"
        with self._lock:
            if self._job is not job:
                return
            if blob is not None:
                try:
                    _save(self._profile, blob)
                except Exception:
                    result, blob = "unavailable", None
            if self._session_blob != blob:
                self._libraries.clear()
            self._state, self._session_blob = result, blob
            self._last = time.monotonic()
            self._qr = self._job = None
            # begin() may have arrived just after a background restore
            # decided no QR had been requested. Never lose that explicit tap.
            late_request = self._want_qr and not prompt and result in ("guest", "expired")
            self._want_qr = False
            if late_request:
                self._start(True)
            self._lock.notify_all()

    def read_official(self, path):
        """Internal, non-exportable HTML. No arbitrary URL, media or episode requests."""
        if not isinstance(path, str) or not PAGE.fullmatch(path):
            return None
        return self._read(path)

    def library(self, tab, offset, count):
        """Read a bounded slice of the owner's PC library, never the public feed.

        The watch indexes usable rows. The upstream cursor counts raw records,
        including inaccessible titles, duplicates and holes in the catalogue.
        Keep it separate, in this account instance's short-lived memory only.
        """
        if (not isinstance(tab, str) or tab not in LIBRARY or type(offset) is not int
                or type(count) is not int or not 0 <= offset < MAX_ROWS or not 1 <= count <= MAX_ROWS):
            raise RuntimeError("page_unavailable")
        end = min(MAX_ROWS, offset + count)
        with self._library_lock:
            with self._lock:
                if self.status()["checking"]:
                    self._lock.wait_for(lambda: not self._job or self._state == "pending", timeout=6.5)
                if self._state != "signed_in":
                    raise RuntimeError("page_unavailable" if self._state == "unavailable" else "account_required")
                if self._job or not self._session_blob:
                    raise RuntimeError("page_unavailable")
                blob = self._session_blob
                cache = self._libraries.get(tab)
            if not cache or time.monotonic() - cache[0] >= (12 if not offset else 60):
                cache = time.monotonic(), [], set(), 0
            started, rows, keys, cursor = cache
            rows, keys = rows.copy(), keys.copy()
            try:
                jar = _decode(blob)
                if not _session(jar):
                    raise _Stop("expired")
                pages = 0
                while cursor is not None and len(rows) < min(end + 1, MAX_ROWS):
                    if pages >= 12:
                        raise _Stop("unavailable")
                    with self._lock:
                        if self._state != "signed_in" or self._session_blob != blob:
                            raise _Stop("expired")
                    batch, cursor = _library_fetch(jar, tab, cursor)
                    pages += 1
                    for item in batch:
                        row = _library_row(tab, item)
                        if not row:
                            continue
                        key = row["vid"] if tab == "likes" and row["vid"] else row["id"]
                        if key not in keys:
                            rows.append(row)
                            keys.add(key)
                            if len(rows) == MAX_ROWS:
                                break
            except _Stop as exc:
                if exc.args[0] in ("expired", "verification"):
                    with self._lock:
                        if self._session_blob == blob:
                            self._libraries.clear()
                    raise RuntimeError("account_required") from None
                raise RuntimeError("page_unavailable") from None
            except Exception:
                raise RuntimeError("page_unavailable") from None
            with self._lock:
                if self._state != "signed_in" or self._session_blob != blob or self._job:
                    raise RuntimeError("account_required")
                self._libraries[tab] = started, rows, keys, cursor
                return dict(items=[r.copy() for r in rows[offset:end]], more=len(rows) > end)

    def episode_html(self,sid,vid):
        if SID.fullmatch(sid) and re.fullmatch(r"[A-Za-z0-9_-]{6,47}",vid):
            return self._read("/player/"+sid+"/"+vid)

    def catalogue_page(self, sid):
        """Preserve session expiry and verification on the signed-in retry."""
        if not isinstance(sid, str) or not SID.fullmatch(sid):
            raise RuntimeError("bad_id")
        return self._read("/detail?series_id=" + sid, strict=True)

    def player_page(self, sid, vid=""):
        """Read an exact, verified official page with sanitized failure reasons."""
        if not SID.fullmatch(sid) or (vid and not VID.fullmatch(vid)):
            raise RuntimeError("bad_id")
        return self._read("/player/" + sid + ("/" + vid if vid else ""), strict=True)

    def episode_info(self,vid):
        if re.fullmatch(r"[A-Za-z0-9_-]{6,47}",vid):
            return self._read("/api/video/protected/fallback-play-info",vid)

    def _read(self,path,vid=None,*,strict=False):
        with self._lock:
            state=self.status()
            if strict and state["checking"]:
                self._lock.wait_for(lambda:not self._job,timeout=0.65)
                state=self._snapshot()
            if state != {"state": "signed_in", "checking": False}:
                if strict:
                    raise RuntimeError("page_unavailable" if state["checking"] or state["state"]=="unavailable"
                                       else "account_required")
                return None
            blob = self._session_blob
        try:
            jar = _decode(blob)
            if not _session(jar):
                raise _Stop("expired")
            data, _ = _get(jar, path,item_id=vid)
        except _Stop as exc:
            if strict:
                raise RuntimeError({"expired":"account_required", "verification":"verification_required"}
                                   .get(exc.args[0],"page_unavailable")) from None
            return None
        except Exception:
            if strict:
                raise RuntimeError("page_unavailable") from None
            return None
        with self._lock:
            if self._state == "signed_in" and self._session_blob is blob and self._job is None:
                return data
        if strict:
            raise RuntimeError("account_required")
        return None

    def inspect_series(self, sid):
        visible, total = [], 0
        if isinstance(sid, str) and SID.fullmatch(sid):
            raw = self.read_official("/detail?series_id=" + sid)
            if raw:
                p = _Visible(sid)
                p.feed(raw.decode("utf8", "replace"))
                if len(p.totals) == 1 and p.links:
                    n = p.totals.pop()
                    if n <= 4096 and max(p.links) <= n:
                        visible, total = sorted(p.links), n
        with self._lock:
            return dict(state=self._state, visible=visible, total=total)

    def open_series(self, sid, vid=""):
        with self._lock:
            return dict(state=self._state, opened=False)
