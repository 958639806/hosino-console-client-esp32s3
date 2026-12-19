"""Exercise a live loopback reader while a neighbouring episode is checked."""
from contextlib import closing
import hashlib
from http.client import HTTPConnection
import json
from pathlib import Path
import socket
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    from test_episode_refresh import Episodes, SID, hg
finally:
    sys.path.pop(0)


AUTH = {"Authorization": "Bearer local-fixture"}
HEAD = b"FLV" + b"a" * 100000  # Pass the initial buffering threshold.
TAIL = b"b" * 65537


class EpisodeHttpRefresh(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        cfg = SimpleNamespace(state=Path(tmp.name), library=None, stock=True,
                              ffmpeg="unused", ffprobe="unused")
        owner = SimpleNamespace(_session_blob=b"fixture-A", close=lambda: None,
                                status=lambda refresh=False: dict(state="signed_in"))
        self.src = Episodes()
        self.app = hg.Gateway(cfg, self.src, account=owner)
        self.addCleanup(self.app.close)
        server = hg.vod.Server(("127.0.0.1", 0), hg.Handler)
        self.addCleanup(server.server_close)
        server.gateway = self.app
        server.auth = hashlib.sha256(AUTH["Authorization"].encode()).digest()
        self.address = server.server_address
        connect = socket.socket.connect

        def loopback(sock, address):
            if address != self.address:
                raise AssertionError("unexpected external connection")
            return connect(sock, address)

        self.release = threading.Event()
        self.clock = SimpleNamespace(now=0.)
        self.clock.monotonic = lambda: self.clock.now
        info = SimpleNamespace(width=360, height=640, duration_ms=1600, sar=1, rotation=0)
        for p in [
            patch.object(socket.socket, "connect", loopback),
            patch.object(self.src, "download", side_effect=lambda uid, path, cancel: path.write_bytes(b"fixture")),
            patch.object(hg.vod, "probe_video", return_value=info),
            patch.object(hg.vod, "stream_flv", side_effect=self.blocks),
            # Advance only the transport clock for the periodic recheck.
            patch.object(hg.vod, "time", self.clock),
        ]:
            p.start()
            self.addCleanup(p.stop)
        thread = threading.Thread(target=server.serve_forever, args=(.01,), daemon=True)
        thread.start()
        self.addCleanup(thread.join, 3)
        self.addCleanup(server.shutdown)
        self.addCleanup(self.release.set)

    def blocks(self, *args, **kwargs):
        yield HEAD
        if not self.release.wait(8):
            raise TimeoutError("fixture encoder stalled")
        # Even a late encoder block must pass the live transport guard.
        yield TAIL

    def get(self, path):
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            with closing(HTTPConnection(*self.address, timeout=3)) as conn:
                conn.request("GET", path, headers=AUTH)
                with conn.getresponse() as response:
                    self.assertEqual(response.status, 200)
                    data = json.load(response)
            if data != hg.vod.WAIT:
                return data
            time.sleep(.005)
        self.fail("synthetic request did not complete")

    def refresh(self, *, deny=False):
        page = f"/v1/feed?tab=episodes&q={SID}&episode="
        eid = self.get(page + "1")["items"][0]["id"]
        self.assertTrue(eid.startswith("94"))
        self.assertEqual(self.get("/v1/prepare/" + eid)["status"], "ready")
        clip = self.app.jobs[eid, "standard"]
        with closing(HTTPConnection(*self.address, timeout=5)) as conn:
            conn.request("GET", f"/v1/streams/{eid}-standard.flv", headers=AUTH)
            with conn.getresponse() as media:
                self.assertEqual(media.status, 200)
                self.assertEqual(media.read(len(HEAD)), HEAD)
                self.assertEqual(clip.readers, 1)
                self.assertFalse(clip.end)
                self.src.failure = "player"
                pending = self.get(page + "2")
                for field in (eid, "_origin", "_owner_pending"):
                    self.assertNotIn(field, json.dumps(pending))
                row = pending["items"][0]
                self.assertEqual(row["number"], 1)
                self.assertTrue(row["retryable"])
                self.assertFalse(row["playable"])
                self.assertEqual(self.get("/v1/prepare/" + row["id"])["error"], "official_only")
                cancelled_on_timeout = clip.cancel.is_set()
                if deny:
                    self.src.failure = "denied"
                    denied = self.get(page + "2")["items"][0]
                    self.assertFalse(denied["playable"] or denied.get("retryable"))
                    self.assertTrue(clip.cancel.is_set())
                self.clock.now += 2
                self.release.set()
                remainder = media.read()
                self.assertEqual(len(remainder), 0 if deny else len(TAIL))
                self.assertEqual(remainder, b"" if deny else TAIL)
                self.assertFalse(cancelled_on_timeout)
        self.assertEqual(clip.readers, 0)
        self.assertEqual(self.src.download.call_count, 1)

    def test_timeout_keeps_open_response_without_offering_old_ticket(self):
        self.refresh()

    def test_explicit_denial_after_timeout_stops_open_response(self):
        self.refresh(deny=True)


if __name__ == "__main__":
    unittest.main()
