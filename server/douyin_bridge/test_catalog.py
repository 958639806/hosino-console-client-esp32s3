"""Offline checks for catalogue parsing and bounded two-origin media downloads."""
from concurrent.futures import ThreadPoolExecutor
from http.client import IncompleteRead
import io
import json
from pathlib import Path
import tempfile
import threading
import unittest
from unittest import mock

if __package__:
    from . import catalog
else:
    import catalog


UID = "1000000000000000001"
MAIN = "https://v1.douyinvod.com/media/first.mp4"
BACKUP = "https://v2.douyinvod.com:443/media/second.mp4"
THIRD = "https://v3.douyinvod.com/media/third.mp4"
MP4 = b"\0\0\0\x18ftypisom" + bytes(2048)


def source(url=MAIN, backups=None, **options):
    meta = dict(vwidth=540, vheight=960, vtype="mp4", codec_type="h264", size=len(MP4))
    meta.update(options)
    return {"main_url":url, "backup_url":backups or [], "video_meta":meta}


def page(*entries, duration=18.5):
    model = dict(video_id="clip1", status=10, media_type="video", video_duration=duration,
                 video_list=entries)
    row = dict(gid=UID, video_id="clip1", media_user={"screen_name":"作者"}, title="短片",
               digg_count=123, video_model=json.dumps(model))
    data = {"data":{"storeState":{"detail":{"videoData":{"result":row}}}}}
    return "<script>window._SSR_DATA = " + json.dumps(data) + ";</script>"


class PublicSources(unittest.TestCase):
    def test_only_official_candidates_are_accepted(self):
        for bad in ("http://v1.douyinvod.com/x", "https://notdouyinvod.com/x",
                    "https://v1.douyinvod.com.invalid/x", "https://a@v1.douyinvod.com/x",
                    "https://v1.douyinvod.com:444/x", "https://v1.douyinvod.com:abc/x",
                    "https://[invalid", MAIN + "\n", MAIN + "\\x", MAIN + " " + BACKUP,
                    MAIN + "a"*8192, None, 7):
            with self.subTest(candidate_type=type(bad).__name__):
                with self.assertRaisesRegex(catalog.NotPlayable,"no_source"):
                    catalog.parse(page(source(bad,[bad])), UID)
                item, urls, _ = catalog.parse(page(source(bad,[bad,BACKUP])),UID)
                self.assertEqual(urls,[BACKUP])
                self.assertEqual(item,dict(id=UID, author="作者", title="短片", ms=18500, likes="123"))

    def test_source_order_deduplication_and_format_limits(self):
        alternatives = [source(MAIN,[BACKUP,MAIN,THIRD]), source(MAIN, BACKUP),
                        source(THIRD,size=1030,vwidth=180)]
        _,urls,_ = catalog.parse(page(*alternatives),UID)
        self.assertEqual(urls,[MAIN,BACKUP,THIRD])
        for changes in (dict(vwidth=0), dict(vheight=True), dict(codec_type="hevc"), dict(vtype="webm"),
                        dict(vwidth=3000,vheight=2000),dict(size=catalog.MAX_SOURCE+1)):
            with self.subTest(changes=changes):
                with self.assertRaisesRegex(catalog.NotPlayable,"no_source"):
                    catalog.parse(page(source(**changes)),UID)
        with self.assertRaisesRegex(catalog.NotPlayable,"too_long"):
            catalog.parse(page(source(),duration=180.1),UID)


class Response(io.BytesIO):
    """A controllable response with explicit close/read observations."""
    def __init__(self, body=MP4, length="auto", *, before=None):
        super().__init__(body)
        self.headers = {} if length is None else {"Content-Length":str(len(body) if length=="auto" else length)}
        self.before = before
        self.reads = []
        self.finished = threading.Event()
        self.close_count = 0

    def read(self, n=-1):
        self.reads.append(n)
        if self.before is not None:
            self.before(len(self.reads))
        return super().read(n)

    def close(self):
        self.close_count += 1
        super().close()
        self.finished.set()


