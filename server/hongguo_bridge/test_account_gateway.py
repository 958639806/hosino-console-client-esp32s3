"""Loopback tests. No Hongguo credentials, user media or browser access."""
import hashlib
import http.client
import json
from pathlib import Path
import secrets
import sys
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import gateway as hg
    from authorized import Authorized
finally:
    sys.path.pop(0)

SERIES="7012345678901234567"
OTHER="7112345678901234567"
PREVIEW="2012345678901234567"
PHONE="2212345678901234567"
MP4=b"\0\0\0\x18ftypisom"+b"synthetic"*30


class Web:
    def __init__(self):
        self.state="guest"
        self.busy=False
        self.visits=[]
        self.refreshes=0
        self.visible=[1,2,3,3,0,81,-1,None,"9"]
        self.total=80
        self.interrupt=False

    def status(self, refresh=False):
        self.refreshes+=int(refresh)
        return dict(state=self.state,checking=self.busy,name="hidden-test-alias",reason="never-export")

    def begin(self):
        self.state="pending"
        return self.status()

    def cancel(self):
        self.state="guest"
        return self.status()

    def inspect_series(self, sid):
        if self.interrupt:
            self.state="expired"
        return dict(state=self.state,visible=self.visible,total=self.total)

    def open_series(self,sid,vid):
        self.visits.append((sid,vid))
        return dict(state=self.state,opened=True)

    def close(self):
        pass


class Catalogue:
    def detail(self,sid):
        return dict(id=sid,title="合成剧目",author="合成片库",total=80,local=False,intro="测试",
                    episodes=[dict(id=PREVIEW,number=1,title="首集试看",playable=True,preview=True,
                                   ms=10000,vid="v_first"),
                              dict(id=PHONE,number=2,title="第2集",playable=False,preview=False,
                                   ms=0,vid="v_second")])


