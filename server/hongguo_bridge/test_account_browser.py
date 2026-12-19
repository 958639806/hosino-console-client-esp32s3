"""Offline account UI tests. No browser, network, or account is required."""
from concurrent.futures import ThreadPoolExecutor
import re
from pathlib import Path
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import account_browser as ab
finally:
    sys.path.pop(0)

SID = "7712345678901234567"
VID = "v1_public-episode"


class Visible:
    def __init__(self, labels=()):
        self.labels = labels

    def filter(self, **kwargs):
        return self

    def count(self):
        return len(self.labels)

    def first_match(self, text):
        if isinstance(text, str):
            return Visible([s for s in self.labels if s==text])
        return Visible([s for s in self.labels if text.search(s)])

    def get_by_text(self, text):
        return self.first_match(text)

    def get_by_role(self, role, **kwargs):
        if role=="dialog":
            return self.first_match(re.compile(r"登录红果|扫码登录"))
        if role=="button":
            return self.first_match(kwargs.get("name", ""))
        return Visible()

    def all_inner_texts(self):
        return self.labels


class FakePage(Visible):
    def __init__(self, *labels, url=ab.HOME):
        super().__init__(labels)
        self.url = url
        self.closed = self.front = False
        self.navigated = []
        self.episode_labels = []

    def locator(self, selector):
        return Visible(self.episode_labels)

    def is_closed(self):
        return self.closed

    def close(self):
        self.closed = True

    def goto(self,url,**kwargs):
        self.navigated.append(url)
        self.url = url

    def bring_to_front(self):
        self.front = True


class Context:
    def __init__(self, home, next_labels=()):
        self.pages = [home]
        self.next_labels = next_labels

    def new_page(self):
        self.pages.append(FakePage(*self.next_labels))
        return self.pages[-1]


class Recognition(unittest.TestCase):
    def test_unrecognised_pages_never_imply_signed_in(self):
        for url in ("https://other.invalid/", "http://hongguoduanju.com/", "https://hongguoduanju.com.test/",
                    "https://user@hongguoduanju.com/", "about:blank", "https://hongguoduanju.com:8999/"):
            self.assertEqual(ab._state(FakePage("退出登录", url=url)), "unavailable")
        self.assertEqual(ab._state(FakePage()), "unavailable")
        self.assertEqual(ab._state(FakePage("加载中")), "unavailable")
        self.assertEqual(ab._state(FakePage("登录","退出登录")), "guest")
        self.assertEqual(ab._state(FakePage("登录","扫码登录")), "pending")
        self.assertEqual(ab._state(FakePage("登录","安全验证")), "verification")
        self.assertEqual(ab._state(FakePage("扫码登录","二维码已过期")), "expired")
        self.assertEqual(ab._state(FakePage("退出登录")), "signed_in")

    def test_series_links_are_scoped_to_current_detail_and_total(self):
        page = FakePage("共69集 ·","共77集",url=ab.HOME+"detail?series_id="+SID)
        page.episode_labels = ["2","1","2","0","77","已锁定","3 手机"]
        self.assertEqual(ab._episodes(page,SID), ([1,2],69))
        self.assertEqual(ab._episodes(page,"7"*19), ([],0))
        page.labels = ["共69集 ·","共70集 ·"]
        self.assertEqual(ab._episodes(page,SID), ([],0))

    def test_existing_player_or_verification_prevents_automatic_inspection(self):
        browser = ab._Web(None,False)
        browser.home = FakePage("退出登录")
        browser.context = Context(browser.home)
        existing = browser.context.new_page()
        existing.url = ab.HOME + "player/" + SID
        self.assertEqual(browser.inspect(SID),("signed_in",[],0))
        self.assertFalse(existing.navigated or existing.closed or existing.front)
        existing.labels=["人机验证"]
        self.assertEqual(browser.open_series(SID, VID),("signed_in",False))
        self.assertEqual(len(browser.context.pages),2)
        self.assertFalse(existing.closed)

    def test_reopening_after_home_was_closed_never_closes_player(self):
        browser = ab._Web(None,False)
        browser.home = FakePage("个人中心")
        browser.context = Context(browser.home)
        browser.home.close()
        player = browser.context.new_page()
        player.url = ab.HOME + "player/" + SID
        browser.context.pages.remove(browser.home)
        self.assertEqual(browser.begin(),"unavailable")
        self.assertEqual(browser.observe(launch=True),"unavailable")
        self.assertFalse(player.closed or player.navigated or player.front)

    def test_open_uses_a_new_tab_only_after_positive_login_signal(self):
        browser = ab._Web(None,False)
        browser.home = FakePage("登录")
        browser.context = Context(browser.home)
        self.assertEqual(browser.open_series(SID,VID), ("guest",False))
        self.assertEqual(len(browser.context.pages),1)
        browser.home.labels = ["个人中心"]
        self.assertEqual(browser.open_series(SID,VID), ("signed_in",True))
        self.assertEqual(browser.context.pages[-1].navigated,[ab.HOME+"player/"+SID+"/"+VID])
        self.assertTrue(browser.context.pages[-1].front)
        self.assertFalse(browser.home.navigated or browser.home.closed)
        browser.context.next_labels = ["安全验证"]
        self.assertEqual(browser.open_series(SID,""), ("verification",False))
        self.assertEqual(browser.observe(),"verification")
        self.assertEqual(browser.open_series(SID,VID),("verification",False))
        self.assertEqual(len(browser.context.pages),3)

    def test_profile_has_its_own_lifecycle(self):
        with tempfile.TemporaryDirectory() as tmp:
            parent=Path(tmp)
            created = ab._prepare_profile(parent/"use")
            self.assertEqual(created,ab._prepare_profile(parent/"use"))
            self.assertNotEqual(created,parent/"use")
            other = parent/"other"
            (other/created.name).mkdir(parents=True)
            with self.assertRaises(ValueError):
                ab._prepare_profile(other)


