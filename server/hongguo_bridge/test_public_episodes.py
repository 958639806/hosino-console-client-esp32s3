"""Synthetic official-player responses. These tests never make network requests."""
import io
import json
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest.mock import patch
from collections import Counter

sys.path.insert(0,str(Path(__file__).resolve().parent))
try:
    import source as s
    import gateway as gateway
finally:
    sys.path.pop(0)

SID="7012345678901234567"
VID="v03000publicTestVideo"
URL="https://v11-hgweb.qznovelvod.com/path.mp4?exp=1"

def player():
    return dict(series_id=SID,vid=VID,isSuccess=True,req=dict(pcLoginRequired=False,pcAuthenticatedPlayback=False),
                seriesDetail=dict(series_id=SID,vid_list=[VID,"v_bbbbbbb"],accessible_episode_cnt=1))


def html(vid=VID, **changes):
    row=player()
    row["vid"]=vid
    row["seriesDetail"].update(series_name="合成剧",episode_cnt=10,accessible_episode_cnt=2)
    row.update(changes)
    return ("<script>_ROUTER_DATA="+json.dumps({"loaderData":{"app/page":row}})+";</script>").encode()


class FakeWeb:
    def __init__(self):
        self.reads=Counter()
        self.responses={}

    def player_page(self,sid,vid=""):
        self.reads[vid]+=1
        answer=self.responses.get(vid,[])
        if not answer:return html(vid or VID)
        value=answer.pop(0)
        if isinstance(value,Exception):raise value
        return value


