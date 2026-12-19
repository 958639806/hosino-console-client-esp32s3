"""Optional account hints from the official Hongguo desktop UI.

Only the dedicated local browser can show login and complete verification.
This module does not read credentials, cookies, browser storage or media. An
unlocked button means just that, not a licence to stream the episode.

Use Playwright >= 1.51 and its Chromium, or set HOSINO_HG_CHROMIUM to a system
Chromium executable. The normal mode requires an interactive graphical desktop.
No browser or worker is started until an enabled account is queried.
"""
from __future__ import annotations

from concurrent.futures import Future, TimeoutError as TooSlow
import os
from pathlib import Path
import re
import threading
import time
from urllib.parse import parse_qs, urlsplit

HOME = "https://hongguoduanju.com/"
SERIES = re.compile(r"[1-9][0-9]{18}")
VID = re.compile(r"[0-9A-Za-z_-]{6,47}")
TOTAL = re.compile(r"^共\s*([1-9][0-9]{0,3})\s*集\s*[·•]$")
NUMBER = re.compile(r"^\s*[1-9][0-9]{0,3}\s*$")
VERIFY = re.compile(r"^.{0,6}(?:安全验证|滑块验证|完成验证|验证身份|人机验证|验证后继续).{0,14}$")
EXPIRED = re.compile(r"^(?:(?:登录)?二维码|登录码|登录状态|登录信息|登录).{0,4}(?:失效|过期|超时).{0,20}$")
SIGN_IN = re.compile(r"^(?:登录红果(?:短剧)?|扫码登录|验证码登录|密码登录|手机扫码登录|手机验证码登录)$")
SIGNED = re.compile(r"^(?:退出登录|账号设置|账户设置|我的主页|登录成功|已登录)$")
PROFILE = re.compile(r"^(?:个人中心|账号中心|我的主页|用户头像|我的头像|账号菜单|个人菜单)$")
IN_PROGRESS = {"opening", "pending", "verification"}
POLL = 1.5
LOGIN_LIFETIME = 150
STALE = 25
REFRESH_WAIT = 0.65
INSPECTION_TIMEOUT = 9.8
OPEN_TIMEOUT = 7.8


def _official(url):
    try:
        u = urlsplit(url)
        return u.scheme == "https" and u.netloc.lower() in ("hongguoduanju.com", "hongguoduanju.com:443")
    except (TypeError, ValueError, AttributeError):
        return False


def _prepare_profile(base):
    # Never attach to a personal browser, a running debug port or an arbitrary
    # user data directory. Only Chromium itself has access to the new profile.
    if base.is_symlink():
        raise ValueError("profile")
    base.mkdir(mode=0o700, parents=True, exist_ok=True)
    directory = base / "official-window-v1"
    marker = base / ".hosino-hongguo-v1"
    if marker.is_symlink() or directory.is_symlink():
        raise ValueError("profile")
    if not marker.is_file():
        if directory.exists():
            raise ValueError("profile")
        marker.touch(mode=0o600, exist_ok=False)
    directory.mkdir(mode=0o700, exist_ok=True)
    if directory.resolve() != base.resolve() / directory.name:
        raise ValueError("profile")
    return directory


def _shown(locator):
    return locator.filter(visible=True).count() > 0


def _state(page):
    """Only use visible labels and accessibility roles. Do not return page text."""
    if page is None or page.is_closed() or not _official(page.url):
        return "unavailable"
    if _shown(page.get_by_text(VERIFY)):
        return "verification"
    if _shown(page.get_by_text(EXPIRED)):
        return "expired"
    if _shown(page.get_by_role("dialog").get_by_text(SIGN_IN)):
        return "pending"
    if _shown(page.get_by_role("button", name="登录", exact=True)):
        return "guest"
    for role in ("button", "link", "menuitem"):
        if _shown(page.get_by_role(role, name=SIGNED)):
            return "signed_in"
    if (_shown(page.get_by_role("banner").get_by_role("img", name=PROFILE)) or
            _shown(page.get_by_role("button", name=PROFILE)) or
            _shown(page.get_by_role("link", name=PROFILE))):
        return "signed_in"
    # A blank page, a closed dialog, or the absence of a login button alone
    # cannot establish a successful login.
    return "unavailable"


