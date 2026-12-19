"""Offline regression tests for the Hongguo wire protocol and series library."""
from __future__ import annotations
from pathlib import Path
from types import SimpleNamespace
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

sys.path.insert(0,str(Path(__file__).resolve().parent))
try:
    from gateway import Gateway, SeriesLibrary, vod
    from source import SourceError
finally:
    sys.path.pop(0)

A="7111111111111111111"
B="7222222222222222222"


def series(sid):
    return dict(id=sid,title="测试剧"+sid[-1],author="短剧",total=48,local=sid==A,
                intro="甲乙丙丁"*55,cover="https://example.invalid/never-exposed.jpg")


class Fake:
    def home(self,tab,q,offset,limit):
        return [series(A),series(B)][offset:offset+limit]

    def detail(self,sid):
        if sid not in (A,B):
            raise SourceError("not_found")
        return dict(series(sid), episodes=[
            dict(id=str(int(sid)+1000+n),title="片段",number=n,playable=sid==A or n==1,
                 preview=sid==B and n==1,ms=10000,vid="" if sid==A else "v_example")
            for n in range(1,48,2)])

    def cover(self,sid):
        raise SourceError("no_cover")


class AppTest(unittest.TestCase):
    def setUp(self):
        tmp=tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.state=Path(tmp.name)
        cfg=SimpleNamespace(state=self.state,library=None,ffmpeg="unused",stock=True)
        self.app=Gateway(cfg,Fake())
        self.addCleanup(self.app.close)

    def feed(self,*args,**kwargs):
        deadline=time.monotonic()+2
        while time.monotonic()<deadline:
            data=self.app.feed(*args,**kwargs)
            if data["status"]!="preparing":
                return data
            time.sleep(.005)
        self.fail("unresolved page")

    def test_no_cdn_or_ambient_state(self):
        feed=self.feed("hot")
        self.assertEqual([v["id"] for v in feed["items"]],[A,B])
        self.assertNotIn("cover",feed["items"][0])
        self.assertNotIn("example.invalid",str(feed))
        self.assertIsNone(self.app.poster(A))
        self.assertIsNone(self.app.poster("000"))
        self.assertEqual(self.app.mark("9999999999999999999",True)["status"],"error")
        self.assertEqual(self.app.feed("missing")["error"],"bad_tab")
        self.assertEqual(self.app.feed("episodes","not-an-id")["error"],"bad_id")
        self.assertEqual(self.app.feed("search","")["error"],"query")
        self.assertEqual(self.app.feed("hot",offset=-1)["error"],"bad_page")
        self.assertEqual(self.app.feed("episodes",A,episode=5000)["error"],"bad_page")

    def test_locate_sparse_episodes_and_recover_stale_position(self):
        detail=self.feed("episodes",A,offset=30,episode=37)
        self.assertEqual(detail["offset"],15)
        self.assertEqual(detail["items"][3]["number"],37)
        self.assertEqual(len(detail["intro"]),220)
        self.assertFalse(detail["more"])
        self.assertEqual(self.feed("episodes",A,offset=80,episode=80)["offset"],0)
        self.assertEqual(self.feed("episodes",A,offset=75)["offset"],0)
        self.assertEqual(self.feed("episodes","7888888888888888888")["error"],"not_found")

    def test_separate_series_and_episode_ids(self):
        rows=self.feed("episodes",B)["items"]
        self.assertNotIn(B,self.app.known)
        self.assertEqual(self.app.prepare(B,"standard","")["status"],"error")
        self.assertFalse(self.app.jobs)
        self.assertTrue(rows[0]["preview"])
        self.assertEqual(self.app.prepare(rows[1]["id"],"standard","")["error"],"official_only")
        self.assertFalse(self.app.jobs)
        with patch.object(vod.Gateway,"prepare",return_value=vod.WAIT) as prepare:
            self.app.prepare(rows[0]["id"],"standard",rows[1]["id"])
            prepare.assert_called_with(rows[0]["id"],"standard","")

    def test_watchlist_restart_and_series_history(self):
        eps=self.feed("episodes",A)["items"]
        self.assertTrue(self.app.mark(A,True)["saved"])
        self.assertTrue(self.feed("episodes",A)["series"]["saved"])
        self.assertEqual(self.feed("history")["items"],[])
        for row in eps[:2]:
            self.app.lib.seen(self.app.known[row["id"]])
        old=SeriesLibrary(self.state)
        for tab in ("saved","history"):
            saved=old.list(tab)
            self.assertEqual(len(saved),1)
            self.assertEqual(saved[0]["id"],A)
            self.assertTrue(saved[0]["local"])
            self.assertEqual(saved[0]["total"],48)
        self.assertFalse(self.app.mark(A,False)["saved"])
        self.assertFalse(self.feed("episodes",A)["series"]["saved"])
        self.assertFalse(SeriesLibrary(self.state).is_saved(A))
        self.assertEqual(len(old.list("history")),1)

    def test_catalogue_is_bounded_and_local_ids_are_opaque(self):
        for i in range(125):
            self.app.lib.mark(series(str(int(A)+i)),True)
        self.assertEqual(len(self.app.lib.list("saved")),120)
        first=self.feed("saved")
        self.assertTrue(first["more"])
        self.assertEqual(len(first["items"]),6)
        self.assertNotIn("intro",first["items"][0])
        self.assertEqual(self.feed("saved",offset=120)["items"],[])


if __name__=="__main__":
    unittest.main()
