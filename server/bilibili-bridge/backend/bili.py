"""Normal web API session. QR authorization always requires the user's phone.

Only fixed API endpoints and a bounded allowlisted QR handoff are fetched. No
browser profile, existing application cookie store, password or access token is
read. API changes/risk-control responses remain explicit failures.
"""
from __future__ import annotations

import hashlib
import html
from http.cookies import SimpleCookie
import json
import re
import secrets
import threading
import time
from urllib.parse import parse_qsl, quote, urlencode, urljoin, urlsplit

from common import ApiError, bvid, page, positive, private_read, private_write, require

API = "https://api.bilibili.com"
PASSPORT = "https://passport.bilibili.com"
LIVE_API = "https://api.live.bilibili.com"
MESSAGE_API = "https://message.bilibili.com"
REQUEST_ORIGINS = {"main": API, "live": LIVE_API, "message": MESSAGE_API,
                   "dm": "https://api.vc.bilibili.com"}
REFERER = "https://www.bilibili.com/"
COOKIE_NAMES = {"SESSDATA", "bili_jct", "DedeUserID", "DedeUserID__ckMd5", "sid"}
LOGIN_COOKIES = {"SESSDATA", "bili_jct", "DedeUserID"}
COVER_HOSTS = {"i0.hdslb.com", "i1.hdslb.com", "i2.hdslb.com"}
HANDOFF_HOSTS = {"passport.bilibili.com", "passport.biligame.com", "www.bilibili.com"}
MIXIN = (46, 47, 18, 2, 53, 8, 23, 32, 15, 50, 10, 31, 58, 3, 45, 35,
         27, 43, 5, 49, 33, 9, 42, 19, 29, 28, 14, 39, 12, 38, 41, 13)


def valid_cookie_value(value):
    return isinstance(value, str) and 0 < len(value) <= 8192 and value.isascii() and not re.search(r"[\x00-\x20\x7f]", value)


def clean(value, limit=160):
    text = html.unescape(re.sub(r"<[^>]*>", "", str(value or "")))
    return "".join(char for char in text if char >= " " or char == "\n")[:limit]


def duration(value):
    if isinstance(value, (int, float)):
        return max(0, int(value))
    if isinstance(value, str) and re.fullmatch(r"\d+(?::\d+){1,2}", value):
        result = 0
        for part in value.split(":"):
            result = result * 60 + int(part)
        return result
    return None


def cover_url(value):
    """Normalize observed public cover CDN URLs, never video sources/auth URLs.

    Current public metadata uses HTTP pic URLs even though the same static
    image is available via HTTPS. Only these observed image hosts/paths may
    be upgraded; bad/unsupported values remain an empty placeholder.
    """
    if (not isinstance(value, str) or not 0 < len(value) <= 1024 or not value.isascii()
            or any(ord(char) <= 32 or ord(char) == 127 for char in value)
            or any(char in value for char in "\\?#%")):
        return ""
    if value.startswith("//"):
        value = "https:" + value
    try:
        parsed = urlsplit(value)
        port = parsed.port
    except ValueError:
        return ""
    if (parsed.scheme not in ("http", "https") or parsed.hostname not in COVER_HOSTS
            or parsed.username is not None or parsed.password is not None
            or port not in (None, 80 if parsed.scheme == "http" else 443)
            or not re.fullmatch(r"/bfs/[A-Za-z0-9_/.-]+\.(?:jpg|jpeg|png|webp)", parsed.path, re.I)
            or any(part in (".", "..") for part in parsed.path.split("/"))):
        return ""
    return "https://" + parsed.hostname + parsed.path


def avatar_url(value):
    """Remove only an existing CDN resize recipe. The device adds its own."""
    if isinstance(value, str) and len(value) <= 1024:
        value = re.sub(r"@[0-9A-Za-z_!.-]{1,96}\Z", "", value)
    url = cover_url(value)
    return url if len(url) < 384 else ""


def statistic(*values):
    """Preserve real zeroes, but not '-', hidden counts or rounded display strings."""
    for value in values:
        if isinstance(value, str) and re.fullmatch(r"[0-9]{1,16}", value):
            value = int(value)
        if type(value) is int and 0 <= value <= 2**53 - 1:
            return value
    return None


