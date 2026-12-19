"""Exercise CDNHandler with scripted curl callbacks and no network sockets."""
from collections import deque
import io
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import playback
from bili import TrackSources


PRIMARY = "https://primary.bilivideo.com/movie?sig=syntheticA"
BACKUP = "https://backup.bilivideo.cn:443/movie?sig=syntheticB"
AUDIO = "https://audio.bilivideo.com/audio?sig=syntheticC"
REDIRECT = "https://mirror.bilivideo.com/new?sig=syntheticD"
OTHER = "https://other.bilivideo.cn/alternative?sig=syntheticE"
OTHER_MIRROR = "https://mirror.bilivideo.cn/alternative?sig=syntheticF"
OK = {"status": 206, "body": b"abcd"}
FIRST = {**OK, "range": "bytes 0-3/512"}
OPTIONS = SimpleNamespace(**{key: key for key in (
    "URL", "HTTPHEADER", "FOLLOWLOCATION", "PROXY", "CONNECTTIMEOUT", "TIMEOUT",
    "CONNECTTIMEOUT_MS", "TIMEOUT_MS", "LOW_SPEED_LIMIT", "LOW_SPEED_TIME",
    "MAX_RECV_SPEED_LARGE", "HEADERFUNCTION", "WRITEFUNCTION")})


class CurlFailure(Exception):
    def __init__(self, code):
        self.code = code
        super().__init__(f"simulated transfer failure for {PRIMARY}")


class ScriptedCurl:
    def __init__(self, test):
        self.test = test
        self.opts = {}
        self.closed = False
        test.handles.append(self)

    def impersonate(self, _):
        return 0

    def setopt(self, key, value):
        self.opts[key] = value

    def close(self):
        self.closed = True

    def perform(self):
        test = self.test
        test.urls.append(self.opts["URL"].decode())
        test.starts.append(test.clock)
        if not test.replies:
            raise CurlFailure(7)
        spec = test.replies.popleft()
        test.clock += spec.get("duration", 0)
        if spec.get("stop"):
            test.job.stopped.set()
        if spec.get("stale"):
            test.job.nonce = "changed"
        if "competing_commit" in spec:
            test.job.sources["video"] = spec["competing_commit"]
        if spec.get("fail"):
            raise CurlFailure(spec["fail"])
        status = spec["status"]
        lines = [f"HTTP/1.1 {status} response"]
        if status == 206:
            lines.extend(["Content-Range: " + spec.get("range", "bytes 16-19/256"),
                          "Content-Length: 4", "Content-Encoding: identity"])
        if "location" in spec:
            lines.append("Location: " + spec["location"])
        for line in lines + [""]:
            raw = (line + "\r\n").encode()
            if self.opts["HEADERFUNCTION"](raw) != len(raw):
                raise CurlFailure(23)
        data = spec.get("body", b"")
        if data and self.opts["WRITEFUNCTION"](data) != len(data):
            raise CurlFailure(23)
        if "fail_after" in spec:
            raise CurlFailure(spec["fail_after"])


class CdnBackupTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        client = SimpleNamespace(detail_raw=lambda bv: {"bvid": bv, "cid": 1, "pages": [{"cid": 1, "duration": 12}]})
        self.manager = playback.PlaybackManager(client, "unused", "unused", work.name)
        self.addCleanup(self.manager.stop)
        with patch("playback.threading.Thread.start"):
            self.manager.create({"bvid": "BV13x41117TL"})
        self.job = self.manager.current
        self.job.sources = {"video": [PRIMARY, BACKUP], "audio": [AUDIO]}
        self.clock = 123.0
        self.job.deadline = self.clock + 60
        self.handles, self.urls, self.starts = [], [], []
        self.modules = {
            "curl_cffi": SimpleNamespace(Curl=lambda: ScriptedCurl(self), CurlOpt=OPTIONS),
            "curl_cffi.curl": SimpleNamespace(CURL_WRITEFUNC_ERROR=-1),
            "curl_cffi.requests.impersonate": SimpleNamespace(DEFAULT_CHROME="test"),
        }

    def relay(self, *replies, kind="video", range_header="bytes=16-19", write_error=False, header_error=False):
        self.replies = deque(replies)
        h = playback.CDNHandler.__new__(playback.CDNHandler)
        h.server = SimpleNamespace(job=self.job)
        h.connection = SimpleNamespace(settimeout=lambda _: None)
        h.headers = {"Range": range_header}
        h.path = f"/{self.job.nonce}/{kind}"
        h.statuses, h.output_headers = [], {}
        h.send_error = lambda status, *_: h.statuses.append(status)
        h.send_response = lambda status, *_: h.statuses.append(status)
        h.send_header = lambda k, v: h.output_headers.update({k: v})
        h.end_headers = lambda: None
        if header_error:
            def fail_headers():
                raise BrokenPipeError()
            h.end_headers = fail_headers
        h.wfile = io.BytesIO()
        if write_error:
            def fail(_):
                raise BrokenPipeError()
            h.wfile.write = fail
        with patch.dict(sys.modules, self.modules), \
                patch.object(playback, "time", SimpleNamespace(monotonic=lambda: self.clock)):
            h.do_GET()
        self.assertTrue(all(handle.closed for handle in self.handles))
        for handle in self.handles:
            self.assertEqual(handle.opts["FOLLOWLOCATION"], 0)
            self.assertEqual(handle.opts["PROXY"], b"")
        # All relay slots must be returned, even on early rejection or cancel.
        for _ in range(4):
            self.assertTrue(self.job.relay_slots.acquire(blocking=False))
        for _ in range(4):
            self.job.relay_slots.release()
        log = repr(self.job.report["cdn_requests"])
        self.assertNotIn("sig=", log)
        self.assertNotIn("https://", log)
        return h

    def check_ok(self, h, kind="video"):
        self.assertEqual(h.statuses, [206])
        self.assertEqual(h.wfile.getvalue(), b"abcd")
        self.assertEqual(h.output_headers["Content-Range"], "bytes 16-19/256")
        self.assertEqual(h.output_headers["Content-Length"], "4")
        self.assertEqual(h.output_headers["Content-Type"], kind + "/mp4")
        row = self.job.report["cdn_requests"][-1]
        self.assertEqual(row["received_bytes"], 4)
        self.assertEqual(row["local_status"], 206)
        self.assertIsNone(row["error"])

    def test_disallowed_redirect_uses_backup_and_prefers_it_for_next_range_only_on_same_track(self):
        bad = "https://peer.mcdn.bilivideo.cn:8082/untrusted"
        h = self.relay({"status": 302, "location": bad}, OK)
        self.check_ok(h)
        self.assertEqual(self.urls, [PRIMARY, BACKUP])
        self.assertEqual(self.job.source_bytes, 4)
        self.assertTrue(all(b"Range: bytes=16-19" in c.opts["HTTPHEADER"] for c in self.handles))
        h = self.relay({**OK, "range": "bytes 20-23/256"}, range_header="bytes=20-23")
        self.assertEqual((h.statuses, h.wfile.getvalue()), ([206], b"abcd"))
        self.assertIn(b"Range: bytes=20-23", self.handles[-1].opts["HTTPHEADER"])
        self.check_ok(self.relay(OK, kind="audio"), "audio")
        self.assertEqual(self.urls, [PRIMARY, BACKUP, BACKUP, AUDIO])
        self.assertEqual(self.job.source_bytes, 12)

    def test_redirect_off_domain_is_never_contacted(self):
        h = self.relay({"status": 302, "location": "https://bilivideo.com.untrusted.invalid/file"}, OK)
        self.check_ok(h)
        self.assertEqual(self.urls, [PRIMARY, BACKUP])

    def test_allowed_redirect_reuses_exact_range_and_discards_redirect_body(self):
        h = self.relay({"status": 302, "location": REDIRECT, "body": b"redirect"}, OK)
        self.check_ok(h)
        self.assertEqual(self.urls, [PRIMARY, REDIRECT])
        self.assertEqual(self.job.source_bytes, 4)
        self.assertTrue(all(b"Range: bytes=16-19" in c.opts["HTTPHEADER"] for c in self.handles))

    def test_malformed_content_range_is_rejected_before_backup(self):
        h = self.relay({**OK, "range": "bytes 15-18/256"}, OK)
        self.check_ok(h)
        self.assertEqual(self.urls, [PRIMARY, BACKUP])
        self.assertEqual(self.job.source_bytes, 4)

    def test_transport_failure_can_switch_before_downstream_headers(self):
        self.check_ok(self.relay({"fail": 7}, OK))
        self.assertEqual(self.urls, [PRIMARY, BACKUP])

    def test_all_sources_failed_sends_one_error_and_no_media(self):
        h = self.relay({"status": 502}, {"fail": 7})
        self.assertEqual(self.urls, [PRIMARY, BACKUP])
        self.assertEqual(h.statuses, [502])
        self.assertFalse(h.wfile.getvalue())
        self.assertEqual(self.job.source_bytes, 0)

    def test_four_attempts_include_redirects_and_backups(self):
        self.job.sources["video"].extend(f"https://other{i}.bilivideo.cn/a" for i in range(3))
        h = self.relay({"status": 302, "location": REDIRECT}, *[{"status": 503}] * 5)
        self.assertEqual(self.urls[:2], [PRIMARY, REDIRECT])
        self.assertIn(BACKUP, self.urls)
        self.assertLessEqual(len(self.urls), 4)
        self.assertEqual(h.statuses, [502])

    def test_expired_shared_deadline_cannot_start_backup(self):
        h = self.relay({"status": 302, "location": REDIRECT, "duration": 5},
                       {"duration": 3.2, "fail": 28}, OK)
        self.assertEqual(self.urls, [PRIMARY, REDIRECT])
        self.assertEqual(h.statuses, [502])
        for curl, start in zip(self.handles, self.starts):
            timeout_ms = curl.opts["TIMEOUT_MS"]
            self.assertGreater(timeout_ms, 0)
            self.assertLessEqual(timeout_ms, (8 - (start - self.starts[0])) * 1000)

    def test_shorter_job_deadline_lowers_timeout_of_each_attempt(self):
        self.job.deadline = self.clock + 2.5
        self.check_ok(self.relay({"duration": 2, "fail": 28}, OK))
        self.assertEqual([c.opts["TIMEOUT_MS"] for c in self.handles], [2500, 500])

    def test_access_denied_and_rate_limit_never_trigger_backup(self):
        for status in (401, 403, 412, 429):
            with self.subTest(status=status):
                previous = len(self.urls)
                self.job.sources["video"] = TrackSources([(PRIMARY, BACKUP), (OTHER,)])
                h = self.relay({"status": status}, FIRST, range_header="bytes=0-3")
                self.assertEqual(self.urls[previous:], [PRIMARY])
                self.assertEqual(h.statuses, [502])
                self.assertEqual(h.wfile.getvalue(), b"")

    def test_first_range_can_fall_back_to_another_encoding_and_pin_its_mirrors(self):
        self.job.sources["video"] = TrackSources([(PRIMARY, BACKUP), (OTHER, OTHER_MIRROR)])
        h = self.relay({"status": 302, "location": "https://peer.bilivideo.cn:8082/file"},
                       {"status": 503}, FIRST, range_header="bytes=0-3")
        self.assertEqual(self.urls, [PRIMARY, BACKUP, OTHER])
        self.assertEqual(h.statuses, [206])
        self.assertEqual(h.wfile.getvalue(), b"abcd")
        self.assertEqual(h.output_headers["Content-Range"], "bytes 0-3/512")
        self.assertEqual(list(self.job.sources["video"]), [OTHER, OTHER_MIRROR])
        self.assertFalse(getattr(self.job.sources["video"], "alternatives", ()))
        self.assertEqual(self.job.sources["audio"], [AUDIO])
        h = self.relay({"fail": 7}, {**OK, "range": "bytes 4-7/512"}, range_header="bytes=4-7")
        self.assertEqual(self.urls[-2:], [OTHER, OTHER_MIRROR])
        self.assertEqual(h.statuses, [206])
        self.assertEqual(h.wfile.getvalue(), b"abcd")

    def test_nonzero_range_cannot_switch_encoding_even_before_the_first_commit(self):
        self.job.sources["video"] = TrackSources([(PRIMARY, BACKUP), (OTHER,)])
        h = self.relay({"fail": 7}, {"status": 503}, OK)
        self.assertEqual(self.urls, [PRIMARY, BACKUP])
        self.assertEqual(h.statuses, [502])
        self.assertFalse(h.wfile.getvalue())

    def test_audio_fallback_is_independent_and_a_fresh_byte_zero_request_stays_pinned(self):
        video = self.job.sources["video"]
        self.job.sources["audio"] = TrackSources([(AUDIO,), (OTHER,)])
        h = self.relay({"fail": 7}, FIRST, kind="audio", range_header="bytes=0-3")
        self.assertEqual(h.statuses, [206])
        self.assertEqual(h.output_headers["Content-Type"], "audio/mp4")
        self.assertIs(self.job.sources["video"], video)
        h = self.relay({"status": 502}, FIRST, kind="audio", range_header="bytes=0-3")
        self.assertEqual(self.urls, [AUDIO, OTHER, OTHER])
        self.assertEqual(h.statuses, [502])

    def test_concurrent_range_committed_other_encoding_blocks_stale_206(self):
        self.job.sources["video"] = TrackSources([(PRIMARY,), (OTHER,)])
        h = self.relay({**FIRST, "competing_commit": [OTHER]}, FIRST, range_header="bytes=0-3")
        self.assertEqual(self.urls, [PRIMARY])
        self.assertEqual(h.statuses, [502])
        self.assertEqual(self.job.sources["video"], [OTHER])
        self.assertFalse(h.wfile.getvalue())

    def test_header_write_failure_cannot_roll_forward_to_another_encoding(self):
        self.job.sources["video"] = TrackSources([(PRIMARY, BACKUP), (OTHER,)])
        h = self.relay(FIRST, FIRST, range_header="bytes=0-3", header_error=True)
        self.assertEqual(self.urls, [PRIMARY])
        self.assertEqual(h.statuses, [206])
        self.assertFalse(getattr(self.job.sources["video"], "alternatives", ()))
        self.assertFalse(h.wfile.getvalue())

    def test_stale_generation_stops_before_retry(self):
        h = self.relay({"stale": True, "fail": 7}, OK)
        self.assertEqual(self.urls, [PRIMARY])
        self.assertNotIn(206, h.statuses)
        self.assertTrue(self.job.report["cdn_requests"][-1]["cancelled"])

    def test_cancelled_primary_cannot_start_another_url(self):
        h = self.relay({"stop": True, "status": 302, "location": REDIRECT}, OK)
        self.assertEqual(self.urls, [PRIMARY])
        self.assertNotIn(206, h.statuses)
        self.assertEqual(self.job.source_bytes, 0)
        self.assertTrue(self.job.report["cdn_requests"][-1]["cancelled"])

    def test_no_retry_after_206_even_if_first_body_callback_never_arrives(self):
        h = self.relay({"status": 206, "fail_after": 28}, OK)
        self.assertEqual(h.statuses, [206])
        self.assertEqual(self.urls, [PRIMARY])
        self.assertFalse(h.wfile.getvalue())
        self.assertEqual(self.job.source_bytes, 0)

    def test_partial_206_body_is_never_spliced_with_backup(self):
        h = self.relay({"status": 206, "body": b"ab", "fail_after": 18}, OK)
        self.assertEqual(h.statuses, [206])
        self.assertEqual(self.urls, [PRIMARY])
        self.assertEqual(h.wfile.getvalue(), b"ab")
        self.assertEqual(self.job.source_bytes, 2)
        self.assertTrue(h.close_connection)

    def test_no_retry_after_broken_downstream_pipe(self):
        h = self.relay(OK, OK, write_error=True)
        self.assertEqual(h.statuses, [206])
        self.assertEqual(self.urls, [PRIMARY])
        self.assertFalse(h.wfile.getvalue())

    def test_pre_cancelled_and_invalid_ranges_never_contact_upstream(self):
        self.relay(OK, range_header="bytes=21-20")
        self.job.stopped.set()
        self.assertEqual(self.relay(OK).statuses, [410])
        self.assertFalse(self.urls)


if __name__ == "__main__":
    unittest.main(verbosity=2)
