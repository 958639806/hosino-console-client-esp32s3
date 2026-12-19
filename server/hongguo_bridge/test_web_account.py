"""Synthetic HTTPS transcript only. No real service, account, or QR is used."""
import base64
import binascii
from email.message import Message
import io
import json
import os
from pathlib import Path
import stat
import struct
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch
from urllib.parse import parse_qs, urlsplit
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import web_account as web
finally:
    sys.path.pop(0)


def chunk(tag, value):
    return struct.pack(">I", len(value)) + tag + value + struct.pack(">I", binascii.crc32(tag + value))


PNG = (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 32, 32, 8, 0, 0, 0, 0)) +
       chunk(b"IDAT", zlib.compress(bytes(33 * 32))) + chunk(b"IEND", b""))
QR = dict(token="offline-stub", qrcode="data:image/png;base64," + base64.b64encode(PNG).decode())
COOKIE = "sessionid=synthetic; Path=/; HttpOnly; Secure"
SID = "7111111111111111111"


class Response(io.BytesIO):
    def __init__(self, data=None, *, status=200, message="success", cookie="", location="", body=None):
        if body is None:
            body = json.dumps(dict(message=message, data=data)).encode()
        super().__init__(body)
        self.status = status
        self.headers = Message()
        if cookie:
            self.headers.add_header("Set-Cookie", cookie)
        if location:
            self.headers.add_header("Location", location)

    def getheader(self, key, default=None):
        return self.headers.get(key, default)

    def info(self):
        return self.headers


class AccountTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.profile = Path(folder.name) / "private"
        self.record = self.profile / web.SESSION
        self.calls, self.queue = [], []
        server = self

        class Wire:
            def __init__(self, host, timeout):
                server.assertEqual(host, web.HOST)
                server.assertLessEqual(timeout, 7)

            def request(self, method, path, headers):
                server.assertEqual(method, "GET")
                server.calls.append((path, headers))

            def getresponse(self):
                step = server.queue.pop(0)
                return step() if callable(step) else step

            def close(self):
                pass

        for mocker in (patch.object(web, "HTTPSConnection", Wire), patch.object(web, "INTERVAL", 0.016)):
            mocker.start()
            self.addCleanup(mocker.stop)
        self.client = self.new_client()

    def new_client(self):
        client = web.WebAccount(self.profile)
        self.addCleanup(client.close)
        return client

    def wait(self, name, client=None):
        client = client or self.client
        end = time.monotonic() + 2
        while time.monotonic() < end:
            status = client.status()
            self.assertEqual(set(status), {"state", "checking"})
            if status["state"] == name and not status["checking"]:
                return
            time.sleep(0.002)
        self.fail(f"wanted {name}, got {status}")

    def login(self):
        self.queue.extend([
            Response(dict(QR, expire_time=int(time.time()) + 240), cookie="passport_csrf_token=nonce; Path=/"),
            Response(dict(status="2")),
            Response(dict(status=3, redirect_url="/callback")),
            Response(status=302, location=web.HOME, cookie=COOKIE),
            Response(body=b"welcome"),
            Response(dict(has_login=True, nickname="private name")),
        ])
        self.client.begin()
        self.wait("pending")
        self.assertEqual(self.client.qr_png(), PNG)
        self.assertEqual(self.client.begin()["state"], "pending")
        self.wait("signed_in")
        self.assertIsNone(self.client.qr_png())
        self.assertEqual([urlsplit(p).path for p, _ in self.calls],
                         [web.QR, web.CHECK, web.CHECK, "/callback", "/", web.INFO])
        for p, hdr in self.calls[1:3]:
            self.assertEqual(parse_qs(urlsplit(p).query)["next"], [web.HOME])
            self.assertEqual(hdr["x-tt-passport-csrf-token"], "nonce")
        self.assertIn("sessionid=synthetic", self.calls[-1][1]["Cookie"])

    def test_save_reload_validate_and_expire(self):
        self.wait("guest")
        self.assertFalse(self.calls)
        self.login()
        saved = self.record.read_bytes()
        self.assertNotIn(b"offline-stub", saved)
        self.assertNotIn(b"private name", saved)
        if os.name == "posix":
            self.assertEqual(stat.S_IMODE(self.profile.stat().st_mode), 0o700)
            self.assertEqual(stat.S_IMODE(self.record.stat().st_mode), 0o600)
        self.client.close()
        other = self.new_client()
        self.queue.append(Response(dict(user_info=dict(user_id_str="123456"))))
        self.wait("signed_in", other)
        self.assertEqual(urlsplit(self.calls[-1][0]).path, web.INFO)
        self.queue.append(Response(dict(has_login=False, user_id=123)))
        self.assertEqual(other.status(refresh=True)["state"], "expired")
        self.assertIsNone(other.read_official("/player/" + SID))
        self.assertEqual(self.record.read_bytes(), saved)

    def test_api_and_redirect_are_origin_bound(self):
        for target in ("https://else.invalid/", "http://hongguoduanju.com/", "//else.invalid/a",
                       "https://hongguoduanju.com@else.invalid/", "https://hongguoduanju.com:81/",
                       "/\\else.invalid", "/a\nb"):
            with self.subTest(target=target):
                with self.assertRaises(web._Stop):
                    web._target(target)
        self.queue.extend([Response(QR), Response(dict(status="confirmed", redirect_url="/cb")),
                           Response(status=302, cookie=COOKIE, location="//else.invalid/")])
        self.client.begin()
        self.wait("unavailable")
        self.assertEqual(len(self.calls), 3)
        self.assertFalse(self.record.exists())
        self.queue.extend([Response(status=302, location="/same-origin-surprise")])
        self.client.begin()
        self.wait("unavailable")
        self.assertEqual(len(self.calls), 4)

    def test_fallback_csrf_and_top_level_confirmation(self):
        self.queue.extend([Response(dict(QR, qrcode=QR["qrcode"].rstrip("=") + "\n"),
                                    cookie="passport_csrf_token_default=fake=; Path=/"),
                           Response(dict(status=3), cookie=COOKIE),
                           Response(body=b'{"message":"success","has_login":true}')])
        self.client.begin()
        self.wait("signed_in")
        self.assertEqual(self.calls[1][1].get("x-tt-passport-csrf-token"), "fake=")

    def test_does_not_accept_ambiguous_or_anonymous_info(self):
        for info, expected in (({"has_login": False, "uid": "23"}, "expired"),
                               ({"has_login": "yes", "uid": "12"}, "unavailable"),
                               ({"has_login": 1, "user": {"has_login": 0}}, "expired"),
                               ({"nickname": "private"}, "unavailable")):
            with self.subTest(info=info):
                self.queue.extend([Response(QR), Response(dict(status=3), cookie=COOKIE), Response(info)])
                self.client.begin()
                self.wait(expected)
                self.assertFalse(self.record.exists())
                self.assertIsNone(self.client.qr_png())

    def test_no_automatic_retry_on_verification(self):
        for reply in (Response(dict(error_code=1105), message="error"),
                      Response(dict(verify_center_decision_conf="not exported")),
                      Response(status=403)):
            self.queue.extend([Response(QR), reply])
            self.client.begin()
            self.wait("verification")
            n = len(self.calls)
            self.assertIsNone(self.client.qr_png())
            self.assertEqual(self.client.begin()["state"], "verification")
            self.assertEqual(self.client.status(refresh=True)["state"], "verification")
            self.assertEqual(len(self.calls), n)
            self.client.cancel()
        self.assertFalse(self.record.exists())

    def test_expiry_and_invalid_images(self):
        for data, state in ((dict(QR, expire_time=0), "expired"),
                            (dict(QR, qrcode="AAAA"), "unavailable"),
                            (dict(QR, qrcode="data:text/html;base64,AA=="), "unavailable")):
            self.queue.append(Response(data))
            self.client.begin()
            self.wait(state)
            self.assertIsNone(self.client.qr_png())
        self.queue.extend([Response(QR), Response(dict(status="5"))])
        self.client.begin()
        self.wait("expired")
        self.assertFalse(self.record.exists())

    def test_late_confirmation_cannot_undo_cancel(self):
        entered, release = threading.Event(), threading.Event()

        def delayed():
            entered.set()
            release.wait(timeout=1)
            return Response(dict(has_login=True))

        self.queue.extend([Response(QR), Response(dict(status=3), cookie=COOKIE), delayed])
        self.client.begin()
        self.assertTrue(entered.wait(timeout=1))
        self.assertEqual(self.client.cancel()["state"], "guest")
        self.assertIsNone(self.client.qr_png())
        release.set()
        self.client._thread.join(timeout=1)
        self.assertFalse(self.record.exists())
        self.wait("guest")

    def test_html_is_private_and_scoped(self):
        self.login()
        count = len(self.calls)
        for path in ("/passport/anything", "http://else.invalid", "/player/" + SID + "/episode",
                     "/detail?series_id=" + SID + "&next=/other", "/player/../" + SID):
            self.assertIsNone(self.client.read_official(path))
        self.assertFalse(self.client.open_series(SID)["opened"])
        self.assertEqual(len(self.calls), count)
        page = (f'<p>共 12 集 ·</p><a href="/player/{SID}">1</a>'
                f'<a href="/player/{SID}/video22">2</a>'
                f'<a href="/player/{SID}/video33"><img>3</a>'
                f'<a href="/player/8111111111111111111/video44">4</a>')
        self.queue.append(Response(body=page.encode()))
        self.assertEqual(self.client.inspect_series(SID), dict(state="signed_in", visible=[1, 2], total=12))
        self.queue.append(Response(status=302, location="/other"))
        self.assertIsNone(self.client.read_official("/player/" + SID))
        self.assertEqual(len(self.calls), count + 2)

    def test_failed_save_does_not_claim_login(self):
        self.queue.extend([Response(QR), Response(dict(status="confirmed"), cookie=COOKIE),
                           Response(dict(has_login=1))])
        with patch.object(web.os, "replace", side_effect=OSError("private exception")):
            self.client.begin()
            self.wait("unavailable")
        self.assertEqual(list(self.profile.iterdir()), [])

    def test_malformed_private_file_is_not_replaced(self):
        self.profile.mkdir()
        self.record.write_bytes(b"arbitrary")
        self.client.begin()
        self.wait("unavailable")
        self.assertEqual(self.record.read_bytes(), b"arbitrary")
        self.assertFalse(self.calls)

    @staticmethod
    def page(items, cursor=None):
        data = dict(items=items, has_more=cursor is not None, next_offset=cursor)
        return Response(body=json.dumps(dict(isSuccess=True, data=data)).encode())

    @staticmethod
    def series(number):
        return dict(series_id=str(int(SID) + number), series_title=f"合成剧目 {number}",
                    series_cover_url="https://p3-novel.byteimg.com/cover.png",
                    series_intro="this is not sent to the watch")

    def test_favorites_use_opaque_cursor_and_skip_unavailable_rows(self):
        self.login()
        # The wire offsets are not necessarily row counts. Six visible rows
        # may cross two upstream pages even when the requested block is full.
        self.queue.extend([self.page([self.series(0), self.series(1), self.series(1), {}, self.series(2)], 27),
                           self.page([self.series(n) for n in range(3, 8)], 301),
                           self.page([self.series(n) for n in range(8, 12)])])
        a = self.client.library("favorites", 0, 6)
        self.assertEqual([r["id"] for r in a["items"]], [str(int(SID) + n) for n in range(6)])
        self.assertTrue(a["more"])
        self.assertEqual(set(a["items"][0]), {"id", "title", "author", "total", "ms", "number", "vid", "cover"})
        self.assertEqual(a["items"][0]["total"], 0)
        self.assertTrue(a["items"][0]["cover"])
        a["items"][0]["title"] = "ui edit"
        self.assertNotEqual(self.client.library("favorites", 0, 6)["items"][0]["title"], "ui edit")
        b = self.client.library("favorites", 6, 6)
        self.assertFalse(b["more"])
        self.assertEqual([r["id"] for r in b["items"]], [str(int(SID) + n) for n in range(6, 12)])
        for (url, headers), offset in zip(self.calls[-3:], ("0", "27", "301")):
            target = urlsplit(url)
            self.assertEqual(target.path, "/api/pc/bookshelf-list")
            self.assertEqual(parse_qs(target.query), dict(aid=["8662"], offset=[offset], count=["20"]))
            self.assertEqual(headers["X-Xs-From-Web"], "1")
        self.assertNotIn(b"series_title", self.record.read_bytes())
        self.assertNotIn(b"cover.png", self.record.read_bytes())

    def test_likes_preserve_distinct_episodes_without_inventing_indices(self):
        self.login()
        detail = dict(series_name="合成", series_id=SID, episode_cnt=31,
                      series_cover="https://p3-reading-sign.fqnovelpic.com/p.jpg", vid_list=[])
        first = dict(item_id="episode_123", series_detail=detail, user_id="never_return")
        second = dict(item_id="episode_456", series_detail=dict(detail, vid_list=["other_vid", "episode_456"]))
        self.queue.append(self.page([first, second, first, None, {"series_id": SID}]))
        data = self.client.library("likes", 0, 6)
        self.assertEqual([r["vid"] for r in data["items"]], ["episode_123", "episode_456"])
        self.assertEqual([r["number"] for r in data["items"]], [0, 2])
        self.assertNotIn("never_return", str(data))
        self.assertEqual(urlsplit(self.calls[-1][0]).path, "/api/pc/liked-list")

    def test_history_progress_excludes_clamped_and_mismatched_rows(self):
        self.login()
        def row(i):
            sid = str(int(SID) + i)
            detail = dict(series_name="合成", series_id=sid, episode_cnt=10, tags=["悬疑", "冒险"],
                          vid_list=["ep_one", "ep_two"], series_cover="https://evil.invalid/foo")
            return dict(series_id=sid, series_detail=detail, item_id="ep_two", current_play_position="35617")
        self.queue.append(self.page([row(0), dict(row(1), clamped_to_max_episode=True),
                                     dict(row(2), series_id=SID), dict(row(3), item_id="ep_last", watched_episode=10),
                                     dict(row(4), item_id="ep_two", watched_episode=2)]))
        data = self.client.library("history", 0, 6)["items"]
        self.assertEqual([(r["number"], r["ms"], r["vid"]) for r in data],
                         [(2, 35617, "ep_two"), (0, 0, ""), (10, 0, ""), (2, 35617, "ep_two")])
        self.assertFalse(any(r["cover"] for r in data))
        self.assertEqual(urlsplit(self.calls[-1][0]).path, "/api/pc/watch-history")

    def test_library_guard_and_malformed_results(self):
        self.wait("guest")
        with self.assertRaisesRegex(RuntimeError, "^account_required$"):
            self.client.library("likes", 0, 6)
        self.assertFalse(self.calls)
        self.login()
        for args in (("unknown", 0, 6), ("history", 0, 0), ("history", 120, 6),
                     ("favorites", -1, 1), ("favorites", True, 1), ("likes", 0, 121)):
            with self.assertRaisesRegex(RuntimeError, "^page_unavailable$"):
                self.client.library(*args)
        for reply in (self.page([], 0), self.page([], 10001), Response(body=b"bad json"),
                      Response(body=b'{"isSuccess":true,"data":{"items":[]}}')):
            self.queue.append(reply)
            with self.assertRaisesRegex(RuntimeError, "^page_unavailable$"):
                self.client.library("history", 0, 6)
        for reply in (Response(body=b'{"isSuccess":false,"reason":"unauthenticated"}'),
                      Response(status=401), Response(status=403)):
            self.queue.append(reply)
            with self.assertRaisesRegex(RuntimeError, "^account_required$"):
                self.client.library("history", 0, 6)

    def test_library_ceiling_and_close(self):
        self.login()
        for i in range(6):
            self.queue.append(self.page([self.series(k) for k in range(i * 20, (i + 1) * 20)], 30 * (i + 1)))
        data = self.client.library("favorites", 114, 6)
        self.assertFalse(data["more"])
        self.assertEqual(len(data["items"]), 6)
        self.assertEqual(data["items"][-1]["id"], str(int(SID) + 119))
        self.client.close()
        self.assertFalse(self.client._libraries)

    def test_verified_player_page_distinguishes_denial_from_outage(self):
        with self.assertRaisesRegex(RuntimeError, "^account_required$"):
            self.client.player_page(SID)
        self.login()
        with self.assertRaisesRegex(RuntimeError, "^bad_id$"):
            self.client.player_page(SID, "../guest")
        self.queue.extend([Response(body=b"catalogue"), Response(body=b"episode")])
        self.assertEqual(self.client.player_page(SID), b"catalogue")
        self.assertEqual(self.client.player_page(SID, "example_vid"), b"episode")
        for status, code in ((403, "verification_required"), (429, "verification_required"),
                             (401, "account_required"), (503, "page_unavailable")):
            self.queue.append(Response(status=status))
            with self.assertRaisesRegex(RuntimeError, "^" + code + "$"):
                self.client.player_page(SID, "example_vid")


if __name__ == "__main__":
    unittest.main()
