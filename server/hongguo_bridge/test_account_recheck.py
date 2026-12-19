"""Offline checks for the signed-in catalogue fallback after a player outage."""
from contextlib import nullcontext
from email.message import Message
import json
from pathlib import Path
import sys
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import source as s
    import web_account as web
finally:
    sys.path.pop(0)


SID = "7100000000000000001"
VID = "video_one"


def response(status, payload=b""):
    return nullcontext(SimpleNamespace(status=status, info=Message,
                                      getheader=lambda key, default=None: default,
                                      read=lambda limit: payload[:limit]))


class AccountRecheck(unittest.TestCase):
    def setUp(self):
        self.src = s.Source(public_episodes=True)
        self.owner = self.src.web = web.WebAccount()
        self.addCleanup(self.owner.close)
        self.owner._state = "signed_in"
        self.owner._session_blob = json.dumps(
            {"v": 1, "cookies": [["sessionid", "fixture", "/", None]]}).encode()
        self.src._online = lambda sid: (dict(id=sid, total=1), {1: VID}, {})
        self.src._public = Mock(return_value=False)
        https = patch.object(web, "HTTPSConnection")
        self.wire = https.start().return_value
        self.addCleanup(https.stop)
        delay = patch.object(s.time, "sleep")
        delay.start()
        self.addCleanup(delay.stop)

    def check_denial(self, status, code):
        self.wire.getresponse.side_effect = [response(503), response(status)]
        with self.assertRaisesRegex(s.SourceError, "^" + code + "$"):
            self.src.detail(SID, signed=True)
        self.assertEqual([c.args[:2] for c in self.wire.request.call_args_list],
                         [("GET", "/player/" + SID), ("GET", "/detail?series_id=" + SID)])
        self.src._public.assert_not_called()

    def test_catalogue_401_after_player_outage_expires_prior_grant(self):
        self.check_denial(401, "account_required")

    def test_catalogue_403_after_player_outage_requires_verification(self):
        self.check_denial(403, "verification_required")

    def test_transient_catalogue_failure_remains_retryable(self):
        self.wire.getresponse.side_effect = [response(503), response(503)]
        info = self.src.detail(SID, signed=True)
        self.assertEqual(info["_owner_pending"], {1: VID})
        self.assertTrue(info["episodes"][0]["retryable"])
        self.assertFalse(info["episodes"][0]["playable"])
        self.assertEqual(self.wire.request.call_count, 2)

    def test_valid_detail_fallback_is_still_usable(self):
        detail = dict(series_id=SID, episode_cnt=1, accessible_episode_cnt=1, vid_list=[VID])
        page = dict(isSuccess=True, seriesDetail=detail)
        data = json.dumps({"loaderData": {"detail/page": page}})
        html = ("<script>_ROUTER_DATA=" + data + ";</script>").encode()
        self.wire.getresponse.side_effect = [response(503), response(200, html)]
        self.assertEqual(self.src._read_owner_catalogue(SID), (detail, {1: VID}))

    def test_invalid_series_id_never_reaches_either_catalogue_reader(self):
        legacy = Mock()
        for sid in (None, 12, "", SID[:-1], "0" + SID[1:], SID + "&next=/other", SID + "\n"):
            with self.subTest(sid=sid):
                with self.assertRaisesRegex(RuntimeError, "^bad_id$"):
                    self.owner.catalogue_page(sid)
                with patch.object(self.src, "web", SimpleNamespace(read_official=legacy)):
                    with self.assertRaisesRegex(s.SourceError, "^bad_id$"):
                        self.src._account_page(sid, catalogue=True)
        self.wire.request.assert_not_called()
        legacy.assert_not_called()


if __name__ == "__main__":
    unittest.main()
