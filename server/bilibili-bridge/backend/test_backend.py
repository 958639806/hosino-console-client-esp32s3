"""Offline contract/security/lifecycle tests. No Bilibili account/network used."""
from __future__ import annotations

from collections import deque
from concurrent.futures import ThreadPoolExecutor
from http.cookiejar import CookieJar
import http.client
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from bili import BiliClient, handoff_url, qr_display_url, video_row, wbi_parameters
from bridge import Application, BridgeServer, Handler
from common import ApiError, bvid, position, private_directory, private_read, private_write
from playback import PROFILES, Playback, PlaybackManager, SourceServer, safe_diagnostic, sample_statistics
from live_relay_probe import RelayServer
from real_stream_probe import media_url


class Cookies:
    def __init__(self):
        self.jar = CookieJar()

    def set(self, key, value, domain="", path="/"):
        from http.cookiejar import Cookie
        self.jar.set_cookie(Cookie(0, key, value, None, False, domain, True, domain.startswith("."),
                                   path, True, False, None, True, None, None, {}, False))

    def clear(self):
        self.jar.clear()


class Response:
    def __init__(self, value, status=200, headers=None):
        self.value, self.status_code = value, status
        self.content = json.dumps(value).encode()
        self.headers = headers or Headers()

    def json(self):
        return self.value


class Headers(dict):
    def get_list(self, key):
        value = self.get(key, [])
        return value if isinstance(value, list) else [value]


class Session:
    def __init__(self, responses=()):
        self.cookies, self.responses, self.calls = Cookies(), list(responses), []

    def request(self, method, url, **kwargs):
        self.calls.append((method, url, kwargs))
        return self.responses.pop(0)

    def get(self, url, **kwargs):
        return self.request("GET", url, **kwargs)


class FakeClient:
    ready = True
    verified_logged_in = False

    def __init__(self):
        self.actions = []

    def feed(self, page):
        return {"items": [{"bvid": "BV13x41117TL", "cid": 1, "title": "测试", "author": "作者", "duration": 30, "cover": ""}], "page": page, "has_more": False}

    def me(self):
        return {"logged_in": False, "mid": None}

    def favorite(self, identifier, folder, action):
        self.actions.append((identifier, folder, action))
        return {"changed": True}

    def detail_raw(self, identifier):
        return {"bvid": identifier, "cid": 1, "pages": [{"cid": 1, "duration": 30}]}


class HTTPTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.client = FakeClient()
        self.token = "unit-test-device-bearer-value-12345"
        self.app = Application(self.token, Path(self.temp.name) / "state", "unused", "unused", client=self.client)
        self.server = BridgeServer(("127.0.0.1", 0), Handler, self.app)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def tearDown(self):
        self.app.playbacks.stop()
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()
        self.temp.cleanup()

    def request(self, method, path, body=None, authorized=True, headers=None):
        connection = http.client.HTTPConnection("127.0.0.1", self.server.server_address[1], timeout=3)
        merged = {"Content-Type": "application/json"}
        if authorized:
            merged["Authorization"] = "Bearer " + self.token
        merged.update(headers or {})
        connection.request(method, path, json.dumps(body) if body is not None else None, merged)
        response = connection.getresponse()
        status, result = response.status, json.loads(response.read())
        connection.close()
        return status, result

    def test_health_is_public_but_feed_requires_bearer(self):
        status, health = self.request("GET", "/v1/health", authorized=False)
        self.assertEqual(status, 200)
        self.assertEqual(set(health["data"]), {"version", "source_session_ready", "account_logged_in", "capabilities"})
        self.assertEqual(set(health["data"]["capabilities"]), {"adaptive_video_fps", "native_video_aspect", "comment_publish",
                        "direct_messages", "dm_settings", "dm_recall",
                        "vod_stream_options", "vod_fast_control", "watch_extras", "video_interactions", "offline_download", "offline_stream_options", "live_playback"})
        self.assertIs(health["data"]["capabilities"]["vod_fast_control"], True)
        self.assertIs(health["data"]["capabilities"]["vod_stream_options"], True)
        self.assertIs(health["data"]["capabilities"]["adaptive_video_fps"], True)
        self.assertIs(health["data"]["capabilities"]["native_video_aspect"], True)
        self.assertIs(health["data"]["capabilities"]["comment_publish"], True)
        self.assertEqual(self.request("GET", "/v1/feed", authorized=False)[0], 401)
        status, result = self.request("GET", "/v1/feed?page=1")
        self.assertEqual(status, 200)
        self.assertEqual(result["data"]["items"][0]["title"], "测试")

    def test_account_https_boundary_cannot_be_enabled_by_header_alone(self):
        self.assertEqual(self.request("GET", "/v1/me", headers={"X-Forwarded-Proto": "https"})[0], 403)
        self.app.trusted_tls_proxy = True
        self.assertEqual(self.request("GET", "/v1/me")[0], 403)
        self.assertEqual(self.request("GET", "/v1/me", headers={"X-Forwarded-Proto": "https"})[0], 200)

    def test_get_or_invalid_body_cannot_write_favorite(self):
        self.app.trusted_tls_proxy = True
        headers = {"X-Forwarded-Proto": "https"}
        self.assertEqual(self.request("GET", "/v1/favorite", headers=headers)[0], 404)
        self.assertEqual(self.request("POST", "/v1/favorite", {"bvid": "BV13x41117TL"}, headers=headers)[0], 400)
        self.assertEqual(self.client.actions, [])
        self.assertEqual(self.request("POST", "/v1/favorite", {"bvid": "BV13x41117TL", "folder_id": 10, "action": "add"}, headers=headers)[0], 200)
        self.assertEqual(self.client.actions, [("BV13x41117TL", 10, "add")])

    def test_rejects_url_token_duplicate_query_and_arbitrary_media_url(self):
        for path in ("/v1/feed?token=forbidden", "/v1/feed?page=1&page=2", "/v1/feed?url=http://127.0.0.1"):
            self.assertEqual(self.request("GET", path)[0], 400)
        self.assertEqual(self.request("POST", "/v1/playbacks", {"bvid": "BV13x41117TL", "url": "http://127.0.0.1"})[0], 400)

    def test_danmaku_requires_bearer_and_returns_timed_public_text(self):
        path = "/v1/danmaku?cid=42"
        with patch("danmaku.cached_items", return_value=((520, "你好"),)) as source:
            self.assertEqual(self.request("GET", path, authorized=False)[0], 401)
            self.assertEqual(self.request("GET", path + "&unexpected=1")[0], 400)
            source.assert_not_called()
            status, result = self.request("GET", path)
            self.assertEqual(status, 200)
            self.assertEqual(result, {"ok": True, "data": {"items": [{"time_ms": 520, "text": "你好"}],
                                                        "start_ms": 0, "end_ms": 521}})

    def test_watch_routes_keep_account_tls_and_public_bearer_boundaries(self):
        headers = {"X-Forwarded-Proto": "https"}
        route = "/v1/history?page=1"
        with patch.object(self.app.watch, "history", return_value={"items": [], "page": 1, "has_more": False}) as entries:
            self.assertEqual(self.request("GET", route, authorized=False, headers=headers)[0], 401)
            self.assertEqual(self.request("GET", route, headers=headers)[0], 403)
            self.app.trusted_tls_proxy = True
            self.assertEqual(self.request("GET", route)[0], 403)
            entries.assert_not_called()
            self.assertEqual(self.request("GET", route, headers=headers)[0], 200)
            entries.assert_called_once_with(1)
        self.assertEqual(self.request("GET", "/v1/popular", authorized=False)[0], 401)
        self.assertEqual(self.request("GET", "/v1/popular")[0], 200)

    def test_comment_threads_are_bearer_reads_and_only_publication_requires_account_tls(self):
        route = "/v1/comment-replies?bvid=BV13x41117TL&root=42"
        public_comments = "/v1/comments?bvid=BV13x41117TL"
        draft = {"bvid": "BV13x41117TL", "message": "测试"}
        proxy = {"X-Forwarded-Proto": "https"}
        with patch.object(self.app.watch, "comment_replies", return_value={"items": [], "root": "42"}), \
             patch.object(self.app.watch, "comments", return_value={"items": []}), \
             patch.object(self.app.watch, "publish_comment", return_value={"created": True}) as publish:
            self.assertEqual(self.request("GET", route, authorized=False)[0], 401)
            self.assertEqual(self.request("GET", route)[0], 200)
            self.assertEqual(self.request("GET", public_comments)[0], 200)
            self.assertEqual(self.request("POST", "/v1/comments", draft, authorized=False, headers=proxy)[0], 401)
            self.assertEqual(self.request("POST", "/v1/comments", draft, headers=proxy)[0], 403)
            self.app.trusted_tls_proxy = True
            self.assertEqual(self.request("POST", "/v1/comments", draft)[0], 403)
            publish.assert_not_called()
            self.assertEqual(self.request("POST", "/v1/comments", draft, headers=proxy)[0], 200)
            publish.assert_called_once_with("BV13x41117TL", "测试", None, None)

    def test_http_disconnect_stops_real_stream_child(self):
        # Exercise the actual authenticated HTTP streaming/cancellation path;
        # the child emits arbitrary bytes, so this makes no codec/playback claim.
        producer = Path(self.temp.name) / "producer.py"
        producer.write_text("import sys,time\nwhile True:\n sys.stdout.buffer.write(b'x'*65536)\n sys.stdout.buffer.flush()\n time.sleep(.02)\n")
        job = Playback.__new__(Playback)
        job.lock, job.stopped, job.ready = threading.RLock(), threading.Event(), threading.Event()
        job.source_condition = threading.Condition(job.lock)
        job.ready.set()
        job.manager = self.app.playbacks
        job.session_id = "unit-stream"
        job.claimed, job.status, job.error = False, "ready", None
        job.created, job.deadline, job.seconds = time.monotonic(), time.monotonic() + 30, 30
        job.server, job.serving, job.quality, job.output_bytes = None, None, 8, 0
        job.audio_sample_rate = 22050
        job.processes = set()
        job.report = {"encoder_exit_code": None, "encoder_errors": deque(maxlen=8), "cdn_requests": deque(maxlen=64)}
        job.directory = tempfile.TemporaryDirectory(dir=self.temp.name)
        job.base_command = lambda: [sys.executable, str(producer)]
        job.input_command = lambda *_args: []
        job.video_command = lambda *_args: []
        launched = []
        original_start = job.start_process
        def start(command, **kwargs):
            process = original_start(command, **kwargs)
            launched.append(process)
            return process
        job.start_process = start
        self.app.playbacks.current = job
        connection = http.client.HTTPConnection("127.0.0.1", self.server.server_address[1], timeout=3)
        connection.request("GET", "/v1/streams/unit-stream", headers={"Authorization": "Bearer " + self.token})
        response = connection.getresponse()
        self.assertEqual(response.status, 200)
        self.assertEqual(len(response.read(1024)), 1024)
        response.close()
        connection.close()
        self.assertTrue(job.stopped.wait(5), "disconnect did not cancel the producer")
        limit = time.monotonic() + 3
        while launched[0].poll() is None and time.monotonic() < limit:
            time.sleep(.01)
        self.assertIsNotNone(launched[0].poll())


class ClientTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.path = Path(self.temp.name) / "cookies.json"

    def tearDown(self):
        self.temp.cleanup()

    def client(self, responses):
        result = BiliClient(self.path, Session(responses))
        result.ready = True
        return result

    def source_client(self, video=None, audio=None):
        video = video if video is not None else {
            "codecs": "avc1.64001e", "bandwidth": 100000,
            "baseUrl": "https://upos-sz-estgoss.bilivideo.com/video?synthetic=1"}
        audio = audio if audio is not None else {
            "codecs": "mp4a.40.2", "bandwidth": 64000,
            "baseUrl": "https://upos-sz-mirrorcos.bilivideo.com/audio?synthetic=1"}
        return self.client([Response({"code": 0, "data": {"dash": {
            "video": [video], "audio": [audio]}}})])

    def test_source_rejected_peer_primary_keeps_https_443_backups(self):
        backups = ["https://upos-sz-mirrorcoso1.bilivideo.com:443/audio?synthetic=1",
                   "https://upos-sz-mirrorcos.bilivideo.com/audio?synthetic=2"]
        client = self.source_client(audio={"codecs": "mp4a.40.2", "bandwidth": 64000,
            "baseUrl": "https://xy140x249x234x146xy.mcdn.bilivideo.cn:8082/audio?synthetic=0",
            "backupUrl": backups})
        result = client.sources("BV1vqWe6EEKQ", 1)
        self.assertEqual(result["audio"], backups)
        self.assertEqual(len(result["video"]), 1)
        self.assertEqual(len(client.session.calls), 1)
        self.assertEqual(client.session.calls[0][1], "https://api.bilibili.com/x/player/playurl")

    def test_source_good_primary_survives_rejected_backup(self):
        good = "https://upos-sz-estgoss.bilivideo.com/video?synthetic=1"
        bad_values = ["http://x.bilivideo.com/video", "https://x.bilivideo.com:8082/video",
                      "https://bilivideo.com.evil.invalid/video", "https://127.0.0.1/video",
                      "https://user:password@x.bilivideo.com/video", "https://x.bilivideo.com:bad/video"]
        for bad in bad_values:
            with self.subTest(bad=bad):
                client = self.source_client(video={"codecs": "avc1.64001e", "bandwidth": 100000,
                    "baseUrl": good, "backupUrl": [bad]})
                self.assertEqual(client.sources("BV13x41117TL", 1)["video"], [good])

    def test_source_all_rejected_or_missing_has_explicit_failure(self):
        for kind, codec in (("video", "avc1.64001e"), ("audio", "mp4a.40.2")):
            for values in (("http://x.bilivideo.com/source", ["https://x.bilivideo.cn:8082/source"]),
                           (None, [None, ""]), ({"unexpected": "object"}, [42, True])):
                with self.subTest(kind=kind, values=values):
                    row = {"codecs": codec, "bandwidth": 64000,
                           "baseUrl": values[0], "backupUrl": values[1]}
                    client = self.source_client(**{kind: row})
                    with self.assertRaises(ApiError) as caught:
                        client.sources("BV13x41117TL", 1)
                    self.assertEqual(caught.exception.code, "source_host_rejected")
                    self.assertEqual(caught.exception.status, 502)

    def test_source_candidates_deduplicate_and_skip_empty_or_bad_values(self):
        good = "https://upos-sz-estgoss.bilivideo.com/video?synthetic=1"
        other = "https://upos-sz-mirroralib.bilivideo.com/video?synthetic=2"
        for primary, backups, expected in ((good, [good, other], [good, other]),
                                           (None, [None, good], [good]),
                                           ({"invalid": True}, [42, good], [good])):
            with self.subTest(primary=primary, backups=backups):
                client = self.source_client(video={"codecs": "avc1.64001e", "bandwidth": 100000,
                    "baseUrl": primary, "backupUrl": backups})
                self.assertEqual(client.sources("BV13x41117TL", 1)["video"], expected)

    def test_source_malformed_backup_container_is_not_a_url_list(self):
        good = "https://upos-sz-estgoss.bilivideo.com/video?synthetic=1"
        for backups in ("https://x.bilivideo.com/not-a-list", {"url": good}, 42, True):
            with self.subTest(backups=backups):
                client = self.source_client(video={"codecs": "avc1.64001e", "bandwidth": 100000,
                    "baseUrl": good, "backupUrl": backups})
                self.assertEqual(client.sources("BV13x41117TL", 1)["video"], [good])

    def test_source_snake_case_aliases_keep_existing_bounds_and_codec_choice(self):
        good = "https://x.bilivideo.cn/video?synthetic=1"
        ignored = "https://x.bilivideo.com/third-backup?synthetic=1"
        client = self.source_client(video={"codecs": "avc1.64001e", "bandwidth": 100000,
            "base_url": None, "backup_url": ["http://x.bilivideo.com/source", good, ignored]})
        self.assertEqual(client.sources("BV13x41117TL", 1)["video"], [good])

    def test_qr_wait_scan_expire_and_poll_throttling(self):
        client = self.client([Response({"code": 0, "data": {"code": 86090}})])
        client.qr["id"] = {"key": "private-key", "expires": time.monotonic() + 10, "last_poll": 0, "status": "waiting"}
        self.assertEqual(client.qr_poll("id"), {"status": "scanned"})
        self.assertEqual(client.qr_poll("id"), {"status": "scanned"})
        self.assertEqual(len(client.session.calls), 1)
        client.qr["id"]["expires"] = 0
        self.assertEqual(client.qr_poll("id"), {"status": "expired"})

    def test_current_official_account_scan_url_is_displayed_without_fetch(self):
        link = "https://account.bilibili.com/h5/account-h5/auth/scan-web?navhide=1&callback=opaque-relative-value&qrcode_key=synthetic-qr-key&from=test"
        client = self.client([Response({"code": 0, "data": {"url": link, "qrcode_key": "synthetic-qr-key"}})])
        result = client.qr_new()
        self.assertEqual(result["qr_url"], link)
        self.assertEqual(result["expires_in"], 180)
        self.assertEqual(len(client.session.calls), 1)
        self.assertEqual(client.session.calls[0][1], "https://passport.bilibili.com/x/passport-login/web/qrcode/generate")
        self.assertNotIn("qrcode_key", result)

    def test_qr_url_policy_keeps_legacy_and_rejects_unobserved_or_unsafe_routes(self):
        for link in ("https://passport.bilibili.com/h5-app/passport/login/scan?qrcode_key=synthetic",
                     "https://www.bilibili.com/legacy-scan?qrcode_key=synthetic"):
            self.assertEqual(qr_display_url(link), link)
        for link in ("https://account.bilibili.com/other/path?qrcode_key=synthetic",
                     "https://account.bilibili.com/h5/account-h5/auth/scan-web/",
                     "https://account.bilibili.com/h5/account-h5/auth/scan-web#fragment",
                     "http://account.bilibili.com/h5/account-h5/auth/scan-web",
                     "https://account.bilibili.com.evil.invalid/h5/account-h5/auth/scan-web",
                     "https://user@account.bilibili.com/h5/account-h5/auth/scan-web",
                     "https://account.bilibili.com:444/h5/account-h5/auth/scan-web",
                     "https://account.bilibili.com:bad/h5/account-h5/auth/scan-web",
                     "https://account.bilibili.com/h5/account-h5/auth/scan-web?x=ok\n"):
            with self.assertRaises(ApiError) as caught:
                qr_display_url(link)
            self.assertEqual(caught.exception.code, "qr_url_invalid")

    def test_success_without_new_credentials_is_not_previous_account_success(self):
        client = self.client([Response({"code": 0, "data": {"code": 0}})])
        client._set_cookie("SESSDATA", "old-value")
        client.qr["id"] = {"key": "private", "expires": time.monotonic() + 10, "last_poll": 0, "status": "waiting"}
        with self.assertRaises(ApiError) as caught:
            client.qr_poll("id")
        self.assertEqual(caught.exception.code, "qr_cookie_missing")
        self.assertFalse(self.path.exists())

    def test_normal_confirm_captures_new_cookie_and_persists_privately(self):
        client = self.client([Response({"code": 0, "data": {"code": 0,
            "url": "https://passport.bilibili.com/crossDomain?SESSDATA=new-value&bili_jct=new-csrf&DedeUserID=123"}}),
            Response({"code": 0, "data": {"isLogin": True, "mid": 123, "uname": "测试"}})])
        client.qr["id"] = {"key": "private", "expires": time.monotonic() + 10, "last_poll": 0, "status": "waiting"}
        self.assertEqual(client.qr_poll("id"), {"status": "confirmed"})
        self.assertEqual(json.loads(private_read(self.path))["cookies"]["SESSDATA"], "new-value")
        if os.name == "posix":
            self.assertEqual(self.path.stat().st_mode & 0o777, 0o600)

        class AccountSession(Session):
            def request(self, method, url, **kwargs):
                if url.endswith("/x/web-interface/nav"):
                    credentials = {item.name: item.value for item in self.cookies.jar
                                   if item.domain == ".bilibili.com" and item.path == "/"}
                    if credentials == {"SESSDATA": "new-value", "bili_jct": "new-csrf", "DedeUserID": "123"}:
                        return Response({"code": 0, "data": {"isLogin": True, "mid": 123}})
                    return Response({"code": -101, "data": None})
                return super().request(method, url, **kwargs)

        with patch("bili.time.sleep"):
            restored = BiliClient(self.path, AccountSession([Response({}), Response({"code": 0})]))
            self.assertEqual(restored.me()["mid"], 123)
            self.assertTrue(restored.verified_logged_in)
            self.assertTrue(restored.logout()["remote_session_revoked"])
            self.assertFalse(self.path.exists())
            signed_out = BiliClient(self.path, AccountSession([Response({})]))
            self.assertFalse(signed_out.me()["logged_in"])

    def test_me_only_reports_logged_out_for_an_explicit_upstream_answer(self):
        private_write(self.path, {"cookies": {"SESSDATA": "synthetic"}})
        original = self.path.read_bytes()
        for body in ({"code": -101, "data": None}, {"code": -101, "data": {"isLogin": True}},
                     {"code": 0, "data": {"isLogin": False}}):
            with self.subTest(body=body):
                client = self.client([Response(body)])
                client.verified_logged_in = True
                self.assertFalse(client.me()["logged_in"])
                self.assertFalse(client.verified_logged_in)
                self.assertEqual(self.path.read_bytes(), original)

    def test_transient_and_malformed_nav_responses_preserve_previous_login(self):
        private_write(self.path, {"cookies": {"SESSDATA": "synthetic"}})
        original = self.path.read_bytes()
        for responses, expected in (([], "upstream_network"), ([Response({}, 412)], "upstream_http_412"),
                                    ([Response({"code": 0, "data": {}})], "upstream_account_state"),
                                    ([Response({"code": 0, "data": {"isLogin": "false"}})], "upstream_account_state")):
            with self.subTest(expected=expected):
                client = self.client(responses)
                client.verified_logged_in = True
                with self.assertRaises(ApiError) as error:
                    client.me()
                self.assertEqual(error.exception.code, expected)
                self.assertTrue(client.verified_logged_in)
                self.assertEqual(self.path.read_bytes(), original)

    def test_logout_cannot_interleave_with_applying_account_response(self):
        reading, resume = threading.Event(), threading.Event()

        class DelayedNav(dict):
            def get(self, key, default=None):
                if key == "isLogin":
                    reading.set()
                    if not resume.wait(3):
                        raise TimeoutError("account test did not release nav response")
                return super().get(key, default)

        client = self.client([Response({"code": 0, "data": DelayedNav(isLogin=True, mid=123)})])
        for name, value in {"SESSDATA": "session", "bili_jct": "csrf", "DedeUserID": "123"}.items():
            client._set_cookie(name, value)
        with ThreadPoolExecutor(max_workers=2) as executor:
            account = executor.submit(client.me)
            try:
                self.assertTrue(reading.wait(3))
                acquired = client.lock.acquire(blocking=False)
                if acquired:
                    client.lock.release()
                self.assertFalse(acquired)
                logout = executor.submit(client.logout)
            finally:
                resume.set()
            self.assertTrue(account.result()["logged_in"])
            self.assertFalse(logout.result()["logged_in"])
        self.assertFalse(client.verified_logged_in)

    def test_verified_account_restores_missing_file_but_does_not_rewrite_unchanged_file(self):
        nav = Response({"code": 0, "data": {"isLogin": True, "mid": 123}})
        cookies = {"SESSDATA": "session", "bili_jct": "csrf", "DedeUserID": "123"}
        client = self.client([nav, nav, nav])
        for name, value in cookies.items():
            client._set_cookie(name, value)
        with patch("bili.private_write", side_effect=OSError("unwritable")):
            with self.assertRaises(ApiError) as error:
                client.me()
            self.assertEqual(error.exception.code, "account_storage")
            self.assertFalse(client.verified_logged_in)
        self.assertTrue(client.me()["logged_in"])
        self.assertEqual(json.loads(private_read(self.path))["cookies"], cookies)
        with patch("bili.private_write") as write:
            self.assertTrue(client.me()["logged_in"])
            write.assert_not_called()

    def test_me_cannot_persist_incomplete_mismatched_or_foreign_account(self):
        nav = Response({"code": 0, "data": {"isLogin": True, "mid": 123}})
        for cookies in ({}, {"SESSDATA": "session", "DedeUserID": "123"},
                        {"SESSDATA": "session", "bili_jct": "csrf", "DedeUserID": "456"}):
            client = self.client([nav])
            for name, value in cookies.items():
                client._set_cookie(name, value)
            with self.assertRaises(ApiError) as error:
                client.me()
            self.assertEqual(error.exception.code, "account_credentials_invalid")
            self.assertFalse(self.path.exists())
        old = {"SESSDATA": "other", "bili_jct": "other-csrf", "DedeUserID": "456"}
        private_write(self.path, {"cookies": old})
        client = self.client([nav])
        client._set_cookie("DedeUserID", "123")
        with self.assertRaises(ApiError) as error:
            client.me()
        self.assertEqual(error.exception.code, "account_credentials_invalid")
        self.assertEqual(json.loads(private_read(self.path))["cookies"], old)

    def test_failed_qr_keeps_old_account_and_retries_handoff_without_polling_again(self):
        old = {"SESSDATA": "old", "bili_jct": "old-csrf", "DedeUserID": "123"}
        new = {"SESSDATA": "new", "bili_jct": "new-csrf", "DedeUserID": "456"}
        old_nav = Response({"code": 0, "data": {"isLogin": True, "mid": 123}})
        new_nav = Response({"code": 0, "data": {"isLogin": True, "mid": 456}})
        poll = Response({"code": 0, "data": {"code": 0}}, headers=Headers({
            "Set-Cookie": [f"{k}={v}; Path=/" for k, v in new.items()]}))
        private_write(self.path, {"cookies": old})
        client = self.client([old_nav, poll, old_nav, old_nav, new_nav, old_nav, new_nav])
        self.assertTrue(client.me()["logged_in"])
        client.qr["id"] = {"key": "synthetic", "expires": time.monotonic() + 60, "last_poll": 0, "status": "waiting"}
        with self.assertRaises(ApiError) as error:
            client.qr_poll("id")  # nav returned a different mid from the new credentials
        self.assertEqual(error.exception.code, "account_credentials_invalid")
        self.assertEqual(client.me()["mid"], 123)
        self.assertEqual(client.cookie("SESSDATA"), "old")
        client.qr["id"]["last_poll"] = 0
        with patch("common.os.replace", side_effect=OSError("full")):
            with self.assertRaises(ApiError) as error:
                client.qr_poll("id")
            self.assertEqual(error.exception.code, "account_storage")
        self.assertEqual(json.loads(private_read(self.path))["cookies"], old)
        self.assertEqual(client.me()["mid"], 123)
        self.assertTrue(client.verified_logged_in)
        client.qr["id"]["last_poll"] = 0
        self.assertEqual(client.qr_poll("id"), {"status": "confirmed"})
        self.assertEqual(json.loads(private_read(self.path))["cookies"], new)
        self.assertEqual(client.cookie("DedeUserID"), "456")
        self.assertNotIn("handoff", client.qr["id"])
        self.assertEqual(sum(url.endswith("/poll") for _, url, _ in client.session.calls), 1)

    def test_partial_set_cookie_from_failed_qr_is_never_used_by_me(self):
        class PartialSession(Session):
            def request(self, method, url, **kwargs):
                if url.endswith("/poll"):
                    self.cookies.set("SESSDATA", "partial", domain=".bilibili.com", path="/")
                return super().request(method, url, **kwargs)

        transport = PartialSession([Response({"code": 0, "data": {"code": 0}},
                                             headers=Headers({"Set-Cookie": "SESSDATA=partial; Path=/"})),
                                    Response({"code": -101, "data": None}),
                                    Response({"code": 0, "data": {"code": 0}}, headers=Headers({"Set-Cookie": [
                                        "SESSDATA=complete; Path=/", "bili_jct=csrf; Path=/", "DedeUserID=456; Path=/"]})),
                                    Response({"code": 0, "data": {"isLogin": True, "mid": 456}})])
        client = BiliClient(self.path, transport)
        client.ready = True
        client.qr["id"] = {"key": "synthetic", "expires": time.monotonic() + 60, "last_poll": 0, "status": "waiting"}
        with self.assertRaises(ApiError) as error:
            client.qr_poll("id")
        self.assertEqual(error.exception.code, "qr_cookie_missing")
        self.assertFalse(client.cookie("SESSDATA"))
        self.assertFalse(client.me()["logged_in"])
        self.assertFalse(self.path.exists())
        client.qr["id"]["last_poll"] = 0
        self.assertEqual(client.qr_poll("id"), {"status": "confirmed"})
        self.assertEqual(json.loads(private_read(self.path))["cookies"]["SESSDATA"], "complete")

    def test_normal_confirm_accepts_direct_set_cookie_without_handoff(self):
        client = self.client([Response({"code": 0, "data": {"code": 0}}, headers=Headers({"Set-Cookie": [
            "SESSDATA=direct-session; Path=/", "bili_jct=direct-csrf; Path=/", "DedeUserID=456; Path=/"]})),
            Response({"code": 0, "data": {"isLogin": True, "mid": 456}})])
        client.qr["id"] = {"key": "private", "expires": time.monotonic() + 10, "last_poll": 0, "status": "waiting"}
        self.assertEqual(client.qr_poll("id"), {"status": "confirmed"})
        self.assertEqual(client.cookie("SESSDATA"), "direct-session")

    def test_partial_handoff_query_collects_cookie_header_and_trusted_redirect_query(self):
        url = "https://passport.biligame.com/crossDomain?SESSDATA=synthetic-session"
        redirect = "https://passport.bilibili.com/crossDomain?DedeUserID=321"
        client = self.client([
            Response({"code": 0, "data": {"code": 0, "url": url}}),
            Response({}, 302, Headers({"Set-Cookie": "bili_jct=synthetic-csrf; Path=/", "Location": redirect})),
            Response({"code": 0, "data": {"isLogin": True, "mid": 321}})])
        client.qr["id"] = {"key": "synthetic", "expires": time.monotonic() + 60, "last_poll": 0, "status": "scanned"}
        self.assertEqual(client.qr_poll("id"), {"status": "confirmed"})
        self.assertEqual(client.session.calls[1][1], url)
        self.assertEqual(json.loads(private_read(self.path))["cookies"],
                         {"SESSDATA": "synthetic-session", "bili_jct": "synthetic-csrf", "DedeUserID": "321"})

    def test_partial_handoff_does_not_follow_foreign_redirect(self):
        url = "https://passport.bilibili.com/crossDomain?SESSDATA=synthetic-session"
        client = self.client([Response({}, 302, Headers({"Location": "https://foreign.invalid/crossDomain?DedeUserID=321"}))])
        with self.assertRaises(ApiError) as error:
            client._capture_handoff(url)
        self.assertEqual(error.exception.code, "qr_handoff_host")
        self.assertEqual([call[1] for call in client.session.calls], [url])
        self.assertFalse(client.cookie("DedeUserID"))

    def test_qr_can_recover_only_numeric_id_from_verified_nav(self):
        for mid in ("321", False, 0, None, -123, 2**53, 321):
            with self.subTest(mid=mid):
                poll = Response({"code": 0, "data": {"code": 0}}, headers=Headers({"Set-Cookie": [
                    "SESSDATA=session; Path=/", "bili_jct=csrf; Path=/"]}))
                client = self.client([poll, Response({"code": 0, "data": {"isLogin": True, "mid": mid}})])
                client.qr["id"] = {"key": "synthetic", "expires": time.monotonic() + 60, "last_poll": 0, "status": "scanned"}
                if mid == 321:
                    self.assertEqual(client.qr_poll("id"), {"status": "confirmed"})
                    self.assertEqual(json.loads(private_read(self.path))["cookies"]["DedeUserID"], "321")
                else:
                    with self.assertRaises(ApiError) as error:
                        client.qr_poll("id")
                    self.assertEqual(error.exception.code, "qr_verify_failed")
                    self.assertFalse(self.path.exists())
                    self.assertFalse(client.cookie("SESSDATA"))

    def test_crossdomain_set_cookie_only_allowlisted_normal_login_fields(self):
        client = self.client([Response({}, headers=Headers({"Set-Cookie": [
            "SESSDATA=normal; Domain=.biligame.com; Path=/", "bili_jct=csrf; Path=/", "tracking=ignored; Path=/"]}))])
        client._capture_handoff("https://passport.biligame.com/x/passport-login/web/crossDomain?ticket=test")
        self.assertEqual(client.cookie("SESSDATA"), "normal")
        self.assertFalse(any(cookie.name == "tracking" for cookie in client.session.cookies.jar))

    def test_upstream_412_has_explicit_error_and_cooldown(self):
        client = self.client([Response({}, 412)])
        with self.assertRaises(ApiError) as caught:
            client.request("/x/web-interface/popular")
        self.assertEqual(caught.exception.code, "upstream_http_412")
        with self.assertRaises(ApiError) as caught:
            client.request("/x/web-interface/popular")
        self.assertEqual(caught.exception.code, "upstream_cooldown")
        self.assertEqual(len(client.session.calls), 1)

    def test_folder_and_favorite_pages_split_upstream_twenty(self):
        client = self.client([])
        client.own_folder = lambda value: int(value)
        client.request = lambda *_args, **_kwargs: {"medias": [{"bvid": "BV13x41117TL", "title": str(i)} for i in range(20)], "has_more": False}
        first, second = client.favorites(1, 1), client.favorites(1, 2)
        self.assertEqual([row["title"] for row in first["items"]], list(map(str, range(10))))
        self.assertEqual([row["title"] for row in second["items"]], list(map(str, range(10, 20))))
        self.assertTrue(first["has_more"])
        self.assertFalse(second["has_more"])


