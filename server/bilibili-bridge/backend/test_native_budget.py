"""Offline native MJPEG budget regression using the real manager and prepare loop.

Only the upstream, relay and external processes are fakes. Packet sizes come
from a deterministic fixture. No sockets, accounts or FFmpeg binaries needed.
"""
from copy import deepcopy
import json
from pathlib import Path
import re
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import playback


class NativeBudgetTests(unittest.TestCase):
    qualities = [2, 4, 8, 12, 20, 31]

    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        client = SimpleNamespace(
            detail_raw=lambda bv: {"bvid": bv, "cid": 1, "pages": [{"cid": 1, "duration": 30}]},
            sources=lambda *_: {"video": [], "audio": []})
        self.manager = playback.PlaybackManager(client, "encode", "probe", work.name)
        self.addCleanup(self.manager.stop)
        self.original_profiles = deepcopy(playback.PROFILES)
        self.calls = []

    def tearDown(self):
        self.assertEqual(playback.PROFILES, self.original_profiles)

    def make(self, **options):
        if self.manager.current:
            self.manager.stop()
        self.calls.clear()
        with patch("playback.threading.Thread.start"):
            state = self.manager.create({"bvid": "BV13x41117TL", "profile": "clear", "video_kbps": 800,
                                         "native_aspect": True, **options})
        self.assertNotIn("video_width", state)
        self.assertIsNone(state["effective_video_fps"])
        job = self.manager.current
        job.claimed = True  # No idle expiry wait after the synchronous run.
        return job

    def prepare(self, job, initial, fit_at=7, fault=None, fault_at=7):
        def sample(command, timeout=12):
            if command[0] == "encode":
                vf = command[command.index("-vf") + 1]
                fixed = re.search(r"scale=(\d+):(\d+)(?=:|,|$)", vf)
                size = tuple(map(int, fixed.groups())) if fixed else initial
                fps = int(re.search(r"fps=(\d+)", vf)[1])
                q = int(command[command.index("-q:v") + 1])
                seconds = float(command[command.index("-t") + 1])
                self.calls.append((size, fps, q, vf, seconds, job.target_kbps))
                if fault == "cancel" and len(self.calls) == fault_at:
                    job.stop()
                return b""

            size, fps, _, _, seconds, _ = self.calls[-1]
            current = len(self.calls)
            over = 1.25 if current < fit_at else .85
            byte_size = round(job.target_kbps * over * 1000 / (8 * fps))
            packets = [{"pts_time": str(i / fps), "size": byte_size} for i in range(round(seconds * fps))]
            width, height = size
            if current == fault_at:
                if fault == "incomplete":
                    packets = packets[:1]
                elif fault == "timestamps":
                    packets[-1]["pts_time"] = "0"
                elif fault == "drift":
                    width -= 2
                elif fault == "odd":
                    height -= 1
                elif fault == "expire":
                    job.created = time.monotonic() - playback.PREPARE_SECONDS - 1
                elif fault == "cancel_probe":
                    job.stop()
            return json.dumps({"packets": packets, "streams": [
                {"codec_name": "mjpeg", "width": width, "height": height, "sample_aspect_ratio": "1:1"}
            ]}).encode()

        with patch("playback.SourceServer") as server, patch("playback.threading.Thread.start"), \
                patch("playback.select.select", return_value=([], [], [])), patch.object(job, "run_small", sample):
            server.return_value.server_address = ("127.0.0.1", 12345)
            job.prepare()
        return job.public()

    def check_samples(self, job, state, original, fps):
        attempts = state["diagnostics"]["sample_attempts"]
        self.assertEqual(len(self.calls), len(attempts))
        self.assertLessEqual(len(attempts), 9)
        self.assertEqual([call[2] for call in self.calls[:6]], self.qualities[:len(attempts)])
        for i, (attempt, call) in enumerate(zip(attempts, self.calls)):
            (w, h), rate, q, _, duration, target = call
            self.assertEqual((attempt["width"], attempt["height"]), (w, h))
            self.assertEqual((attempt["fps"], attempt["quality"]), (rate, q))
            self.assertEqual((rate, target), (fps, state["target_video_kbps"]))
            self.assertEqual(attempt["frames"], round(duration * fps))
            self.assertAlmostEqual(attempt["duration_seconds"], duration, delta=1 / fps)
            self.assertGreater(min(w, h), 0)
            self.assertEqual((w % 2, h % 2), (0, 0))
            if i < 6:
                self.assertEqual((w, h), original)
            else:
                self.assertEqual(q, 31)
                prev_w, prev_h = self.calls[i-1][0]
                self.assertLess(w, prev_w)
                self.assertLess(h, prev_h)
                # Rounding to whole chroma samples may move an edge by one pixel.
                self.assertAlmostEqual((w / h) / (original[0] / original[1]), 1, delta=.02)
        if state["status"] == "ready":
            self.assertLessEqual(state["sample_video_kbps"], job.target_kbps)
            self.assertEqual(state["effective_video_fps"], fps)
            self.assertEqual((state["video_width"], state["video_height"]), self.calls[-1][0])
            self.assertEqual(job.video_command(job.quality)[1], self.calls[-1][3])
        else:
            self.assertNotIn("video_width", state)
            self.assertNotIn("video_height", state)
            self.assertIsNone(state["effective_video_fps"])

    def test_first_success_at_original_size_stops_immediately(self):
        for n in (2, 4, 6):
            with self.subTest(n=n):
                job = self.make(frame_rate=20)
                state = self.prepare(job, (480, 270), fit_at=n)
                self.assertEqual(state["status"], "ready")
                self.assertEqual(len(self.calls), n)
                self.check_samples(job, state, (480, 270), 20)

    def test_portrait_landscape_square_and_profile_limits(self):
        for profile, size, fps, audio in (("clear", (480, 270), 30, 706), ("clear", (270, 480), 24, 353),
                                          ("standard", (320, 180), 15, 176), ("standard", (180, 320), 12, 706),
                                          ("clear", (270, 270), 20, 353), ("clear", (480, 202), 20, 353)):
            with self.subTest(profile=profile, size=size, fps=fps):
                job = self.make(profile=profile, frame_rate=fps, audio_kbps=audio)
                state = self.prepare(job, size, fit_at=8)
                self.assertEqual(state["status"], "ready")
                self.assertEqual(len(self.calls), 8)
                self.assertEqual((state["video_kbps"], state["target_video_kbps"]), (800, 800))
                self.assertEqual((state["frame_rate"], state["audio_kbps"], state["audio_sample_rate"]),
                                 (fps, audio, playback.PCM_SAMPLE_RATES[audio]))
                self.check_samples(job, state, size, fps)

    def test_actual_final_encoder_uses_last_probed_size_rate_and_position(self):
        job = self.make(frame_rate=20, audio_kbps=176, position_seconds=8.25)
        state = self.prepare(job, (480, 270))
        self.assertEqual(state["status"], "ready")
        self.check_samples(job, state, (480, 270), 20)
        self.assertEqual(len(self.calls), 7)
        job.claimed = False
        with patch.object(job, "start_process", side_effect=InterruptedError) as launch, self.assertRaises(InterruptedError):
            job.stream(None)
        command = launch.call_args.args[0]
        self.assertEqual(command[command.index("-vf") + 1], self.calls[-1][3])
        self.assertEqual(command[command.index("-q:v") + 1], "31")
        self.assertEqual(command[command.index("-ar") + 1], "11025")
        self.assertEqual([command[i+1] for i, arg in enumerate(command) if arg == "-ss"], ["8.25", "8.25"])

    def test_short_clip_and_automatic_kbps(self):
        job = self.make(video_kbps=0, frame_rate=20, position_seconds=29.25)
        state = self.prepare(job, (480, 270))
        self.assertEqual(state["status"], "ready")
        self.assertEqual(state["target_video_kbps"], playback.PROFILES["clear"]["auto_kbps"])
        self.assertEqual(state["video_kbps"], 0)
        self.assertTrue(all(c[4] == .75 for c in self.calls))
        self.check_samples(job, state, (480, 270), 20)

    def test_reduced_geometry_does_not_change_next_job(self):
        job = self.make(frame_rate=30, video_kbps=1200)
        first = self.prepare(job, (270, 480))
        self.assertEqual(first["status"], "ready")
        self.assertLess(first["video_height"], 480)
        next_job = self.make(frame_rate=15)
        self.assertIsNone(next_job.video_geometry)
        second = self.prepare(next_job, (480, 270), fit_at=2)
        self.assertEqual(second["status"], "ready")
        self.assertEqual((second["video_width"], second["video_height"]), (480, 270))
        self.assertEqual(second["effective_video_fps"], 15)

    def test_legacy_fixed_canvas_still_rejects_oversize(self):
        job = self.make(native_aspect=False, frame_rate=20)
        state = self.prepare(job, (480, 270))
        self.assertEqual(state["error"]["code"], "bitrate_unattainable")
        self.assertEqual(len(self.calls), 6)
        self.assertTrue(all("pad=480:270:" in call[3] for call in self.calls))
        self.assertNotIn("video_width", state)

    def test_exhausted_reductions_cannot_publish_an_over_budget_sample(self):
        job = self.make(frame_rate=20)
        state = self.prepare(job, (480, 270), fit_at=100)
        self.assertEqual(state["error"]["code"], "bitrate_unattainable")
        self.assertGreater(len(self.calls), 6)
        self.assertGreater(state["sample_video_kbps"], 800)
        self.assertEqual(state["target_video_kbps"], 800)
        self.check_samples(job, state, (480, 270), 20)

    def test_bad_samples_are_never_rescued_by_reducing_geometry(self):
        for fault, code in (("incomplete", "sample_incomplete"), ("timestamps", "sample_timestamps"),
                            ("drift", "sample_geometry"), ("odd", "sample_geometry"), ("expire", "prepare_timeout")):
            for index in (6, 7):
                with self.subTest(fault=fault, index=index):
                    job = self.make(frame_rate=20)
                    state = self.prepare(job, (480, 270), fault=fault, fault_at=index)
                    self.assertEqual(state["status"], "error")
                    self.assertEqual(state["error"]["code"], code)
                    self.assertIsNone(state["effective_video_fps"])
                    self.assertNotIn("video_width", state)
                    self.assertEqual(len(self.calls), index)

    def test_cancel_during_retry_or_probe_cannot_publish_or_start_another_sample(self):
        for fault in ("cancel", "cancel_probe"):
            with self.subTest(fault=fault):
                job = self.make(frame_rate=24)
                state = self.prepare(job, (270, 480), fit_at=8, fault=fault)
                self.assertTrue(job.stopped.is_set())
                self.assertEqual(state["status"], "stopped")
                self.assertEqual(len(self.calls), 7)
                self.assertIsNone(state["effective_video_fps"])
                self.assertNotIn("video_width", state)

    @unittest.skipUnless(hasattr(playback, "ADAPTIVE_FPS"), "No alternate FPS mode in this build")
    def test_separate_opt_in_frame_fallback_does_not_resize(self):
        job = self.make(allow_adaptive_fps=True)
        state = self.prepare(job, (480, 270))
        self.assertEqual(state["status"], "ready")
        self.assertLess(state["effective_video_fps"], 15)
        self.assertEqual((state["video_width"], state["video_height"]), (480, 270))
        self.assertEqual(len(self.calls), 7)


if __name__ == "__main__":
    unittest.main(verbosity=2)