class DownloadRace(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.target = Path(tmp.name) / "source.mp4"
        self.cancel = threading.Event()
        # Only the HTTP boundary is replaced. No external sockets can open.
        self.catalog = catalog.Catalog.__new__(catalog.Catalog)
        self.routes = {}
        self.catalog.get = mock.Mock(side_effect=lambda url,referer: self.routes[url])

    def pull(self,*urls):
        self.catalog.download(UID,urls,self.target,self.cancel)

    def closed(self,*responses):
        for response in responses:
            self.assertTrue(response.finished.wait(2),"download worker did not release its response")
            self.assertTrue(response.closed)
            self.assertEqual(response.close_count,1)

    def test_first_usable_response_wins_in_either_order(self):
        for winner,loser in ((MAIN,BACKUP),(BACKUP,MAIN)):
            with self.subTest(winner=winner):
                race = threading.Barrier(2)
                release = threading.Event()
                def slow(read):
                    if read == 1:
                        race.wait(2)
                        release.wait(3)
                def fast(read):
                    if read == 1:
                        race.wait(2)
                self.routes = {winner:Response(MP4+b"winner",before=fast),
                               loser:Response(MP4+b"loser",before=slow)}
                try:
                    with ThreadPoolExecutor(max_workers=1) as pool:
                        task = pool.submit(self.pull,MAIN,BACKUP)
                        try:
                            task.result(timeout=2)
                            self.assertEqual(self.target.read_bytes(),MP4+b"winner")
                        finally:
                            release.set()
                finally:
                    release.set()
                self.closed(*self.routes.values())
                self.assertEqual(self.routes[loser].reads,[64])
                self.assertEqual(self.routes[winner].reads[0],64)

    def test_invalid_primary_does_not_beat_valid_backup(self):
        for bad in (Response(b"<html>"+bytes(2048)), Response(length="unknown"), Response(length=500),
                    Response(length=catalog.MAX_SOURCE+1)):
            with self.subTest(reason=bad.headers):
                def second(read):
                    if read==1:
                        bad.finished.wait(2)
                valid = Response(MP4+b"OK",before=second)
                self.routes = {MAIN:bad,BACKUP:valid}
                self.pull(MAIN,BACKUP)
                self.closed(bad,valid)
                self.assertEqual(self.target.read_bytes(),MP4+b"OK")
                self.assertEqual(len(bad.reads),1)

    def test_bad_content_length_and_truncated_response_do_not_succeed(self):
        def broken(read):
            if read==2:
                raise IncompleteRead(b"partial")
        for bad in (Response(length=len(MP4)+10),Response(MP4[:600]),Response(length="-1"),
                    Response(MP4[:6],length=None),Response(before=broken)):
            with self.subTest(length=bad.headers):
                self.routes = {MAIN:bad}
                with self.assertRaises(catalog.NotPlayable):
                    self.pull(MAIN)
                self.closed(bad)

    def test_second_pair_replaces_failed_short_read(self):
        bad = Response(b"not an MP4")
        bad_other = Response(b"invalid")
        good = Response(MP4+b"backup",length=None)
        self.routes = {MAIN:bad, BACKUP:bad_other, THIRD:good}
        self.pull(MAIN,BACKUP,THIRD)
        self.assertEqual(self.target.read_bytes(),MP4+b"backup")
        self.closed(bad,bad_other,good)

    def test_partial_primary_retries_other_member_of_pair(self):
        race = threading.Barrier(2)
        def lead(n):
            if n == 1:
                race.wait(2)
        def lost(n):
            if n == 1:
                race.wait(2)
                first.finished.wait(2)
        first = Response(MP4+b"truncated",length=9000,before=lead)
        slow = Response(MP4+b"lost",before=lost)
        retry = Response(MP4+b"retried")
        backups = iter([slow,retry])
        self.catalog.get.side_effect = lambda url,ref: first if url==MAIN else next(backups)
        self.pull(MAIN,BACKUP)
        self.closed(first,slow,retry)
        self.assertEqual(self.target.read_bytes(),MP4+b"retried")
        self.assertEqual(slow.reads,[64])
        self.assertEqual(self.catalog.get.call_count,3)

    def test_cancellation_while_receiving_data_stops_subsequent_requests(self):
        def cancel(read):
            if read==2:
                self.cancel.set()
        response = Response(MP4+bytes(100000),before=cancel)
        self.routes={MAIN:response}
        with self.assertRaises(catalog.NotPlayable):
            self.pull(MAIN)
        self.closed(response)
        self.assertLess(self.target.stat().st_size,len(MP4))
        self.assertEqual(self.catalog.get.call_count,1)
        with self.assertRaises(catalog.NotPlayable):
            self.pull(THIRD)
        self.assertEqual(self.catalog.get.call_count,1)

    def test_cancel_during_both_headers_closes_every_response(self):
        active = threading.Barrier(3)
        release = threading.Event()
        def wait_for_cancel(read):
            if read==1:
                active.wait(2)
                release.wait(2)
        self.routes = {url:Response(before=wait_for_cancel) for url in (MAIN,BACKUP)}
        with ThreadPoolExecutor(max_workers=1) as pool:
            task = pool.submit(self.pull, MAIN, BACKUP)
            try:
                active.wait(2)
                self.cancel.set()
                with self.assertRaises(catalog.NotPlayable):
                    task.result(timeout=1)
            finally:
                release.set()
        self.closed(*self.routes.values())
        self.assertFalse(self.target.exists())
        self.assertTrue(all(r.reads == [64] for r in self.routes.values()))


if __name__ == "__main__":
    unittest.main()