def video_row(raw):
    owner = raw.get("owner") or raw.get("upper") or {}
    owner = owner if isinstance(owner, dict) else {}
    author_mid = raw.get("author_mid") or owner.get("mid") or raw.get("mid")
    cover = cover_url(raw.get("pic") or raw.get("cover") or "")
    stat = raw["stat"] if isinstance(raw.get("stat"), dict) else {}
    counts = raw["cnt_info"] if isinstance(raw.get("cnt_info"), dict) else {}
    return {"bvid": raw.get("bvid") or "", "cid": raw.get("cid"),
            "title": clean(raw.get("title")), "author": clean(raw.get("author") or owner.get("name"), 64),
            "author_mid": statistic(author_mid) or 0,
            "author_avatar": avatar_url(owner.get("face") or raw.get("author_face") or raw.get("upic")),
            "view_count": statistic(stat.get("view"), stat.get("play"), raw.get("play"), counts.get("play")),
            "danmaku_count": statistic(stat.get("danmaku"), raw.get("video_review"), counts.get("danmaku")),
            "duration": duration(raw.get("duration")), "cover": cover}


def wbi_parameters(params, key, timestamp=None):
    require(len(key) >= 64, "wbi_key_invalid", "B站签名参数不可用", 502)
    mixin = "".join(key[index] for index in MIXIN)
    result = {str(k): "".join(char for char in str(v) if char not in "!'()*") for k, v in params.items()}
    result["wts"] = str(int(time.time() if timestamp is None else timestamp))
    query = urlencode(sorted(result.items()), quote_via=quote)
    result["w_rid"] = hashlib.md5((query + mixin).encode()).hexdigest()
    return result


def handoff_url(url):
    require(isinstance(url, str) and len(url) <= 8192, "qr_handoff_invalid", "扫码回调地址不正确", 502)
    parsed = urlsplit(url)
    require(parsed.scheme == "https" and parsed.hostname in HANDOFF_HOSTS and not parsed.username
            and not parsed.password and parsed.port in (None, 443),
            "qr_handoff_host", "扫码回调域名不受支持", 502)
    require((parsed.path.startswith(("/x/passport-login/", "/crossDomain")) or parsed.path in ("/", ""))
            and "\r" not in url and "\n" not in url,
            "qr_handoff_invalid", "扫码回调地址不正确", 502)
    return url


def qr_display_url(link):
    """Allow observed official web-scan origins; this URL is displayed only.

    Current passport generate responses also use account.bilibili.com's exact
    account-h5 scan route. Callback/query values remain opaque QR data and are
    never fetched by this bridge.
    """
    require(isinstance(link, str) and 0 < len(link) <= 4096
            and not any(ord(char) < 32 or ord(char) == 127 for char in link),
            "qr_url_invalid", "二维码地址不受支持", 502)
    try:
        parsed = urlsplit(link)
        port = parsed.port
    except ValueError:
        raise ApiError("qr_url_invalid", "二维码地址不受支持", 502) from None
    legacy = parsed.hostname in {"passport.bilibili.com", "www.bilibili.com"}
    current = (parsed.hostname == "account.bilibili.com"
               and parsed.path == "/h5/account-h5/auth/scan-web" and not parsed.fragment)
    require(parsed.scheme == "https" and (legacy or current) and parsed.username is None
            and parsed.password is None and port in (None, 443),
            "qr_url_invalid", "二维码地址不受支持", 502)
    return link


class TrackSources(list):
    """The list holds interchangeable mirrors of ONE DASH representation.

    Other encodings are candidates only before the first successful range.
    They never share byte offsets with the selected encoding.
    """
    def __init__(self, tracks):
        super().__init__(tracks[0])
        self.alternatives = tuple(tracks[1:])


