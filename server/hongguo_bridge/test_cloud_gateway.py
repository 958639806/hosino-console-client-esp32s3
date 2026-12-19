"""Paired cloud shelves on a loopback bridge, with synthetic accounts only."""
import hashlib
import http.client
import json
from pathlib import Path
import secrets
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import gateway as hg
    import source
finally:
    sys.path.pop(0)


SID = "7012345678901234567"
EID = "2111111111111111111"
IMG = "https://p3-reading-sign.fqnovelpic.com/image.jpeg?secret=not-exported"
RGB = bytes([90]) * (128 * 168 * 2)


class Owner:
    def __init__(self):
        self.state = "signed_in"
        self.busy = False
        self.calls = []
        self.extra = None
        self.second = False

    def status(self, refresh=False):
        return dict(state=self.state, checking=self.busy, nickname="not-exported")

    def library(self, tab, offset, count):
        self.calls.append((tab, offset, count))
        if self.extra:
            return self.extra()
        rows = [dict(id=SID if tab == "likes" else str(int(SID) + i),
                     title="另一台设备" if self.second else "合成剧目",
                     author="奇幻", total=36, number=i + 1, ms=i * 1000, vid=f"v_next_{i}",
                     cover=IMG, user_id="not-exported", session="not-exported",
                     licensed=True, preview=True, local=True, web=True, playable=True)
                for i in range(6)]
        return dict(items=rows, more=True, diagnostics="not-exported")

    def inspect_series(self, sid):
        return {"state": self.state, "visible": [], "total": 0}

    def close(self):
        pass


class Stories:
    @staticmethod
    def account_cover(url):
        if url != IMG:
            raise AssertionError("unexpected image")
        return b"synthetic poster"

    @staticmethod
    def detail(sid):
        return dict(id=sid, title="独立详情", author="合成", total=36,
                    episodes=[dict(id=EID, number=1, vid="v_next_0", playable=False, preview=False)])


class CloudTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.owner = Owner()
        cfg = SimpleNamespace(state=Path(tmp.name), library=None, ffmpeg="dummy", stock=True)
        convert = patch.object(hg.subprocess, "run", return_value=SimpleNamespace(stdout=RGB))
        convert.start()
        self.addCleanup(convert.stop)
        self.app = hg.Gateway(cfg, Stories(), account=self.owner)
        self.addCleanup(self.app.close)
        self.server = hg.vod.Server(("127.0.0.1", 0), hg.Handler)
        self.auth = "Bearer " + secrets.token_hex(22)
        self.server.auth = hashlib.sha256(self.auth.encode()).digest()
        self.server.gateway = self.app
        thread = threading.Thread(target=self.server.serve_forever, args=(.01,), daemon=True)
        thread.start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)

    def req(self, path, paired=True, method="GET"):
        c = http.client.HTTPConnection(*self.server.server_address, timeout=3)
        try:
            c.request(method, path, headers={"Authorization": self.auth} if paired else {})
            res = c.getresponse()
            data = res.read()
            self.assertIn("no-store", res.getheader("Cache-Control", ""))
            self.assertNotIn(b"not-exported", data)
            self.assertNotIn(self.auth.encode(), data)
            if res.headers.get_content_type() == "application/json":
                data = json.loads(data)
            return res.status, data
        finally:
            c.close()

    def feed(self, tab, offset=0, q=""):
        until = time.monotonic() + 3
        while time.monotonic() < until:
            rc, data = self.req(f"/v1/feed?tab={tab}&q={q}&offset={offset}&fresh=0")
            self.assertEqual(rc, 200)
            if data["status"] != "preparing":
                return data
            time.sleep(.005)
        self.fail("catalogue not delivered")

    def test_contract_duplicate_series_and_fresh_episode_lookup(self):
        for name in ("history", "favorites", "likes"):
            tab = "cloud_" + name
            with self.subTest(name=name):
                data = self.feed(tab, 6)
                self.assertEqual(data["account"], "signed_in")
                self.assertEqual((data["tab"], data["offset"], data["more"]), (tab, 6, True))
                self.assertEqual(self.owner.calls[-1], (name, 6, 6))
                self.assertEqual(len(data["items"]), 6)
                self.assertEqual(len({r["id"] for r in data["items"]}), 1 if name == "likes" else 6)
                self.assertEqual(len({r["vid"] for r in data["items"]}), 6)
                for i, row in enumerate(data["items"]):
                    self.assertEqual(set(row), {"id", "title", "author", "total", "number", "ms", "vid", "playable"})
                    self.assertFalse(row["playable"])
                    self.assertEqual((row["number"], row["ms"]), (i + 1, i * 1000))
        self.assertFalse(self.feed("cloud_history", 114)["more"])
        self.assertEqual(self.req(f"/v1/posters/{SID}.rgb"), (200, RGB))
        self.assertFalse(self.app.lib.list("history"))
        self.assertFalse(self.app.lib.list("saved"))
        self.assertFalse(self.app.series)
        self.assertFalse(self.app.known)
        self.assertNotIn(SID, self.app.series)
        self.assertEqual(self.app.prepare(SID, "standard", "")["error"], "not_found")
        detail = self.feed("episodes", q=SID)
        self.assertEqual(detail["series"]["title"], "独立详情")
        self.assertFalse(detail["items"][0]["playable"])
        self.assertEqual(self.app.prepare(EID, "standard", "")["error"], "official_only")

    def test_reject_unpaired_bad_pages_and_other_operations(self):
        endpoint = "/v1/feed?tab=cloud_history"
        self.assertEqual(self.req(endpoint, False)[0], 401)
        self.assertEqual(self.req(endpoint, method="POST")[0], 404)
        for query in ("&offset=1", "&offset=-6", "&offset=120", "&offset=6&offset=0",
                      "&offset=x", "&tab=hot", "&q=series", "&episode=1", "&profile=clear", "&fresh=3"):
            with self.subTest(query=query):
                self.assertEqual(self.req(endpoint + query)[0], 400)
        self.assertFalse(self.owner.calls)
        self.assertEqual(self.app.feed("cloud_likes", offset=True)["error"], "bad_page")
        self.assertEqual(self.app.feed("cloud_likes", episode=1)["error"], "query")

    def test_unverified_and_no_web_library(self):
        for state in ("guest", "expired", "verification", "unconfigured"):
            self.owner.state = state
            self.assertEqual(self.feed("cloud_likes")["error"], "account_required")
        self.owner.state = "signed_in"
        self.owner.busy = True
        self.assertIs(self.app.feed("cloud_history"), hg.vod.WAIT)
        self.assertFalse(self.owner.calls)
        self.owner.busy = False
        self.owner.library = None
        self.assertEqual(self.feed("cloud_history")["error"], "page_unavailable")

    def test_identity_termination_purges_cloud_data(self):
        self.feed("cloud_favorites")
        self.assertTrue(self.app._cloud_images)
        self.owner.state = "expired"
        self.assertEqual(self.req(f"/v1/posters/{SID}.rgb")[0], 404)
        self.assertFalse(self.app._cloud_images)
        self.assertEqual(self.feed("cloud_favorites")["error"], "account_required")
        self.owner.state = "signed_in"
        self.owner.second = True
        self.assertEqual(self.feed("cloud_favorites")["items"][0]["title"], "另一台设备")

    def test_delayed_result_cannot_cross_owner_change(self):
        arrived, release = threading.Event(), threading.Event()

        def slow():
            arrived.set()
            release.wait(timeout=2)
            return dict(items=[{"id": SID, "title": "old", "cover": IMG}], more=False)

        self.owner.extra = slow
        self.assertIs(self.app.feed("cloud_likes"), hg.vod.WAIT)
        self.assertTrue(arrived.wait(timeout=1))
        self.app.account = Owner()
        self.app.account.second = True
        self.app.account_status()
        release.set()
        rows = self.feed("cloud_likes")["items"]
        self.assertTrue(rows)
        self.assertTrue(all(r["title"] == "另一台设备" for r in rows))
        self.assertFalse(any(v[0] in hg.CLOUD for v in self.app.pages))

    def test_deny_and_error_codes_are_sanitized(self):
        self.feed("cloud_history")
        for code in ("account_required", "unrelated not-exported"):
            def fail():
                raise RuntimeError(code)
            self.owner.extra = fail
            self.assertEqual(self.feed("cloud_likes")["error"],
                             "account_required" if code == "account_required" else "page_unavailable")
        self.assertFalse(self.app._cloud_images)
        for change in (dict(id="0" * 19), dict(total=4097), dict(ms=2, number=0), dict(vid="x"),
                       dict(total=1, number=2), dict(title="   "), dict(ms=True), dict(number=-1)):
            self.owner.extra = lambda: dict(items=[{"id": SID, "title": "title", **change}], more=False)
            self.assertEqual(self.feed("cloud_likes")["error"], "page_unavailable")
        self.owner.extra = lambda: dict(items=[], more=True)
        self.assertEqual(self.feed("cloud_history")["error"], "page_unavailable")
        self.owner.extra = lambda: dict(items=[], more=False)
        self.assertEqual(self.feed("cloud_history")["items"], [])

    def test_cover_domain_and_no_public_cache_registration(self):
        src = source.Source()
        with patch.object(source, "_fetch", return_value=b"\xff\xd8\xffimage") as fetch:
            for uri in ("http://p3-novel.byteimg.com/logo", "https://evil.invalid/x",
                        "https://p3-novel.byteimg.com@else.invalid/x", "file:///image"):
                with self.assertRaises(source.SourceError):
                    src.account_cover(uri)
            fetch.assert_not_called()
            src.account_cover(IMG)
            fetch.assert_called_once_with(IMG, "image")
        self.assertFalse(src._cards)
        self.owner.extra = lambda: dict(items=[dict(id=SID, title="合成", cover="https://else.invalid/image")],
                                        more=False)
        self.assertEqual(len(self.feed("cloud_history")["items"]), 1)
        self.assertFalse(self.app._cloud_images)

    def test_partial_episode_delivery_window_and_explicit_refresh(self):
        # Exercise the real HTTP preparing / ready handshake. Only the
        # catalogue clock is virtual, not the server or the reader worker.
        route = "/v1/feed?tab=episodes&q=" + SID + "&offset=0&fresh="
        now = 100.0
        source_calls = []

        def detail(sid):
            source_calls.append(sid)
            page = Stories.detail(sid)
            result = page["episodes"][0]
            if len(source_calls) in (1, 2, 4):
                result["retryable"] = True
            else:
                result["playable"] = True
            return page

        def queue(fresh="0"):
            self.assertEqual(self.req(route + fresh), (200, hg.vod.WAIT))
            self.app.readers.submit(lambda: None).result(timeout=2)

        with patch.object(self.app.source, "detail", side_effect=detail), \
                patch.object(hg, "time", SimpleNamespace(monotonic=lambda: now)):
            queue()
            now += 2.9
            row = self.req(route + "0")[1]["items"][0]
            self.assertTrue(row["retryable"])
            self.assertFalse(row["playable"])
            # Simulate switching away before collecting the second result.
            queue()
            now += 3.1
            queue()
            now += 20
            self.assertTrue(self.req(route + "0")[1]["items"][0]["playable"])
            self.assertEqual(len(source_calls), 3)
            # The client sends fresh=1 only on the initial request. Refresh
            # must bypass even a partial page which is not yet 3 s old.
            queue()
            now += .1
            queue("1")
            self.assertTrue(self.req(route + "0")[1]["items"][0]["playable"])
            self.assertEqual(len(source_calls), 5)


if __name__ == "__main__":
    unittest.main()