def _episodes(page, sid):
    u = urlsplit(page.url)
    if (not _official(page.url) or u.path.rstrip("/")!="/detail" or
            parse_qs(u.query).get("series_id") != [sid]):
        return [], 0
    titles = page.get_by_text(TOTAL).filter(visible=True).all_inner_texts()
    counts = {int(m[1]) for t in titles if (m := TOTAL.fullmatch(t.strip()))}
    if len(counts) != 1 or max(counts) > 4096:
        return [], 0
    total = counts.pop()
    # The detail page offers real numeric links for available web choices and
    # plain text for the rest. Do not infer access from a missing lock icon.
    # The link target is matched in place, never copied or returned.
    choices = page.locator(f'a[href="/player/{sid}"],a[href^="/player/{sid}/"]')
    cells = choices.filter(visible=True,has_text=NUMBER,has_not=page.get_by_role("img")).all_inner_texts()
    visible = {int(t.strip()) for t in cells if re.fullmatch("[1-9][0-9]{0,3}", t.strip())}
    return sorted(i for i in visible if i <= total), total


class _Web:
    """Playwright objects live exclusively on the owning worker thread."""
    def __init__(self, profile, headless):
        self.profile, self.headless = profile, headless
        self.pw = self.context = self.home = None
        self.prompt = None

    def close(self):
        for obj, op in ((self.context, "close"), (self.pw, "stop")):
            if obj is not None:
                try:
                    getattr(obj, op)()
                except Exception:
                    pass
        self.pw = self.context = self.home = self.prompt = None

    def _launch(self):
        from playwright.sync_api import sync_playwright
        directory = _prepare_profile(self.profile)
        self.pw = sync_playwright().start()
        try:
            self.context = self.pw.chromium.launch_persistent_context(
                str(directory), headless=self.headless, accept_downloads=False,
                executable_path=os.environ.get("HOSINO_HG_CHROMIUM") or None,
                locale="zh-CN", viewport={"width": 1366, "height": 850}, timeout=7500,
                args=["--autoplay-policy=user-gesture-required"])
            self.context.set_default_timeout(1600)
            blank = next((p for p in self.context.pages if p.url == "about:blank"), None)
            self.home = blank or self.context.new_page()
            self.home.goto(HOME, wait_until="domcontentloaded", timeout=8500)
            self.home.wait_for_timeout(750)
        except Exception:
            self.close()
            raise

    def observe(self, *, launch=False):
        if self.prompt is not None:
            checker = _state(self.prompt)
            if checker in ("pending","verification","expired"):
                return checker
            self.prompt = None
        if self.home is None or self.home.is_closed():
            if not launch:
                return "unavailable"
            if self.context is not None and self.context.pages:
                # The owner may close the home tab and keep a player open.
                # Do not tear down their session or commandeer another tab.
                return "unavailable"
            self.close()
            self._launch()
        return _state(self.home)

    def begin(self, restart=False):
        state = self.observe(launch=True)
        if restart and state=="pending":
            state = self.cancel()
        if state in ("pending", "verification", "signed_in"):
            return state
        if (self.home is None or self.home.is_closed() or not _official(self.home.url)
                or urlsplit(self.home.url).path != "/"):
            return "unavailable"
        if state == "expired":
            self.cancel()
        button = self.home.get_by_role("button",name="登录",exact=True).filter(visible=True)
        if button.count() != 1:
            return "unavailable"
        self.home.bring_to_front()
        button.click(timeout=1800)
        try:
            self.home.get_by_role("dialog").get_by_text(SIGN_IN).first.wait_for(
                state="visible", timeout=2200)
        except Exception:
            pass
        return self.observe()

    def cancel(self):
        # An explicit cancel dismisses only a recognised login dialog. Leave
        # verification, completed sign-in and other user windows untouched.
        state = self.observe()
        page = self.prompt or self.home
        if (state in ("pending", "expired") and page and _official(page.url)
                and _shown(page.get_by_role("dialog").get_by_text(SIGN_IN))):
            page.keyboard.press("Escape")
            page.wait_for_timeout(260)
            state = self.observe()
        return state

    def inspect(self, sid):
        current = self.observe()
        if current not in ("guest", "signed_in"):
            return current, [], 0
        # Only the detail sheet is observed. The actual player is left alone
        # even if the user is viewing this very series.
        pages = self.context.pages
        if len(pages) != 1 or _shown(self.home.get_by_role("dialog")) or _shown(self.home.locator("video")):
            return current, [], 0
        here = urlsplit(self.home.url).path
        if here.rstrip("/") == "/detail":
            return current, *_episodes(self.home, sid)
        if here != "/":
            return current, [], 0
        page = self.context.new_page()
        try:
            page.goto(HOME + "detail?series_id=" + sid,wait_until="domcontentloaded",timeout=6000)
            if not _official(page.url):
                return current, [], 0
            page.get_by_text(TOTAL).first.wait_for(state="visible",timeout=1350)
            # The guest SSR shell can be replaced by the account's real
            # controls. Only report two consecutive matching visible results.
            page.wait_for_timeout(650)
            first = _episodes(page, sid)
            page.wait_for_timeout(340)
            if first != _episodes(page, sid):
                return current, [], 0
            if _shown(page.get_by_text(VERIFY)) or _shown(page.get_by_role("dialog")):
                return current, [], 0
            return current, *first
        except Exception:
            # Failure to read a particular catalogue page is not a logout.
            # Preserve only what the account window still confirms.
            return self.observe(), [], 0
        finally:
            if not page.is_closed() and (page.url=="about:blank" or
                    (_official(page.url) and urlsplit(page.url).path.rstrip("/")=="/detail"
                     and parse_qs(urlsplit(page.url).query).get("series_id")==[sid]
                     and not _shown(page.get_by_text(VERIFY)) and not _shown(page.get_by_role("dialog")))):
                page.close()

    def open_series(self, sid, vid):
        current = self.observe()
        if current!="signed_in" or self.headless:
            return current, False
        pages = self.context.pages
        if len(pages) >= 8:
            return current, False
        for other in pages:
            if (not _official(other.url) or _shown(other.get_by_text(VERIFY)) or
                    _shown(other.get_by_role("dialog"))):
                return current, False
        path = "/player/" + sid + ("/" + vid if vid else "")
        page = self.context.new_page()
        page.goto(HOME.rstrip("/") + path, wait_until="domcontentloaded", timeout=5600)
        if (not _official(page.url) or urlsplit(page.url).path.rstrip("/") != path):
            return current, False
        if _shown(page.get_by_text(VERIFY)):
            self.prompt = page
            return "verification", False
        if _shown(page.get_by_role("dialog").get_by_text(SIGN_IN)):
            self.prompt = page
            return "pending", False
        page.bring_to_front()
        # Opening the official page is the only acknowledgement. A stream,
        # playback entitlement or progress is never sent to the watch.
        return current, True


