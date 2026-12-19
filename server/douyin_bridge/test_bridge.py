"""Loopback tests for the device protocol. No browser, account or public URLs."""
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import hashlib
import http.client
import io
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import bridge, catalog, page_worker
    from transcode import VideoInfo, _flv_tags
finally:
    sys.path.pop(0)


def clip(number):
    return dict(id=str(1000000000000000000 + number), title=f"短片 {number}", author="视频测试",
                ms=2100, likes="12")


A, B, C = [clip(n)["id"] for n in (1, 2, 3)]
HIDDEN = clip(99)["id"]


class GatewayTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.cfg = SimpleNamespace(state=Path(tmp.name), stock=True, ffmpeg="unused", ffprobe="unused",
                                   page_socket="unused")
        self.secret = "Bearer " + secrets.token_urlsafe(32)
        self.calls = Counter()
        self.read_page = lambda tab, q: {"items": [clip(1),clip(2),clip(3)]}
        self.catalog = mock.Mock()
        self.catalog.lookup.side_effect = lambda uid: (clip(int(uid) - 10**18), ["local"], [clip(99)])
        self.catalog.download.side_effect = self.download
        self.encoder = self.encode
        def patch(obj, attr, **kw):
            patcher = mock.patch.object(obj, attr, **kw)
            self.addCleanup(patcher.stop)
            return patcher.start()
        patch(bridge, "Catalog", return_value=self.catalog)
        def page(_path, tab, q="", *, offset=None):
            self.calls[tab] += 1
            return self.read_page(tab, q if offset is None else offset)
        patch(bridge, "page", new=page)
        self.probe = patch(bridge, "probe_video", return_value=VideoInfo(2100, 540, 960, True, "h264"))
        self.wire = patch(bridge, "stream_flv", side_effect=lambda *a, **kw: self.encoder(*a, **kw))
        self.app = bridge.Gateway(self.cfg)
        self.addCleanup(self.app.close)
        self.server = bridge.Server(("127.0.0.1",0), bridge.Handler)
        self.server.gateway = self.app
        self.server.auth = hashlib.sha256(self.secret.encode()).digest()
        self.thread = threading.Thread(target=self.server.serve_forever, args=(.02,), daemon=True)
        self.thread.start()
        self.addCleanup(self.shutdown)

    def shutdown(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(2)

    def download(self, uid, urls, path, cancel):
        self.calls["download:"+uid] += 1
        Path(path).write_text(uid, "ascii")

    def encode(self, path, info, ffmpeg, **kw):
        uid = Path(path).read_text("ascii")
        self.calls["encode:"+uid] += 1
        yield b"FLV" + uid.encode() * 5400
        yield b"tail"

    def request(self, target, method="GET", paired=True, body=None):
        conn = http.client.HTTPConnection(*self.server.server_address,timeout=4)
        try:
            headers = {"Authorization":self.secret} if paired else {}
            conn.request(method,target,headers=headers,body=body)
            response = conn.getresponse()
            data = response.read()
            if response.headers.get_content_type() == "application/json":
                data = json.loads(data)
            return response.status, data
        finally:
            conn.close()

    def ready(self, target):
        until = time.monotonic() + 4
        while True:
            code, data = self.request(target)
            self.assertEqual(code,200)
            if data["status"] != "preparing":
                return data
            if time.monotonic() >= until:
                self.fail("no completion on "+target)
            time.sleep(.015)

    def gate(self):
        event = threading.Event()
        self.addCleanup(event.set)
        return event

    def test_pairing_empty_and_unknown(self):
        self.assertEqual(self.request("/v1/health",paired=False)[0],200)
        for method,target in [("GET","/v1/feed?tab=hot"), ("GET",f"/v1/prepare/{A}"),
                              ("GET",f"/v1/streams/{A}-standard.flv"), ("POST","/v1/history/clear")]:
            self.assertEqual(self.request(target,method,paired=False)[0],401)
        for tab in ("saved","history"):
            self.assertEqual(self.ready("/v1/feed?tab="+tab)["items"],[])
        self.assertEqual(self.ready(f"/v1/prepare/{A}")["error"],"not_found")
        self.assertEqual(self.request(f"/v1/streams/{A}-standard.flv")[0],404)
        self.assertEqual(self.request(f"/v1/saved/{A}/add","POST")[0],404)
        self.assertEqual(self.request("/v1/history/clear","POST",body=b"x")[0],400)
        self.assertEqual(self.request("/v1/feed?offset=oops")[0],400)
        self.assertEqual(self.ready("/v1/feed?tab=search")["status"],"error")
        self.assertEqual(self.ready("/v1/feed?tab=bogus")["status"],"error")
        self.assertFalse(self.catalog.lookup.called)
        self.assertFalse(self.calls)

    def test_account_requests_accept_only_the_paired_browser_and_page(self):
        for tab in bridge.ACCOUNT_TABS:
            uri = "/v1/feed?tab=" + tab
            self.assertEqual(self.request(uri, paired=False)[0], 401)
            for bad in ("&q=" + A, "&uid=" + A, "&account=other", "&id=" + A,
                        "&fresh=2", "&offset=1", "&offset=-12", "&offset=132",
                        "&offset=12&offset=0", "&tab=hot", "&q=&q="):
                with self.subTest(tab=tab, bad=bad):
                    self.assertEqual(self.request(uri + bad)[0], 400)
            self.assertEqual(self.request(uri, "POST")[0], 404)
            self.assertEqual(self.app.feed(tab, "arbitrary"), bridge.error("query"))
        self.assertEqual(self.request("/v1/feed?tab=me&offset=12")[0], 400)
        self.assertFalse(self.calls)
        collect = mock.Mock(return_value={"items": []})
        with mock.patch.dict(sys.modules, account_feed=SimpleNamespace(collect_account=collect)):
            for bad in ({"query": A}, {"account": "other"}, {"offset": 12.0}, {"offset": -1},
                        {"offset": True}, {"offset": 132}, {"offset": 16}, {"user_id": A}):
                self.assertEqual(page_worker.read(dict(tab="my_likes", **bad)), {"error": "query"})
            self.assertEqual(page_worker.read({"tab": "me", "offset": 12}), {"error": "query"})
            collect.assert_not_called()
            self.assertEqual(page_worker.read({"tab": "my_likes", "offset": 12}), {"items": []})
            collect.assert_called_once_with("my_likes", 12)

    def test_profile_wire_is_allowlisted_and_does_not_touch_local_library(self):
        private = "private-only-value"
        raw = dict(nickname="测试\u202e 昵称", signature="喜欢音乐\n和猫咪", following=29,
                   followers="1.2万", liked="23,451", works=0, cookie=private, uid=A,
                   sessionid=private, url="https://example.invalid/" + private)
        self.read_page = lambda tab, offset: dict(profile=raw, items=[clip(1)], account_key="a"*64,
                                                  auth=private, more=True)
        data = self.ready("/v1/feed?tab=me&q=&offset=0&fresh=0")
        expected = dict(nickname="测试 昵称", signature="喜欢音乐 和猫咪", following="29",
                        followers="1.2万", liked="23451", works="0")
        self.assertEqual(data, dict(tab="me", status="ready", profile=expected, items=[], offset=0, more=False))
        self.assertNotIn(A, self.app.known)
        self.assertEqual(self.calls["me"], 1)
        self.assertEqual(self.ready("/v1/feed?tab=me"), data)
        self.assertEqual(self.calls["me"], 1)
        self.assertEqual(self.app.lib.list("saved"), [])
        self.assertEqual(self.app.lib.list("history"), [])
        self.assertFalse(self.app.lib.path.exists())

    def test_account_tabs_paginate_in_order_without_private_lookups(self):
        self.catalog.lookup.side_effect = TimeoutError()
        def rows(tab, offset):
            result = [clip(n) for n in range(1 + offset, 14 + offset)]
            result[1]["ms"] = 181000
            result[2]["playable"] = False
            result[3]["title"] = "sessionid=LEAK"
            result[4].update(avatar="private-avatar", stream="private-stream", author="https://example.invalid/")
            return dict(profile={"nickname": "自己"}, items=result, offset=offset, more=True)
        self.read_page = rows
        for tab in ("my_posts", "my_likes", "my_favorites", "my_history"):
            uri = "/v1/feed?tab=" + tab
            first = self.ready(uri)
            self.assertEqual([i["id"] for i in first["items"]], [clip(n)["id"] for n in range(1, 13)])
            self.assertEqual([i["playable"] for i in first["items"][:3]], [True, False, False])
            self.assertEqual(first["items"][3]["title"], "")
            self.assertEqual(first["items"][4]["author"], "")
            self.assertNotIn("private-", json.dumps(first))
            self.assertTrue(first["more"])
            self.assertNotIn(B, self.app.known)
            self.assertNotIn(C, self.app.known)
            if tab == "my_posts":
                self.assertNotIn(clip(13)["id"], self.app.known)
            self.assertEqual(self.app.known[A], {"id": A})
            second = self.ready(uri + "&offset=12")
            self.assertEqual((second["offset"], second["items"][0]["id"]), (12, clip(13)["id"]))
            self.assertFalse(self.ready(uri + "&offset=120")["more"])
            self.assertEqual(self.ready(uri), first)
            self.assertEqual(self.calls[tab], 3)
        self.assertFalse(self.catalog.lookup.called)
        self.assertFalse(self.app.jobs)
        self.assertFalse(self.app.lib.path.exists())
        self.assertEqual(self.ready("/v1/feed?tab=history")["items"], [])
        self.assertEqual(self.ready("/v1/feed?tab=saved")["items"], [])

    def test_account_one_shot_worker_reconnect(self):
        self.read_page = mock.Mock(side_effect=[ConnectionResetError(), BrokenPipeError(),
                                               dict(items=[clip(1)])])
        data = self.ready("/v1/feed?tab=my_likes")
        self.assertEqual(data["items"][0]["id"], A)
        self.assertEqual(self.read_page.call_args_list, [mock.call("my_likes", 0)]*3)

    def test_account_reset_retries_are_bounded(self):
        self.read_page = mock.Mock(side_effect=ConnectionResetError())
        self.assertEqual(self.ready("/v1/feed?tab=my_posts"), bridge.error("page_unavailable"))
        self.assertEqual(self.read_page.call_count, 4)
        self.read_page = mock.Mock(return_value={"error": "verification_required"})
        self.assertEqual(self.ready("/v1/feed?tab=me"), bridge.error("verification_required"))
        self.read_page.assert_called_once()

    def test_account_refresh_supersedes_worker_retry(self):
        reset = self.gate()
        def page(tab, offset):
            if tab == "my_favorites":
                reset.set()
                raise ConnectionResetError()
            return dict(profile={"nickname": "示例账号"}, items=[])
        self.read_page = page
        self.assertEqual(self.request("/v1/feed?tab=my_favorites")[1], bridge.WAIT)
        self.assertTrue(reset.wait(1))
        self.assertEqual(self.request("/v1/feed?tab=me&fresh=1")[1], bridge.WAIT)
        self.assertEqual(self.ready("/v1/feed?tab=me")["status"], "ready")
        self.assertEqual(self.calls["my_favorites"], 1)
        self.assertNotIn(("my_favorites", 0), self.app.pages)

    def test_account_empty_error_metadata_and_utf8(self):
        self.read_page = lambda *a: {"items": []}
        self.assertEqual(self.ready("/v1/feed?tab=my_posts")["items"], [])
        self.assertEqual(self.ready("/v1/feed?tab=me"), bridge.error("profile_unavailable"))
        for err in bridge.ACCOUNT_ERRORS:
            with self.subTest(err=err):
                value, _ = bridge.account_result("my_history", 0, dict(error=err, items=[clip(1)]))
                self.assertEqual(value, bridge.error(err))
        for bad in (None, {}, {"items": [{"id": "bad"}]}, {"items": [clip(2)], "offset": 12},
                    {"error": "bad cookie=private"}, {"items": "private-token"}):
            data, _ = bridge.account_result("my_likes", 0, bad)
            self.assertEqual(data["status"], "error")
            self.assertNotIn("private", json.dumps(data))
        rows = [dict(clip(i), title="中😃"*90, author="跳舞😀"*60) for i in range(12)]
        profile = dict(nickname="😀"*220, signature="雪😀"*250, following="foo", followers="token=aaa")
        data, _ = bridge.account_result("my_favorites", 0, dict(profile=profile, items=rows))
        self.assertLess(len(json.dumps(data, ensure_ascii=False).encode()), 16384)
        self.assertEqual(data["profile"]["followers"], "")
        for field, maximum in [("nickname",111), ("signature",335)]:
            self.assertTrue(0 < len(data["profile"][field].encode()) <= maximum)
        for field, maximum in [("title",263), ("author",111)]:
            self.assertTrue(0 < len(data["items"][0][field].encode()) <= maximum)

    def test_profile_switch_and_logout_drop_cached_pages_and_unplayed_works(self):
        self.app.remember([clip(3)])
        owner = ["a"*64]
        uri = "/v1/feed?tab=my_posts"
        def account(tab, offset):
            if not owner[0]:
                return {"error": "login_required"}
            return dict(profile={"nickname": "同名"}, account_key=owner[0], items=[clip(1 if owner[0][0]=="a" else 2), clip(3)])
        self.read_page = account
        self.assertEqual(self.ready(uri)["items"][0]["id"], A)
        self.ready(uri+"&offset=12")
        self.assertIn(A,self.app.known)
        self.assertEqual(self.request(uri+"&fresh=1")[1],bridge.WAIT)
        self.ready(uri)
        self.ready(uri+"&offset=12")
        self.assertEqual(self.calls["my_posts"],4)
        owner[0] = "b"*64
        self.ready("/v1/feed?tab=me")
        self.assertEqual(self.ready(f"/v1/prepare/{A}"),bridge.error("not_found"))
        self.assertEqual(self.ready(uri)["items"][0]["id"], B)
        self.assertIn(C,self.app.known)
        owner[0] = None
        self.assertEqual(self.ready("/v1/feed?tab=my_likes"), bridge.error("login_required"))
        self.assertEqual(self.ready(uri), bridge.error("login_required"))
        self.assertNotIn(B, self.app.known)
        self.assertIn(C,self.app.known)
        self.assertFalse(self.catalog.lookup.called)

    def test_delayed_profile_cannot_publish_after_refresh(self):
        entered, release = self.gate(), self.gate()
        def answer(tab, offset):
            if tab=="my_likes":
                entered.set()
                release.wait(2)
                return dict(items=[clip(1)], account_key="a"*64)
            return dict(profile={"nickname": "当前账号"}, account_key="b"*64)
        self.read_page = answer
        uri="/v1/feed?tab=my_likes"
        self.assertEqual(self.request(uri)[1], bridge.WAIT)
        self.assertTrue(entered.wait(1))
        self.assertEqual(self.request(uri)[1], bridge.WAIT)
        self.assertEqual(self.request("/v1/feed?tab=me&fresh=1")[1], bridge.WAIT)
        release.set()
        self.assertEqual(self.ready("/v1/feed?tab=me")["profile"]["nickname"], "当前账号")
        self.assertNotIn(A,self.app.known)
        self.assertNotIn(("my_likes",0),self.app.pages)
        self.assertEqual(self.calls["my_likes"],1)

    def test_account_work_can_use_existing_player(self):
        self.read_page = lambda *a: dict(items=[clip(1),dict(clip(2),playable=False)])
        self.ready("/v1/feed?tab=my_history")
        self.assertEqual(self.ready(f"/v1/prepare/{B}"), bridge.error("not_found"))
        self.assertEqual(self.ready(f"/v1/prepare/{A}")["status"], "ready")
        self.assertEqual(self.request(f"/v1/streams/{A}-standard.flv")[0], 200)
        self.assertEqual([r["id"] for r in self.app.lib.list("history")], [A])

    def test_browse_coalesces_then_refreshes_after_failure(self):
        entered, release = self.gate(), self.gate()
        def unavailable(*_):
            entered.set()
            release.wait(2)
            raise TimeoutError()
        self.read_page = unavailable
        uri = "/v1/feed?tab=following"
        self.assertEqual(self.request(uri)[1]["status"],"preparing")
        self.assertTrue(entered.wait(1))
        self.assertEqual(self.request(uri+"&fresh=1")[1]["status"],"preparing")
        release.set()
        self.assertEqual(self.ready(uri)["error"],"page_unavailable")
        self.read_page = lambda *a: {"items":[clip(1)]}
        self.assertEqual(self.ready(uri)["error"],"page_unavailable")
        self.request(uri+"&fresh=1")
        self.assertEqual(self.ready(uri)["items"],[clip(1)])
        self.assertEqual(self.calls["following"],2)

    def test_only_items_returned_to_the_device_can_be_prepared(self):
        self.read_page = lambda *a: {"items":[clip(i) for i in range(1,19)]}
        data = self.ready("/v1/feed?tab=hot")
        self.assertEqual(len(data["items"]),16)
        self.assertEqual(self.ready(f"/v1/prepare/{A}")["status"],"ready")
        # Neither the unpublished tail nor a scraped related-video ID is on the device.
        for uid in (clip(17)["id"],HIDDEN):
            with self.subTest(uid=uid):
                self.assertEqual(self.ready(f"/v1/prepare/{uid}").get("error"),"not_found")
                self.assertEqual(self.request(f"/v1/saved/{uid}/add","POST")[0],404)

    def test_all_long_recommendations_return_explicit_reason(self):
        self.read_page = lambda *args: {"items":[{"id":clip(n)["id"]} for n in range(1,10)]}
        self.catalog.lookup.side_effect = bridge.NotPlayable("too_long")
        self.assertEqual(self.ready("/v1/feed?tab=recommend"),bridge.error("no_short_videos"))
        self.assertFalse(self.app.jobs)
        self.assertEqual(self.catalog.lookup.call_count,9)
        self.assertEqual(self.calls["hot"],0)
        self.assertEqual(self.ready(f"/v1/prepare/{A}")["error"],"not_found")
        # Explicit upstream errors, including a login prompt, must survive filtering.
        self.read_page = lambda *args: {"error":"login_required"}
        self.assertEqual(self.ready("/v1/feed?tab=following"),bridge.error("login_required"))

    def test_four_feeds_share_filtered_details_and_warm_playback(self):
        def detail(uid):
            if uid == B:
                raise bridge.NotPlayable("no_source")
            if uid == C:
                return dict(clip(3), ms=190000),["local"],[]
            return clip(int(uid)-10**18),["local"],[]
        self.catalog.lookup.side_effect = detail
        self.read_page = lambda *args: {"items":[{"id":A},clip(2),clip(3),clip(1),clip(4),
                                                   dict(clip(5),ms=190001)]}
        for tab in ("recommend","following","search&q=clip","hot"):
            rows = self.ready("/v1/feed?tab="+tab)["items"]
            self.assertEqual(rows,[clip(1),clip(4)])
        self.assertEqual(self.ready(f"/v1/prepare/{A}")["status"],"ready")
        self.assertEqual(self.catalog.lookup.call_count,4)
        self.assertEqual(self.calls["download:"+A],1)
        self.assertEqual(self.ready(f"/v1/prepare/{B}")["error"],"not_found")

    def test_prefetch_overlaps_slow_details_and_stays_private_until_listed(self):
        hold, warmed = self.gate(), self.gate()
        def detail(uid):
            if uid != A:
                hold.wait(3)
            return clip(int(uid)-10**18), ["local"], []
        def encode(*a, **kw):
            yield b"x"*49152
            warmed.set()
        self.encoder = encode
        self.catalog.lookup.side_effect = detail
        uri = "/v1/feed?tab=hot&profile=lite"
        self.assertEqual(self.request(uri)[1], bridge.WAIT)
        try:
            self.assertTrue(warmed.wait(1))
            self.assertNotIn(A, self.app.known)
            self.assertEqual(self.request(f"/v1/streams/{A}-lite.flv")[0],404)
            self.assertEqual(self.ready(f"/v1/prepare/{A}?profile=lite")["error"], "not_found")
            self.assertEqual(self.app.lib.list("history"), [])
        finally:
            hold.set()
        self.assertEqual(self.ready(uri)["items"][0]["id"], A)
        self.assertEqual(self.ready(f"/v1/prepare/{A}?profile=lite")["status"],"ready")
        self.assertEqual(self.calls["download:"+A],1)
        self.assertEqual(self.request(f"/v1/streams/{A}-lite.flv")[0],200)
        self.assertEqual(set(self.app.jobs),{(A,"lite")})

    def test_hot_pending_refresh_keeps_old_list_but_explicit_refresh_waits(self):
        uri = "/v1/feed?tab=hot"
        initial = self.ready(uri)
        self.app.pages["hot",""] = initial, 0
        hold = self.gate()
        def slow(*_):
            hold.wait(2)
            return {"items":[clip(2)]}
        self.read_page = slow
        try:
            self.assertEqual(self.request(uri)[1], initial)
            self.assertEqual(self.request(uri)[1], initial)
            self.assertEqual(self.request(uri+"&fresh=1")[1], bridge.WAIT)
        finally:
            hold.set()
        self.app.readers.submit(lambda: None).result(timeout=1)
        self.assertEqual(self.ready(uri)["items"],[clip(2)])
        self.assertEqual(self.calls["hot"],2)

    def test_first_buffer_ready_before_encoder_finishes(self):
        self.ready("/v1/feed?tab=hot")
        hold = self.gate()
        def encode(*a,**kw):
            yield b"x"*49152
            hold.wait(3)
            yield b"end"
        self.encoder = encode
        try:
            self.assertEqual(self.request(f"/v1/prepare/{A}")[1]["status"],"ready")
            self.assertFalse(self.app.jobs[A,"standard"].end)
        finally:
            hold.set()

    def test_details_are_bounded_and_keep_finished_items(self):
        slow = self.gate()
        lock = threading.Lock()
        active = peak = 0
        def lookup(uid):
            nonlocal peak,active
            with lock:
                active += 1
                peak = max(active,peak)
            try:
                if uid != A:
                    slow.wait(2)
                return clip(int(uid)-10**18),["local"],[]
            finally:
                with lock:
                    active -= 1
        self.catalog.lookup.side_effect = lookup
        self.read_page = lambda *args: {"items":[clip(i) for i in range(1,14)]}
        with mock.patch.object(catalog,"DETAIL_BUDGET",.2):
            start = time.monotonic()
            result = self.ready("/v1/feed?tab=hot")
            elapsed = time.monotonic()-start
            slow.set()
        self.assertLess(elapsed,1.5)
        self.assertLessEqual(peak,3)
        self.assertLessEqual(self.catalog.lookup.call_count,4)
        self.assertEqual(result["items"],[clip(1)])

    def test_prefetch_coalesces_and_history_tracks_actual_reads(self):
        feed = self.ready("/v1/feed?tab=recommend")
        self.assertEqual([r["id"] for r in feed["items"]],[A,B,C])
        with ThreadPoolExecutor(max_workers=4) as ex:
            rows = list(ex.map(self.ready,[f"/v1/prepare/{A}?next={B}"]*4))
        self.assertEqual([r["status"] for r in rows],["ready"]*4)
        self.assertEqual((rows[0]["w"],rows[0]["h"],rows[0]["fps"],rows[0]["pcm"]),(240,426,20,22050))
        self.assertTrue(self.app.jobs[B,"standard"].ready.wait(1))
        self.assertEqual(self.calls["encode:"+A],1)
        self.assertEqual(self.calls["encode:"+B],1)
        self.assertEqual(self.calls["encode:"+C],0)
        self.assertEqual(self.ready("/v1/feed?tab=history")["items"],[])
        self.assertTrue(self.request(f"/v1/saved/{A}/add","POST")[1]["saved"])
        self.assertTrue(self.ready(f"/v1/prepare/{A}")["saved"])
        self.assertEqual(self.ready("/v1/feed?tab=saved")["items"][0]["id"],A)
        for uid in (A,B,A):
            code, data = self.request(f"/v1/streams/{uid}-standard.flv")
            self.assertEqual((code,data),(200,b"FLV"+uid.encode()*5400+b"tail"))
        self.assertEqual([v["id"] for v in self.ready("/v1/feed?tab=history")["items"]],[A,B])
        self.assertEqual(self.request("/v1/history/clear","POST")[0],200)
        self.assertEqual(self.ready("/v1/feed?tab=history")["items"],[])
        self.assertFalse(self.request(f"/v1/saved/{A}/remove","POST")[1]["saved"])
        self.assertFalse(self.ready("/v1/feed?tab=saved")["items"])
        self.assertEqual(self.ready(f"/v1/prepare/{A}?profile=lite")["fps"],15)
        self.assertEqual(self.ready(f"/v1/prepare/{A}?profile=clear")["fps"],24)

    def test_rapid_return_while_cancel_is_in_flight(self):
        self.ready("/v1/feed?tab=hot")
        started, aborted, finish = self.gate(), self.gate(), self.gate()
        def download(uid, urls, path, cancel):
            if uid == A and not started.is_set():
                started.set()
                if cancel.wait(3):
                    aborted.set()
                    finish.wait(2)
                    raise bridge.NotPlayable("cancelled")
            self.download(uid,urls,path,cancel)
        self.catalog.download.side_effect = download
        with ThreadPoolExecutor(max_workers=2) as ex:
            first = ex.submit(self.request, f"/v1/prepare/{A}")
            self.assertTrue(started.wait(1))
            self.assertEqual(self.ready(f"/v1/prepare/{B}")["status"],"ready")
            self.assertTrue(aborted.wait(1))
            back = ex.submit(self.ready, f"/v1/prepare/{A}")
            until = time.monotonic()+1
            while (A,"standard") not in self.app.demand and time.monotonic()<until:
                time.sleep(.01)
            finish.set()
            self.assertEqual(back.result(timeout=3)["status"],"ready")
            first.result(timeout=2)
        self.assertEqual(self.request(f"/v1/streams/{A}-standard.flv")[0],200)

    def test_ready_but_unread_prefetch_yields_encoder_on_switch(self):
        self.ready("/v1/feed?tab=hot")
        started, aborted = self.gate(), self.gate()
        def block(path, info, ffmpeg, **kw):
            yield b"x"*100000
            if Path(path).read_text("ascii")==A:
                started.set()
                if kw["cancel"].wait(2):
                    aborted.set()
                    raise bridge.TranscodeError("cancelled")
            yield b"end"
        self.encoder = block
        self.assertEqual(self.ready(f"/v1/prepare/{A}")["status"],"ready")
        self.assertTrue(started.wait(1))
        switched = self.request(f"/v1/prepare/{B}")[1]
        self.assertTrue(aborted.wait(.15),"unwatched clip keeps the only encoder")
        self.assertIn(switched["status"],("ready","preparing"))
        self.assertEqual(self.ready(f"/v1/prepare/{B}")["status"],"ready")

    def test_switch_at_final_packet_does_not_cache_cancelled_state(self):
        self.ready("/v1/feed?tab=hot")
        at_eof, finish = self.gate(), self.gate()
        def completing(path, info, ffmpeg, **kw):
            yield b"1"*96000
            if Path(path).read_text("ascii")==A:
                # The process already succeeded when the user switched clips.
                # It now only has to return and let the writer close its output.
                at_eof.set()
                finish.wait(2)
        self.encoder = completing
        self.assertEqual(self.ready(f"/v1/prepare/{A}")["status"],"ready")
        self.assertTrue(at_eof.wait(1))
        first = self.app.jobs[A,"standard"]
        with ThreadPoolExecutor(max_workers=1) as ex:
            switched = ex.submit(self.ready, f"/v1/prepare/{B}")
            self.assertTrue(first.cancel.wait(1))
            finish.set()
            self.assertEqual(switched.result(timeout=3)["status"],"ready")
        self.assertTrue(first.end)
        # Retry once in case the bridge legitimately discards the cancelled file.
        for attempt in range(2):
            status = self.request(f"/v1/prepare/{A}")[1]["status"]
            if status=="ready":
                break
        self.assertEqual(status,"ready")

    def test_library_pagination_does_not_repeat_first_page(self):
        for n in range(20):
            self.app.lib.seen(clip(n))
        first = self.ready("/v1/feed?tab=history&offset=0")
        second = self.ready("/v1/feed?tab=history&offset=16")
        self.assertTrue(first["more"])
        self.assertFalse(second["more"])
        self.assertEqual(first["items"]+second["items"],[clip(i) for i in reversed(range(20))])
        self.assertEqual(self.ready("/v1/feed?tab=history&offset=20")["items"],[])

    def test_seek_tracks_are_rebased_and_independent(self):
        def tag(kind,pts,body):
            return (bytes([kind])+len(body).to_bytes(3,"big")+pts.to_bytes(3,"big")+bytes(4)
                    +body+(len(body)+11).to_bytes(4,"big"))
        def data(*args,**kwargs):
            out = bytearray(b"FLV\x01\x05\0\0\0\x09\0\0\0\0")
            out += tag(18,0,b"metadata")
            for index in range(42):
                if index%2 == 0:
                    out += tag(8,index*50,b"\x3a"+bytes(4410))
                out += tag(9,index*50,b"\x11"+bytes([index])*3000)
            for pos in range(0,len(out),15361):
                yield out[pos:pos+15361]
        self.encoder = data
        self.ready("/v1/feed?tab=hot")
        self.ready(f"/v1/prepare/{A}")
        def seek(offset):
            code, data = self.request(f"/v1/streams/{A}-standard-{offset}.flv")
            self.assertEqual(code,200)
            packets = list(_flv_tags(io.BytesIO(data)))
            v = [(pts,body) for kind,pts,body in packets if kind==9]
            a = [(pts,body) for kind,pts,body in packets if kind==8]
            index = offset//50
            self.assertEqual(v[0],(0,b"\x11"+bytes([index])*3000))
            self.assertEqual(a[0][0],0)
            self.assertEqual(len(a[0][1]),1+(4410 if index%2==0 else 2206))
            self.assertEqual(v[-1][0],(41-index)*50)
        with ThreadPoolExecutor(max_workers=3) as ex:
            list(ex.map(seek,[566,1070,1733]))
        self.assertEqual(self.request(f"/v1/streams/{A}-standard-2100.flv")[0],416)
        self.assertEqual(self.ready("/v1/feed?tab=history")["items"],[])
        self.assertEqual(self.request(f"/v1/streams/{A}-standard-0.flv")[0],200)
        self.assertEqual(self.ready("/v1/feed?tab=history")["items"][0]["id"],A)
        self.assertEqual(self.wire.call_count,1)

    def test_seek_beyond_written_bytes_is_bounded(self):
        finish = self.gate()
        def stalled(*args,**kwargs):
            payload = bytes(8000)
            tag = b"\x09" + len(payload).to_bytes(3,"big") + bytes(7) + payload + (8011).to_bytes(4,"big")
            yield b"FLV\x01\x05\0\0\0\x09\0\0\0\0" + tag*12
            finish.wait(1)
        self.encoder = stalled
        self.ready("/v1/feed?tab=hot")
        self.ready(f"/v1/prepare/{A}")
        with mock.patch.object(bridge,"SEEK_TIMEOUT",.05):
            code, data = self.request(f"/v1/streams/{A}-standard-1500.flv")
            self.assertEqual((code,data["error"]),(503,"not_ready"))
        finish.set()
        self.assertEqual(self.ready("/v1/feed?tab=history")["items"],[])

    def test_read_while_transcoding(self):
        self.ready("/v1/feed?tab=hot")
        finish = self.gate()
        def slow_encoder(*args,**kw):
            yield b"1"*96000
            finish.wait(2)
            yield b"complete"
        self.encoder = slow_encoder
        self.assertEqual(self.ready(f"/v1/prepare/{A}")["status"],"ready")
        conn=http.client.HTTPConnection(*self.server.server_address,timeout=2)
        self.addCleanup(conn.close)
        conn.request("GET",f"/v1/streams/{A}-standard.flv",headers={"Authorization":self.secret})
        response=conn.getresponse()
        self.assertIsNone(response.getheader("Content-Length"))
        self.assertEqual(response.read(32768),b"1"*32768)
        finish.set()
        self.assertEqual(response.read(),b"1"*(96000-32768)+b"complete")

    @unittest.skipUnless(os.environ.get("FFMPEG") and os.environ.get("FFPROBE"), "optional standard media tools")
    def test_generated_clip_through_http(self):
        import transcode
        self.cfg.ffmpeg,self.cfg.ffprobe = os.environ["FFMPEG"],os.environ["FFPROBE"]
        self.wire.side_effect = transcode.stream_flv
        self.probe.side_effect = transcode.probe_video
        def download(uid,urls,path,cancel):
            subprocess.run([self.cfg.ffmpeg,"-v","error","-y","-f","lavfi","-i",
                            "testsrc2=size=320x180:rate=30","-t","1.2","-c:v","libx264",str(path)],
                           check=True,timeout=10)
        self.catalog.download.side_effect = download
        self.ready("/v1/feed?tab=hot")
        clipinfo = self.ready(f"/v1/prepare/{A}")
        self.assertEqual((clipinfo["w"],clipinfo["h"],clipinfo["ms"]),(384,216,1200))
        status, data = self.request(f"/v1/streams/{A}-standard.flv")
        self.assertEqual(status,200)
        self.assertEqual(data[:5],b"FLV\1\5")
        self.assertIn(b"\x11\xff\xd8",data)
        self.assertIn(b"\x3a"+bytes(100),data)
        code, seek_data = self.request(f"/v1/streams/{A}-standard-500.flv")
        self.assertEqual(code,200)
        original = list(_flv_tags(io.BytesIO(data)))
        seeked = list(_flv_tags(io.BytesIO(seek_data)))
        self.assertEqual([body for kind,_,body in seeked if kind==9],
                         [body for kind,pts,body in original if kind==9 and pts>=500])
        self.assertEqual([pts for kind,pts,_ in seeked if kind==9],list(range(0,700,50)))
        self.assertEqual(next(pts for kind,pts,_ in seeked if kind==8),0)


if __name__ == "__main__":
    unittest.main()
