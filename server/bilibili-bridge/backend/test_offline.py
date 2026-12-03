"""Regression coverage for prepared AVI publication and repeated download requests."""
from contextlib import redirect_stdout
import hashlib
from http.client import HTTPConnection
from io import BytesIO, StringIO
from pathlib import Path
from types import SimpleNamespace
import struct
import tempfile
import threading
import unittest
from unittest.mock import Mock, patch

from bridge import Application, BridgeServer, Handler as BridgeHandler
from common import ApiError
from offline import OfflineManager, OfflineJob, TRANSFER_SOCKET_TIMEOUT, indexed_avi
from playback import CDNHandler


def avi_chunk(tag, contents):
    return struct.pack("<4sI", tag, len(contents)) + contents + b"\x00" * (len(contents) % 2)


def sample_avi():
    return avi_chunk(b"RIFF", b"AVI " + avi_chunk(b"LIST", b"hdrl")
                     + avi_chunk(b"LIST", b"movi" + avi_chunk(b"00dc", b"hello"))
                     + avi_chunk(b"idx1", bytes(16)))


class Handler:
    def __init__(self):
        self.stream_started = False
        self.headers = {}
        self.wfile = BytesIO()
        self.connection = self

    def settimeout(self, timeout):
        self.timeout = timeout

    def send_response(self, status):
        self.status = status

    def send_header(self, key, value):
        self.headers[key] = value

    def end_headers(self):
        pass


