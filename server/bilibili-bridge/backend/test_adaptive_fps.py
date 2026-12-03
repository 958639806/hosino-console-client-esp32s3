"""Offline opt-in frame-budget tests; no external API, job or encoding claim."""
from pathlib import Path
import json
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from common import ApiError
from playback import ADAPTIVE_FPS, PROFILES, QUALITIES, Playback, PlaybackManager
from test_backend import FakeClient


class AdaptiveFpsTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.client = FakeClient()
        self.client.sources = lambda *_: {"video": [], "audio": []}
        self.manager = PlaybackManager(self.client, "ffmpeg-test", "ffprobe-test", self.temp.name)
        self.jobs = []
        self.calls = []

    def tearDown(self):
        for job in self.jobs:
            job.stop()
        self.temp.cleanup()

    def make(self, **extra):
        # Construct the real job without its background preparation race; tests
        # invoke the real prepare() synchronously after installing sample I/O.
        with patch("playback.threading.Thread.start", lambda _: None):
            result = self.manager.create({"bvid": "BV13x41117TL", "video_kbps": 800, **extra})
        job = self.manager.current
        self.jobs.append(job)
        job.claimed = True  # Avoid the ready-but-unclaimed60s expiry loop.
        self.assertIsNone(result["effective_video_fps"])
        return job

    def prepare(self, job, rate, truncated_fps=None, truncated_at=None, expire_fps=None):
        def small(command, timeout=12):
            self.assertGreater(timeout, 0)
            if hasattr(self, "maximum_timeout"):
                self.assertLessEqual(timeout, self.maximum_timeout)
            if command[0] == "ffmpeg-test":
                self.assertLessEqual(timeout, 12)
                self.calls.append((job.profile["fps"], int(command[command.index("-q:v") + 1]),
                                   job.target_kbps, command[command.index("-vf") + 1]))
                return b""
            self.assertEqual(command[0], "ffprobe-test")
            self.assertLessEqual(timeout, 5)
            fps, quality = self.calls[-1][:2]
            count = round(3 * fps)
            if fps == truncated_fps or (fps, quality) == truncated_at:
                count = 1
            size = round(rate(fps, quality) * 1000 / 8 / fps)
            packets = [{"pts_time": str(i / fps), "size": size} for i in range(count)]
            if fps == expire_fps:
                job.created = time.monotonic() - 43
            return json.dumps({"packets": packets}).encode()
        with patch.object(job, "run_small", small):
            job.prepare()
        return job.public()

    def test_legacy_missing_or_false_stays_at_original_fps_and_error(self):
        for extra in ({}, {"allow_adaptive_fps": False}):
            with self.subTest(extra=extra):
                job = self.make(**extra)
                result = self.prepare(job, lambda fps, q: 900)
                self.assertEqual(result["status"], "error")
                self.assertEqual(result["error"]["code"], "bitrate_unattainable")
                self.assertEqual([(fps, q) for fps, q, *_ in self.calls], [(20, q) for q in QUALITIES])
                self.assertFalse(result["allow_adaptive_fps"])
                self.assertIsNone(result["effective_video_fps"])
                self.assertEqual(result["target_video_kbps"], 800)
                self.calls.clear()

    def test_boolean_is_strict_and_unknown_fields_still_rejected(self):
        for extra in ({"allow_adaptive_fps": value} for value in (0, 1, "true", None, [], {})):
            with self.assertRaises(ApiError):
                self.manager.create({"bvid": "BV13x41117TL", **extra})
        with self.assertRaises(ApiError):
            self.manager.create({"bvid": "BV13x41117TL", "allow_adaptive_fps": True, "fps": 5})
        self.assertIsNone(self.manager.current)

    def test_legacy_success_reports_original_effective_fps(self):
        job = self.make()
        result = self.prepare(job, lambda fps, q: 700 if q == 4 else 900)
        self.assertEqual(result["status"], "ready")
        self.assertFalse(result["allow_adaptive_fps"])
        self.assertEqual(result["effective_video_fps"], 20)
        self.assertEqual(result["requested_video_fps"], 20)
        self.assertIsNone(result["fps_adjustment_reason"])
        self.assertEqual([(fps, q) for fps, q, *_ in self.calls], [(20, 2), (20, 4)])

    def test_explicit_frame_rate_locks_selection_even_when_auto_was_enabled(self):
        job = self.make(frame_rate=12, allow_adaptive_fps=True)
        result = self.prepare(job, lambda *_: 900)
        self.assertEqual(result["error"]["code"], "bitrate_unattainable")
        self.assertFalse(result["allow_adaptive_fps"])
        self.assertEqual([(fps, q) for fps, q, *_ in self.calls], [(12, q) for q in QUALITIES])

    def test_opt_in_never_falls_back_when_original_quality_fits(self):
        job = self.make(allow_adaptive_fps=True)
        result = self.prepare(job, lambda fps, q: 700 if q == 12 else 900)
        self.assertEqual(result["status"], "ready")
        self.assertEqual([(fps, q) for fps, q, *_ in self.calls], [(20, q) for q in (2, 4, 8, 12)])
        self.assertEqual(result["effective_video_fps"], 20)
        self.assertIsNone(result["fps_adjustment_reason"])

    def test_original_q31_must_be_complete_before_any_fallback(self):
        job = self.make(allow_adaptive_fps=True)
        result = self.prepare(job, lambda *_: 900, truncated_at=(20, 31))
        self.assertEqual(result["status"], "error")
        self.assertEqual(result["error"]["code"], "sample_incomplete")
        self.assertEqual(len(self.calls), len(QUALITIES))
        self.assertEqual(len(job.sample_attempts), len(QUALITIES) - 1)
        self.assertIsNone(result["effective_video_fps"])

    def test_tight_floor_is_measured_at_each_fps_without_budget_increase(self):
        job = self.make(allow_adaptive_fps=True)
        result = self.prepare(job, lambda fps, q: fps * 95)
        self.assertEqual(result["status"], "ready")
        self.assertEqual([(fps, q) for fps, q, *_ in self.calls],
                         [(20, q) for q in QUALITIES] + [(15, 31), (10, 31), (8, 31)])
        self.assertEqual(result["requested_video_fps"], 20)
        self.assertEqual(result["effective_video_fps"], 8)
        self.assertEqual(result["selected_quality"], 31)
        self.assertEqual(result["fps_adjustment_reason"], "complete_q31_sample_above_target_at_requested_fps")
        self.assertTrue(all(target == 800 for _, _, target, _ in self.calls))
        self.assertTrue(all("scale=320:180:" in vf for *_, vf in self.calls))
        self.assertLessEqual(result["sample_video_kbps"], 800)
        self.assertIn("fps=8", job.video_command(job.quality)[1])
        self.assertEqual(PROFILES["standard"]["fps"], 20)
        self.assertIsNot(job.profile, PROFILES["standard"])

    def test_clear_keeps_resolution_and_independent_profile_for_next_job(self):
        job = self.make(profile="clear", allow_adaptive_fps=True)
        result = self.prepare(job, lambda fps, q: fps * 100)
        self.assertEqual(result["effective_video_fps"], 8)
        self.assertEqual(result["requested_video_fps"], 15)
        self.assertEqual(PROFILES["clear"]["fps"], 15)
        self.assertTrue(all("scale=480:270:" in vf for *_, vf in self.calls))
        job.stop()
        next_job = self.make(profile="clear")
        self.assertEqual(next_job.profile["fps"], 15)
        self.assertFalse(next_job.allow_adaptive_fps)

    def test_truncated_fallback_cannot_publish_ready_or_effective_fps(self):
        job = self.make(allow_adaptive_fps=True)
        result = self.prepare(job, lambda *_: 900, truncated_fps=15)
        self.assertEqual(result["status"], "error")
        self.assertEqual(result["error"]["code"], "sample_incomplete")
        self.assertEqual(len(self.calls), len(QUALITIES) + 1)
        self.assertEqual(len(job.sample_attempts), len(QUALITIES))
        self.assertIsNone(result["effective_video_fps"])
        self.assertIsNone(result["fps_adjustment_reason"])

    def test_lowest_fps_unattainable_is_honest_and_target_never_changes(self):
        job = self.make(allow_adaptive_fps=True)
        result = self.prepare(job, lambda *_: 900)
        self.assertEqual(result["status"], "error")
        self.assertEqual(result["error"]["code"], "bitrate_unattainable")
        self.assertEqual([fps for fps, _, *_ in self.calls[-4:]], list(ADAPTIVE_FPS["standard"]))
        self.assertTrue(all(target == 800 for _, _, target, _ in self.calls))
        self.assertEqual(result["target_video_kbps"], 800)
        self.assertIsNone(result["effective_video_fps"])

    def test_expired_complete_fallback_never_publishes_ready(self):
        job = self.make(allow_adaptive_fps=True)
        result = self.prepare(job, lambda fps, q: 700 if fps < 20 else 900, expire_fps=15)
        self.assertEqual(result["status"], "error")
        self.assertEqual(result["error"]["code"], "prepare_timeout")
        self.assertIsNone(result["effective_video_fps"])
        self.assertEqual(len(job.sample_attempts), len(QUALITIES))

    def test_expired_job_starts_no_preparation_process(self):
        job = self.make(allow_adaptive_fps=True)
        job.created = time.monotonic() - 43
        result = self.prepare(job, lambda *_: 700)
        self.assertEqual(result["error"]["code"], "prepare_timeout")
        self.assertEqual(self.calls, [])
        self.assertIsNone(job.server)

    def test_every_process_and_drain_is_clamped_to_remaining_budget(self):
        job = self.make(allow_adaptive_fps=True)
        seen = []
        original_drain = job.wait_sources_idle
        self.maximum_timeout = .4
        def drain(reason, timeout=9):
            seen.append((reason, timeout))
            self.assertLessEqual(timeout, .4)
            return original_drain(reason, timeout)
        with patch.object(job, "preparation_remaining", lambda: .4), patch.object(job, "wait_sources_idle", drain):
            result = self.prepare(job, lambda fps, q: 700 if fps == 15 else 900)
        self.assertEqual(result["status"], "ready")
        self.assertTrue(any(name == "before_ready" for name, _ in seen))
        self.assertEqual(len(self.calls), len(QUALITIES) + 1)

    def test_budget_expiring_during_final_drain_cannot_publish_ready(self):
        job = self.make(allow_adaptive_fps=True)
        original = job.wait_sources_idle
        def drain(reason, timeout=9):
            original(reason, timeout)
            if reason == "before_ready":
                job.created = time.monotonic() - 43
        with patch.object(job, "wait_sources_idle", drain):
            result = self.prepare(job, lambda *_: 700)
        self.assertEqual(result["status"], "error")
        self.assertEqual(result["error"]["code"], "prepare_timeout")
        self.assertIsNone(result["effective_video_fps"])


if __name__ == "__main__":
    unittest.main(verbosity=2)