class Driver:
    def __init__(self):
        self.called=[]
        self.threads=set()
        self.state="guest"
        self.block=threading.Event()
        self.block.set()
        self.check_started=threading.Event()
        self.error = None

    def log(self, item):
        self.called.append(item)
        self.threads.add(threading.get_ident())
        if self.error and item!="close":
            raise self.error

    def observe(self,launch=False):
        self.log("launch" if launch else "observe")
        if not launch:
            self.block.wait(2)
        return self.state

    def begin(self,restart=False):
        self.log("restart" if restart else "begin")
        self.block.wait(2)
        self.state="pending"
        return self.state

    def inspect(self,sid):
        self.log("inspect")
        self.check_started.set()
        self.block.wait(2)
        return self.state,[1,2],69

    def open_series(self,sid,vid):
        self.log(("open",sid,vid))
        return self.state,self.state=="signed_in"

    def cancel(self):
        self.log("cancel")
        self.state="guest"
        return self.state

    def close(self):
        self.log("close")


class Worker(unittest.TestCase):
    def setUp(self):
        self.driver = Driver()
        for swap in (patch.object(ab,"_Web",return_value=self.driver),patch.object(ab,"POLL",.015)):
            swap.start()
            self.addCleanup(swap.stop)
        self.account=ab.BrowserAccount(Path("unused-test-directory"))
        self.addCleanup(self.account.close)
        self.addCleanup(self.driver.block.set)

    def until(self,state):
        until=time.monotonic()+2
        while time.monotonic()<until:
            reply=self.account.status()
            if reply["state"]==state:
                return reply
            time.sleep(.005)
        self.fail(f"expected {state}, saw {reply}, calls {self.driver.called}")

    def test_unconfigured_never_starts_worker(self):
        account=ab.BrowserAccount()
        self.assertEqual(account.status(True),{"state":"unconfigured"})
        self.assertEqual(account.begin(),account.cancel())
        self.assertEqual(account.inspect_series(SID),dict(state="unconfigured",visible=[],total=0))
        self.assertEqual(account.open_series(SID),dict(state="unconfigured",opened=False))
        account.close()
        self.assertFalse(self.driver.called)

    def test_single_worker_and_public_results_only(self):
        self.assertEqual(self.account.status()["state"],"opening")
        self.until("guest")
        self.assertFalse(self.account.open_series(SID, VID)["opened"])
        self.assertEqual(self.account.begin()["state"],"opening")
        self.until("pending")
        self.assertEqual(self.account.inspect_series(SID),dict(state="pending",visible=[],total=0))
        self.driver.state="verification"
        self.until("verification")
        self.assertFalse(self.account.open_series(SID)["opened"])
        self.driver.state="signed_in"
        self.assertEqual(self.until("signed_in"),{"state":"signed_in"})
        self.assertEqual(self.account.inspect_series(SID),dict(state="signed_in",visible=[1,2],total=69))
        self.assertEqual(self.account.open_series(SID,VID),dict(state="signed_in",opened=True))
        self.assertEqual(self.account.cancel()["state"],"signed_in")
        self.account.close()
        self.assertEqual(len(self.driver.threads),1)
        self.assertNotIn(threading.get_ident(),self.driver.threads)
        self.assertEqual(self.driver.called[-1],"close")

    def test_expire_refresh_and_restart(self):
        with patch.object(ab,"LOGIN_LIFETIME",.055):
            self.account.begin()
            self.until("pending")
            self.assertEqual(self.until("expired")["reason"],"login_timeout")
        self.account.status(True)
        time.sleep(.05)
        self.assertEqual(self.account.status()["state"],"expired")
        self.account.begin()
        self.until("pending")
        self.assertIn("restart",self.driver.called)
        self.assertEqual(self.account.cancel()["state"],"guest")

    def test_closed_during_open_never_restores_cancelled_login(self):
        self.driver.block.clear()
        before=time.monotonic()
        self.account.begin()
        self.account.begin()
        self.assertEqual(self.account.cancel()["state"],"guest")
        self.assertLess(time.monotonic()-before,.2)
        self.driver.block.set()
        time.sleep(.05)
        self.assertEqual(self.account.status()["state"],"guest")
        self.assertLessEqual(self.driver.called.count("begin"),1)

    def test_stale_inspection_not_visible_after_new_login(self):
        self.until("guest")
        self.driver.block.clear()
        with ThreadPoolExecutor(max_workers=1) as executor:
            check=executor.submit(self.account.inspect_series,SID)
            self.assertTrue(self.driver.check_started.wait(1))
            self.account.begin()
            self.driver.block.set()
            self.assertEqual(check.result(timeout=1)["visible"],[])
            self.until("pending")

    def test_invalid_ids_and_headless_cannot_open(self):
        self.driver.state="signed_in"
        self.until("signed_in")
        for sid,vid in [(SID,"https://example.org"),(SID,"/"),(SID,None),("0"*19,VID),
                        (SID,"a"*48),(SID,"a b"),(SID,"abcde?"),(1,""),("1"*20,"")]:
            self.assertFalse(self.account.open_series(sid,vid)["opened"])
        self.assertEqual(self.account.inspect_series("../x")["total"],0)
        self.account._headless=True
        self.assertFalse(self.account.open_series(SID,VID)["opened"])
        self.assertEqual(self.driver.called,["launch"])

    def test_browser_errors_do_not_export_private_information(self):
        for exc,reason in [(RuntimeError("do not leak browser details"),"browser_unavailable"),
                           (ModuleNotFoundError("no browser"),"playwright_missing")]:
            self.driver.error=exc
            self.account.begin()
            self.assertEqual(self.until("unavailable"),dict(state="unavailable",reason=reason))

    def test_refresh_can_detect_session_expiration(self):
        self.driver.state="signed_in"
        self.until("signed_in")
        self.driver.state="guest"
        self.assertEqual(self.account.status(refresh=True),{"state":"guest"})
        self.assertFalse(self.account.open_series(SID)["opened"])

    def test_refresh_shares_pending_work_and_finishes_via_nonblocking_poll(self):
        self.driver.state="signed_in"
        self.until("signed_in")
        self.driver.state="guest"
        self.driver.block.clear()
        start=time.monotonic()
        self.assertEqual(self.account.status(refresh=True),dict(state="signed_in",checking=True))
        self.assertLess(time.monotonic()-start,.76)
        before=time.monotonic()
        for _ in range(15):
            self.assertTrue(self.account.status()["checking"])
        self.assertLess(time.monotonic()-before,.1)
        self.assertEqual(self.driver.called.count("observe"),1)
        self.driver.block.set()
        self.assertEqual(self.until("guest"),{"state":"guest"})

    def test_refresh_during_inspection_does_not_cancel_response(self):
        self.until("guest")
        self.driver.block.clear()
        with ThreadPoolExecutor(max_workers=1) as executor, patch.object(ab,"REFRESH_WAIT",.03):
            check=executor.submit(self.account.inspect_series,SID)
            self.assertTrue(self.driver.check_started.wait(1))
            self.assertTrue(self.account.status(refresh=True)["checking"])
            self.driver.block.set()
            self.assertEqual(check.result(timeout=1)["visible"],[1,2])
            deadline=time.monotonic()+1
            while self.account.status().get("checking") and time.monotonic()<deadline:
                time.sleep(.005)
            self.assertEqual(self.driver.called,["launch","inspect","observe"])
            self.assertEqual(self.account.status(),{"state":"guest"})

    def test_cancel_after_pending_login_and_relogin(self):
        self.account.begin()
        self.until("pending")
        self.assertTrue(self.account.cancel()["checking"])
        self.assertEqual(self.account.status(refresh=True),dict(state="guest"))
        self.account.begin()
        self.until("pending")
        self.driver.state="signed_in"
        self.assertEqual(self.account.status(refresh=True),dict(state="signed_in"))
        self.assertEqual(self.driver.called.count("cancel"),1)
        self.assertEqual(self.driver.called.count("begin"),2)


if __name__=="__main__":
    unittest.main()
