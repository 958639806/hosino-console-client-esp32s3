"""No live credentials, subprocess or network access is needed for this suite."""
from concurrent.futures import ThreadPoolExecutor
from copy import deepcopy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import hg_web as hg
import test_mobile_gateway as fixtures
from gateway import Gateway, vod
from mobile import MobileSource
from source import SourceError, Source

SID, ALT = fixtures.FIRST, fixtures.SECOND


def catalogue(sid=SID):
    return dict(status="ready", series_id=sid, title="示例短剧", total=8, items=[
        dict(number=n, episode_id=fixtures.remote_id(n), duration_ms=40_000) for n in (1, 2, 3, 4, 6, 7, 8)])


def search():
    return dict(status="ready", items=[dict(id=SID, title="示例短剧", total=8, author="示例", intro="简介",
                                            cover="https://p3-novel.byteimg.com/cover.jpg")])


class AdapterTests(unittest.TestCase):
    def test_sparse_no_playback_or_implicit_duration(self):
        index = hg._directory(SID, catalogue())
        self.assertEqual(index.provider, "hongguo-web")
        self.assertEqual([x.number for x in index.items], [1, 2, 3, 4, 6, 7, 8])
        self.assertNotIn("playable", vars(index.items[0]))
        self.assertNotIn("duration_ms", vars(index.items[0]))

    def test_malformed_or_foreign_data_rejected_as_a_whole(self):
        for mutation in [dict(episode_id=7), dict(number=1), dict(number=True), dict(playable=True),
                         dict(episode_id=fixtures.remote_id(1)), dict(duration_ms=-1), dict(number=9),
                         dict(url="https://example.invalid"), dict(series_id=ALT)]:
            data = catalogue()
            data["items"][1].update(mutation)
            with self.subTest(keys=list(mutation)), self.assertRaises(SourceError):
                hg._directory(SID, data)
        for data in (None, {}, catalogue(ALT), dict(catalogue(), total=True), dict(catalogue(), items=[])):
            with self.assertRaises(SourceError):
                hg._directory(SID, data)

    def test_one_request_for_concurrent_readers_and_bounded_lifetime(self):
        invoke = Mock(return_value=catalogue())
        now = [100]
        directory = hg.Directory(invoke, clock=lambda:now[0])
        with ThreadPoolExecutor(max_workers=3) as pool:
            results = list(pool.map(directory.index, [SID]*6))
        self.assertTrue(all(index is results[0] for index in results))
        invoke.assert_called_once_with(dict(op="catalogue", series_id=SID))
        now[0] += 241
        invoke.side_effect = SourceError("restricted")
        self.assertIsNone(directory.index(SID))
        now[0] += 30
        self.assertIsNone(directory.index(SID))
        self.assertEqual(invoke.call_count, 2)
        now[0] += 31
        invoke.side_effect = None
        self.assertIsNotNone(directory.index(SID))
        self.assertEqual(invoke.call_count, 3)

    def test_no_source_approval_from_catalogue(self):
        directory = hg.Directory(Mock(return_value=catalogue()))
        entry = directory.index(SID).items[0]
        self.assertIsNone(directory.peek(SID, entry))
        self.assertEqual(directory.lookup(SID, entry).status, "unavailable")

    def test_id_and_title_search_avoid_local_manifests(self):
        src = Source()
        invoke = Mock(return_value=catalogue())
        d = hg.Directory(invoke)
        with patch.object(src, "has_manifest", return_value=True):
            self.assertIsNone(d.search(src, SID, 0, 7))
        src.library = Path("library")
        with patch.object(src, "_library", return_value=[{"title":"局部测试", "author":"合成"}]):
            self.assertIsNone(d.search(src, "局部", 0, 7))
        invoke.assert_not_called()
        src.library = None
        self.assertEqual(d.search(src, SID, 0, 7)[0]["id"], SID)
        self.assertEqual(d.search(src, SID, 6, 7), [])
        d.index(SID)
        invoke.assert_called_once()

    def test_search_cache_is_by_page_and_does_not_expose_image_tokens(self):
        reply = search()
        fn = Mock(return_value=reply)
        d = hg.Directory(fn)
        src = Source()
        result = d.search(src, "短剧", 6, 7)
        result[0]["title"] = "modified"
        self.assertEqual(d.search(src, "短剧", 6, 7)[0]["title"], "示例短剧")
        self.assertEqual(src._cards[SID]["cover"], reply["items"][0]["cover"])
        fn.assert_called_once_with(dict(op="search", query="短剧", offset=6, limit=7))
        other = deepcopy(reply)
        other["items"][0]["cover"] = "https://127.0.0.1/invalid"
        fn.return_value = other
        self.assertEqual(d.search(src, "短剧", 12, 7)[0]["cover"], "")
        self.assertEqual(fn.call_count, 2)
        self.assertEqual(src._cards[SID]["cover"], reply["items"][0]["cover"])
        fn.side_effect = SourceError("retry")
        self.assertIsNone(d.search(src, "找不到", 0, 7))

    def test_subprocess_no_credentials_private_cwd_and_timeout(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root/"code").mkdir()
            node = hg.Node(root/"code", root/"state", sys.executable)
            with patch.object(hg, "_has_headroom", return_value=True), \
                    patch.dict(hg.os.environ, {"NODE_OPTIONS":"private", "HONGGUO_SESSION_API_KEY":"private"}), \
                    patch.object(subprocess, "run") as run:
                run.return_value = SimpleNamespace(returncode=0, stdout=json.dumps(catalogue()).encode())
                request = {"op":"catalogue", "series_id":SID}
                self.assertEqual(node(request)["status"], "ready")
                kw = run.call_args.kwargs
                self.assertEqual(kw["cwd"], node.home)
                self.assertEqual(kw["env"]["HOME"], str(node.home))
                self.assertNotIn("private", kw["env"].values())
                self.assertEqual(json.loads(kw["input"]), request)
                self.assertNotIn(SID, str(run.call_args.args[0]))
                self.assertLessEqual(kw["timeout"], 12)
                run.side_effect = subprocess.TimeoutExpired("mock", 1)
                with self.assertRaisesRegex(SourceError, "^retry$"):
                    node(request)
                run.side_effect = None
                for raw in (b"x"*524289, b"{", b'{"status":"error","error":"secret"}'):
                    run.return_value = SimpleNamespace(returncode=0, stdout=raw)
                    with self.assertRaisesRegex(SourceError, "^unavailable$"):
                        node(request)

    def test_headroom_guard_v2_limit_and_unknown_platform(self):
        with patch.object(Path, "read_text", side_effect=["0::/unit", str(192<<20), str(110<<20)]):
            self.assertFalse(hg._has_headroom())
        with patch.object(Path, "read_text", side_effect=["0::/unit", str(192<<20), str(25<<20)]):
            self.assertTrue(hg._has_headroom())
        with patch.object(Path, "read_text", side_effect=FileNotFoundError()):
            self.assertTrue(hg._has_headroom())

    def test_legacy_config_and_no_mobile(self):
        with tempfile.TemporaryDirectory() as temp, patch("hg_web.shutil.which", return_value=sys.executable):
            path = Path(temp)
            cfg = SimpleNamespace(state=path/"state", hongguo_web_root=path/"code")
            self.assertIsNone(hg.configured(cfg, None))
            js = path/"code/server/src/service/client.js"
            js.parent.mkdir(parents=True)
            js.touch()
            cfg.no_mobile = True
            self.assertIsNone(hg.configured(cfg, None))
            cfg.no_mobile, cfg.no_hongguo_web = False, True
            self.assertIsNone(hg.configured(cfg, None))
            cfg.no_hongguo_web = False
            with patch("hg_web.shutil.which", return_value=None):
                self.assertIsNone(hg.configured(cfg, None))
            self.assertIsInstance(hg.configured(cfg, None), hg.Directory)


