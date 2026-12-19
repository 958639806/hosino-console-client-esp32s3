"""Owner-only media regression tests using local fixtures and synthetic sessions."""
from http.client import HTTPConnection
import hashlib
import json
from pathlib import Path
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
finally:
    sys.path.pop(0)

SID = "7123456789012345678"
SOURCE_ID = "9412345678901234567"
PUBLIC_ID = "9312345678901234567"


class Account:
    def __init__(self, blob=b"synthetic-A"):
        self._session_blob = blob
        self.state = "signed_in"

    def status(self, refresh=False):
        return dict(state=self.state, checking=False)

    def close(self):
        pass


class Stories:
    public_episodes = True

    def __init__(self):
        self.allowed = True
        self.downloaded = []
        self.before_return = None

    def detail(self, sid, *, signed, page_offset=0, locate=0):
        allowed = self.allowed and signed
        result = dict(id=sid, title="Fixture", total=2, web_visible=[1, 2], episodes=[
            dict(id=SOURCE_ID if allowed else "2111111111111111111", number=1,
                 title="Private", vid="video_first", playable=allowed, preview=False),
            dict(id=PUBLIC_ID, number=2, title="Public", vid="video_second",
                 playable=True, preview=False)])
        if self.before_return:
            self.before_return()
        return result

    def download(self, uid, path, cancel):
        self.downloaded.append(uid)
        path.write_bytes(b"synthetic")


