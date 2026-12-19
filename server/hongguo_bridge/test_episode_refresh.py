"""Offline regressions for rechecking a page while another episode is playing."""
import json
from pathlib import Path
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import gateway as hg
finally:
    sys.path.pop(0)


SID = "7100000000000000001"


class Episodes(hg.Source):
    """Replace provider I/O while keeping the real merge and ticket logic."""
    def __init__(self):
        super().__init__(public_episodes=True)
        self.vids = {1: "video_one", 2: "video_two"}
        self.failure = None
        self.guest = False

    def _online(self, sid):
        return dict(id=sid, title="Fixture", total=2), dict(self.vids), {}

    def _owner_choices(self, sid, total, guest):
        if self.failure == "catalogue":
            raise hg.SourceError("page_unavailable")
        if self.failure == "withdrawn":
            return {2: self.vids[2]}
        return dict(self.vids)

    def _checked_web_page(self, sid, n, vid):
        if n == 1 and self.failure == "player":
            raise hg.SourceError("timeout")
        return n != 1 or self.failure != "denied"

    def _public(self, sid, n, vid):
        if n == 1 and self.failure == "withdrawn":
            raise hg.SourceError("timeout")
        return self.guest and self.vids.get(n) == vid


class EpisodeRefresh(unittest.TestCase):
    def setUp(self):
        offline = patch("socket.socket.connect", side_effect=AssertionError("unexpected connection"))
        network = offline.start()
        self.addCleanup(offline.stop)
        self.addCleanup(network.assert_not_called)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        cfg = SimpleNamespace(state=Path(tmp.name), library=None, stock=True,
                              ffmpeg="unused", ffprobe="unused")
        self.owner = SimpleNamespace(_session_blob=b"fixture-A", close=lambda: None,
                                     status=lambda refresh=False: dict(state="signed_in"))
        self.src = Episodes()
        self.app = hg.Gateway(cfg, self.src, account=self.owner)
        self.addCleanup(self.app.close)
        self.eid = self.page(1)["id"]
        self.assertTrue(self.eid.startswith("94"))
        self.origin = self.app.known[self.eid]["_origin"]
        self.job = hg.vod.Clip(self.app.directory, self.eid, "standard")
        self.job.readers = 1
        self.job.meta = dict(id=self.eid, status="ready", licensed=True)
        self.job.ready.set()
        self.key = (self.eid, "standard")
        self.app.jobs[self.key] = self.job
        self.app.demand.add(self.key)

    def page(self, episode):
        until = time.monotonic() + 3
        while time.monotonic() < until:
            data = self.app.feed("episodes", SID, episode=episode)
            if data is not hg.vod.WAIT:
                self.assertEqual(data.get("status"), "ready", data)
                self.assertEqual(data["account"], "signed_in")
                self.assertNotIn("_origin", json.dumps(data))
                self.assertNotIn("_owner_pending", json.dumps(data))
                self.assertEqual([row["number"] for row in data["items"]], [1, 2])
                return data["items"][0]
            time.sleep(.005)
        self.fail("timed out reading synthetic episodes")

    def assert_continues(self):
        result = self.app.prepare(self.eid, "standard", "")
        self.assertEqual(result.get("status"), "ready", result)
        self.assertTrue(self.app.stream_guard(self.eid))
        self.assertEqual(self.app.details.lookup(self.eid)[1], (self.origin,))
        self.assertIs(self.app.jobs.get(self.key), self.job)
        self.assertIn(self.key, self.app.demand)
        self.assertFalse(self.job.cancel.is_set())
        self.src.failure = None
        self.assertEqual(self.page(1)["id"], self.eid)

    def assert_revoked(self):
        self.assertFalse(self.app.stream_guard(self.eid))
        self.assertNotIn(self.eid, self.app.known)
        self.assertTrue(self.job.cancel.is_set())
        self.assertNotIn(self.key, self.app.demand)

    def test_player_timeout_on_neighbor_refresh_does_not_cancel_active_reader(self):
        self.src.failure = "player"
        retry = self.page(2)
        self.assertTrue(retry["retryable"])
        self.assertFalse(retry["playable"])
        self.assertNotEqual(retry["id"], self.eid)
        self.assertEqual(self.app.prepare(retry["id"], "standard", "")["error"], "official_only")
        self.assert_continues()

    def test_temporary_catalogue_failure_keeps_same_video_preparation(self):
        self.job.readers = 0
        self.job.meta = hg.vod.WAIT
        self.job.ready.clear()
        self.src.failure = "catalogue"
        self.assertFalse(self.page(2)["playable"])
        self.assertFalse(self.job.cancel.is_set())
        self.assertIn(self.key, self.app.demand)
        self.assertTrue(self.app.stream_guard(self.eid))

    def test_independently_confirmed_guest_copy_does_not_replace_owner_job(self):
        self.src.failure = "player"
        self.src.guest = True
        public = self.page(2)
        self.assertTrue(public["playable"] and public["id"].startswith("93"))
        self.assert_continues()
        self.owner._session_blob = b"fixture-B"
        self.app.account_status()
        self.assert_revoked()
        self.assertIn(public["id"], self.app.known)

    def test_explicit_denial_still_revokes_and_never_uses_guest_copy(self):
        self.src.failure = "denied"
        self.src.guest = True
        row = self.page(2)
        self.assertFalse(row["playable"] or row.get("retryable"))
        self.assert_revoked()
        self.src.failure = None
        self.assertNotEqual(self.page(1)["id"], self.eid)

    def test_different_vid_during_timeout_cannot_preserve_owner_job(self):
        self.src.failure = "player"
        self.src.vids[1] = "video_replaced"
        self.assertTrue(self.page(2)["retryable"])
        self.assert_revoked()

    def test_guest_retry_after_owner_withdrawal_cannot_keep_old_ticket(self):
        self.src.failure = "withdrawn"
        self.assertTrue(self.page(2)["retryable"])
        self.assert_revoked()

    def test_later_denial_cancels_job_kept_during_timeout(self):
        self.src.failure = "player"
        self.assertTrue(self.page(2)["retryable"])
        self.assertTrue(self.app.stream_guard(self.eid))
        self.src.failure = "denied"
        self.assertFalse(self.page(2)["playable"])
        self.assert_revoked()

    def test_unread_completed_clip_is_not_kept_on_timeout(self):
        self.job.readers = 0
        self.job.end = True
        self.src.failure = "player"
        self.assertTrue(self.page(2)["retryable"])
        self.assert_revoked()

    def test_already_cancelled_job_is_not_restored_on_timeout(self):
        self.job.cancel.set()
        self.src.failure = "player"
        self.assertTrue(self.page(2)["retryable"])
        self.assert_revoked()

    def test_pending_ticket_never_starts_another_profile_or_reopens_an_idle_clip(self):
        self.src.failure = "player"
        self.page(2)
        self.assertNotIn("_continuing", self.app.details.lookup(self.eid)[0])
        with patch.object(self.app.work, "submit") as submit:
            self.assertEqual(self.app.prepare(self.eid, "lite", "")["status"], "error")
            with self.app.lock:
                self.assertIsNone(self.app._start(self.eid, "clear"))
            submit.assert_not_called()
        self.assertTrue(self.app.stream_guard(self.eid))
        self.job.end = True
        self.job.readers = 0
        self.assert_revoked()

    def test_handoff_expires_even_after_repeated_timeouts(self):
        self.job.readers = 0
        self.src.failure = "player"
        clock = SimpleNamespace(now=100.)
        clock.monotonic = lambda: clock.now
        with patch.object(hg, "time", clock):
            self.page(2)
            clock.now += 10
            self.page(1)
            self.job.end = True
            self.assertTrue(self.app.stream_guard(self.eid))
            clock.now += 6
            self.assert_revoked()

    def test_completed_handoff_ends_when_the_reader_leaves(self):
        self.job.readers = 0
        self.src.failure = "player"
        self.page(2)
        self.job.readers = 1
        self.assertTrue(self.app.stream_guard(self.eid))
        self.job.end = True
        self.job.readers = 0
        self.assert_revoked()

    def test_positive_recheck_restores_normal_profiles(self):
        self.src.failure = "player"
        self.page(2)
        self.assertIsNotNone(self.app.restricted(self.eid, "lite"))
        self.src.failure = None
        self.assertEqual(self.page(1)["id"], self.eid)
        self.assertIsNone(self.app.restricted(self.eid, "lite"))
        self.assertNotIn("_continuing", self.app.known[self.eid])

    def test_pending_refresh_cannot_keep_an_expired_session(self):
        self.src.failure = "player"
        self.assertTrue(self.page(2)["retryable"])
        self.owner.status = lambda refresh=False: dict(state="expired")
        self.assert_revoked()


if __name__ == "__main__":
    unittest.main()