class OfflineTests(unittest.TestCase):
    body = {"bvid": "BV13x41117TL", "cid": 7, "profile": "clear", "video_kbps": 800}

    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.manager = OfflineManager(object(), "ffmpeg", "ffprobe", self.directory.name)
        self.addCleanup(self.directory.cleanup)
        self.addCleanup(self.manager.stop)

    def test_index_must_follow_complete_riff(self):
        data = sample_avi()
        path = Path(self.directory.name) / "test.avi"
        path.write_bytes(data)
        self.assertTrue(indexed_avi(path, len(data)))
        for invalid in (data[:-1], b"RIFX" + data[4:], data.replace(b"idx1", b"junk")):
            with self.subTest(invalid=invalid[-20:]):
                path.write_bytes(invalid)
                self.assertFalse(indexed_avi(path, len(invalid)))

    def test_busy_offline_relay_waits_for_previous_range_within_job_deadline(self):
        job = OfflineJob(self.manager, self.body["bvid"], self.body["cid"], "clear", 800)
        self.addCleanup(job.directory.cleanup)
        job.sources = {"video": []}
        job.relay_slots = Mock()
        job.relay_slots.acquire.return_value = False
        handler = Mock(path=f"/{job.nonce}/video", server=SimpleNamespace(job=job))
        with patch("playback.time.monotonic", return_value=100):
            for deadline, expected_wait in ((150, 9), (103, 3)):
                with self.subTest(deadline=deadline):
                    job.deadline = deadline
                    CDNHandler.do_GET(handler)
                    job.relay_slots.acquire.assert_called_with(timeout=expected_wait)
                    handler.send_error.assert_called_with(503)

    def test_duplicate_create_and_cancel_during_prepare(self):
        started = threading.Event()

        def prepare(job):
            started.set()
            job.stopped.wait(2)
            job.done.set()
            job.manager.finished(job)

        with patch.object(OfflineJob, "prepare", prepare):
            result = self.manager.dispatch("POST", "/v1/offline", {}, self.body)
            self.assertTrue(started.wait(1))
            job = self.manager.job
            directory = job.path.parent
            status_path = "/v1/offline/" + result["id"]
            self.assertEqual(self.manager.create(self.body)["id"], result["id"])
            self.assertEqual(self.manager.create({**self.body, "frame_rate": 15, "audio_kbps": 353})["id"], result["id"])
            self.assertEqual((result["frame_rate"], result["audio_kbps"], result["audio_sample_rate"]), (15, 353, 22050))
            for changes in ({"cid": 8}, {"frame_rate": 20}, {"audio_kbps": 706}):
                with self.subTest(changes=changes), self.assertRaises(ApiError) as busy:
                    self.manager.create({**self.body, **changes})
                self.assertEqual(busy.exception.code, "offline_busy")
            with self.assertRaises(ApiError) as early:
                self.manager.stream(status_path + "/file", Handler())
            self.assertEqual(early.exception.code, "offline_not_ready")
            self.assertEqual(self.manager.dispatch("DELETE", status_path, {}, {}), {"stopped": True})
            self.assertTrue(job.done.wait(1))
            self.manager.stop()
            self.assertFalse(directory.exists())

    def test_file_is_exact_and_deleted_after_release(self):
        data = sample_avi()
        job = self.manager.job = OfflineJob(self.manager, self.body["bvid"], 7, "clear", 800)
        job.path.write_bytes(data)
        job.file_bytes, job.status = len(data), "ready"
        job.done.set()
        handler = Handler()
        file_path = job.public()["file_path"]
        self.manager.stream(file_path, handler)
        self.assertTrue(handler.stream_started)
        self.assertEqual(handler.status, 200)
        self.assertEqual(handler.headers["Content-Length"], str(len(data)))
        self.assertEqual(handler.headers["Accept-Ranges"], "bytes")
        self.assertEqual(handler.headers["Cache-Control"], "no-store")
        self.assertEqual(handler.wfile.getvalue(), data)
        self.assertEqual(handler.timeout, TRANSFER_SOCKET_TIMEOUT)
        self.manager.dispatch("DELETE", file_path.removesuffix("/file"), {}, {})
        self.assertFalse(job.path.exists())
        with self.assertRaises(ApiError):
            self.manager.stream(file_path, Handler())

    def ready_file(self, media):
        job = self.manager.job = OfflineJob(self.manager, self.body["bvid"], 7, "clear", 800)
        job.path.write_bytes(media)
        job.file_bytes, job.status = len(media), "ready"
        job.done.set()
        return job, job.public()["file_path"]

    def test_http_range_preserves_auth_and_reassembles_exact_file(self):
        media = sample_avi()
        _, file_path = self.ready_file(media)
        token = "offline-test-loopback-token-123456"
        app = Application(token, Path(self.directory.name) / "app", "ffmpeg", "ffprobe", True, object())
        app.offline = self.manager
        server = BridgeServer(("127.0.0.1", 0), BridgeHandler, app)
        thread = threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.05})
        thread.start()

        def get(headers):
            connection = HTTPConnection("127.0.0.1", server.server_port, timeout=3)
            try:
                connection.request("GET", file_path, headers=headers)
                response = connection.getresponse()
                return response.status, dict(response.getheaders()), response.read()
            finally:
                connection.close()

        try:
            start = 18
            base = {"Range": f"bytes={start}-"}
            self.assertEqual(get(base)[0], 401)
            self.assertEqual(get({**base, "Authorization": "Bearer " + token})[0], 403)
            status, headers, rest = get({**base, "Authorization": "Bearer " + token, "X-Forwarded-Proto": "https"})
            self.assertEqual(status, 206)
            self.assertEqual(headers["Content-Range"], f"bytes {start}-{len(media) - 1}/{len(media)}")
            self.assertEqual(headers["Content-Length"], str(len(media) - start))
            self.assertEqual(hashlib.sha256(media[:start] + rest).digest(), hashlib.sha256(media).digest())
        finally:
            server.shutdown()
            server.server_close()
            thread.join()

    def test_invalid_and_unsatisfiable_ranges_have_empty_416(self):
        media = sample_avi()
        _, route = self.ready_file(media)
        for invalid in (("bytes=0-10",), ("bytes=0-,14-",), ("bytes=-100",), ("items=10-",), ("",),
                        ("bytes=0-", "bytes=1-"), (f"bytes={len(media)}-",), ("bytes=10000000000000000000-",)):
            with self.subTest(range=invalid):
                handler = Handler()
                self.manager.stream(route, handler, invalid)
                self.assertEqual(handler.status, 416)
                self.assertEqual(handler.headers["Content-Range"], f"bytes */{len(media)}")
                self.assertEqual(handler.headers["Content-Length"], "0")
                self.assertEqual(handler.wfile.getvalue(), b"")

    def test_disconnect_leaves_file_for_a_serial_resume_and_logs_only_counts(self):
        media = bytes(150_000)
        job, route = self.ready_file(media)
        handler = Handler()
        original_write = handler.wfile.write

        def broken_after_one_chunk(data):
            if handler.wfile.tell():
                raise BrokenPipeError("sensitive transport text for test")
            with self.assertRaises(ApiError) as busy:
                self.manager.stream(route, Handler(), ("bytes=1-",))
            self.assertEqual(busy.exception.code, "offline_busy")
            return original_write(data)

        handler.wfile.write = broken_after_one_chunk
        output = StringIO()
        with redirect_stdout(output):
            self.manager.stream(route, handler)
        self.assertIn("reason=peer_closed offset=0 sent=65536 total=150000", output.getvalue())
        self.assertNotIn("sensitive", output.getvalue())
        self.assertNotIn(job.identifier, output.getvalue())
        self.assertFalse(job.serving)
        self.assertTrue(job.path.exists())
        received = Handler()
        self.manager.stream(route, received, ("bytes=65536-",))
        self.assertEqual(handler.wfile.getvalue() + received.wfile.getvalue(), media)

    def test_cancel_cuts_the_transfer_and_removes_prepared_file(self):
        job, route = self.ready_file(bytes(150_000))
        handler = Handler()
        original_write = handler.wfile.write

        def cancel(data):
            self.manager.stop()
            return original_write(data)

        handler.wfile.write = cancel
        output = StringIO()
        with redirect_stdout(output):
            self.manager.stream(route, handler)
        self.assertIn("reason=cancelled offset=0 sent=65536 total=150000", output.getvalue())
        self.assertFalse(job.path.exists())

    def test_profile_or_remote_path_rejected(self):
        for patch_data in ({"source_url": "http://127.0.0.1"}, {"profile": []},
                           {"video_kbps": True}, {"cid": "../../33"}, {"frame_rate": 60}, {"audio_kbps": 128},
                           {"frame_rate": "24"}, {"audio_kbps": 353.0}, {"frame_rate": None}, {"audio_kbps": True}):
            with self.subTest(patch_data=patch_data), self.assertRaises(ApiError):
                self.manager.create({**self.body, **patch_data})

    def test_new_settings_replace_ready_file_and_reach_encoder(self):
        old, _ = self.ready_file(sample_avi())
        with patch.object(OfflineJob, "prepare", lambda job: job.done.set()):
            result = self.manager.create({**self.body, "profile": "standard", "frame_rate": 24, "audio_kbps": 176})
            job = self.manager.job
            self.assertTrue(job.done.wait(1))
            self.assertNotEqual(old.identifier, result["id"])
            self.assertFalse(old.path.exists())
            self.assertEqual((result["profile"], result["video_kbps"], result["frame_rate"], result["audio_sample_rate"]),
                             ("standard", 800, 24, 11025))
            command = job.encode_command("video", "audio", "progress")
            self.assertIn("320", command[command.index("-vf") + 1])
            self.assertTrue(command[command.index("-vf") + 1].endswith(",fps=24"))
            self.assertEqual(command[command.index("-ar") + 1], "11025")


if __name__ == "__main__":
    unittest.main()
