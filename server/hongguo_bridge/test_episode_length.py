"""Exercise the actual preparation worker with synthetic, local metadata."""
from pathlib import Path
from types import SimpleNamespace
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import gateway as hg
finally:
    sys.path.pop(0)

UID = "9100000000000000001"
SID = "7100000000000000001"


class LongEpisodeTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        cfg = SimpleNamespace(state=Path(work.name), library=None,
                              ffmpeg="unused", ffprobe="unused", stock=True)
        self.app = hg.Gateway(cfg)
        self.addCleanup(self.app.close)
        self.app.known[UID] = dict(id=UID, series_id=SID, number=6, playable=True)

    def encode(self, duration, *, width=1080, height=1920, fail=None):
        info = SimpleNamespace(duration_ms=duration, width=width, height=height)
        job = hg.vod.Clip(self.app.directory, UID, "standard")
        with patch.object(self.app.source, "download", side_effect=fail), \
             patch.object(hg.vod, "probe_video", return_value=info), \
             patch.object(hg.vod, "output_size", return_value=(240,426)), \
             patch.object(hg.vod, "stream_flv", return_value=(b"x"*64 for _ in range(2))):
            self.app._encode(job)
        self.assertTrue(job.end and job.ready.is_set())
        return job

    def test_long_episode_and_douyin_limits_are_independent(self):
        self.assertEqual(hg.vod.Gateway.max_duration_ms, 181000)
        self.assertEqual(hg.vod.Gateway.max_encoded_bytes, 48<<20)
        self.assertEqual(hg.Gateway.max_encoded_bytes, 192<<20)
        for ms in (181000,181001,300000,600000):
            with self.subTest(ms=ms):
                job = self.encode(ms)
                self.assertEqual(job.meta["status"], "ready")
                self.assertEqual(job.meta["ms"], ms)
                self.assertEqual(job.written, 128)
        self.assertEqual(self.encode(600001).meta["error"], "too_long")

    def test_duration_resolution_and_size_are_distinct_and_leave_no_partial_file(self):
        self.assertEqual(self.encode(12000,width=3840,height=2160).meta["error"],"too_many_pixels")
        self.assertEqual(self.encode(0,fail=hg.SourceError("too_large")).meta["error"],"source_too_large")
        self.app.max_encoded_bytes=100
        job=self.encode(12000)
        self.assertEqual(job.meta["error"], "encoded_too_large")
        self.assertFalse(job.path.exists())

    def test_keep_active_prefetched_and_demanded_jobs_when_eviction_is_needed(self):
        self.app.max_encoded_bytes=100
        self.app.cache_budget=301
        def clip(number,size,active=False):
            key = str(int(UID)+number),"standard"
            job = hg.vod.Clip(self.app.directory,*key)
            job.path.write_bytes(b"f"*size)
            job.written,job.end = size,not active
            self.app.jobs[key] = job
            return key
        reading=clip(1,50)
        self.app.jobs[reading].readers=1
        active=clip(2,1,True)
        demanded=clip(3,50)
        self.app.demand.add(demanded)
        old=clip(4,60)
        last=clip(5,1)
        with self.app.lock, patch.object(self.app.work, "submit") as submit:
            self.assertIsNotNone(self.app._start(UID,"standard"))
            self.assertNotIn(old,self.app.jobs)
            self.assertTrue(all(k in self.app.jobs for k in (reading,active,demanded,last)))
            self.assertIsNone(self.app._start(str(int(UID)+6),"standard"))
            self.assertEqual(submit.call_count,1)
        self.assertTrue(all(k in self.app.jobs for k in (reading,active,demanded)))


if __name__ == "__main__":
    unittest.main()