class OwnerStreams(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.owner = Account()
        self.src = Stories()
        self.movie = b"FLV" + b"A" * 100000
        for name, kwargs in [
            ("probe_video", dict(return_value=SimpleNamespace(width=360, height=640, duration_ms=1600,
                                                              sar=1, rotation=0))),
            ("stream_flv", dict(side_effect=lambda *a, **kw: iter_bytes(self.movie))),
        ]:
            mock = patch.object(hg.vod, name, **kwargs)
            mock.start()
            self.addCleanup(mock.stop)
        cfg = SimpleNamespace(state=Path(tmp.name), library=None, ffmpeg="dummy",
                              ffprobe="dummy", stock=True)
        self.app = hg.Gateway(cfg, self.src, account=self.owner)
        self.addCleanup(self.app.close)
        self.server = hg.vod.Server(("127.0.0.1", 0), hg.Handler)
        self.server.gateway = self.app
        self.server.auth = hashlib.sha256(b"Bearer fixture").digest()
        thread = threading.Thread(target=self.server.serve_forever, args=(.01,), daemon=True)
        thread.start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)

    def stream(self, eid, suffix=""):
        c = HTTPConnection(*self.server.server_address, timeout=2)
        try:
            c.request("GET", f"/v1/streams/{eid}-standard{suffix}.flv",
                      headers={"Authorization":"Bearer fixture"})
            response = c.getresponse()
            return response.status, response.read()
        finally:
            c.close()

    def page(self):
        for _ in range(300):
            result = self.app.feed("episodes", SID)
            if result is not hg.vod.WAIT:
                self.assertEqual(result["status"], "ready")
                self.assertNotIn("_origin", json.dumps(result))
                self.assertNotIn("synthetic-A", json.dumps(result))
                return result["items"]
            time.sleep(.005)
        self.fail("timed out waiting for catalogue")

    def cached(self):
        row, public = self.page()
        self.assertTrue(row["playable"])
        self.assertEqual(public["id"], PUBLIC_ID)
        eid = row["id"]
        self.assertRegex(eid, r"^94[0-9]{17}$")
        self.assertNotEqual(eid, SOURCE_ID)
        data = self.app.prepare(eid, "standard", "")
        self.assertEqual(data["status"], "ready")
        self.assertNotIn("_origin", data)
        self.assertFalse(data.get("licensed"))
        job = self.app.jobs[(eid, "standard")]
        with job.condition:
            self.assertTrue(job.condition.wait_for(lambda:job.end, timeout=2))
        self.assertTrue(job.meta["licensed"])  # existing periodic stream guard
        self.assertEqual(self.src.downloaded[-1], SOURCE_ID)
        return eid

    def denied(self, eid):
        self.assertNotIn(eid, self.app.known)
        self.assertFalse(self.app.stream_guard(eid))
        self.assertEqual(self.app.prepare(eid, "standard", "")["error"], "account_required")
        self.assertEqual(self.stream(eid)[0], 403)
        self.assertEqual(self.stream(eid, "-250")[0], 403)

    def test_same_session_refresh_reuses_only_its_own_ready_job(self):
        def session(tracking, expiry):
            return json.dumps({"cookies":[["sessionid","A","/",expiry],
                                          ["tracking",tracking,"/",expiry]]}).encode()
        self.owner._session_blob = session("x", 100)
        eid = self.cached()
        self.assertEqual(self.stream(eid), (200, self.movie))
        self.owner._session_blob = session("y", 105)
        self.app.account_status(refresh=True)
        self.assertEqual(self.cached(), eid)
        self.assertEqual(self.src.downloaded, [SOURCE_ID])
        self.denied(SOURCE_ID)

    def test_expiry_and_new_login_require_fresh_lookup_and_distinct_media(self):
        eid = self.cached()
        old = self.app.jobs[eid, "standard"]
        self.owner.state = "expired"
        self.app.account_status()
        self.denied(eid)
        self.assertNotIn((eid, "standard"), self.app.jobs)
        self.assertFalse(old.path.exists())
        self.owner.state = "signed_in"
        self.owner._session_blob = b"synthetic-B"
        self.app.account_status()
        self.denied(eid)
        self.movie = b"FLV" + b"B" * 100000
        new = self.cached()
        self.assertNotEqual(new, eid)
        self.assertEqual(self.stream(new), (200, self.movie))
        self.denied(eid)

    def test_owner_replacement_or_restored_session_purges_private_not_public(self):
        eid = self.cached()
        self.owner._session_blob = b"synthetic-C"
        self.app.account_status()
        self.denied(eid)
        second = self.cached()
        self.app.account = Account(b"synthetic-C")
        self.app.account_status()
        self.denied(second)
        self.assertIn(PUBLIC_ID, self.app.known)
        self.assertEqual(self.app.prepare(PUBLIC_ID, "standard", "")["status"], "ready")

    def test_revocation_and_delayed_encoder_do_not_reissue_retired_ids(self):
        eid = self.cached()
        late, _, _ = self.app.details.lookup(eid)
        self.src.allowed = False
        self.assertFalse(self.page()[0]["playable"])
        self.app.remember([late])  # delayed encoder's post-lookup registration
        self.denied(eid)
        self.src.allowed = True
        self.assertNotEqual(self.cached(), eid)
        self.denied(eid)

    def test_official_denial_invalidates_cached_media_before_next_status_check(self):
        for reason in ("account_required","verification_required"):
            with self.subTest(reason=reason):
                eid = self.cached()
                with patch.object(self.src, "detail", side_effect=hg.SourceError(reason)):
                    self.assertIs(self.app.feed("episodes", SID),hg.vod.WAIT)
                    self.app.readers.submit(lambda:None).result(timeout=2)
                    self.assertEqual(self.app.feed("episodes", SID)["error"],reason)
                    self.denied(eid)
                self.assertNotEqual(self.cached(),eid)

    def test_official_library_denial_invalidates_prior_tickets(self):
        eid = self.cached()
        with patch.object(self.owner,"library",create=True,side_effect=RuntimeError("account_required")):
            self.assertIs(self.app.feed("cloud_history"),hg.vod.WAIT)
            self.app.readers.submit(lambda:None).result(timeout=2)
            self.assertEqual(self.app.feed("cloud_history")["error"],"account_required")
        self.denied(eid)

    def test_slow_periodic_refresh_waits_for_confirmation_without_restarting_it(self):
        eid = self.cached()
        events = []
        def pending(refresh=False):
            events.append(refresh)
            return dict(state="signed_in", checking=len(events)<5)
        with patch.object(self.owner,"status",side_effect=pending), patch.object(hg.time,"sleep"):
            self.assertTrue(self.app.stream_guard(eid))
        self.assertEqual(events,[False,True,False,False,False])

    def test_periodic_refresh_timeout_and_denial_are_not_authorization(self):
        eid = self.cached()
        checking = dict(state="signed_in",checking=True)
        clock = SimpleNamespace(monotonic=lambda:clock.now,now=0.)
        def advance(seconds):
            clock.now+=seconds
        clock.sleep=advance
        with patch.object(hg,"time",clock), patch.object(self.owner,"status",return_value=checking):
            self.assertFalse(self.app.stream_guard(eid))
            self.assertAlmostEqual(clock.now,5.85)
        with patch.object(self.owner,"status",side_effect=[checking,checking,dict(state="expired")]):
            self.assertFalse(self.app.stream_guard(eid))
        self.denied(eid)

    def test_expiry_while_serving_a_completed_clip_ends_the_old_reader(self):
        eid = self.cached()
        job = self.app.jobs[eid, "standard"]
        def blocks():
            yield b"first"
            self.owner.state = "expired"
            self.app.account_status()
            self.assertTrue(job.cancel.is_set())
            self.owner.state = "signed_in"
            self.app.account_status()
            yield b"must not reach reader"
        # Exercise the shared guard immediately without sleeping or relying
        # on scheduling. Only replace the transport's monotonic clock.
        clock = SimpleNamespace(monotonic=iter([1., 3.]).__next__)
        with patch.object(job, "read", blocks), patch.object(hg.vod, "time", clock):
            job.end = False  # avoid fixed Content-Length on deliberately cut stream
            self.assertEqual(self.stream(eid), (200, b"first"))
        self.assertFalse(job.readers)
        self.denied(eid)

    def test_stale_catalogue_cannot_issue_private_stream_after_owner_switch(self):
        entered, release = threading.Event(), threading.Event()
        def block():
            entered.set()
            release.wait(timeout=2)
        self.src.before_return = block
        self.assertIs(self.app.feed("episodes", SID), hg.vod.WAIT)
        self.assertTrue(entered.wait(2))
        self.app.account = Account(b"synthetic-B")
        self.app.account_status()
        self.src.before_return = None
        self.src.allowed = False
        release.set()
        self.assertFalse(self.page()[0]["playable"])
        self.assertFalse(any(uid.startswith("94") for uid in self.app.known))


def iter_bytes(data):
    yield data


if __name__ == "__main__":
    unittest.main()