class GatewayTests(unittest.TestCase):
    def setUp(self):
        network = patch("socket.socket.connect", side_effect=AssertionError("offline only"))
        self.addCleanup(network.stop)
        self.addCleanup(network.start().assert_not_called)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        cfg = SimpleNamespace(state=root/"state", library=root/"library", stock=True,
                              public_episodes=True, ffmpeg="unused", ffprobe="unused")
        cfg.state.mkdir()
        cfg.library.mkdir()
        self.source = fixtures.Web(cfg.library)
        self.provider = fixtures.Provider()
        self.account = fixtures.Account()
        self.media = MobileSource(self.provider)
        self.reply = catalogue()
        self.invoke = Mock(side_effect=lambda req: self.reply if req["op"]=="catalogue" else search())
        self.adapter = hg.Directory(self.invoke, self.media)
        self.app = Gateway(cfg, self.source, account=self.account, mobile=self.media, directory=self.adapter)
        self.addCleanup(self.app.close)
        self.assertEqual(self.app.directory, cfg.state/"media")

    def feed(self, n=0, tab="episodes", query=SID):
        until = time.monotonic() + 3
        while time.monotonic() < until:
            result = self.app.feed(tab, query, episode=n)
            if result is not vod.WAIT:
                self.assertEqual(result.get("status"), "ready", result)
                return result
            time.sleep(.005)
        self.fail("gateway request did not complete")

    def row(self, n):
        return next(row for row in self.feed(n)["items"] if row["number"] == n)

    def test_no_bulk_lookup_and_no_cross_source_upgrade(self):
        r = self.feed()
        self.assertEqual(r["directory_source"], "hongguo-web")
        self.assertEqual((r["mobile_count"],r["web_count"]),(7,6))
        self.assertEqual([i["number"] for i in r["items"]],list(range(1,9)))
        self.assertEqual(r["items"][5]["availability"], "listed")
        self.assertFalse(r["items"][5]["playable"])
        self.assertEqual(self.row(1)["origin"], "web")
        self.assertEqual(self.provider.calls, [])
        self.assertEqual(self.row(6)["availability"], "protected")
        self.assertEqual(self.row(8)["availability"], "restricted")
        self.assertEqual(self.provider.plays, [(SID,6)])
        self.assertNotIn("episode_id", json.dumps(r))
        self.assertNotIn("fixture-session", json.dumps(r))
        self.assertNotIn("https://", json.dumps(r))

    def test_explicit_request_must_match_number_and_remote_id(self):
        self.reply["items"][3]["episode_id"] = fixtures.remote_id(55)
        msg = self.row(4)
        self.assertEqual(msg["availability"], "unavailable")
        self.assertFalse(msg["playable"])
        self.assertEqual(self.provider.plays, [])

    def test_mobile_ticket_still_expires_on_owner_switch(self):
        selected = self.row(4)
        self.assertEqual((selected["origin"], selected["availability"]), ("mobile", "full"))
        self.assertTrue(self.app.stream_guard(selected["id"]))
        self.account._session_blob = b"another-synthetic-identity"
        self.app.account_status()
        self.assertFalse(self.app.stream_guard(selected["id"]))

    def test_unavailable_directory_uses_original_mobile_source(self):
        self.invoke.side_effect = SourceError("retry")
        result = self.feed(6)
        self.assertNotIn("directory_source", result)
        self.assertEqual(result["items"][5]["availability"], "protected")
        self.assertEqual(self.provider.plays, [(SID,6)])

    def test_search_poster_and_original_source_fallback(self):
        with patch.object(self.app, "_poster") as poster:
            result = self.feed(tab="search", query="合成")
            self.assertEqual(result["directory_source"], "hongguo-web")
            self.assertEqual(result["items"][0]["id"], SID)
            poster.assert_called_with(SID)
            self.assertNotIn("https://", json.dumps(result))
            self.invoke.side_effect = SourceError("unavailable")
            with patch.object(self.source, "home", return_value=[]) as home:
                result = self.feed(tab="search", query="其他")
                self.assertNotIn("directory_source", result)
                home.assert_called_once_with("hot","其他",0,7)


if __name__ == "__main__":
    unittest.main()