class CatalogueRetryTest(unittest.TestCase):
    def setUp(self):
        self.source=s.Source(public_episodes=True)
        self.web=self.source.web=FakeWeb()
        self.source._online=lambda sid:(dict(id=sid,total=10),{1:VID},{})
        sleep=patch.object(s.time,"sleep")
        self.delay=sleep.start()
        self.addCleanup(sleep.stop)

    def test_signed_catalogue_uses_detail_only_after_empty_player_shell(self):
        detail=player()["seriesDetail"]
        detail.update(episode_cnt=10,series_title="Fixture",accessible_episode_cnt=2)
        body=("<script>_ROUTER_DATA="+json.dumps({"loaderData":{"detail/page":{
            "isSuccess":True,"seriesDetail":detail}}})+";</script>").encode()
        self.web.responses[""]=[b"<html></html>"]
        with patch.object(self.web,"read_official",create=True,return_value=body) as read:
            rows=self.source.detail(SID,signed=True)["episodes"]
            self.assertEqual(len(rows),2)
            self.assertTrue(all(r["playable"] and r["id"].startswith("94") for r in rows))
            read.assert_called_once_with("/detail?series_id="+SID)
            self.assertEqual(self.web.reads[VID],1)
        self.web.responses[""]=[b"<html></html>"]
        with patch.object(self.web,"read_official",create=True,return_value=body.replace(SID.encode(),b"8"*19)):
            with self.assertRaisesRegex(s.SourceError,"official_only"):
                self.source._read_owner_catalogue(SID)

    def test_signed_landing_first_episode_still_checks_vid_and_flags(self):
        with patch.object(self.web,"read_official",create=True) as read:
            self.web.responses[VID]=[b"<html/>"]
            self.assertTrue(self.source._checked_web_page(SID,1,VID))
            self.web.responses[VID]=[b"<html/>"]
            self.web.responses[""]=[html(vid="v_other")]
            with self.assertRaisesRegex(s.SourceError,"page_unavailable"):
                self.source._checked_web_page(SID,1,VID)
            blocked=html(req=dict(pcLoginRequired=True,pcAuthenticatedPlayback=False))
            self.web.responses[VID]=[b"<html/>"]
            self.web.responses[""]=[blocked]
            self.assertFalse(self.source._checked_web_page(SID,1,VID))
            self.web.responses[VID]=[blocked]
            self.assertFalse(self.source._checked_web_page(SID,1,VID))
            self.assertEqual(self.web.reads[""],3)
            read.assert_not_called()

    def test_recover_empty_ssr_as_owner_but_never_cache_as_public(self):
        self.web.responses[VID]=[b"<html></html>",html()]
        with patch.object(s,"_fetch") as get:
            data=self.source.detail(SID,signed=True)
            get.assert_not_called()
        self.assertEqual(data["web_visible"],[1,2])
        self.assertEqual([r["playable"] for r in data["episodes"]],[True,True])
        self.assertTrue(all(r["id"].startswith("94") for r in data["episodes"]))
        self.assertEqual(self.web.reads[VID],2)
        self.delay.assert_called_once_with(.3)
        self.assertFalse(self.source._cache)
        with patch.object(s,"_fetch",return_value=html()) as get:
            guest=self.source.detail(SID)
            self.assertEqual(get.call_count,1)
        self.assertEqual(len(guest["episodes"]),1)
        self.assertTrue(guest["episodes"][0]["id"].startswith("93"))
        self.assertNotIn("web_visible",guest)

    def test_invalid_or_protected_page_is_not_retried(self):
        for page in (html(vid="v_other"),html(req=dict(pcLoginRequired=True,pcAuthenticatedPlayback=False)),
                     html(req=dict(pcLoginRequired=False,pcAuthenticatedPlayback=True)),
                     html(series_id="8"*19),html(isSuccess=False)):
            with self.subTest():
                self.source._cache.clear()
                self.web.reads.clear()
                self.web.responses[VID]=[page]
                with patch.object(s,"_fetch",return_value=page) as get:
                    data=self.source.detail(SID,signed=True)
                    get.assert_not_called()
                    guest=self.source.detail(SID)
                self.assertFalse(data["episodes"][0]["playable"])
                self.assertNotIn("retryable",data["episodes"][0])
                self.assertTrue(data["episodes"][1]["playable"])
                self.assertFalse(guest["episodes"][0]["playable"])
                self.assertEqual(self.web.reads[VID],1)
                self.assertEqual(get.call_count,1)
        self.delay.assert_not_called()

    def test_signed_overlap_ignores_guest_denial_and_rechecks_at_download(self):
        self.source._online=lambda sid:(dict(id=sid,total=10),{1:VID},{1:"sample"})
        gated=html(req=dict(pcLoginRequired=True,pcAuthenticatedPlayback=False))
        with patch.object(s,"_fetch",return_value=gated) as get:
            guest=self.source.detail(SID)["episodes"][0]
            self.assertTrue(guest["preview"])
            row=self.source.detail(SID,signed=True)["episodes"][0]
            self.assertTrue(row["playable"] and not row["preview"])
            self.assertEqual(row["ms"],0)
            self.assertTrue(row["id"].startswith("94"))
            self.assertEqual(self.source.resolve(row["id"]),(SID,1,VID,"account"))
            self.assertNotEqual(guest["id"],row["id"])
            self.assertEqual(self.source.detail(SID)["episodes"][0],guest)
            self.assertEqual(get.call_count,1)
            self.web.responses[VID]=[gated]
            with self.assertRaisesRegex(s.SourceError,"^account_required$"):
                with self.source._video(self.source.resolve(row["id"]),None,row["id"]):
                    self.fail("a revoked grant reached the media stream")
        self.assertEqual(self.web.reads[VID],2)
        self.delay.assert_not_called()

    def test_transient_with_sample_is_nonplayable_and_never_reuses_preview_or_stream(self):
        self.source._online=lambda sid:(dict(id=sid,total=10),{1:VID},{1:"sample"})
        self.web.responses[VID]=[b"",b"<html/>"]
        gated=html(req=dict(pcLoginRequired=True,pcAuthenticatedPlayback=False))
        with patch.object(s,"_fetch",return_value=gated) as get:
            sample=self.source.detail(SID)["episodes"][0]
            self.assertTrue(sample["preview"])
            retry=self.source.detail(SID,signed=True)["episodes"][0]
            self.assertTrue(retry["retryable"])
            self.assertFalse(retry["playable"] or retry["preview"])
            self.assertEqual(retry["ms"],0)
            self.assertNotIn("试看",retry["title"])
            self.assertEqual(self.web.reads[VID],2)
            recovered=self.source.detail(SID,signed=True)["episodes"][0]
            self.assertTrue(recovered["playable"] and recovered["id"].startswith("94"))
            self.assertNotIn("retryable",recovered)
            self.assertEqual(get.call_count,1)
        self.assertEqual(len({r["id"] for r in (sample,retry,recovered)}),3)
        self.assertEqual(self.source.resolve(sample["id"]),"sample")
        with self.assertRaisesRegex(s.SourceError,"^official_only$"):
            self.source.resolve(retry["id"])
        self.delay.assert_called_once_with(.3)

    def test_guest_transient_with_sample_is_retryable_then_rechecked(self):
        self.source._online=lambda sid:(dict(id=sid,total=10),{1:VID},{1:"sample"})
        with patch.object(s,"_fetch",side_effect=[b"<html/>",s.SourceError("timeout"),html()]) as get:
            retry=self.source.detail(SID)["episodes"][0]
            self.assertTrue(retry["retryable"])
            self.assertFalse(retry["preview"] or retry["playable"])
            self.assertFalse(self.source._cache)
            self.assertTrue(self.source.detail(SID)["episodes"][0]["id"].startswith("93"))
            self.assertEqual(get.call_count,3)
        self.assertFalse(self.web.reads)
        self.delay.assert_called_once_with(.3)

    def test_owner_timeout_can_use_independently_confirmed_same_public_episode(self):
        self.web.responses[VID]=[b"",b"<html/>"]
        with patch.object(s,"_fetch",return_value=html()) as get:
            data=self.source.detail(SID,signed=True)
        ep=data["episodes"][0]
        self.assertTrue(ep["playable"] and not ep["preview"])
        self.assertTrue(ep["id"].startswith("93"))
        self.assertEqual(self.source.resolve(ep["id"]),(SID,1,VID))
        self.assertEqual(get.call_count,1)
        self.assertEqual(self.web.reads[VID],2)
        self.assertEqual(self.source.detail(SID,signed=True)["episodes"][0]["id"][:2],"94")

    def test_empty_public_episode_shell_uses_only_matching_first_player(self):
        self.web.responses[VID]=[b"",b""]
        with patch.object(s,"_fetch",side_effect=[b"<html/>",html()]) as get:
            row=self.source.detail(SID,signed=True)["episodes"][0]
            self.assertTrue(row["playable"] and row["id"].startswith("93"))
            self.assertTrue(self.source._public(SID,1,VID))
            self.assertEqual([call.args for call in get.call_args_list],[
                (s.SITE+"/player/"+SID+"/"+VID,"episode"), (s.SITE+"/player/"+SID,"page")])

    def test_recent_exact_guest_player_survives_empty_episode_html(self):
        src=s.Source(public_episodes=True)
        with patch.object(s,"_fetch",side_effect=[html(),b"<html/>"]) as get:
            src._online(SID)
            self.assertTrue(src._public(SID,1,VID))
            self.assertEqual(get.call_count,2)
            self.assertNotIn(("landing",SID,VID),src._cache)

    def test_guest_player_hint_expires_and_cannot_override_denial(self):
        gated=html(req=dict(pcLoginRequired=True,pcAuthenticatedPlayback=False))
        for elapsed, exact, count in [(16,b"<html/>",3),(1,gated,2)]:
            with self.subTest(elapsed=elapsed):
                src=s.Source(public_episodes=True)
                with patch.object(s,"_fetch",side_effect=[html(),exact,gated]) as get, \
                        patch.object(s.time,"monotonic",return_value=100.) as now:
                    src._online(SID)
                    now.return_value+=elapsed
                    self.assertFalse(src._public(SID,1,VID))
                    self.assertEqual(get.call_count,count)

    def test_public_landing_does_not_authorize_other_episodes_or_missing_player(self):
        for page in (html("v_other"),html(req=None)):
            with patch.object(s,"_fetch",side_effect=[b"<html/>",page]) as get:
                with self.assertRaisesRegex(s.SourceError,"^page_unavailable$"):
                    self.source._public(SID,1,VID)
                self.assertEqual(get.call_count,2)
        with patch.object(s,"_fetch",side_effect=[b"<html/>",html()]) as get:
            self.assertFalse(self.source._public(SID,2,"v_bbbbbbb"))
            self.assertEqual([call.args[1] for call in get.call_args_list],["episode","episode"])
        gated=html(req=dict(pcLoginRequired=True,pcAuthenticatedPlayback=False))
        with patch.object(s,"_fetch",side_effect=[gated,html()]) as get:
            self.assertFalse(self.source._public(SID,1,VID))
            self.assertEqual(get.call_count,1)

    def test_never_fall_back_to_public_after_explicit_session_or_player_denial(self):
        for problem in ("account_required","verification_required"):
            self.web.responses[VID]=[RuntimeError(problem)]
            with patch.object(s,"_fetch",return_value=html()) as get:
                with self.assertRaisesRegex(s.SourceError,problem):
                    self.source.detail(SID,signed=True)
                get.assert_not_called()
        self.web.responses[VID]=[html(req=dict(pcLoginRequired=True,pcAuthenticatedPlayback=False))]
        with patch.object(s,"_fetch",return_value=html()) as get:
            self.assertFalse(self.source.detail(SID,signed=True)["episodes"][0]["playable"])
            get.assert_not_called()

    def test_owner_timeout_cannot_claim_a_different_public_video(self):
        self.web.responses[VID]=[b"",b""]
        with patch.object(s,"_fetch",return_value=html("wrong_vid")) as get:
            row=self.source.detail(SID,signed=True)["episodes"][0]
            self.assertFalse(row["playable"])
            self.assertTrue(row["retryable"])
            self.assertEqual(get.call_count,1)

    def test_owner_player_timeout_after_listing_rechecks_public_identity(self):
        episode=self.source.detail(SID,signed=True)["episodes"][0]
        target=self.source.resolve(episode["id"])
        self.assertEqual(target,(SID,1,VID,"account"))
        with patch.object(self.source, "_checked_web_page", side_effect=s.SourceError("timeout")), \
             patch.object(s, "_fetch", return_value=html()) as read, \
             patch.object(s, "_direct_location", return_value=URL) as locate, \
             patch.object(s, "clear_stream") as clear:
            with self.source._video(target,None,episode["id"]):
                pass
            locate.assert_called_once_with(VID)
            clear.assert_called_once_with(URL,None)
            self.assertEqual(read.call_count,1)
            self.source._online=lambda sid:(dict(id=sid,total=10),{1:"v_changed"},{})
            with self.assertRaisesRegex(s.SourceError,"timeout"):
                with self.source._video(target,None,episode["id"]):
                    self.fail("a mismatched video was played")
            self.assertEqual(locate.call_count,1)
            self.assertEqual(read.call_count,1)

    def test_owner_catalogue_outage_keeps_confirmed_guest_streams_only(self):
        vids=[VID,"v_bbbbbbb","v_ccccccc"]
        self.source._online=lambda sid:(dict(id=sid,total=10),dict(enumerate(vids,1)),{1:"sample"})
        self.web.responses[""]=[b"",RuntimeError("page_unavailable")]
        detail=dict(series_id=SID,vid_list=vids,episode_cnt=10,accessible_episode_cnt=3)
        def exact(url,kind):
            self.assertEqual(kind,"episode")
            vid=url.rsplit("/",1)[-1]
            self.assertIn(vid,vids)
            return html(vid,seriesDetail=detail,req=dict(pcLoginRequired=vid==VID,pcAuthenticatedPlayback=False))
        with patch.object(s,"_fetch",side_effect=exact) as get:
            result=self.source.detail(SID,signed=True)
            self.assertEqual(get.call_count,3)
        self.assertNotIn("web_visible",result)
        retry,*others=result["episodes"]
        self.assertTrue(retry["retryable"])
        self.assertFalse(retry["preview"] or retry["playable"])
        self.assertTrue(all(r["playable"] and r["id"].startswith("93") for r in others))
        self.assertEqual(self.web.reads,Counter({"":2}))
        self.delay.assert_called_once_with(.3)

    def test_missing_total_uses_list_length_without_extending_access(self):
        for count,access,expected in ((None,1,1),(None,0,0),(0,2,0),("0",2,0)):
            with self.subTest(count=count,access=access):
                detail=dict(series_id=SID,series_name="合成剧",vid_list=[VID,"v_bbbbbbb"],
                            accessible_episode_cnt=access)
                if count is not None:
                    detail["episode_cnt"]=count
                page=html(seriesDetail=detail)
                src=s.Source(public_episodes=True)
                src.web=FakeWeb()
                src.web.responses={"":[page],VID:[page]}
                with patch.object(s,"_fetch",return_value=page) as get:
                    data=src.detail(SID,signed=True)
                self.assertEqual(get.call_count,1)
                self.assertEqual(data["total"],2 if count is None else 0)
                self.assertEqual(len(data["episodes"]),expected)
                self.assertTrue(all(r["id"].startswith("94") for r in data["episodes"]))
                self.assertEqual(src.web.reads[VID],expected)
                self.assertFalse(src.web.reads["v_bbbbbbb"])

    def test_transient_retry_stays_bounded_and_next_read_can_succeed(self):
        with patch.object(s,"_fetch",side_effect=[s.SourceError("timeout"),b"<html/>",html()]) as get:
            with self.assertRaisesRegex(s.SourceError,"^page_unavailable$"):
                self.source.detail(SID)
            self.assertEqual(get.call_count,2)
            self.assertFalse(self.source._cache)
            self.assertTrue(self.source.detail(SID)["episodes"][0]["playable"])
            self.assertEqual(get.call_count,3)
        self.delay.assert_called_once_with(.3)

    def test_both_public_catalogues_missing_use_verified_owner_only(self):
        src=s.Source(public_episodes=True)
        src.web=self.web
        with patch.object(s,"_fetch",return_value=b"<html></html>") as get:
            result=src.detail(SID,signed=True)
            self.assertEqual(get.call_count,2)
            self.assertEqual(result["total"],10)
            self.assertTrue(all(r["id"].startswith("94") for r in result["episodes"]))
            self.assertEqual(self.web.reads[""],1)
            self.assertFalse(src._cache)
            self.assertFalse(src._cards)
            with self.assertRaisesRegex(s.SourceError,"^page_unavailable$"):
                src.detail(SID,signed=False)
            self.assertEqual(self.web.reads[""],1)
        self.web.responses[""]=[html(series_id="8"*19)]
        with patch.object(s,"_fetch",return_value=b"<html/>"):
            with self.assertRaisesRegex(s.SourceError,"^official_only$"):
                src.detail(SID,signed=True)

    def test_retry_owner_only_if_same_series_and_index(self):
        invalid=player()["seriesDetail"]
        invalid.update(episode_cnt=10,vid_list=["different_vid","v_bbbbbbb"],accessible_episode_cnt=2)
        self.web.responses[""]=[html(seriesDetail=invalid)]
        with patch.object(s,"_fetch",side_effect=[b"<html/>",html()]) as get:
            data=self.source.detail(SID,signed=True)
        self.assertEqual(len(data["episodes"]),1)
        self.assertTrue(data["episodes"][0]["id"].startswith("93"))
        self.assertEqual(get.call_count,2)
        self.assertFalse(self.web.reads[VID])

    def test_partial_failure_marks_only_unverified_cell(self):
        self.web.responses["v_bbbbbbb"]=[b"",b"<html></html>"]
        with patch.object(s,"_fetch",return_value=html()):
            rows=self.source.detail(SID,signed=True)["episodes"]
        self.assertTrue(rows[0]["playable"])
        self.assertFalse(rows[1]["playable"])
        self.assertTrue(rows[1]["retryable"])
        self.assertNotIn("retryable",rows[0])
        self.assertEqual(self.web.reads["v_bbbbbbb"],2)
        self.delay.assert_called_once_with(.3)

    def test_challenge_or_session_expiry_stops_without_retry(self):
        with patch.object(s,"_fetch",return_value="<title>安全验证</title>".encode()) as get:
            with self.assertRaisesRegex(s.SourceError,"^verification_required$"):
                self.source.detail(SID)
            self.assertEqual(get.call_count,1)
        for code in ("verification_required","account_required"):
            self.web.responses[""]=[RuntimeError(code)]
            with self.assertRaisesRegex(s.SourceError,code):
                self.source.detail(SID,signed=True)
        self.delay.assert_not_called()

