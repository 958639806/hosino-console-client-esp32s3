"""Local-only tests for the optional free-episode player and its ticket lifecycle."""
from concurrent.futures import ThreadPoolExecutor
import io
import json
from pathlib import Path
import os
import sys
import tempfile
import threading
import unittest
from unittest.mock import Mock, patch
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import mobile as m
    import watch_player as w
    import install_hg_web as install
finally:
    sys.path.pop(0)

SID = "7100000000000000001"
SOURCE = b"\0\0\0\x18ftypisom" + bytes(range(128)) * 1200


def eid(n):
    return str(7200000000000000000 + n)


def index(*, missing=None):
    return {"series_id": SID, "status": "ready", "title": "Fixture", "total": 106,
            "items": [dict(number=n, episode_id=eid(n), playable=n!=missing) for n in (6,7,30,106)]}


def item(n=6):
    return m.Entry(n,eid(n),True)


def success(n=6):
    return dict(series_id=SID, episode_id=eid(n), number=n, seconds=70, bytes=len(SOURCE),status="ready")


def video():
    return {"format":{"format_name":"mov,mp4,m4a","duration":"70.05"},
            "streams":[dict(codec_type="video",codec_name="vvc",codec_tag_string="vvc1",width=1280,height=720),
                       dict(codec_type="audio",codec_name="aac",codec_tag_string="mp4a")]}


