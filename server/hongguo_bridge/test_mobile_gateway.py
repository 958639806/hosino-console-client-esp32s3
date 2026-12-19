"""Offline tests through the real episode reader, source merger and ticket guards.

Only provider I/O and the final encoder are replaced. No socket or account is needed.
"""
from __future__ import annotations

import json
from pathlib import Path
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from gateway import Gateway, NotPlayable, vod
from mobile import MobileSource
from source import Source, SourceError


FIRST = "7100000000000000001"
SECOND = "7100000000000000002"
PARTNER = "9500000000000000003"
MEDIA_URL = "https://fixture.qznovelvod.com/session/clear.mp4?ephemeral=private"


def remote_id(number):
    # Deliberately reuse these numbers in two shows. Series identity must also match.
    return str(7200000000000000000 + number)


class Web(Source):
    def __init__(self, directory):
        super().__init__(directory, public_episodes=True)
        self.listed = {1, 2, 3, 5, 6, 7}
        self.full = {1, 5, 7}
        self.owner = set()
        self.samples = {2}
        self.checked = []
        self.failure = None
        self.total = 8

    def _online(self, sid):
        if self.failure:
            raise SourceError(self.failure)
        card = dict(id=sid, title="Web " + sid[-1], author="Web", total=self.total, intro="")
        return (card, {n: f"web_vid_{n}" for n in self.listed},
                {n: f"sample_{n}" for n in self.samples})

    def _owner_choices(self, sid, total, guest):
        return {n: guest[n] for n in self.owner}

    def _checked_web_page(self, sid, n, vid):
        return n in self.owner

    def _public(self, sid, n, vid):
        self.checked.append((sid, n))
        return n in self.full


class Account:
    def __init__(self):
        self.state = "signed_in"
        self._session_blob = b"fixture-session-one"
        self.open_series = Mock(return_value={"state": "signed_in", "opened": True})

    def status(self, refresh=False):
        return {"state": self.state}

    def cancel(self):
        self.state = "guest"
        return self.status()

    def inspect_series(self, sid):
        return {"state": self.state, "total": 8, "visible": [1, 2, 3, 5, 6, 7]}

    def close(self):
        pass


class Provider:
    def __init__(self):
        self.calls = []
        self.listed = {1: True, 2: True, 3: True, 4: True, 6: True, 7: True, 8: False}
        self.denied = {(FIRST, 6): "protected"}
        self.before_reply = None
        self.no_index = False

    @property
    def plays(self):
        return [(r["series_id"], r["number"]) for r in self.calls if r["op"] == "play"]

    def __call__(self, request):
        self.calls.append(dict(request))
        sid = request["series_id"]
        if request["op"] == "catalogue":
            if self.no_index:
                raise SourceError("unavailable")
            return dict(status="ready", series_id=sid, title="Mobile " + sid[-1],
                        total=max(self.listed), items=[
                            dict(number=n, episode_id=remote_id(n), playable=self.listed[n])
                            for n in sorted(self.listed, reverse=True)])
        n = request["number"]
        if self.before_reply:
            self.before_reply()
        if (sid, n) in self.denied:
            raise SourceError(self.denied[sid, n])
        return dict(status="ready", series_id=sid, number=n, episode_id=remote_id(n),
                    encrypted=False, url=MEDIA_URL)


