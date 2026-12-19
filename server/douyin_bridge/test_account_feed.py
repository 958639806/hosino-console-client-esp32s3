"""Offline checks for the paired user's profile adapter. Uses synthetic data only."""
import hashlib
import shutil
import subprocess
import sys
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import account_feed as account
finally:
    sys.path.pop(0)

SELF = account.ORIGIN + "/user/self"
OWNER = dict(nickname="沙丘", identity="sample-user", signature="模拟签名",
             following="0", followers="913", liked="2.3万", works="48")


def row(n, category="video", **other):
    return dict(href=account.ORIGIN + "/" + category + "/" + str(10**18+n), **other)


def snap(nums=(), **opts):
    view = dict(profile=OWNER, active=True, rows=[row(i) for i in nums])
    return {**view, **opts}


class AccountFeedTests(unittest.TestCase):
    def page(self, *states):
        self.now = 1.0
        self.context = Mock()
        page = self.context.new_page.return_value
        self.page_obj = page
        page.url = SELF
        views = iter(states)
        def evaluate(script, *args):
            if script == account.SCROLL:
                return True
            self.assertEqual(script, account.SNAPSHOT)
            return next(views, states[-1])
        page.evaluate.side_effect = evaluate
        def wait(ms):
            self.now += ms / 1000
        page.wait_for_timeout.side_effect = wait
        clock = patch.object(account.time, "monotonic", side_effect=lambda: self.now)
        clock.start()
        self.addCleanup(clock.stop)
        return page

    def read(self, tab="me", off=0, budget=10):
        try:
            return account.read_self(self.context, tab, off, budget)
        finally:
            self.page_obj.close.assert_called_once()

    def test_input_validation_before_browser_open(self):
        context = Mock()
        for tab, off in (("my_posts", True), ("me", 12), ("my_likes", 1), ("my_favorites", -12),
                         ("my_history", 132), ("other_user", 0), (["me"], 0)):
            with self.assertRaisesRegex(account.FeedError, "invalid_query"):
                account.read_self(context, tab, off)
        context.new_page.assert_not_called()

    def test_fast_path_checks_self_navigation_during_list_read(self):
        page=self.page(snap(range(13)))
        session=self.context.new_cdp_session.return_value
        session.send.return_value={"frameTree":{"frame":{"id":"main"}}}
        def snapshot(*_):
            session.on.call_args.args[1]({"requestId":"r","resourceType":"Document",
                "frameId":"main","request":{"url":account.ORIGIN+"/user/someone-else"}})
            session.send.assert_called_with("Fetch.failRequest",
                                            {"requestId":"r","errorReason":"BlockedByClient"})
            return snap(range(13))
        page.evaluate.side_effect=snapshot
        with self.assertRaisesRegex(account.FeedError,"unexpected_page"):
            self.read("my_posts")
        self.assertEqual(page.goto.call_args.kwargs["wait_until"],"commit")
        page.route.assert_not_called()
        session.detach.assert_called_once_with()

    def test_full_profile_and_extra_row_do_not_wait_for_optional_media(self):
        page=self.page({"pending":True},snap(range(13)))
        data=self.read("my_likes")
        self.assertEqual(len(data["items"]),12)
        self.assertTrue(data["more"])
        page.wait_for_timeout.assert_called_once_with(120)
        page.wait_for_function.assert_called_once_with(
            unittest.mock.ANY,arg="account",polling=120,timeout=4200)

    def test_profile_ready_probe_never_returns_unvalidated_account(self):
        page=self.page({"error":"login_required"},snap(range(13)))
        page.wait_for_function.side_effect=TimeoutError()
        with self.assertRaisesRegex(account.FeedError,"login_required"):
            self.read("my_posts")
        self.assertEqual(page.evaluate.call_count,1)
        self.assertEqual(page.goto.call_count,1)

    def test_known_short_post_count_and_partial_likes_have_bounded_wait(self):
        self.page(snap([1,2],profile={**OWNER,"works":"2"}))
        self.assertEqual(len(self.read("my_posts")["items"]),2)
        self.assertLess(self.now-1,1.0)
        self.page(snap([1,2],profile={**OWNER,"works":"2"}),snap(range(18)))
        data=self.read("my_likes")
        self.assertTrue(data["more"])
        self.assertEqual(len(data["items"]),12)
        self.page(snap([1,2]))
        self.assertEqual(len(self.read("my_history")["items"]),2)
        self.assertLess(self.now-1,2.7)

    def test_pending_shell_then_login_never_exposes_cards(self):
        self.page({"pending":True},{"error":"login_required"},snap(range(15)))
        with self.assertRaisesRegex(account.FeedError,"login_required"):
            self.read("my_history")

    def test_owner_only_and_redirect_gates(self):
        self.assertIsNone(account._gate(SELF + "?showTab=like"))
        for url, msg in ((account.ORIGIN + "/login", "login_required"),
                         (account.ORIGIN + "/verify", "verification_required"),
                         (account.ORIGIN + "/user/other", "unexpected_page"),
                         ("https://www.douyin.com.evil.invalid/user/self", "unexpected_page")):
            with self.subTest(url=url):
                self.assertEqual(account._gate(url), msg)
        page = self.page(snap())
        def goto(*args, **kwargs):
            route = Mock()
            route.request.frame = page.main_frame
            route.request.is_navigation_request.return_value = True
            route.request.url = account.ORIGIN + "/login"
            page.route.call_args[0][1](route)
            route.abort.assert_called_once()
            route.continue_.assert_not_called()
            raise RuntimeError()
        page.goto.side_effect = goto
        with self.assertRaisesRegex(account.FeedError, "login_required"):
            self.read()

    def test_late_hydration_and_no_identity_on_wire(self):
        incomplete = {**OWNER, "following": "", "liked": "", "followers": ""}
        self.page({"pending":True}, *([snap(profile=incomplete)]*10), snap(profile={**OWNER, "signature":""}))
        data = self.read()
        self.assertGreater(self.now, 3.0)
        self.assertEqual(data["profile"], {k:v for k,v in OWNER.items() if k != "identity"})
        self.assertEqual(data["account_key"], hashlib.sha256(b"sample-user").hexdigest())
        self.assertEqual(data["items"], [])

    def test_partial_metrics_return_bounded_and_do_not_invent_zero(self):
        self.page(snap(profile={**OWNER, "liked": "隐藏", "followers": 0}))
        data = self.read()
        self.assertEqual(data["profile"]["followers"], "0")
        self.assertEqual(data["profile"]["liked"], "")
        self.assertLess(self.now, 8.0)

    def test_only_own_labels_and_visible_list_are_used(self):
        page = self.page(snap([52], active=False), snap(range(13)))
        data = self.read("my_posts")
        self.assertEqual(page.goto.call_args[0][0], SELF)
        self.assertEqual([e["id"] for e in data["items"]], [str(10**18+i) for i in range(12)])
        self.assertTrue(data["more"])
        self.assertTrue(all(row["author"] == OWNER["nickname"] for row in data["items"]))

    def test_lists_never_mix_two_accounts(self):
        self.page(snap([0,1]), snap([2,3],profile={**OWNER, "identity":"another-user"}))
        with self.assertRaisesRegex(account.FeedError, "profile_unavailable"):
            self.read("my_likes")

    def test_scoped_links_and_metadata(self):
        items = account._rows([row(1, "note"), row(2, restricted=True), row(3, seconds=180),
                               row(4, seconds=181), row(5, seconds=-1), row(6, seconds=0),
                               row(7, seconds=992222), row(8, "room"), None,
                               dict(href="https://not-douyin.invalid/video/1000000000000000000")])
        self.assertEqual([e["playable"] for e in items.values()], [False,False,True,False,False,True,False])
        account._rows([row(6, restricted=True), row(3, seconds=241), row(4, seconds=10)], result=items)
        self.assertTrue(all(not e["playable"] for e in items.values()))

    def test_virtualized_works_and_overlap(self):
        page = self.page(snap(range(10)), snap(range(9,20)), snap(range(15,30)))
        data = self.read("my_favorites", 12)
        self.assertEqual(page.goto.call_args[0][0], SELF + "?showTab=favorite_collection")
        self.assertEqual([x["id"] for x in data["items"]], [str(10**18+i) for i in range(12,24)])
        self.assertTrue(data["more"])

    def test_paging_limit(self):
        self.page(snap(range(144)))
        data = self.read("my_history",120)
        self.assertEqual(data["offset"],120)
        self.assertEqual(len(data["items"]),12)
        self.assertFalse(data["more"])

    def test_empty_state_differs_from_timeout_or_disabled(self):
        self.page(snap(empty=True))
        self.assertFalse(self.read("my_favorites")["items"])
        for state, why in ((snap(disabled=True), "history_disabled"), (snap(), "section_unavailable"),
                           ({"pending":True}, "profile_unavailable"),
                           ({"error":"verification_required"}, "verification_required"),
                           ({"error":"login_required"}, "login_required")):
            self.page(state)
            with self.assertRaisesRegex(account.FeedError, why):
                self.read("my_history", budget=2)

    @unittest.skipUnless(shutil.which("node"), "JavaScript syntax check requires node")
    def test_selectors_parse(self):
        subprocess.run(["node", "--check", "-"], input="("+account.SNAPSHOT+");("+account.SCROLL+");",
                       check=True, text=True, capture_output=True)


if __name__ == "__main__":
    unittest.main()