class BiliClient:
    def __init__(self, cookie_file, session=None):
        if session is None:
            from curl_cffi import requests
            session = requests.Session(impersonate="chrome", trust_env=False)
        self.session, self.cookie_file = session, cookie_file
        self.lock = threading.RLock()
        self.ready = False
        self.verified_logged_in = False
        self.qr = {}
        self.cache = {}
        self.cooldown = 0
        self.last_response_cookies = {}
        if cookie_file.exists():
            saved = json.loads(private_read(cookie_file))
            for key, value in saved.get("cookies", {}).items():
                self._set_cookie(key, value)

    def _set_cookie(self, key, value):
        if key in COOKIE_NAMES and valid_cookie_value(value):
            self.session.cookies.set(key, value, domain=".bilibili.com", path="/")

    def cookie(self, key):
        with self.lock:
            return next((cookie.value for cookie in self.session.cookies.jar
                         if cookie.name == key and cookie.domain.lstrip(".") == "bilibili.com" and cookie.path == "/"), "")

    def _credentials(self):
        return {key: value for key in COOKIE_NAMES if valid_cookie_value(value := self.cookie(key))}

    def _swap_auth_cookies(self, replacement):
        jar = self.session.cookies.jar
        previous = [cookie for cookie in jar if cookie.name in COOKIE_NAMES]
        for cookie in previous:
            jar.clear(cookie.domain, cookie.path, cookie.name)
        for cookie in replacement:
            jar.set_cookie(cookie)
        return previous

    def _persist_verified(self, mid, *, change_account=False):
        credentials = self._credentials()
        require(LOGIN_COOKIES <= credentials.keys() and type(mid) is int and mid > 0
                and credentials["DedeUserID"] == str(mid), "account_credentials_invalid",
                "登录凭据不完整或与B站账号不匹配，请重新扫码", 502)
        try:
            saved = json.loads(private_read(self.cookie_file)) if self.cookie_file.exists() else None
            if saved is not None and not change_account:
                previous = saved.get("cookies") if isinstance(saved, dict) else None
                require(isinstance(previous, dict) and previous.get("DedeUserID") == str(mid),
                        "account_credentials_invalid", "服务器保存的是另一个账号，请扫码确认更换", 502)
                if previous == credentials:
                    return
            private_write(self.cookie_file, {"schema": 1, "cookies": credentials})
        except (OSError, ValueError):
            raise ApiError("account_storage", "服务器暂时无法读写登录记录，请稍后重试", 503) from None

    def _raw(self, method, url, **kwargs):
        require(time.monotonic() >= self.cooldown, "upstream_cooldown", "B站请求受限，请稍后重试", 429)
        try:
            response = self.session.request(method, url, timeout=12, allow_redirects=False,
                                            headers={"Referer": REFERER}, **kwargs)
        except Exception:
            raise ApiError("upstream_network", "连接B站失败，请稍后重试", 502) from None
        if response.status_code in (412, 429):
            self.cooldown = time.monotonic() + 60
        require(response.status_code == 200, "upstream_http_" + str(response.status_code),
                "B站暂时拒绝请求（HTTP %s）" % response.status_code, 502)
        require(len(response.content) <= 2_000_000, "upstream_too_large", "B站响应过大", 502)
        return response

    def request(self, path, params=None, form=None, passport=False, allow_not_logged=False,
                *, service="main", payload="data", json_body=None):
        with self.lock:
            if not self.ready:
                self._raw("GET", REFERER)
                self.ready = True
                time.sleep(1)
            require(form is None or json_body is None, message="上游请求正文类型不正确")
            origin = PASSPORT if passport else REQUEST_ORIGINS[service]
            body_args = {"json": json_body} if json_body is not None else {"data": form}
            response = self._raw("POST" if form is not None or json_body is not None else "GET", origin + path,
                                 params=params, **body_args)
            self.last_response_cookies = {}
            for header in response.headers.get_list("Set-Cookie"):
                parsed = SimpleCookie()
                try:
                    parsed.load(header)
                    self.last_response_cookies.update({key: morsel.value for key, morsel in parsed.items() if key in COOKIE_NAMES})
                except Exception:
                    pass
            try:
                body = response.json()
            except Exception:
                raise ApiError("upstream_json", "B站返回了无法识别的数据", 502) from None
            code = body.get("code")
            if code == -101:
                self.verified_logged_in = False
                if allow_not_logged:
                    return body.get(payload) or {}
                raise ApiError("login_required", "请先扫码登录B站", 401)
            require(code == 0, "upstream_code_" + str(code), "B站接口返回错误（%s）" % code, 502)
            result = body.get(payload)
            return {} if result is None else result

    def cached(self, key, seconds, loader):
        with self.lock:
            entry = self.cache.get(key)
            if entry and entry[0] > time.monotonic():
                return entry[1]
            result = loader()
            self.cache[key] = (time.monotonic() + seconds, result)
            if len(self.cache) > 128:
                self.cache.pop(next(iter(self.cache)))
            return result

    def feed(self, number):
        number = page(number)
        def load():
            result = self.request("/x/web-interface/popular", {"pn": number, "ps": 10})
            rows = [video_row(row) for row in result.get("list", [])[:10] if row.get("bvid")]
            return {"items": rows, "page": number, "has_more": not result.get("no_more", len(rows) < 10)}
        return self.cached(("feed-v2", number), 30, load)

    def search(self, query, number):
        number = page(number)
        require(isinstance(query, str) and 0 < len(query.strip()) <= 80, message="搜索词需要1至80个字")
        def load():
            nav = self.request("/x/web-interface/nav", allow_not_logged=True)
            wbi = nav.get("wbi_img") or {}
            key = "".join(urlsplit(wbi.get(name, "")).path.rsplit("/", 1)[-1].split(".")[0]
                          for name in ("img_url", "sub_url"))
            # Upstream search uses 20 results; split its page into two device pages.
            upstream_page, offset = (number + 1) // 2, 0 if number % 2 else 10
            params = wbi_parameters({"search_type": "video", "keyword": query, "page": upstream_page, "page_size": 20}, key)
            result = self.request("/x/web-interface/wbi/search/type", params)
            source = result.get("result") or []
            items = [video_row(row) for row in source[offset:offset + 10] if row.get("bvid")]
            total = int(result.get("numResults") or 0)
            return {"items": items, "page": number, "has_more": number * 10 < total}
        return self.cached(("search", query, number), 20, load)

    def detail_raw(self, identifier):
        identifier = bvid(identifier)
        return self.cached(("detail", identifier), 120,
                           lambda: self.request("/x/web-interface/view", {"bvid": identifier}))

    def detail(self, identifier):
        raw = self.detail_raw(identifier)
        description = clean(raw.get("desc"), 512).encode("utf-8")[:512].decode("utf-8", errors="ignore")
        stats = raw["stat"] if isinstance(raw.get("stat"), dict) else {}
        return {**video_row(raw), "description": description,
                **{name + "_count": statistic(stats.get(name))
                   for name in ("like", "coin", "favorite", "share", "reply")},
                "pages": [{"cid": row.get("cid"), "title": clean(row.get("part")),
                           "duration": duration(row.get("duration"))} for row in raw.get("pages", [])[:100]]}

    def _account_profile(self):
        try:
            nav = self.request("/x/web-interface/nav")
        except ApiError as error:
            if error.code != "login_required":
                raise
            nav = {"isLogin": False}
        require(isinstance(nav, dict) and isinstance(nav.get("isLogin"), bool),
                "upstream_account_state", "暂时无法确认B站登录状态，请稍后重试", 502)
        if not nav["isLogin"]:
            return {"logged_in": False, "mid": None, "name": "", "avatar": "", "level": None, "vip_label": "", "coins": None}
        return {"logged_in": True, "mid": nav.get("mid"), "name": clean(nav.get("uname"), 64),
                "avatar": avatar_url(nav.get("face")), "level": (nav.get("level_info") or {}).get("current_level"),
                "vip_label": clean(((nav.get("vip") or {}).get("label") or {}).get("text"), 32),
                "coins": nav.get("money")}

    def me(self):
        with self.lock:
            account = self._account_profile()
            if account["logged_in"]:
                try:
                    self._persist_verified(account["mid"])
                except ApiError:
                    self.verified_logged_in = False
                    self.cache.pop(("me",), None)
                    raise
            self.verified_logged_in = account["logged_in"]
            if not self.verified_logged_in:
                self.cache.pop(("me",), None)
            return account

    def require_account(self):
        result = self.cached(("me",), 10, self.me)
        require(result.get("logged_in"), "login_required", "请先扫码登录B站", 401)
        return result

    def folders_all(self):
        me = self.require_account()
        return self.cached(("folders", me["mid"]), 20, lambda: self.request(
            "/x/v3/fav/folder/created/list-all", {"up_mid": me["mid"], "type": 2}).get("list") or [])

    def folders(self, number):
        number = page(number)
        rows = self.folders_all()
        return {"items": [{"id": row.get("id"), "title": clean(row.get("title"), 64),
                           "count": row.get("media_count")} for row in rows[(number - 1) * 10:number * 10]],
                "page": number, "has_more": number * 10 < len(rows)}

    def own_folder(self, identifier):
        identifier = positive(identifier, "folder_id")
        require(any(int(row.get("id") or 0) == identifier for row in self.folders_all()),
                "folder_not_owned", "请选择当前账号的收藏夹", 403)
        return identifier

    def favorites(self, identifier, number):
        number, identifier = page(number), self.own_folder(identifier)
        upstream_page, offset = (number + 1) // 2, 0 if number % 2 else 10
        result = self.request("/x/v3/fav/resource/list", {"media_id": identifier, "pn": upstream_page,
                              "ps": 20, "order": "mtime", "type": 0, "tid": 0, "platform": "web"})
        rows = result.get("medias") or []
        items = [video_row(row) for row in rows[offset:offset + 10] if row.get("bvid")]
        return {"items": items, "page": number, "has_more": len(rows) > offset + 10 or bool(result.get("has_more"))}

    def favorite(self, identifier, folder, action):
        require(action in ("add", "remove"), message="收藏操作不正确")
        folder = self.own_folder(folder)
        raw = self.detail_raw(bvid(identifier))
        csrf = self.cookie("bili_jct")
        require(bool(csrf), "csrf_missing", "登录信息缺少CSRF，请重新扫码", 401)
        self.request("/x/v3/fav/resource/deal", form={"rid": positive(raw.get("aid"), "aid"), "type": 2,
                     "add_media_ids": str(folder) if action == "add" else "",
                     "del_media_ids": str(folder) if action == "remove" else "", "csrf": csrf})
        self.cache.clear()
        return {"bvid": identifier, "folder_id": folder, "action": action, "changed": True}

    def qr_new(self):
        with self.lock:
            previous = self._swap_auth_cookies(())
            was_logged_in = self.verified_logged_in
            try:
                result = self.request("/x/passport-login/web/qrcode/generate", {"source": "main-fe-header"}, passport=True)
            finally:
                self._swap_auth_cookies(previous)
                self.verified_logged_in = was_logged_in
            key, link = result.get("qrcode_key"), result.get("url")
            require(isinstance(key, str) and 0 < len(key) <= 256 and isinstance(link, str) and len(link) <= 4096,
                    "qr_response_invalid", "B站二维码数据不完整", 502)
            link = qr_display_url(link)
            identifier = secrets.token_urlsafe(18)
            self.qr.clear()  # One phone authorization flow at a time.
            self.qr[identifier] = {"key": key, "expires": time.monotonic() + 180, "last_poll": 0,
                                   "status": "waiting"}
            return {"login_id": identifier, "qr_url": link, "expires_in": 180}

    def _capture_handoff(self, link):
        # A callback can split fields across its query, Set-Cookie, and the
        # next trusted redirect. A session cookie alone cannot complete login.
        for _ in range(4):
            link = handoff_url(link)
            for key, value in parse_qsl(urlsplit(link).query):
                self._set_cookie(key, value)
            if LOGIN_COOKIES <= self._credentials().keys():
                return
            try:
                response = self.session.get(link, timeout=12, allow_redirects=False,
                                            headers={"Referer": PASSPORT + "/"})
            except Exception:
                raise ApiError("qr_handoff_network", "扫码确认后获取登录信息失败，请重新扫码", 502) from None
            require(len(response.content) <= 1_000_000, "qr_handoff_size", "扫码回调响应过大", 502)
            for header in response.headers.get_list("Set-Cookie"):
                parsed_cookie = SimpleCookie()
                try:
                    parsed_cookie.load(header)
                    for key, morsel in parsed_cookie.items():
                        self._set_cookie(key, morsel.value)
                except Exception:
                    pass
            if response.status_code in (301, 302, 303, 307, 308):
                link = urljoin(link, response.headers.get("Location", ""))
                continue
            require(response.status_code == 200, "qr_handoff_http", "扫码回调失败，请重新扫码", 502)
            return
        raise ApiError("qr_handoff_redirects", "扫码回调重定向过多", 502)

    def qr_poll(self, identifier):
        with self.lock:
            row = self.qr.get(identifier)
            require(row is not None, "qr_not_found", "二维码已失效，请重新生成", 404)
            if row["status"] == "confirmed":
                if not self.cookie_file.exists():
                    require(self.me()["logged_in"], "qr_verify_failed", "扫码后登录校验失败，请重新扫码", 502)
                return {"status": "confirmed"}
            if time.monotonic() >= row["expires"]:
                row["status"] = "expired"
                row.pop("handoff", None)
            if row["status"] == "expired" or time.monotonic() - row["last_poll"] < 2:
                return {"status": row["status"]}
            row["last_poll"] = time.monotonic()
            # curl applies Set-Cookie directly to the jar, even if reading the poll
            # response or the subsequent account verification fails.
            previous = self._swap_auth_cookies(())
            was_logged_in = self.verified_logged_in
            try:
                if "handoff" not in row:
                    result = self.request("/x/passport-login/web/qrcode/poll", {"qrcode_key": row["key"],
                                          "source": "main-fe-header"}, passport=True)
                    code = result.get("code")
                    if code in (86101, 86090, 86038):
                        row["status"] = {86101: "waiting", 86090: "scanned", 86038: "expired"}[code]
                        return {"status": row["status"]}
                    require(code == 0, "qr_status_" + str(code), "B站扫码状态异常，请重新扫码", 502)
                    row["handoff"] = {"cookies": dict(self.last_response_cookies), "url": result.get("url")}
                self._swap_auth_cookies(())
                handoff = row["handoff"]
                for name, value in handoff["cookies"].items():
                    self._set_cookie(name, value)
                if handoff["url"]:
                    self._capture_handoff(handoff["url"])
                credentials = self._credentials()
                if not {"SESSDATA", "bili_jct"} <= credentials.keys():
                    del row["handoff"]
                    raise ApiError("qr_cookie_missing", "扫码返回的登录信息不完整，请重试或重新扫码", 502)
                # A handoff ticket can be single-use. Retry verification/storage
                # with these bounded, in-memory credentials until the QR expires.
                row["handoff"] = {"cookies": credentials, "url": None}
                account = self._account_profile()
                require(account["logged_in"], "qr_verify_failed", "扫码后登录校验失败，请重新扫码", 502)
                if not credentials.get("DedeUserID"):
                    # This is the numeric identity, not an authenticator. Read
                    # it only from nav verified with the isolated QR cookies.
                    mid = account["mid"]
                    require(type(mid) is int and 0 < mid <= 2**53 - 1,
                            "qr_verify_failed", "B站未返回有效账号编号，请重新扫码", 502)
                    self._set_cookie("DedeUserID", str(mid))
                self._persist_verified(account["mid"], change_account=True)
                self.verified_logged_in = True
                self.cache.clear()
                del row["handoff"]
                row["status"], row["key"] = "confirmed", ""
            finally:
                if row["status"] != "confirmed":
                    self._swap_auth_cookies(previous)
                    self.verified_logged_in = was_logged_in
            return {"status": row["status"]}

    def logout(self):
        with self.lock:
            revoked = False
            try:
                csrf = self.cookie("bili_jct")
                if csrf and self.cookie("SESSDATA"):
                    self.request("/login/exit/v2", form={"biliCSRF": csrf}, passport=True)
                    revoked = True
            except ApiError:
                pass
            finally:
                self.session.cookies.clear()
                self.verified_logged_in = self.ready = False
                self.qr.clear()
                self.cache.clear()
                if self.cookie_file.exists():
                    self.cookie_file.unlink()
            return {"logged_in": False, "remote_session_revoked": revoked}

    def sources(self, identifier, cid):
        result = self.request("/x/player/playurl", {"bvid": bvid(identifier), "cid": positive(cid, "cid"),
                              "qn": 16, "fnval": 16, "fourk": 0})
        dash = result.get("dash") or {}
        sources = {}
        for kind, prefix in (("video", "avc1"), ("audio", "mp4a")):
            rows = [row for row in dash.get(kind, []) if isinstance(row, dict)
                    and str(row.get("codecs", "")).startswith(prefix)]
            require(bool(rows), "source_codec_unavailable", "该视频暂无可用的H264/AAC音轨", 422)
            from live_relay_probe import media_url
            tracks = []
            for row in sorted(rows, key=lambda item: int(item.get("bandwidth") or 2**60)):
                values = [row.get("baseUrl") or row.get("base_url")]
                backups = row.get("backupUrl") or row.get("backup_url") or []
                if isinstance(backups, (list, tuple)):
                    values.extend(backups[:2])
                accepted = []
                for value in values:
                    try:
                        candidate = media_url(value)
                    except ValueError:
                        continue
                    if candidate not in accepted:
                        accepted.append(candidate)
                if accepted and tuple(accepted) not in tracks:
                    tracks.append(tuple(accepted))
                if len(tracks) == 3:
                    break
            require(bool(tracks), "source_host_rejected", "视频源域名不受支持", 502)
            sources[kind] = TrackSources(tracks)
        return sources