class BoundaryTests(unittest.TestCase):
    def test_video_profiles_fit_display_aspect_inside_fixed_square_pixel_frames(self):
        job = object.__new__(Playback)
        job.native_aspect = False
        for name, width, height, fps in (("standard", 320, 180, 20), ("clear", 480, 270, 15)):
            with self.subTest(profile=name):
                job.profile = PROFILES[name].copy()
                self.assertEqual(job.video_command(8), [
                    "-vf", f"scale={width}:{height}:flags=bilinear:force_original_aspect_ratio=decrease:"
                    f"force_divisible_by=2:reset_sar=1,pad={width}:{height}:(ow-iw)/2:(oh-ih)/2:black,fps={fps}",
                    "-c:v", "mjpeg", "-threads:v", "2", "-q:v", "8", "-pix_fmt", "yuvj420p",
                ])

    def test_diagnostic_redacts_urls_and_private_headers(self):
        value = safe_diagnostic(b'error https://cdn.invalid/video?secret=yes Cookie: private Authorization=private SESSDATA=private\n')
        self.assertNotIn('secret', value)
        self.assertNotIn('private', value.replace('<private>', ''))
        self.assertIn('<media-url>', value)
        bearer = safe_diagnostic('Authorization: Bearer synthetic-test-token')
        self.assertNotIn('synthetic-test-token', bearer)
        self.assertEqual(bearer, '<private>')

    def test_hosts_reject_private_targets_userinfo_ports_and_bad_protocols(self):
        for url in ("http://x.bilivideo.com/", "https://127.0.0.1/", "https://bilivideo.com.evil.invalid/", "https://u:p@x.bilivideo.com/", "https://x.bilivideo.com:444/"):
            with self.assertRaises(ValueError):
                media_url(url)
        for url in ("https://127.0.0.1/", "https://passport.bilibili.com.evil.invalid/", "http://passport.bilibili.com/", "https://passport.bilibili.com:444/"):
            with self.assertRaises(ApiError):
                handoff_url(url)

    def test_ui_rows_strip_html_and_preserve_unknowns(self):
        row = video_row({"title": '<em class="keyword">中文</em>&amp;测试', "duration": "01:02", "bvid": "BV13x41117TL"})
        self.assertEqual(row["title"], "中文&测试")
        self.assertEqual(row["duration"], 62)
        self.assertIsNone(row["cid"])

    def test_wbi_stable_vector_and_special_char_filter(self):
        key = "7cd084941338484aae1ad9425b84077c" + "4932caff0ff746eab6f01bf08b70ac45"
        result = wbi_parameters({"keyword": "中!'()文*", "page": 1}, key, 1700000000)
        self.assertEqual(result["keyword"], "中文")
        self.assertEqual(result["wts"], "1700000000")
        self.assertEqual(len(result["w_rid"]), 32)
        # Published independent vector: docs/misc/sign/wbi.md.
        vector = wbi_parameters({"foo": "114", "bar": "514", "zab": 1919810}, key, 1702204169)
        self.assertEqual(vector["w_rid"], "8f6f2b5b3d485fe1886cec6a0be8c5d4")

    def test_token_policy_matches_device_authorization_buffer(self):
        with tempfile.TemporaryDirectory() as directory:
            for token in ("x" * 193, "x" * 23, "中" * 24, "x" * 24 + " "):
                with self.assertRaises(ApiError):
                    Application(token, Path(directory) / "state", "unused", "unused", client=FakeClient())

    def test_invalid_cid_and_profile_cannot_start_worker(self):
        with tempfile.TemporaryDirectory() as directory:
            manager = PlaybackManager(FakeClient(), "unused", "unused", directory)
            for extra in ({"cid": 0}, {"cid": 2}, {"profile": []}, {"video_kbps": True}, {"video_kbps": 1000}):
                with self.assertRaises(ApiError):
                    manager.create({"bvid": "BV13x41117TL", **extra})
            self.assertIsNone(manager.current)

    def test_input_boundaries(self):
        for value in (float("nan"), float("inf"), -1, True, "2"):
            with self.assertRaises(ApiError):
                position(value)
        for value in ("http://127.0.0.1", "BVbad", "../../secret"):
            with self.assertRaises(ApiError):
                bvid(value)

    def test_stop_terminates_real_child_process(self):
        with tempfile.TemporaryDirectory() as directory:
            job = Playback.__new__(Playback)
            job.lock, job.stopped, job.ready = threading.RLock(), threading.Event(), threading.Event()
            job.source_condition = threading.Condition(job.lock)
            job.status, job.server = "playing", None
            job.directory = tempfile.TemporaryDirectory(dir=directory)
            process = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"])
            job.processes = {process}
            job.stop()
            self.assertIsNotNone(process.poll())
            self.assertTrue(job.stopped.is_set())
            self.assertEqual(job.status, "stopped")

    def test_cancel_during_relay_creation_cannot_publish_after_cleanup(self):
        with tempfile.TemporaryDirectory() as directory:
            client = FakeClient()
            start_prepare = threading.Event()
            def sources(*_):
                self.assertTrue(start_prepare.wait(3))
                return {"video": [], "audio": []}
            client.sources = sources
            manager = PlaybackManager(client, "unused", "unused", directory)
            entered, release, stop_done = threading.Event(), threading.Event(), threading.Event()
            servers = []
            def delayed_server(job):
                server = SourceServer(job)
                servers.append(server)
                entered.set()
                release.wait(3)
                return server
            def stop():
                manager.stop()
                stop_done.set()
            with patch("playback.SourceServer", delayed_server), patch.object(Playback, "run_small", side_effect=ApiError("cancelled", "测试取消")):
                manager.create({"bvid": "BV13x41117TL"})
                start_prepare.set()
                self.assertTrue(entered.wait(3))
                stopper = threading.Thread(target=stop)
                stopper.start()
                self.assertFalse(stop_done.wait(.05), "stop returned before pending relay publication")
                release.set()
                stopper.join(3)
                manager.current.worker.join(3)
                self.assertTrue(stop_done.is_set())
                self.assertFalse(manager.current.serving.is_alive())
                self.assertEqual(servers[0].fileno(), -1)

    def test_sample_drain_waits_for_handler_and_retires_old_paths(self):
        job = Playback.__new__(Playback)
        job.lock, job.stopped = threading.RLock(), threading.Event()
        job.source_condition = threading.Condition(job.lock)
        job.source_active_connections = 1
        job.server = None
        job.deadline = time.monotonic() + 3
        job.nonce = "previous-generation"
        job.report = {"source_drains": deque(maxlen=8)}
        done = threading.Event()
        def drain():
            job.wait_sources_idle("sample")
            done.set()
        worker = threading.Thread(target=drain)
        worker.start()
        self.assertFalse(done.wait(.05))
        self.assertNotEqual(job.nonce, "previous-generation")
        with job.source_condition:
            job.source_active_connections = 0
            job.source_condition.notify_all()
        self.assertTrue(done.wait(1))
        worker.join()
        self.assertEqual(job.report["source_drains"][0]["initial_connections"], 1)

    def test_new_job_waits_for_callbacks_from_any_previous_job(self):
        manager = PlaybackManager(FakeClient(), "unused", "unused", "unused")
        manager.global_source_active_connections = 1
        job = SimpleNamespace(lock=threading.RLock(), stopped=threading.Event(),
                              deadline=time.monotonic() + 3, report={"source_drains": deque(maxlen=8)})
        done = threading.Event()
        worker = threading.Thread(target=lambda: (manager.wait_prior_sources(job), done.set()))
        worker.start()
        self.assertFalse(done.wait(.05))
        with manager.global_source_condition:
            manager.global_source_active_connections = 0
            manager.global_source_condition.notify_all()
        self.assertTrue(done.wait(1))
        worker.join()
        self.assertEqual(job.report["source_drains"][0]["reason"], "previous_jobs")
        self.assertEqual(job.report["source_drains"][0]["initial_connections"], 1)

    def test_sample_statistics_rejects_truncation_and_uses_actual_duration(self):
        packets = [{"pts_time": str(index / 20), "size": 1000} for index in range(60)]
        measured = sample_statistics(packets, 3, 20)
        self.assertAlmostEqual(measured["duration_seconds"], 3)
        self.assertAlmostEqual(measured["average_video_kbps"], 160)
        with self.assertRaises(ApiError) as caught:
            sample_statistics(packets[:10], 3, 20)
        self.assertEqual(caught.exception.code, "sample_incomplete")
        changed = [dict(packet) for packet in packets]
        changed[-1]["pts_time"] = "2.90"
        with self.assertRaises(ApiError):
            sample_statistics(changed, 3, 20)
        shifted = [{"pts_time": str(index / 20), "size": 1000} for index in range(59)]
        measured = sample_statistics(shifted, 3, 20)
        self.assertAlmostEqual(measured["duration_seconds"], 2.95)
        self.assertAlmostEqual(measured["average_video_kbps"], 59 * 1000 * 8 / 2.95 / 1000)

    def test_truncated_sample_cannot_publish_ready_or_quality(self):
        with tempfile.TemporaryDirectory() as directory:
            client = FakeClient()
            client.sources = lambda *_: {"video": [], "audio": []}
            manager = PlaybackManager(client, "unused", "unused", directory)
            truncated = json.dumps({"packets": [{"pts_time": str(index / 20), "size": 1000} for index in range(10)]}).encode()
            def run_small(_job, command, timeout=12):
                return truncated if command[0] == "ffprobe-test" else b""
            manager.ffprobe = "ffprobe-test"
            with patch.object(Playback, "run_small", run_small):
                manager.create({"bvid": "BV13x41117TL"})
                job = manager.current
                self.assertTrue(job.ready.wait(3))
                job.worker.join(3)
                self.assertEqual(job.status, "error")
                self.assertEqual(job.error["code"], "sample_incomplete")
                self.assertIsNone(job.quality)
                self.assertEqual(job.sample_attempts, [])
                self.assertFalse(job.serving.is_alive())

    def test_sample_stderr_error_rejected_even_with_exit_zero(self):
        job = Playback.__new__(Playback)
        job.lock, job.stopped, job.processes = threading.RLock(), threading.Event(), set()
        job.report = {"sample_errors": deque(maxlen=8)}
        with self.assertRaises(ApiError) as caught:
            job.run_small([sys.executable, "-c", "import sys; sys.stderr.write('Error during demuxing: partial file\\n')"])
        self.assertEqual(caught.exception.code, "sample_media_errors")
        self.assertIn("partial file", job.report["sample_errors"][0])
        self.assertEqual(job.processes, set())


if __name__ == "__main__":
    unittest.main(verbosity=2)