class EpisodeTest(unittest.TestCase):
    def test_opt_in_and_eligibility(self):
        self.assertFalse(s.Source().public_episodes)
        self.assertTrue(s._public_choice(player(),SID,VID,1))
        for fields in (dict(req={}),dict(isSuccess=False),dict(vid="v_different"),dict(series_id="7"*19),
                       dict(publicVideoSeo=dict(available=True,seriesId=SID,itemId="v_other"))):
            self.assertFalse(s._public_choice({**player(),**fields},SID,VID,1))
        for name in ("pcLoginRequired","pcAuthenticatedPlayback"):
            for value in (True,0,None,"false"):
                p=player()
                p["req"][name]=value
                self.assertFalse(s._public_choice(p,SID,VID,1))
        self.assertFalse(s._public_choice(player(),SID,VID,2))
        self.assertFalse(s._public_choice(player(),SID,"v_bbbbbbb",2))

    def test_bounds(self):
        self.assertTrue(s._allowed(URL,"stream"))
        self.assertTrue(s._allowed(s.SITE+"/player/"+SID+"/"+VID,"episode"))
        for target in ("http://v.qznovelvod.com/m","https://qznovelvod.com.invalid/m",
                       "https://v.qznovelvod.com@127.0.0.1/a","https://localhost/a","https://fqnovelvod.com/a",
                       "https://cdn.douyinvod.com:8443/a","https://v.qznovelvod.com/a#x"):
            self.assertFalse(s._allowed(target,"stream"))
        self.assertFalse(s._allowed(s.SITE+"/player/"+SID+"/../../asset","episode"))

    def test_direct_response(self):
        def fetch(**updates):
            answer=dict(main_url=URL,base_resp=dict(StatusCode=0),url_expire=int(time.time())+1000)
            answer.update(updates)
            raw=io.BytesIO(json.dumps(answer).encode())
            raw.status=200
            with patch.object(s,"HTTPSConnection") as conn:
                conn.return_value.getresponse.return_value=raw
                self.assertEqual(s._direct_location(VID),URL)
                call=conn.return_value.request.call_args
                self.assertNotIn("Cookie",call.args[3])
                self.assertNotIn("Authorization",call.args[3])
        fetch()
        for bad in (dict(url_expire=1),dict(encrypted=True),dict(drm=1),
                    dict(base_resp={"StatusCode":401}),dict(main_url="https://evil.invalid/a")):
            with self.assertRaises(s.SourceError):fetch(**bad)

    def test_preview_and_public_cache_separate(self):
        src=s.Source(public_episodes=True)
        src._online=lambda sid:(dict(id=sid,total=21),{1:VID,2:"v_second",3:"v_third",4:"v_fourth"},{1:"sample"})
        src._public=lambda sid,n,vid:n==1
        prior=src.detail(SID)["episodes"]
        self.assertTrue(prior[0]["playable"])
        self.assertFalse(prior[0]["preview"])
        self.assertFalse(prior[1]["playable"])
        self.assertNotIn("url",prior[0])
        src._public=lambda *args:False
        next_rows=src.detail(SID)["episodes"]
        self.assertTrue(next_rows[0]["preview"])
        self.assertNotEqual(prior[0]["id"],next_rows[0]["id"])
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(s.SourceError):src.download(prior[0]["id"],Path(d)/"denied.mp4")
            self.assertFalse(list(Path(d).iterdir()))

    def test_later_groups_are_also_checked(self):
        src=s.Source(public_episodes=True)
        src._online=lambda sid:(dict(id=sid,total=33),{i:f"v_public{i}" for i in range(1,34)},{})
        hits=[]
        src._public=lambda sid,n,vid: not hits.append(n)
        items=src.detail(SID,locate=32)["episodes"]
        self.assertEqual(sorted(hits),[31,32,33])
        self.assertTrue(items[31]["playable"])
        previous=items[31]["id"]
        hits.clear()
        items=src.detail(SID,page_offset=15)["episodes"]
        self.assertEqual(sorted(hits),list(range(16,31)))
        self.assertTrue(items[29]["playable"])
        self.assertEqual(src.resolve(previous),(SID,32,"v_public32"))

    def test_only_account_page_can_serve_qr(self):
        class Client:
            def qr_png(self):return b"synthetic"
        app=object.__new__(gateway.Gateway)
        app.account=Client()
        app.account_status=lambda *args:dict(account="pending",checking=False,status="ready")
        with patch.object(gateway,"qr_bits",return_value="synthetic-bits"):
            self.assertEqual(app.paired_status()["qr_bits"],"synthetic-bits")
            self.assertNotIn("qr_bits",app.paired_status("cancel"))
            app.account_status=lambda *args:dict(account="signed_in",checking=False,status="ready")
            self.assertNotIn("qr_bits",app.paired_status())

if __name__=="__main__":unittest.main()