class GatewayIntegration(unittest.TestCase):
    def setUp(self):
        offline = patch("socket.socket.connect", side_effect=AssertionError("unexpected network access"))
        self.network = offline.start()
        self.addCleanup(offline.stop)
        self.addCleanup(self.network.assert_not_called)
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        self.library = root / "library"
        self.library.mkdir()
        cfg = SimpleNamespace(state=root/"state", library=self.library, stock=True,
                              public_episodes=True, ffmpeg="unused", ffprobe="unused")
        cfg.state.mkdir()
        self.clock = 1000
        self.web = Web(self.library)
        self.provider = Provider()
        self.mobile = MobileSource(self.provider, clock=lambda: self.clock)
        self.account = Account()
        self.grants = Mock()
        self.grants.episodes.return_value = []
        self.grants.valid.return_value = False
        self.app = Gateway(cfg, self.web, account=self.account, authorized=self.grants, mobile=self.mobile)
        self.addCleanup(self.app.close)

    def page(self, episode=0, sid=FIRST, offset=0):
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            data = self.app.feed("episodes", sid, offset=offset, episode=episode)
            if data is not vod.WAIT:
                return data
            time.sleep(.005)
        self.fail("episode reader did not return its queued result")

    def rows(self, episode=0, sid=FIRST):
        data = self.page(episode, sid)
        self.assertEqual(data.get("status"), "ready", data)
        numbers = [row["number"] for row in data["items"]]
        self.assertEqual(numbers, sorted(set(numbers)))
        self.assertEqual(data["series"]["id"], sid)
        raw = json.dumps(data)
        for private in ("qznovelvod.com", "ephemeral", "fixture-session", "episode_id", "_origin"):
            self.assertNotIn(private, raw)
        return {r["number"]: r for r in data["items"]}

    def grant(self):
        self.grants.episodes.side_effect = lambda sid: ([dict(id=PARTNER, number=3,
            title="Partner", ms=0, playable=True, preview=False, licensed=True)] if sid == FIRST else [])
        self.grants.valid.side_effect = lambda eid: eid == PARTNER

    def test_merge_by_number_and_lazy_checks_preserve_web_full_and_preview(self):
        page = self.page()
        self.assertEqual((page["catalogue"], page["mobile_count"], page["web_count"]), ("merged", 7, 6))
        self.assertEqual([r["number"] for r in page["items"]], list(range(1, 9)))
        rows = {r["number"]: r for r in page["items"]}
        self.assertEqual(rows[2]["availability"], "preview")
        self.assertIs(rows[2].get("can_check_full"), True)
        self.assertNotIn("can_check_full", rows[1])
        self.assertEqual(rows[4]["availability"], "listed")
        self.assertEqual(rows[8]["availability"], "restricted")
        self.assertFalse(rows[4]["playable"])
        self.assertEqual(self.app.prepare(rows[4]["id"], "lite", "")["error"], "official_only")
        self.assertEqual(self.rows(7)[7]["origin"], "web")
        self.assertEqual(self.rows(8)[8]["availability"], "restricted")
        self.assertEqual(self.provider.plays, [])
        upgraded = self.rows(2)[2]
        self.assertEqual((upgraded["origin"], upgraded["availability"]), ("mobile", "full"))
        self.assertFalse(upgraded["preview"])
        self.assertNotEqual(upgraded["id"], rows[2]["id"])
        self.assertEqual(upgraded["ms"], 0)
        self.assertEqual(self.provider.plays, [(FIRST, 2)])

    def test_mobile_denial_never_masks_website_timeout_on_same_episode(self):
        # Web video 1 worked before. The next check timed out, and the
        # independent mobile provider reports protected for its own copy.
        self.provider.denied[FIRST, 1] = "protected"
        self.assertEqual(self.rows()[1]["availability"], "full")
        original = self.web._public
        def intermittent(sid, n, vid):
            if n == 1:
                raise SourceError("timeout")
            return original(sid, n, vid)
        with patch.object(self.web, "_public", side_effect=intermittent):
            targeted, cached = self.rows(1)[1], self.rows()[1]
        for row in (targeted, cached):
            self.assertEqual(row["availability"], "retry")
            self.assertTrue(row["retryable"] and row["web"])
            self.assertFalse(row["playable"])
            self.assertEqual(row["vid"], "web_vid_1")
            self.assertEqual(self.app.prepare(row["id"],"standard","")["error"], "official_only")
        self.assertEqual(self.rows(1)[1]["availability"], "full")
        self.assertEqual(self.provider.plays, [(FIRST, 1)])

    def test_unavailable_site_is_not_evidence_that_all_copies_are_protected(self):
        self.web.failure = "page_unavailable"
        self.assertEqual(self.rows(6)[6]["availability"], "retry")
        self.assertEqual(self.rows()[6]["availability"], "retry")
        self.web.failure = None
        self.assertEqual(self.rows()[6]["availability"], "protected")
        self.assertEqual(self.provider.plays, [(FIRST, 6)])

    def test_preview_without_eligible_mobile_alternative_has_no_upgrade_action(self):
        self.provider.listed[2] = False
        sample = self.rows(2)[2]
        self.assertTrue(sample["preview"])
        self.assertNotIn("can_check_full", sample)
        self.assertEqual(self.provider.plays, [])

    def test_protected_mobile_six_keeps_web_neighbors_and_never_grants_media(self):
        rows = self.rows(6)
        sixth = rows[6]
        self.assertEqual((sixth["availability"], sixth["origin"]), ("protected", "catalogue"))
        self.assertTrue(sixth["web"])  # Visible on the official site alone confers no stream.
        self.assertFalse(sixth["playable"])
        self.assertTrue(sixth["id"].startswith("97"))
        self.assertEqual(self.app.prepare(sixth["id"], "standard", "")["error"], "official_only")
        with self.assertRaises(NotPlayable):
            self.app.details.lookup(sixth["id"])
        for n in (1, 5, 7):
            self.assertEqual((rows[n]["availability"], rows[n]["origin"]), ("full", "web"))
            self.assertTrue(self.app.details.lookup(rows[n]["id"])[0]["playable"])
        self.assertEqual(self.rows(6)[6]["availability"], "protected")
        self.assertEqual(self.provider.plays, [(FIRST, 6)])
        self.web.full.add(6)
        self.assertEqual(self.rows(6)[6]["origin"], "web")
        self.assertEqual(self.provider.plays, [(FIRST, 6)])

    def test_protected_result_does_not_replace_independent_web_sample_or_block_another_show(self):
        self.provider.denied[FIRST, 2] = "protected"
        first = self.rows(2)[2]
        self.assertEqual((first["origin"], first["availability"], first["ms"]), ("web", "preview", 10000))
        second = self.rows(2, SECOND)[2]
        self.assertEqual((second["origin"], second["availability"]), ("mobile", "full"))
        self.assertNotEqual(first["id"], second["id"])
        self.assertEqual(self.provider.plays, [(FIRST, 2), (SECOND, 2)])

    def test_partner_precedence_revocation_and_guest_catalogue(self):
        self.grant()
        row = self.rows(3)[3]
        self.assertEqual((row["id"], row["origin"], row["availability"]), (PARTNER, "licensed", "full"))
        self.assertTrue(self.app.stream_guard(PARTNER))
        self.assertEqual(self.provider.plays, [])
        self.grants.valid.side_effect = None
        self.grants.valid.return_value = False
        self.assertEqual(self.app.prepare(PARTNER, "standard", "")["error"], "license_invalid")
        with self.assertRaisesRegex(NotPlayable, "license_invalid"):
            self.app.details.download(PARTNER, (), None, threading.Event())
        self.grants.download.assert_not_called()
        self.account.state = "guest"
        self.assertEqual(self.app.prepare(PARTNER, "standard", "")["error"], "account_required")
        self.grants.episodes.reset_mock()
        guest = self.rows()[3]
        self.assertFalse(guest["playable"])
        self.assertEqual(guest["availability"], "listed")
        self.grants.episodes.assert_not_called()

    def test_partner_revoked_during_copy_cannot_finish_as_authorized(self):
        self.grant()
        self.rows(3)
        self.grants.download.side_effect = lambda *_: setattr(self.account, "state", "expired")
        with self.assertRaisesRegex(NotPlayable, "account_required"):
            self.app.details.download(PARTNER, (), None, threading.Event())
        self.grants.download.assert_called_once()
        self.assertFalse(self.app.stream_guard(PARTNER))

    def test_account_cancel_revokes_both_web_and_mobile_and_cancels_queued_media(self):
        self.web.owner = {1}
        rows = self.rows(4)
        owner, ticket = rows[1]["id"], rows[4]["id"]
        self.assertTrue(owner.startswith("94") and ticket.startswith("96"))
        keys = [(owner, "lite"), (ticket, "lite")]
        jobs = [SimpleNamespace(cancel=threading.Event(), end=False, readers=0) for _ in keys]
        try:
            for key, job in zip(keys, jobs):
                self.app.jobs[key] = job
                self.app.demand.add(key)
            self.assertEqual(self.app.paired_status("cancel")["account"], "guest")
            for key, job in zip(keys, jobs):
                self.assertTrue(job.cancel.is_set())
                self.assertNotIn(key, self.app.demand)
                self.assertNotIn(key[0], self.app.known)
                self.assertFalse(self.app.stream_guard(key[0]))
            self.assertFalse(self.mobile.valid(ticket))
            self.assertEqual(self.app.prepare(ticket, "lite", "")["error"], "expired")
            self.assertEqual(self.app.prepare(owner, "lite", "")["error"], "account_required")
            self.app.remember([rows[4], rows[1]])
            self.assertNotIn(ticket, self.app.known)
            self.assertNotIn(owner, self.app.known)
        finally:
            for key in keys:
                self.app.jobs.pop(key, None)
                self.app.demand.discard(key)
        self.account.state = "signed_in"
        again = self.rows(4)
        self.assertNotEqual(again[1]["id"], owner)
        self.assertNotEqual(again[4]["id"], ticket)

    def test_same_number_in_different_series_never_reuses_ticket_or_preloads_other_show(self):
        first = self.rows(4)[4]
        second = self.rows(4, SECOND)[4]
        self.assertNotEqual(first["id"], second["id"])
        self.assertEqual(self.provider.plays, [(FIRST, 4), (SECOND, 4)])
        self.assertEqual(self.app.known[first["id"]]["series_id"], FIRST)
        self.assertEqual(self.app.known[second["id"]]["series_id"], SECOND)
        wrong_next = self.rows(5, SECOND)[5]["id"]
        right_next = self.rows(5)[5]["id"]
        # Use a real web vid here so the identity check is what denies the wrong show.
        self.assertEqual(self.app.open_official(SECOND, right_next)["error"], "not_found")
        self.account.open_series.assert_not_called()
        self.assertTrue(self.app.open_official(FIRST, right_next)["opened"])
        self.account.open_series.assert_called_once_with(FIRST, "web_vid_5")
        with patch.object(vod.Gateway, "prepare", return_value={"status":"ready","licensed":True}) as encode:
            public = self.app.prepare(first["id"], "standard", wrong_next)
            encode.assert_called_once_with(first["id"], "standard", "")
            self.assertNotIn("licensed", public)
            self.app.prepare(first["id"], "standard", right_next)
            encode.assert_called_with(first["id"], "standard", right_next)
        self.assertTrue(self.app.details.lookup(first["id"])[0]["licensed"])

    def test_expired_or_withdrawn_catalogue_ticket_cannot_reopen(self):
        ticket = self.rows(4)[4]["id"]
        self.assertTrue(self.app.stream_guard(ticket))
        self.clock += 181
        self.provider.listed[4] = False
        self.assertEqual(self.rows(4)[4]["availability"], "restricted")
        self.assertEqual(self.app.prepare(ticket, "standard", "")["error"], "expired")
        self.assertFalse(self.app.stream_guard(ticket))
        with self.assertRaisesRegex(NotPlayable, "expired"):
            self.app.details.download(ticket, (), None, threading.Event())
        self.clock += 181
        self.provider.listed[4] = True
        fresh = self.rows(4)[4]["id"]
        self.assertNotEqual(ticket, fresh)
        self.clock += 301
        self.assertFalse(self.app.stream_guard(fresh))

    def test_encoder_completion_rechecks_ticket_and_wont_return_a_stale_stream(self):
        ticket = self.rows(4)[4]["id"]
        def expire(*_):
            self.clock += 301
            return {"status": "ready", "stream": "must-not-leave-gateway", "licensed": True}
        with patch.object(vod.Gateway, "prepare", side_effect=expire):
            result = self.app.prepare(ticket, "standard", "")
        self.assertEqual(result["error"], "expired")
        self.assertNotIn("stream", result)
        self.assertFalse(self.app.stream_guard(ticket))

    def test_inflight_mobile_result_cannot_republish_after_session_replacement(self):
        started, release = threading.Event(), threading.Event()
        def blocked():
            started.set()
            if not release.wait(3):
                raise AssertionError("test failed to release the provider")
        self.provider.before_reply = blocked
        pending = []
        submit = self.app.readers.submit
        def capture(*args):
            pending.append(submit(*args))
            return pending[-1]
        with patch.object(self.app.readers, "submit", side_effect=capture):
            try:
                self.assertIs(self.app.feed("episodes", FIRST, episode=4), vod.WAIT)
                self.assertTrue(started.wait(2))
                self.account._session_blob = b"fixture-session-two"
                self.assertEqual(self.app.account_status()["account"], "signed_in")
            finally:
                release.set()
            pending[0].result(timeout=3)
        self.assertFalse(any(eid.startswith("96") for eid in self.app.known))
        self.assertFalse(any(key[0]=="episodes" for key in self.app.pages))
        self.provider.before_reply = None
        ticket = self.rows(4)[4]["id"]
        self.assertTrue(self.app.stream_guard(ticket))
        self.assertEqual(self.provider.plays, [(FIRST, 4), (FIRST, 4)])

    def test_sparse_merged_pagination_checks_only_visible_web_numbers(self):
        self.web.total = 31
        self.web.listed = self.web.full = {1, 16, 17, 31}
        self.web.samples = set()
        self.provider.listed = {n: True for n in range(2, 16)}
        page = self.page(episode=31)
        self.assertEqual(page["offset"], 15)
        self.assertEqual([r["number"] for r in page["items"]], [16, 17, 31])
        self.assertFalse(page["more"])
        self.assertTrue(all(r["origin"]=="web" and r["playable"] for r in page["items"]))
        self.assertCountEqual(self.web.checked, [(FIRST, n) for n in (16, 17, 31)])
        self.assertEqual(self.provider.plays, [])

    def test_partner_only_slot_moves_web_episode_to_the_correct_page(self):
        self.web.total = 31
        self.web.listed = self.web.full = {1, 16, 17, 31}
        self.web.samples = set()
        self.provider.listed = {n: True for n in range(2, 15)}
        self.grants.episodes.return_value = [
            dict(id=PARTNER, number=15, title="Partner", ms=0, playable=True, preview=False, licensed=True)]
        self.grants.valid.return_value = True
        page = self.page(episode=31)
        self.assertEqual(page["offset"], 15)
        self.assertEqual([(r["number"], r["availability"]) for r in page["items"]],
                         [(16, "full"), (17, "full"), (31, "full")])
        self.assertCountEqual(self.web.checked, [(FIRST, n) for n in (16, 17, 31)])
        self.assertEqual(self.provider.plays, [])

    def test_larger_mobile_total_preserves_verified_web_visibility(self):
        self.provider.listed[15] = True
        page = self.page()
        self.assertEqual(page["series"]["total"], 15)
        self.assertEqual(page["web_count"], 6)
        self.assertEqual([r["number"] for r in page["items"] if r["web"]], [1, 2, 3, 5, 6, 7])
        self.assertEqual(self.provider.plays, [])

    def test_web_outage_uses_independent_metadata_but_verification_failure_does_not(self):
        self.web.failure = "page_unavailable"
        data = self.page(4)
        self.assertEqual(data["web_count"], -1)
        self.assertEqual(data["series"]["title"], "Mobile 1")
        rows = {r["number"]: r for r in data["items"]}
        self.assertNotIn(5, rows)
        self.assertEqual(rows[4]["origin"], "mobile")
        self.web.failure = "verification_required"
        self.assertEqual(self.page(4)["error"], "verification_required")
        self.assertFalse(self.app.stream_guard(rows[4]["id"]))
        self.assertEqual(self.provider.plays, [(FIRST, 4)])

    def test_mobile_outage_leaves_public_web_playback_available(self):
        self.provider.no_index = True
        data = self.page(5)
        self.assertEqual((data["mobile_count"], data["catalogue"]), (-1, "web"))
        rows = {r["number"]: r for r in data["items"]}
        self.assertEqual(rows[5]["availability"], "full")
        self.assertFalse(rows[6]["playable"])
        self.assertNotIn(4, rows)
        self.assertEqual(self.provider.plays, [])

    def test_standalone_local_manifest_does_not_contact_other_sources(self):
        directory = self.library/FIRST
        directory.mkdir()
        (directory/"series.json").write_text(json.dumps({"title":"Local","total":6}), encoding="utf-8")
        (directory/"6.mp4").write_bytes(b"fixture")
        self.web.failure = "verification_required"
        self.grant()
        data = self.page(6)
        self.assertEqual(data["catalogue"], "local")
        self.assertEqual([(row["number"], row["origin"]) for row in data["items"]], [(6, "local")])
        self.assertEqual(self.provider.calls, [])
        self.grants.episodes.assert_not_called()

    def test_web_outage_merges_local_six_into_mobile_directory_without_a_media_request(self):
        folder = self.library / FIRST
        folder.mkdir()
        track = folder / "006.mp4"
        track.write_bytes(b"\x00\x00\x00 ftypisom" + b"\0" * 110000)
        self.web.failure = "page_unavailable"
        page = self.page(6)
        self.assertEqual((page["catalogue"], page["series"]["title"], page["web_count"]),
                         ("merged", "Mobile 1", -1))
        rows = {row["number"]: row for row in page["items"]}
        self.assertEqual(set(rows), set(self.provider.listed))
        sixth = rows[6]
        self.assertEqual((sixth["origin"], sixth["availability"], sixth["ms"]), ("local", "full", 0))
        self.assertTrue(sixth["playable"])
        self.assertFalse(sixth["web"] or sixth["vid"] or sixth["preview"])
        self.assertNotIn("retryable", sixth)
        self.assertNotIn(str(self.library), json.dumps(page))
        self.assertEqual(self.provider.plays, [])
        output = self.library.parent / "copy.mp4"
        self.app.details.download(sixth["id"], (), output, threading.Event())
        self.assertEqual(output.read_bytes(), track.read_bytes())
        self.web.failure = None
        self.assertEqual(self.rows(6)[6]["id"], sixth["id"])
        self.assertEqual(self.provider.plays, [])
        track.unlink()
        self.assertEqual(self.rows(6)[6]["availability"], "protected")
        self.assertEqual(self.provider.plays, [(FIRST, 6)])
        with self.assertRaisesRegex(NotPlayable, "not_found"):
            self.app.details.download(sixth["id"], (), output, threading.Event())

    def test_web_and_mobile_down_no_manifest_only_current_show_files_survive(self):
        self.provider.no_index = True
        self.web.failure = "timeout"
        for sid, names in ((FIRST, ["06.mp4", "017.mp4", "106.mp4"]), (SECOND, ["07.mp4"])):
            folder = self.library / sid
            folder.mkdir()
            for name in names:
                (folder / name).write_bytes(b"local")
        data = self.page(106)
        self.assertEqual((data["catalogue"], data["web_count"], data["mobile_count"]), ("local", -1, -1))
        self.assertEqual(data["series"]["total"], 106)
        self.assertEqual([(r["number"], r["origin"]) for r in data["items"]],
                         [(6, "local"), (17, "local"), (106, "local")])
        self.assertEqual(list(self.rows(7, SECOND)), [7])
        self.assertEqual(self.provider.plays, [])
        self.assertEqual(self.web.home("local"), [])

    def test_sparse_local_supplements_and_terminal_episode_use_real_numbers(self):
        self.web.failure = "not_found"
        self.provider.listed = {n: False for n in range(1, 107) if n not in (16, 105)}
        folder = self.library / FIRST
        folder.mkdir()
        for name in ("006.mp4", "016.mp4", "075.mp4", "105.mp4", "106.mp4"):
            (folder / name).write_bytes(b"local")
        for number, offset in ((6, 0), (16, 15), (75, 60), (105, 90), (106, 105)):
            with self.subTest(number=number):
                page = self.page(number)
                self.assertEqual(page["offset"], offset)
                self.assertEqual(page["more"], number != 106)
                rows = {r["number"]: r for r in page["items"]}
                self.assertEqual((rows[number]["origin"], rows[number]["availability"]), ("local", "full"))
                self.assertEqual(self.app.known[rows[number]["id"]]["series_id"], FIRST)
                if number == 6:
                    self.assertEqual(rows[7]["availability"], "restricted")
        self.assertEqual(self.provider.plays, [])

    def test_wrong_mobile_index_is_not_used_to_name_or_fill_local_supplements(self):
        folder = self.library / FIRST
        folder.mkdir()
        (folder / "06.mp4").write_bytes(b"local")
        self.web.failure = "read_failed"
        wrong = self.mobile.index(SECOND)
        with patch.object(self.mobile, "index", return_value=wrong):
            page = self.page(6)
        self.assertNotEqual(page["series"]["title"], wrong.title)
        self.assertEqual(page["series"]["id"], FIRST)
        self.assertEqual([(r["number"], r["origin"]) for r in page["items"]], [(6, "local")])
        self.assertEqual(self.provider.plays, [])

    def test_duplicate_six_does_not_override_protected_mobile_response(self):
        folder = self.library / FIRST
        folder.mkdir()
        for name in ("6.mp4", "006.mp4"):
            (folder / name).write_bytes(b"ambiguous")
        row = self.rows(6)[6]
        self.assertEqual((row["availability"], row["playable"]), ("protected", False))
        self.assertEqual(self.provider.plays, [(FIRST, 6)])

    def test_explicit_web_denial_does_not_enter_local_or_mobile_fallback(self):
        folder = self.library / FIRST
        folder.mkdir()
        (folder / "006.mp4").write_bytes(b"local")
        for error in ("verification_required", "account_required", "official_only", "restricted", "protected"):
            with self.subTest(error=error):
                self.web.failure = error
                self.assertEqual(self.page(6)["error"], error)
                self.assertFalse(self.app.known)
        self.assertEqual(self.provider.plays, [])


if __name__ == "__main__":
    unittest.main()