class BrowserAccount:
    """Nonblocking status/login operations and a bounded read-only series check."""
    def __init__(self, profile: Path | None = None, *, headless=False):
        self._profile = Path(profile) if profile else None
        self._headless = headless
        self._cond = threading.Condition()
        self._worker = None
        self._ending = False
        self._generation = 0
        self._completed = 0
        self._refresh_after = False
        self._last = 0.0
        self._login_end = 0.0
        self._action = None
        self._inspect = None
        self._opening_series = None
        self._state = "unconfigured" if not profile else "opening"
        self._reason = ""

    def _snapshot(self):
        result = {"state": self._state}
        if self._reason:
            result["reason"] = self._reason
        if not self._ending and (self._completed!=self._generation or self._refresh_after):
            result["checking"] = True
        return result

    def _wake(self, action):
        if self._profile is None or self._ending:
            return
        self._generation += 1
        self._action = action
        if self._worker is None:
            self._worker = threading.Thread(target=self._run,daemon=True,name="hongguo-account")
            self._worker.start()
        self._cond.notify_all()

    def status(self, refresh=False):
        with self._cond:
            if self._profile is not None and not self._ending:
                age = time.monotonic()-self._last
                if self._worker is None:
                    self._wake("launch")
                elif self._completed==self._generation and (refresh or age >= STALE):
                    if self._inspect or self._opening_series:
                        # Do not supersede a user's explicit action merely to
                        # refresh the status. Refresh as soon as it finishes.
                        self._refresh_after = True
                    elif self._state=="unavailable" and refresh:
                        self._state, self._reason = "opening", ""
                        self._wake("launch")
                    else:
                        self._wake("observe")
                if refresh:
                    self._cond.wait_for(lambda: self._ending or
                                        (self._completed==self._generation and not self._refresh_after),
                                        timeout=REFRESH_WAIT)
            return self._snapshot()

    def begin(self):
        with self._cond:
            if self._profile is not None and not self._ending and (self._worker is None or
                    (self._state not in ("pending","verification","signed_in") and not self._login_end)):
                retry = self._state=="expired"
                self._state, self._reason = "opening", ""
                self._login_end = time.monotonic()+LOGIN_LIFETIME
                self._wake("restart" if retry else "begin")
            return self._snapshot()

    def cancel(self):
        with self._cond:
            if self._worker and not self._ending and self._state in IN_PROGRESS|{"expired"}:
                self._state, self._reason, self._login_end = "guest", "", 0.0
                self._wake("cancel")
            return self._snapshot()

    def inspect_series(self, sid: str):
        with self._cond:
            empty = dict(state=self._state,visible=[],total=0)
            if (not isinstance(sid,str) or not SERIES.fullmatch(sid) or not self._profile or self._opening_series or
                    self._ending or self._inspect or self._state in ("pending","verification","expired")):
                return empty
            if self._worker is None:
                self._wake("launch")
            elif self._state not in ("signed_in","guest"):
                return empty
            future = Future()
            self._inspect = (sid,future,self._generation)
            self._cond.notify_all()
        try:
            return future.result(timeout=INSPECTION_TIMEOUT)
        except TooSlow:
            future.cancel()
            with self._cond:
                return dict(state=self._state,visible=[],total=0)

    def open_series(self, sid: str, vid: str = ""):
        with self._cond:
            if (not isinstance(sid,str) or not SERIES.fullmatch(sid) or not isinstance(vid,str)
                    or (vid and not VID.fullmatch(vid)) or self._headless or self._ending or self._inspect
                    or self._opening_series or not self._profile or self._state!="signed_in"):
                return dict(state=self._state,opened=False)
            future = Future()
            self._opening_series = (sid, vid, future, self._generation)
            self._cond.notify_all()
        try:
            return future.result(timeout=OPEN_TIMEOUT)
        except TooSlow:
            future.cancel()
            with self._cond:
                return dict(state=self._state,opened=False)

    def close(self):
        with self._cond:
            self._ending = True
            self._generation += 1
            self._state = "unavailable" if self._profile else "unconfigured"
            self._reason = ""
            if self._inspect and not self._inspect[1].done():
                self._inspect[1].set_result(dict(state=self._state,visible=[],total=0))
            if self._opening_series and not self._opening_series[2].done():
                self._opening_series[2].set_result(dict(state=self._state,opened=False))
            self._cond.notify_all()
        if self._worker:
            self._worker.join(timeout=12)

    def _run(self):
        web = _Web(self._profile, self._headless)
        try:
            while True:
                with self._cond:
                    if self._refresh_after and not self._inspect and not self._opening_series and not self._ending:
                        self._refresh_after = False
                        if not self._action:
                            self._wake("observe")
                    if not self._action and not self._inspect and not self._opening_series and not self._ending:
                        delay = POLL if self._login_end else None
                        self._cond.wait(timeout=delay)
                    if self._ending:
                        break
                    action, self._action = self._action, None
                    generation = self._generation
                    check = self._inspect if not action else None
                    opening = self._opening_series if not action else None
                    if not action and not check and not opening and not self._login_end:
                        continue
                    if opening and (opening[2].cancelled() or opening[3]!=generation or self._state!="signed_in"):
                        self._opening_series = None
                        if not opening[2].done():
                            opening[2].set_result(dict(state=self._state,opened=False))
                        continue
                    if check and (check[1].cancelled() or check[2]!=generation or
                                  self._state not in ("guest","signed_in")):
                        self._inspect = None
                        if not check[1].done():
                            check[1].set_result(dict(state=self._state,visible=[],total=0))
                        continue
                reason = ""
                visible, total = [], 0
                opened = False
                try:
                    if check:
                        state, visible, total = web.inspect(check[0])
                    elif opening:
                        state, opened = web.open_series(opening[0],opening[1])
                    elif action in ("begin","restart"):
                        state = web.begin(restart=action=="restart")
                    elif action=="cancel":
                        state = web.cancel()
                    else:
                        state = web.observe(launch=action=="launch")
                except ImportError:
                    state, reason = "unavailable", "playwright_missing"
                except Exception:
                    state, reason = "unavailable", "browser_unavailable"
                with self._cond:
                    now = time.monotonic()
                    if self._generation==generation and not self._ending:
                        if state in ("pending","verification"):
                            if ((self._login_end and now>=self._login_end) or
                                    (self._state=="expired" and action=="observe")):
                                state, reason = "expired", "login_timeout"
                            elif not self._login_end and action!="cancel":
                                self._login_end = now + LOGIN_LIFETIME
                        if state not in ("pending","verification"):
                            self._login_end = 0.0
                        self._state, self._reason, self._last = state, reason, now
                        self._completed = generation
                        self._cond.notify_all()
                    if check:
                        self._inspect = None
                        if not check[1].done():
                            if generation!=self._generation or self._ending:
                                visible, total = [], 0
                            check[1].set_result(dict(state=self._state,visible=visible,total=total))
                    if opening:
                        self._opening_series = None
                        if not opening[2].done():
                            opening[2].set_result(dict(state=self._state,
                                opened=opened and generation==self._generation and not self._ending))
        finally:
            web.close()
