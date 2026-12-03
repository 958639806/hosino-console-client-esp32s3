"""Test negotiated frame geometry and compatibility with padded clients."""

import json
import tempfile
import unittest
from unittest.mock import patch

from test_backend import FakeClient
from common import ApiError
from playback import PlaybackManager


class NativeAspectTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        client = FakeClient()
        client.sources = lambda *_: {"video": [], "audio": []}
        self.manager = PlaybackManager(client, "ffmpeg", "ffprobe", self.temp.name)
        self.addCleanup(self.manager.stop)

    def create(self, **body):
        with patch("playback.threading.Thread.start", lambda _: None):
            state = self.manager.create({"bvid": "BV13x41117TL", "profile": "clear", "video_kbps": 800, **body})
        self.assertNotIn("video_width", state)
        job = self.manager.current
        job.claimed = True
        return job

    def test_boolean_validation(self):
        for value in (0, 1, "true", None, [], {}):
            with self.subTest(value=value), self.assertRaises(ApiError):
                self.create(native_aspect=value)
        self.assertIsNone(self.manager.current)

    def test_profile_bounds_and_square_pixels(self):
        job = self.create(profile="standard", native_aspect=True)
        for invalid in ({"width": 181, "height": 320}, {"width": 180, "height": 322},
                        {"width": 200, "height": 200}, {"width": "180", "height": 320},
                        {"width": True, "height": 320}, {"width": 0, "height": 320},
                        {"codec_name": "h264"}, {"sample_aspect_ratio": "4:3"}):
            stream = {"codec_name": "mjpeg", "width": 180, "height": 320, "sample_aspect_ratio": "1:1", **invalid}
            with self.subTest(invalid=invalid), patch.object(job, "run_small", return_value=json.dumps({"streams": [stream]})):
                with self.assertRaises(ApiError) as raised:
                    job.probe_sample("synthetic.flv", timeout=1)
                self.assertEqual(raised.exception.code, "sample_geometry")
                self.assertIsNone(job.video_geometry)

    def test_geometry_cannot_change_after_probe(self):
        job = self.create(native_aspect=True)
        job.video_geometry = (270, 480)
        changed = {"streams": [{"codec_name": "mjpeg", "width": 268, "height": 480}]}
        with patch.object(job, "run_small", return_value=json.dumps(changed)), self.assertRaises(ApiError):
            job.probe_sample("synthetic.flv", timeout=1)
        self.assertEqual(job.video_geometry, (270, 480))

    def test_change_is_opt_in(self):
        job = self.create()
        self.assertIn("pad=480:270:", job.video_command(8)[1])
        with patch.object(job, "run_small", return_value='{"packets": [{}]}') as small:
            self.assertEqual(job.probe_sample("synthetic.flv", timeout=1), [{}])
        self.assertNotIn("-show_streams", small.call_args.args[0])
        self.assertNotIn("video_width", job.public())

    def test_prepare_reports_portrait_shape_and_reuses_it(self):
        job = self.create(native_aspect=True)
        filters = []

        def run_small(command, timeout=12):
            if command[0] == "ffmpeg":
                filters.append(command[command.index("-vf") + 1])
                return b""
            self.assertIn("-show_streams", command)
            self.assertIn("-show_packets", command)
            size = 7500 if len(filters) == 1 else 5000
            return json.dumps({"packets": [{"pts_time": str(index / 15), "size": size} for index in range(45)],
                               "streams": [{"codec_name": "mjpeg", "width": 270, "height": 480,
                                            "sample_aspect_ratio": "1:1"}]}).encode()

        with patch.object(job, "run_small", run_small):
            job.prepare()
        state = job.public()
        self.assertEqual(state["status"], "ready")
        self.assertEqual((state["video_width"], state["video_height"]), (270, 480))
        self.assertLessEqual(state["sample_video_kbps"], 800)
        self.assertIn("if(gte(dar,1),480,270)", filters[0])
        self.assertEqual(filters[1], "scale=270:480:flags=bilinear:reset_sar=1,fps=15")
        self.assertEqual(job.video_command(state["selected_quality"])[1], filters[1])


if __name__ == "__main__":
    unittest.main()
