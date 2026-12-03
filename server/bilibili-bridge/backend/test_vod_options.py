"""VOD request negotiation, fixed-rate calibration, and final encoder arguments."""
from itertools import product
import json
from pathlib import Path
import tempfile
import threading
import time
import unittest
from unittest.mock import Mock, patch

from test_backend import Application, FakeClient
from common import ApiError
from live_playback import ROUTE as LIVE_PLAYBACK
from playback import PlaybackManager, SOURCE_BYTES_PER_HOUR


class VodOptionsTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.client = FakeClient()
        self.client.sources = lambda *_: {"video": [], "audio": []}
        self.manager = PlaybackManager(self.client, "encoder", "probe", directory.name)
        self.addCleanup(self.manager.stop)

    def create(self, **options):
        with patch("playback.threading.Thread.start", lambda _: None):
            state = self.manager.create({"bvid": "BV13x41117TL", **options})
        self.assertIsNone(state["effective_video_fps"])
        return self.manager.current

    def test_profile_frame_rate_audio_rate_and_video_budget_are_independent(self):
        geometries = [("standard", 320, 180), ("clear", 480, 270)]
        audio_rates = [(176, 11025), (353, 22050), (706, 44100)]
        for (profile, w, h), fps, (kbps, hz) in product(geometries, (12, 15, 20, 24, 30), audio_rates):
            with self.subTest(profile=profile, frame_rate=fps, audio_kbps=kbps):
                job = self.create(profile=profile, frame_rate=fps, audio_kbps=kbps, video_kbps=1200)
                state = job.public()
                self.assertEqual((state["frame_rate"], state["audio_kbps"], state["audio_sample_rate"],
                                  state["audio_bps"], state["target_video_kbps"]), (fps, kbps, hz, 16 * hz, 1200))
                job.ready.set()
                job.quality = 8
                # Inspect the actual stream launch before creating an external process.
                with patch.object(job, "source_url", side_effect=lambda kind: kind), \
                     patch.object(job, "start_process", side_effect=InterruptedError) as launch, \
                     self.assertRaises(InterruptedError):
                    job.stream(None)
                command = launch.call_args.args[0]
                self.assertEqual([command[i + 1] for i, arg in enumerate(command) if arg == "-readrate_initial_burst"],
                                 ["1.5", "1.5"])
                self.assertIn(f"pad={w}:{h}:", command[command.index("-vf") + 1])
                self.assertTrue(command[command.index("-vf") + 1].endswith(f",fps={fps}"))
                self.assertEqual(command[command.index("-q:v") + 1], "8")
                self.assertEqual(command[command.index("-c:a") + 1], "pcm_s16le")
                self.assertEqual(command[command.index("-ar") + 1], str(hz))
                self.assertEqual(command[command.index("-ac") + 1], "1")
                self.assertEqual(command[-3:], ["-f", "flv", "pipe:1"])
                job.stop()

    def test_defaults_and_single_field_requests(self):
        for profile, default_fps, default_budget in (("clear", 15, 2500), ("standard", 20, 1800)):
            for options, fps, kbps, hz in (({}, default_fps, 353, 22050),
                                           ({"frame_rate": 24}, 24, 353, 22050),
                                           ({"audio_kbps": 706}, default_fps, 706, 44100)):
                with self.subTest(profile=profile, options=options):
                    job = self.create(profile=profile, **options)
                    state = job.public()
                    self.assertEqual((state["frame_rate"], state["audio_kbps"], state["audio_sample_rate"],
                                      state["target_video_kbps"]), (fps, kbps, hz, default_budget))
                    job.stop()

    def test_long_part_from_start_and_after_seek(self):
        raw = {"bvid": "BV13x41117TL", "cid": 1, "pages": [{"cid": 1, "duration": 9000}]}
        with patch.object(self.client, "detail_raw", return_value=raw):
            for position in (0, 3601.25, 8990):
                with self.subTest(position=position):
                    job = self.create(position_seconds=position)
                    state = job.public()
                    self.assertEqual((state["duration"], state["position_seconds"]), (9000, position))
                    remaining = 9000 - position
                    self.assertEqual(job.source_byte_limit, int(max(1, remaining / 3600) * SOURCE_BYTES_PER_HOUR))
                    job.ready.set()
                    with patch.object(job, "source_url", side_effect=lambda kind: kind), \
                         patch.object(job, "start_process", side_effect=InterruptedError) as launch, \
                         self.assertRaises(InterruptedError):
                        job.stream(None)
                    command = launch.call_args.args[0]
                    self.assertEqual([float(command[i + 1]) for i,x in enumerate(command) if x == "-ss"],
                                     [position, position])
                    self.assertEqual(float(command[command.index("-t") + 1]), remaining)
                    self.assertAlmostEqual(job.deadline - time.monotonic(), remaining + 90, delta=1)
                    job.stop()
            for position in (9000, 9001):
                with self.subTest(position=position), self.assertRaises(ApiError) as err:
                    self.create(position_seconds=position)
                self.assertEqual(err.exception.code, "invalid_position")

    def test_invalid_requests_fail_before_source_lookup(self):
        with patch.object(self.client, "detail_raw") as detail:
            for key, valid in (("frame_rate", 24), ("audio_kbps", 353)):
                for value in (None, False, 0, valid + 1, float(valid), str(valid), [], {}):
                    with self.subTest(field=key, value=value), self.assertRaises(ApiError) as raised:
                        self.create(**{key: value})
                    self.assertEqual(raised.exception.status, 400)
            detail.assert_not_called()
        self.assertIsNone(self.manager.current)

    def test_replace_only_the_selected_session_after_validating_target(self):
        old = self.create()
        for options in ({"replace_session": "x" * 24}, {"replace_session": old.session_id, "cid": 99999},
                        {"replace_session": None}, {}):
            with self.subTest(options=options), self.assertRaises(ApiError):
                self.create(**options)
            self.assertFalse(old.stopped.is_set())
        new = self.create(replace_session=old.session_id)
        self.assertTrue(old.stopped.is_set())
        self.assertNotEqual(new.session_id, old.session_id)
        with self.assertRaises(ApiError):
            self.manager.stop(old.session_id)
        self.assertFalse(new.stopped.is_set())

    def test_prepare_wait_returns_current_state_without_holding_the_media_lock(self):
        with tempfile.TemporaryDirectory() as directory:
            app = Application("x" * 24, Path(directory) / "state", "encoder", "probe", client=self.client)
            app.media_lock = threading.Lock()
            job = Mock()
            created = {"session_id": "j", "status": "preparing"}
            app.playbacks = Mock()
            app.playbacks.create.return_value = created
            app.playbacks.get.return_value = job
            job.public.return_value = created
            def wait(limit):
                self.assertFalse(app.media_lock.locked())
                self.assertIn(limit, (3, 6))
                return False
            job.ready.wait.side_effect = wait
            self.assertEqual(app.dispatch("POST", "/v1/playbacks", {}, {}), created)
            job.ready.wait.assert_not_called()
            self.assertEqual(app.dispatch("POST", "/v1/playbacks", {"wait_ready": "1"}, {}), created)
            job.ready.wait.assert_called_once_with(6)
            job.public.return_value = {"session_id": "j", "status": "ready"}
            self.assertEqual(app.dispatch("GET", "/v1/playbacks", {"wait_ready": "1", "session_id": "j"}, {}),
                             job.public.return_value)
            job.ready.wait.assert_called_with(3)

    def test_distinct_capabilities_for_vod_and_offline_and_unchanged_live_settings(self):
        with tempfile.TemporaryDirectory() as directory:
            app = Application("x" * 24, Path(directory) / "state", "encoder", "probe", client=self.client)
            health = app.dispatch("GET", "/v1/health", {}, {})
            self.assertIs(health["capabilities"]["vod_stream_options"], True)
            self.assertIs(health["capabilities"]["offline_stream_options"], True)
            for options in ({"audio_kbps": 176}, {"frame_rate": 12}):
                with self.subTest(options=options), self.assertRaises(ApiError) as raised:
                    app.dispatch("POST", LIVE_PLAYBACK, {}, {"room_id": 1, **options})
                self.assertEqual(raised.exception.status, 400)

    def test_ready_requires_complete_fixed_fps_sample(self):
        job = self.create(profile="clear", frame_rate=24, audio_kbps=176, native_aspect=True)
        job.claimed = True
        measured = []
        def sample(command, timeout=12):
            if command[0] == "encoder":
                measured.append(command[command.index("-vf") + 1])
                return b""
            return json.dumps({"streams": [{"codec_name": "mjpeg", "width": 240, "height": 480}],
                               "packets": [{"pts_time": str(i / 24), "size": 2000} for i in range(72)]})
        with patch.object(job, "run_small", sample):
            job.prepare()
        state = job.public()
        self.assertEqual((state["status"], state["video_width"], state["video_height"],
                          state["effective_video_fps"]), ("ready", 240, 480, 24))
        self.assertEqual(len(measured), 1)
        self.assertTrue(measured[0].endswith(",fps=24"))
        self.assertEqual(state["diagnostics"]["sample_attempts"][0]["fps"], 24)


if __name__ == "__main__":
    unittest.main()