class AccountGatewayTest(unittest.TestCase):
    def setUp(self):
        temp=tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.tmp=Path(temp.name)
        self.folder=self.tmp/"delivery"/SERIES
        self.folder.mkdir(parents=True)
        for n in (1,2,3):
            (self.folder/f"{n}.mp4").write_bytes(MP4)
        self.write_manifest()
        self.web=Web()
        self.cfg=SimpleNamespace(state=self.tmp/"state",library=None,ffmpeg="unused",ffprobe="unused",stock=True)
        self.app=hg.Gateway(self.cfg,Catalogue(),account=self.web,authorized=Authorized(self.folder.parent))
        self.addCleanup(self.app.close)
        self.server=hg.vod.Server(("127.0.0.1",0),hg.Handler)
        self.auth="Bearer "+secrets.token_hex(18)
        self.server.auth=hashlib.sha256(self.auth.encode()).digest()
        self.server.gateway=self.app
        self.thread=threading.Thread(target=self.server.serve_forever,args=(.01,),daemon=True)
        self.thread.start()
        self.addCleanup(self.close)

    def close(self):
        self.server.shutdown()
        self.thread.join(2)
        self.server.server_close()

    def write_manifest(self, revoked=False):
        data=dict(series_id=SERIES,device_stream=True,revoked=revoked,expires_at=int(time.time())+180,
                  episodes=[dict(number=n,sha256=hashlib.sha256(MP4).hexdigest()) for n in (1,2,3)])
        (self.folder/"license.json").write_text(json.dumps(data),encoding="utf8")

    def req(self,url,method="GET",paired=True):
        conn=http.client.HTTPConnection(*self.server.server_address,timeout=3)
        try:
            conn.request(method,url,headers={"Authorization":self.auth} if paired else {})
            res=conn.getresponse()
            data=res.read()
            self.assertNotIn(b"hidden-test-alias",data)
            self.assertNotIn(b"never-export",data)
            self.assertNotIn(self.auth.encode(),data)
            if res.headers.get_content_type()=="application/json":
                data=json.loads(data)
            return res.status,data
        finally:
            conn.close()

    def feed(self):
        until=time.monotonic()+3
        while time.monotonic()<until:
            code,value=self.req("/v1/feed?tab=episodes&q="+SERIES)
            self.assertEqual(code,200)
            if value["status"]!="preparing":
                self.assertEqual(value["status"],"ready")
                return value
            time.sleep(.01)
        self.fail("detail timeout")

    def test_login_contract_and_pairing(self):
        for verb,action in (("GET","status"),("POST","begin"),("POST","cancel"),("POST","open/"+SERIES)):
            self.assertEqual(self.req("/v1/account/"+action,verb,False)[0],401)
        self.assertEqual(self.req("/v1/account/begin")[0],404)
        self.assertEqual(self.req("/v1/account/begin?force=1","POST")[0],404)
        self.assertEqual(self.req("/v1/account/status?refresh=1")[1]["account"],"guest")
        self.assertEqual(self.web.refreshes,1)
        self.assertEqual(self.req("/v1/account/begin","POST")[1]["account"],"pending")
        self.assertEqual(self.req("/v1/account/cancel","POST")[1]["account"],"guest")
        self.web.state="verification"
        self.assertEqual(self.req("/v1/account/status")[1]["account"],"verification")
        self.web.state="unknown_reply"
        self.assertEqual(self.req("/v1/account/status")[1]["account"],"unavailable")

    def test_signed_in_web_eligibility_is_not_device_streaming(self):
        self.app.authorized=None
        self.web.state="signed_in"
        result=self.feed()
        self.assertEqual(result["web_count"],3)
        self.assertTrue(result["items"][0]["preview"])
        self.assertTrue(result["items"][1]["web"])
        self.assertFalse(result["items"][1]["playable"])
        self.assertEqual(self.app.prepare(PHONE,"standard","")["error"],"official_only")
        self.assertEqual(self.req(f"/v1/streams/{PHONE}-standard.flv")[0],404)
        self.web.total=81
        self.assertEqual(self.feed()["web_count"],-1)
        self.web.total=80
        self.web.state="expired"
        self.assertFalse(any(x["web"] for x in self.feed()["items"]))

    def test_official_page_requires_selected_series_and_current_login(self):
        self.assertEqual(self.req("/v1/account/open/"+SERIES,"POST")[1]["error"],"not_found")
        self.feed()
        self.assertEqual(self.req("/v1/account/open/"+SERIES,"POST")[1]["error"],"account_required")
        self.web.state="signed_in"
        for path in ("/v1/account/open/"+OTHER+"/"+PHONE,"/v1/account/open/"+SERIES+"/"+OTHER):
            self.assertEqual(self.req(path,"POST")[1]["error"],"not_found")
        self.assertEqual(self.req("/v1/account/open/"+SERIES+"?link=ignored","POST")[0],404)
        self.assertEqual(self.web.visits,[])
        self.assertTrue(self.req("/v1/account/open/"+SERIES+"/"+PHONE,"POST")[1]["opened"])
        self.assertEqual(self.web.visits,[(SERIES,"v_second")])
        self.assertEqual(len(self.app.jobs),0)

    def test_expired_while_listing_does_not_restore_licensed_choices(self):
        self.web.state="signed_in"
        self.web.interrupt=True
        result=self.feed()
        self.assertEqual(result["account"],"expired")
        self.assertTrue(result["items"][0]["preview"])
        self.assertFalse(result["items"][1]["playable"])
        self.assertEqual(len(result["items"]),2)

    def test_pending_status_does_not_count_as_access(self):
        self.web.state="signed_in"
        self.web.busy=True
        self.assertTrue(self.req("/v1/account/status")[1]["checking"])
        self.assertTrue(self.feed()["items"][0]["preview"])
        self.web.busy=False
        clip=self.feed()["items"][0]
        self.assertTrue(clip["licensed"])
        self.web.busy=True
        self.assertEqual(self.app.prepare(clip["id"],"standard","")["error"],"account_required")

    def test_authorized_play_and_revoke_including_cached_stream_and_seek(self):
        self.web.state="signed_in"
        result=self.feed()
        first,second,third=result["items"]
        self.assertEqual(first["vid"],"v_first")
        self.assertTrue(first["licensed"] and second["licensed"] and third["licensed"])
        self.assertFalse(first["preview"])
        self.assertFalse(third["vid"])
        eid=first["id"]
        with patch.object(hg.vod,"probe_video",return_value=SimpleNamespace(
                        width=360,height=640,duration_ms=1600,sar=1,rotation=0)), \
             patch.object(hg.vod,"stream_flv",side_effect=lambda *a,**kw:(v for v in [b"FLV"+b"x"*100000])):
            info=self.app.prepare(eid,"standard",second["id"])
            self.assertEqual(info["status"],"ready")
            self.assertTrue(self.app.jobs[second["id"],"standard"].ready.wait(2))
            self.assertEqual(self.req(f"/v1/streams/{eid}-standard.flv")[0],200)
            self.web.state="expired"
            self.assertEqual(self.req(f"/v1/streams/{eid}-standard.flv")[0],403)
            self.assertEqual(self.req(f"/v1/streams/{eid}-standard-200.flv")[0],403)
            self.assertEqual(self.app.prepare(eid,"standard","")["error"],"account_required")
            self.web.state="signed_in"
            self.write_manifest(revoked=True)
            self.assertEqual(self.req(f"/v1/streams/{eid}-standard.flv")[0],403)
            self.assertEqual(self.app.prepare(eid,"standard","")["error"],"license_invalid")
            self.assertFalse(self.app.stream_guard(eid))
            self.assertTrue(self.feed()["items"][0]["preview"])

    def test_browser_profile_cannot_overlap_media(self):
        for key in ("browser_profile","authorized_directory"):
            cfg=SimpleNamespace(**vars(self.cfg))
            setattr(cfg,key,cfg.state/"sub")
            with self.assertRaises(ValueError):
                hg.Gateway(cfg)


if __name__=="__main__":
    unittest.main()