class WatchPlayerTest(unittest.TestCase):
    def setUp(self):
        offline=patch("socket.socket.connect",side_effect=AssertionError("unexpected network access"))
        spy=offline.start()
        self.addCleanup(offline.stop)
        self.addCleanup(spy.assert_not_called)
        tmp=tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root=Path(tmp.name)
        self.now=1234.
        self.clock=lambda:self.now
        self.media=Mock()
        self.invoke=Mock(return_value=index())
        self.provider=m.MobileSource(self.invoke,clock=self.clock,player=self.media)
        self.addCleanup(self.provider.invalidate)
        self.media.select.side_effect=lambda sid,ep,revoked:w.Clip(io.BytesIO(SOURCE),len(SOURCE),70)

    def player(self):
        folder=self.root/"player"
        folder.mkdir(exist_ok=True)
        with patch.object(w.Player,"_verify"):
            return w.Player(folder,self.root/"state",sys.executable,"ffprobe",monotonic=self.clock)

    def test_only_verified_mobile_record_can_request_the_player(self):
        self.assertEqual(self.provider.lookup(SID,item()).status,"unavailable")
        self.invoke.return_value=index(missing=7)
        self.provider.index(SID)
        self.assertEqual(self.provider.lookup(SID,m.Entry(7,eid(7),False)).status,"restricted")
        self.assertEqual(self.provider.lookup(SID,item(7)).status,"unavailable")
        self.assertEqual(self.provider.lookup(SID,m.Entry(6,eid(7),True)).status,"unavailable")
        self.assertIsNone(self.provider.peek(SID,item()))
        self.media.select.assert_not_called()

    def test_selected_once_across_parallel_requests_scoped_to_one_episode(self):
        self.provider.index(SID)
        with ThreadPoolExecutor(max_workers=4) as pool:
            checks=list(pool.map(lambda i:self.provider.lookup(SID,item()),range(9)))
        self.assertEqual(len(set(x.ticket for x in checks)),1)
        self.assertTrue(checks[0].ticket.startswith("96"))
        self.assertEqual(checks[0].url,"")
        self.assertEqual(self.media.select.call_count,1)
        self.assertEqual(self.invoke.call_count,1)
        self.assertIsNone(self.provider.peek(SID,item(7)))
        dest=self.root/"video.mp4"
        self.provider.download(checks[0].ticket,dest)
        self.assertEqual(dest.read_bytes(),SOURCE)
        self.provider.download(checks[0].ticket,dest)
        self.assertEqual(dest.read_bytes(),SOURCE)

    def test_generation_change_during_staging_closes_output(self):
        self.provider.index(SID)
        clip=w.Clip(io.BytesIO(SOURCE),len(SOURCE),70)
        def select(sid,chosen,cancel):
            self.provider.invalidate()
            self.assertTrue(cancel.is_set())
            return clip
        self.media.select.side_effect=select
        self.assertEqual(self.provider.lookup(SID,item()).status,"retry")
        self.assertTrue(clip.file.closed)
        self.assertFalse(self.provider._tickets or self.provider._clips)

    def test_expiry_and_cancellation_release_only_the_selected_file(self):
        self.provider.index(SID)
        a=self.provider.lookup(SID,item())
        file=self.provider._clips[(SID,6,eid(6))].file
        stopped=threading.Event()
        stopped.set()
        dest=self.root/"cancel.mp4"
        with self.assertRaisesRegex(w.SourceError,"cancelled"):
            self.provider.download(a.ticket,dest,stopped)
        self.assertFalse(dest.exists())
        self.assertTrue(self.provider.valid(a.ticket))
        self.now+=200
        b=self.provider.lookup(SID,item(7))
        self.now+=101
        self.assertFalse(self.provider.valid(a.ticket))
        self.assertTrue(file.closed and self.provider.valid(b.ticket))
        self.provider.invalidate()
        self.assertFalse(self.provider.valid(b.ticket))
        self.assertFalse(self.provider._timer)

    def test_stale_listing_cannot_keep_media_after_withdrawal(self):
        self.provider.index(SID)
        a=self.provider.lookup(SID,item())
        self.invoke.return_value=index(missing=6)
        self.now+=181
        self.provider.index(SID)
        self.assertFalse(self.provider.valid(a.ticket))
        self.assertEqual(self.provider.lookup(SID,item()).status,"unavailable")
        self.assertEqual(self.media.select.call_count,1)

    def test_no_fallback_on_refusal_and_no_retry_loop(self):
        self.provider.index(SID)
        for n,reason in [(6,"protected"),(7,"restricted"),(30,"retry"),(106,"unavailable")]:
            self.media.select.side_effect=w.SourceError(reason)
            for _ in range(2):
                result=self.provider.lookup(SID,item(n))
                self.assertEqual(result.status,reason)
                self.assertFalse(result.ticket)
        self.assertEqual(self.media.select.call_count,4)
        self.assertEqual(self.invoke.call_count,1)

    def test_at_most_three_temporary_inputs(self):
        self.provider.index(SID)
        entries=[self.provider.lookup(SID,item(n)) for n in (6,7,30,106)]
        self.assertEqual(len(self.provider._clips),3)
        self.assertEqual([self.provider.valid(x.ticket) for x in entries],[False,True,True,True])

    def test_private_child_receives_no_account_or_bearer(self):
        player=self.player()
        with patch.dict(os.environ,{"NODE_OPTIONS":"untrusted","HONGGUO_SESSION_API_KEY":"fake",
                                    "HTTP_PROXY":"not-used","COOKIE":"private"}):
            allowed=set(player._env(self.root))
        self.assertLessEqual(allowed,{"SYSTEMROOT","WINDIR","HOME","TMPDIR","TEMP","TMP","USERPROFILE","LANG","UV_THREADPOOL_SIZE"})
        self.assertNotIn("fake",str(player._command()))

    def test_wrong_or_unexpected_receipt_is_rejected(self):
        for delta in [dict(series_id=eid(6)),dict(number=True),dict(episode_id=eid(7)),dict(bytes=True),
                      dict(seconds=0),dict(bytes=w.MAX_BYTES+1),dict(url="private"),dict(path="elsewhere")]:
            with self.subTest(delta=delta),self.assertRaises(w.SourceError):
                w._receipt({**success(),**delta},SID,item())
        with self.assertRaisesRegex(w.SourceError,"restricted"):
            w._receipt({"status":"error","error":"restricted"},SID,item())

    def test_invalid_media_never_becomes_playable(self):
        for failure in ["no_sound","multiple_video","protected","unknown","wrong_duration","oversized","other_format"]:
            row=video()
            if failure=="no_sound":row["streams"].pop()
            if failure=="multiple_video":row["streams"].append(row["streams"][0])
            if failure=="protected":row["streams"][0]["codec_tag_string"]="encv"
            if failure=="unknown":row["streams"][0]["codec_name"]="other"
            if failure=="wrong_duration":row["format"]["duration"]="10"
            if failure=="oversized":row["streams"][0]["width"]=9999
            if failure=="other_format":row["format"]["format_name"]="hls"
            with self.subTest(failure=failure),patch.object(w.subprocess,"run",return_value=SimpleNamespace(stdout=json.dumps(row).encode())),self.assertRaises(w.SourceError):
                w._probe(self.root/"input.mp4","unused",70)
        for codec in ["vvc","h264","hevc",None]:
            row=video()
            row["streams"][0]["codec_name"]=codec
            with patch.object(w.subprocess,"run",return_value=SimpleNamespace(stdout=json.dumps(row).encode())):
                w._probe(self.root/"input.mp4","unused",70)

    def test_success_uses_temporary_file_and_leaves_no_named_movie(self):
        player=self.player()
        def render(work,q,stop):
            self.assertEqual(q,{"series_id":SID,"number":6,"episode_id":eid(6)})
            (work/"selected.mp4").write_bytes(SOURCE)
            return success()
        with patch.object(player,"_render",side_effect=render),patch.object(w,"_probe"),patch.object(w,"_headroom",return_value=True):
            clip=player.select(SID,item(),threading.Event())
            try:
                self.assertFalse(list(player.home.glob("select-*")))
                with clip.read() as blocks:
                    self.assertEqual(b"".join(blocks),SOURCE)
            finally:
                clip.close()
        self.assertFalse(list(player.home.iterdir()))

    def test_rejection_cooldown_is_shared_and_no_error_details_leave_the_process(self):
        player=self.player()
        with patch.object(player,"_render",return_value={"status":"error","error":"restricted"}) as render,patch.object(w,"_headroom",return_value=True):
            with self.assertRaisesRegex(w.SourceError,"restricted"):
                player.select(SID,item(),threading.Event())
            with self.assertRaisesRegex(w.SourceError,"retry"):
                player.select(SID,item(7),threading.Event())
            self.assertEqual(render.call_count,1)
            self.assertFalse(list(player.home.iterdir()))

    def test_429_blocks_other_selections_for_a_minute_without_replacing_the_identity(self):
        player=self.player()
        def limited(work,request,cancel):
            (work/"selected.mp4").write_bytes(SOURCE)
            return {"status":"error","error":"retry","stage":"transfer","http_status":429,
                    "detail":"example-private-request"}
        with patch.object(player,"_render",side_effect=limited) as render,patch.object(w,"_headroom",return_value=True):
            with self.assertLogs(w.LOG,level="INFO") as log:
                with self.assertRaisesRegex(w.SourceError,"^retry$"):
                    player.select(SID,item(),threading.Event())
            self.assertNotIn("private",str(log.output))
            self.assertIn("http=429",str(log.output))
            self.assertFalse(list(player.home.glob("select-*")))
            self.now+=59.99
            with self.assertRaisesRegex(w.SourceError,"^retry$"):
                player.select(SID,item(7),threading.Event())
            self.assertEqual(render.call_count,1)
            self.now+=.02
            with self.assertRaisesRegex(w.SourceError,"^retry$"):
                player.select(SID,item(7),threading.Event())
            self.assertEqual(render.call_count,2)

    def test_truncated_output_wrong_codec_and_revocation_remove_staging(self):
        for mode in ("partial","not_mp4","revoked","bad_probe"):
            with self.subTest(mode=mode):
                player=self.player()
                stop=threading.Event()
                def stage(work,request,revoked):
                    data=SOURCE[:-1] if mode=="partial" else SOURCE
                    if mode=="not_mp4":
                        data=b"0"*len(SOURCE)
                    (work/"selected.mp4").write_bytes(data)
                    if mode=="revoked":
                        revoked.set()
                    return success()
                error=w.SourceError("bad_video") if mode=="bad_probe" else None
                with patch.object(player,"_render",side_effect=stage),patch.object(w,"_probe",side_effect=error), \
                     patch.object(w,"_headroom",return_value=True),self.assertRaises(w.SourceError):
                    player.select(SID,item(),stop)
                self.assertFalse(list(player.home.iterdir()))

    def test_invalid_provider_receipts_or_mismatched_ids_cannot_trigger_ffprobe(self):
        for receipt in (None,[],{},{"status":"error","error":"unavailable"}, {**success(),"number":7}):
            player=self.player()
            with patch.object(player,"_render",return_value=receipt),patch.object(w,"_probe") as probe, \
                 patch.object(w,"_headroom",return_value=True),self.assertRaises(w.SourceError):
                player.select(SID,item(),threading.Event())
            probe.assert_not_called()
            self.assertFalse(list(player.home.iterdir()))

    def test_insufficient_memory_or_cancelled_does_not_launch(self):
        player=self.player()
        stop=threading.Event()
        with patch.object(player,"_render") as render,patch.object(w,"_headroom",return_value=False):
            with self.assertRaisesRegex(w.SourceError,"retry"):
                player.select(SID,item(),stop)
            stop.set()
            with self.assertRaisesRegex(w.SourceError,"expired"):
                player.select(SID,item(),stop)
            render.assert_not_called()

    def test_disable_switch_and_independent_manifests(self):
        self.assertIsNone(w.configure(SimpleNamespace(no_watch_player=True,watch_player_root=self.root)))
        self.assertIsNone(w.configure(SimpleNamespace(no_mobile=True,watch_player_root=self.root)))
        self.assertEqual(len(install.read_lock(True)),30)
        self.assertEqual(len(install.read_lock(False)),16)


if __name__=="__main__":
    unittest.main()
