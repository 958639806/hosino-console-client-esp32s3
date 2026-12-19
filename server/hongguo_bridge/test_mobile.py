"""Deterministic mobile adapter tests; no saved profiles, sites or production binaries."""
from __future__ import annotations

from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from pathlib import Path
import json
import os
import subprocess
import sys
import tempfile
import threading
import unittest
from unittest.mock import Mock,patch

sys.path.insert(0,str(Path(__file__).resolve().parent))
try:
    import mobile as m
finally:
    sys.path.pop(0)

SID="7400000000000000001"
EID="7500000000000000006"
URL="https://sample.qznovelvod.com/clear.mp4?test=private"


def catalogue():
    return dict(status="ready",series_id=SID,total=106,title="合成短剧",
                items=[dict(number=6,episode_id=EID,playable=True)])


def ready():
    return dict(status="ready",series_id=SID,episode_id=EID,number=6,
                encrypted=False,url=URL)


class MobileTests(unittest.TestCase):
    def setUp(self):
        self.now=0
        self.wall=1800000000
        self.invoke=Mock()
        self.mobile=m.MobileSource(self.invoke,clock=lambda:self.now,wall_clock=lambda:self.wall)

    def first(self):
        self.invoke.return_value=catalogue()
        return self.mobile.index(SID).items[0]

    def test_noncontiguous_entries_are_not_generated(self):
        idx=m.index_from_reply(SID,catalogue())
        self.assertEqual(idx.total,106)
        self.assertEqual(idx.items,(m.Entry(6,EID,True),))

    def test_bad_catalogue_is_rejected_whole(self):
        for change in (dict(series_id=EID),dict(total=False),dict(total=4097),dict(total=5),
                       dict(title=" "),dict(items=[]),dict(items=catalogue()["items"]*2)):
            with self.subTest(change=change),self.assertRaises(m.SourceError):
                m.index_from_reply(SID,{**catalogue(),**change})
        for change in (dict(number=True),dict(number=0),dict(number=107),dict(episode_id="short"),
                       dict(episode_id="０"*19),dict(series_id=EID),dict(playable=1)):
            data=catalogue()
            data["items"][0].update(change)
            with self.subTest(change=change),self.assertRaises(m.SourceError):
                m.index_from_reply(SID,data)

    def test_explicit_disabled_entry_never_requests_media(self):
        data=catalogue()
        data["items"][0]["playable"]=False
        self.invoke.return_value=data
        row=self.mobile.index(SID).items[0]
        self.assertEqual(self.mobile.lookup(SID,row).status,"restricted")
        self.assertEqual(self.invoke.call_count,1)

    def test_redirected_or_mismatched_answer_never_issues_a_ticket(self):
        for change in (dict(status="error"),dict(encrypted=0),dict(encrypted=True),dict(key="unknown"),
                       dict(number=True),dict(number=1),dict(episode_id=SID),dict(series_id=EID),
                       dict(url="file:///a"),dict(url="https://localhost/video.mp4"),
                       dict(url="https://sample.qznovelvod.com@invalid.example/a")):
            with self.subTest(change=change):
                self.mobile.invalidate()
                row=self.first()
                self.invoke.return_value={**ready(),**change}
                answer=self.mobile.lookup(SID,row)
                self.assertEqual(answer.status,"unavailable")
                self.assertFalse(answer.ticket)
                self.assertFalse(self.mobile.valid("96"+"0"*17))

    def test_shared_call_and_ticket_expiry(self):
        row=self.first()
        self.invoke.return_value=ready()
        with ThreadPoolExecutor(max_workers=6) as pool:
            checks=list(pool.map(lambda _:self.mobile.lookup(SID,row), range(16)))
        self.assertEqual(self.invoke.call_count,2)
        self.assertEqual(len(set(r.ticket for r in checks)),1)
        self.assertNotIn("private",repr(checks[0]))
        ticket=checks[0].ticket
        self.assertTrue(self.mobile.valid(ticket))
        self.now+=301
        self.assertFalse(self.mobile.valid(ticket))
        self.assertIsNone(self.mobile.peek(SID,row))

    def test_expiry_uses_shorter_of_upstream_margin_and_local_limit(self):
        for lifetime, ttl in ((None,300),(11,1),(180,170),(480,470),(730,720),(3600,720)):
            with self.subTest(lifetime=lifetime):
                self.mobile.invalidate()
                self.now=100
                self.wall=1800000000
                row=self.first()
                reply=ready()
                if lifetime is not None:
                    reply["expires_at"]=self.wall+lifetime
                self.invoke.return_value=reply
                calls=self.invoke.call_count
                answer=self.mobile.lookup(SID,row)
                self.assertEqual(answer.status,"full")
                self.assertEqual(answer.until,100+ttl)
                self.assertEqual(answer.expires_at,reply.get("expires_at"))
                self.now+=ttl-.01
                self.wall+=ttl-.01
                self.assertTrue(self.mobile.valid(answer.ticket))
                self.assertIs(self.mobile.lookup(SID,row),answer)
                self.now=100+ttl
                self.wall=1800000000+ttl
                self.assertFalse(self.mobile.valid(answer.ticket))
                self.assertIsNone(self.mobile.peek(SID,row))
                self.assertEqual(self.invoke.call_count,calls+1)

    def test_invalid_or_expired_upstream_deadlines_never_issue_tickets(self):
        for bad in (None,False,True,-1,0,self.wall-1,self.wall,self.wall+10,
                    "1800000600",self.wall+90.0,(self.wall+900)*1000,2**63,{},[]):
            with self.subTest(bad=bad):
                self.mobile.invalidate()
                row=self.first()
                self.invoke.return_value={**ready(),"expires_at":bad}
                answer=self.mobile.lookup(SID,row)
                self.assertEqual(answer.status,"unavailable")
                self.assertFalse(answer.ticket)
                self.assertFalse(answer.url)

    def test_clock_adjustment_or_delayed_reply_cannot_extend_a_grant(self):
        row=self.first()
        expiry=self.wall+600
        def delayed(_):
            self.now+=12
            self.wall+=12.25
            return {**ready(),"expires_at":expiry}
        self.invoke.side_effect=delayed
        check=self.mobile.lookup(SID,row)
        self.assertEqual(check.until,589.75)
        self.wall=expiry-10
        self.assertFalse(self.mobile.valid(check.ticket))
        self.wall-=200
        self.assertFalse(self.mobile.valid(check.ticket))
        self.assertIsNone(self.mobile.peek(SID,row))
        self.assertEqual(self.invoke.call_count,2)
        check=self.mobile.lookup(SID,row)
        self.assertTrue(self.mobile.valid(check.ticket))
        self.wall-=1000
        self.now=check.until
        self.assertFalse(self.mobile.valid(check.ticket))
        self.assertEqual(self.invoke.call_count,3)

    def test_expiry_does_not_override_media_checks(self):
        for change in (dict(encrypted=True),dict(url="https://invalid.example/clip.mp4"),
                       dict(key="unexpected"),dict(status="error")):
            with self.subTest(change=change):
                self.mobile.invalidate()
                row=self.first()
                self.invoke.return_value={**ready(),"expires_at":self.wall+900,**change}
                check=self.mobile.lookup(SID,row)
                self.assertFalse(check.ticket)
                self.assertEqual(check.status,"unavailable")

    def test_protected_is_not_a_temporary_error(self):
        row=self.first()
        self.invoke.side_effect=m.SourceError("protected")
        result=self.mobile.lookup(SID,row)
        self.assertEqual(result.status,"protected")
        self.now+=21
        self.assertEqual(self.mobile.lookup(SID,row),result)
        self.assertEqual(self.invoke.call_count,2)

    def test_explicit_rejection_revokes_ticket_even_after_transient_outage(self):
        row=self.first()
        self.invoke.return_value=ready()
        ticket=self.mobile.lookup(SID,row).ticket
        self.now=181
        self.invoke.side_effect=m.SourceError("retry")
        self.assertEqual(self.mobile.index(SID).items[0],row)
        self.now+=7
        self.invoke.side_effect=m.SourceError("restricted")
        self.assertIsNone(self.mobile.index(SID))
        self.assertFalse(self.mobile.valid(ticket))

    def test_invalidating_during_lookup_discards_response(self):
        row=self.first()
        def play(_):
            self.mobile.invalidate()
            return ready()
        self.invoke.side_effect=play
        self.assertEqual(self.mobile.lookup(SID,row).status,"retry")
        self.assertIsNone(self.mobile.peek(SID,row))

    def test_media_download_boundaries(self):
        row=self.first()
        self.invoke.return_value=ready()
        with tempfile.TemporaryDirectory() as tmp:
            path=Path(tmp)/"clip.mp4"
            for body in (b"",b"invalid header",b"\x00\x00\x00\x18ftypisom"+b"t"*8192):
                ticket=self.mobile.lookup(SID,row).ticket
                @contextmanager
                def stream(*args):
                    self.assertEqual(args[0],URL)
                    yield iter([body]) if body else iter([])
                with patch.object(m,"clear_stream",stream):
                    if body[4:8]==b"ftyp":
                        self.mobile.download(ticket,path)
                        self.assertEqual(path.read_bytes(),body)
                    else:
                        with self.assertRaises(m.SourceError):
                            self.mobile.download(ticket,path)
                        self.assertFalse(self.mobile.valid(ticket))
                        self.assertFalse(list(Path(tmp).iterdir()))
            self.mobile.invalidate()
            with self.assertRaisesRegex(m.SourceError,"expired"):
                self.mobile.download(ticket,path)

    def test_command_uses_only_its_own_profile_and_redacted_errors(self):
        with tempfile.TemporaryDirectory() as tmp:
            profile=Path(tmp)/"sdk/profile.json"
            helper=m.Helper(sys.executable,profile)
            with patch.dict(os.environ,{"ACCOUNT_COOKIE":"test-must-not-leak"}), \
                 patch.object(subprocess,"run") as run:
                run.return_value=Mock(returncode=0,stdout=json.dumps(catalogue()).encode())
                query=dict(op="catalogue",series_id=SID)
                self.assertEqual(helper(query),catalogue())
                kw=run.call_args.kwargs
                self.assertNotIn("ACCOUNT_COOKIE",kw["env"])
                self.assertEqual(kw["env"]["HONGGUO_MOBILE_PROFILE"],str(profile))
                self.assertFalse(kw["shell"])
                self.assertEqual(json.loads(kw["input"]),query)
                for raw in (b"not json",b"[]",b"x"*600000,b'{"status":"error","error":"private"}'):
                    run.return_value=Mock(returncode=0,stdout=raw)
                    with self.assertRaisesRegex(m.SourceError,"^unavailable$"):
                        helper(query)
                run.side_effect=subprocess.TimeoutExpired("sensitive",15)
                with self.assertRaisesRegex(m.SourceError,"^retry$"):
                    helper(query)


if __name__=="__main__":
    unittest.main()
