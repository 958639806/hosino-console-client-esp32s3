"""Offline account, routing, rendering-data and replay tests. No live Bilibili traffic."""
from collections import deque
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import tempfile
from threading import RLock
import time
import unittest
from unittest.mock import patch

from bili import BiliClient, avatar_url, video_row
from common import ApiError
from direct_messages import DirectMessages, DM_ROUTES, DND, HISTORY, SEND, SESSION, message, photo
from extras import notification, person
from watch import WatchFeatures, comment_row
import test_backend

ME, THEM = 18, 91
SEQ, KEY = 1152921504606846991, 7310000000000000073
VIDEO = "BV13x41117TL"
AVATAR = "https://i2.hdslb.com/bfs/face/abc.jpg"
NAV = {"wbi_img": {"img_url": "https://i0.hdslb.com/" + "a" * 32 + ".png",
                   "sub_url": "https://i0.hdslb.com/" + "b" * 32 + ".png"}}
PEERS = {str(THEM): {"mid": str(THEM), "name": "联系人", "face": AVATAR}}
CURRENT = {"talker_id": THEM, "session_type": 1, "top_ts": 0, "is_dnd": 1}
REQUEST = {"mid": THEM, "account_mid": ME, "text": "测试文字🙂", "confirmed": True, "request_id": "abcdefgh01234567"}
RECALL = {"mid": THEM, "account_mid": ME, "id": str(KEY), "confirmed": True, "request_id": "aaaaaaaa01234567"}


def event(seq=SEQ, *, mine=False, **kw):
    sender, target = (ME, THEM) if mine else (THEM, ME)
    row = {"sender_uid": sender, "receiver_id": target, "receiver_type": 1, "msg_seqno": seq,
           "timestamp": int(time.time()) - 5, "msg_type": 1, "msg_key": KEY, "msg_status": 0,
           "content": json.dumps({"content": "Hello, <3 & 🙂"})}
    row.update(kw)
    return row


class Source:
    cached = BiliClient.cached

    def __init__(self, *responses):
        self.responses = deque(responses)
        self.account = ME
        self.lock = RLock()
        self.cache = {}
        self.calls = []
        self.csrf = "fixture-csrf"

    def require_account(self):
        if not self.account:
            raise ApiError("login_required", "请登录", 401)
        return {"mid": self.account}

    def cookie(self, name):
        return {"DedeUserID": str(self.account), "SESSDATA": "fixture-session", "bili_jct": self.csrf}[name]

    def request(self, path, params=None, **kw):
        self.calls.append((path, params, kw))
        value = self.responses.popleft()
        if isinstance(value, Exception):
            raise value
        return value


class ProfileTests(unittest.TestCase):
    def test_avatar_and_extra_lists(self):
        resized = AVATAR.replace("https:", "") + "@96w_96h_1c.webp"
        self.assertEqual(avatar_url(resized), AVATAR)
        self.assertEqual(person({"upic": resized})["avatar"], AVATAR)
        self.assertEqual(person({"face": resized})["avatar"], AVATAR)
        item = notification({"id": 12, "user": {"mid": "11", "avatar": resized}}, "reply")
        self.assertEqual((item["avatar"], item["author_mid"]), (AVATAR, 11))
        source = Source({"isLogin": True, "mid": 24, "face": AVATAR.replace("https:", "http:")})
        self.assertEqual(BiliClient._account_profile(source)["avatar"], AVATAR)
        comment = {"rpid": 12, "member": {"mid": "91", "avatar": resized}, "content": {"message": "hello"}}
        self.assertEqual(comment_row(comment)["avatar"], AVATAR)
        for invalid in ("https://malicious.invalid/bfs/im/a.jpg", AVATAR + "?token=private",
                        AVATAR + "#fragment", "https://i2.hdslb.com@evil.invalid/bfs/face/a.jpg"):
            self.assertFalse(avatar_url(invalid))

    def test_rows_have_real_counts_with_explicit_unknown(self):
        row = {"bvid": VIDEO, "owner": {"mid": 123, "face": AVATAR}, "stat": {"view": 3512, "danmaku": 42,
                "like": 11, "coin": 0, "favorite": "21", "share": 3, "reply": 99}}
        source = Source({"list": [row]})
        source.cache[("feed", 1)] = (time.monotonic() + 30, {"items": []})
        item = BiliClient.feed(source, 1)["items"][0]
        self.assertEqual((item["author_mid"], item["author_avatar"], item["view_count"], item["danmaku_count"]),
                         (123, AVATAR, 3512, 42))
        source.detail_raw = lambda _: row
        detail = BiliClient.detail(source, VIDEO)
        self.assertEqual([detail[k+"_count"] for k in ("like", "coin", "favorite", "share", "reply")], [11, 0, 21, 3, 99])
        self.assertEqual(video_row({"play": "104", "video_review": "9"})["danmaku_count"], 9)
        self.assertEqual(video_row({"cnt_info": {"play": 321}})["view_count"], 321)
        for v in ("-", "1.3万", True, 2**53, -1, {}):
            self.assertIsNone(video_row({"stat": {"view": v}})["view_count"])


class Operations(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.directory = Path(temp.name)
        self.new()

    def new(self, *responses):
        self.source = Source(*responses)
        self.api = DirectMessages(self.source, WatchFeatures(self.source), self.directory)

    def get(self, path="messages", **query):
        if path == "messages":
            query.setdefault("mid", str(THEM))
        return self.api.dispatch("GET", "/v1/dm/" + path, query, {})

    def post(self, body=REQUEST, path="send"):
        return self.api.dispatch("POST", "/v1/dm/" + path, {}, body)

    def test_get_sessions_batch_and_filter(self):
        item = {**CURRENT, "last_msg": event(), "session_ts": 1760000000000000, "unread_count": 3}
        self.new({"session_list": [item, {**item, "talker_id": 50, "session_type": 2},
                                  {**item, "talker_id": 51, "system_msg_type": 5},
                                  {**item, "talker_id": 52, "is_intercept": 1}], "has_more": 1},
                 PEERS, {"session_list": None})
        a = self.get("sessions")
        self.assertEqual((a["page"], a["has_more"], a["account_mid"], len(a["items"])), (1, True, ME, 1))
        row = a["items"][0]
        self.assertEqual((row["unread"], row["seq"], row["avatar"], row["name"]), (3, str(SEQ), AVATAR, "联系人"))
        self.assertTrue(row["muted"])
        self.assertFalse(row["pinned"])
        self.assertEqual(self.source.calls[1][1], {"uids": str(THEM)})
        self.assertFalse(self.get("sessions", page="2")["has_more"])
        self.assertEqual(self.source.calls[-1][1]["end_ts"], 1760000000000000)
        self.assertTrue(all("form" not in options for _, _, options in self.source.calls))

    def test_private_history_order_precision_cursor_and_read(self):
        self.new(NAV, {"messages": [event(), event(SEQ-1, mine=True), event(SEQ-2, sender_uid=123)], "has_more": 1},
                 PEERS, CURRENT, {"messages": [event(SEQ-4), event(SEQ-3)], "has_more": False}, {})
        data = self.get()
        self.assertEqual((data["account_mid"], data["mid"], data["latest_seq"]), (ME, THEM, str(SEQ)))
        self.assertEqual([item["seq"] for item in data["items"]], [str(SEQ-1), str(SEQ)])
        self.assertEqual(data["items"][0]["text"], "Hello, <3 & 🙂")
        self.assertEqual((data["items"][0]["mine"], data["items"][1]["mine"]), (True, False))
        self.assertTrue(data["items"][0]["can_recall"])
        self.assertFalse(data["items"][1]["can_recall"])
        self.assertEqual(self.source.calls[1][0], HISTORY)
        self.assertEqual(self.source.calls[1][2]["service"], "dm")
        self.assertIn("w_rid", self.source.calls[1][1])
        older = self.get(page="2")
        self.assertEqual(self.source.calls[-1][1]["end_seqno"], str(SEQ-2))
        self.assertEqual(older["latest_seq"], str(SEQ))
        self.assertEqual([item["seq"] for item in older["items"]], [str(SEQ-4), str(SEQ-3)])
        self.assertTrue(all("form" not in opts for _, _, opts in self.source.calls))
        for mid, seq in ((THEM, SEQ), (THEM, str(SEQ+1)), (THEM+1, str(SEQ))):
            with self.assertRaises(ApiError):
                self.post({"mid": mid, "seq": seq, "account_mid": ME}, "read")
        self.assertEqual(self.post({"mid": THEM, "seq": str(SEQ), "account_mid": ME}, "read"), {"read": True})
        path, params, opts = self.source.calls[-1]
        self.assertEqual((path, opts["form"]["ack_seqno"], opts["form"]["talker_id"]),
                         (SESSION+"update_ack", str(SEQ), THEM))

    def test_cross_scope_and_revoked_content(self):
        for override in ({"receiver_type": 2}, {"sender_uid": 3}, {"receiver_id": 3},
                         {"msg_status": 2}, {"sys_cancel": True}, {"msg_type": 5}):
            self.assertIsNone(message(event(**override), ME, THEM))
        for status in (1, 2, 50, 88, -1):
            result = message(event(msg_status=status, content='{"content":"never retained"}'), ME, THEM)
            self.assertNotIn("never retained", str(result))
        self.assertEqual(message(event(msg_status=1), ME, THEM)["kind"], "withdrawn")

    def test_images_and_video_cards(self):
        image = "https://message.biliimg.com/bfs/im_new/image.jpg"
        self.assertEqual(photo(image), "https://i0.hdslb.com/bfs/im_new/image.jpg")
        for url in (image+"?token=secret", image.replace(".com/", ".com.invalid/"), "https://example.org/danger.jpg"):
            self.assertFalse(photo(url))
        self.assertEqual(message(event(msg_type=2, content={"url": image}), ME, THEM)["kind"], "image")
        self.assertEqual(message(event(msg_type=11, content={"bvid": VIDEO}), ME, THEM)["bvid"], VIDEO)
        self.assertFalse(message(event(msg_type=7, content={"bvid": "untrusted"}), ME, THEM)["bvid"])
        self.assertEqual(len(message(event(content={"content": "🙂"*1000}), ME, THEM)["text"].encode()), 768)

    def test_cross_account_and_bad_shapes_never_write(self):
        for patch_body in ({"account_mid": ME+1}, {"mid": ME}, {"confirmed": 1}, {"request_id": "short"},
                           {"text": " "}, {"text": "a"*769}, {"text": "\x00"}, {"extra": True}):
            with self.assertRaises(ApiError):
                self.post({**REQUEST, **patch_body})
        self.source.csrf = ""
        with self.assertRaises(ApiError):
            self.post()
        self.source.account = 0
        with self.assertRaises(ApiError):
            self.get("sessions")
        self.assertFalse(self.source.calls)

    def test_page_and_read_do_not_cross_accounts(self):
        self.new(NAV, {"messages": [event()], "has_more": True}, PEERS, CURRENT)
        self.get()
        self.source.account = ME+2
        with self.assertRaises(ApiError):
            self.get(page=2)
        with self.assertRaises(ApiError):
            self.post({"account_mid": ME+2, "mid": THEM, "seq": str(SEQ)}, "read")
        self.assertFalse(any("form" in opt for _, _, opt in self.source.calls))

    def test_send_once_across_threads_and_process_restart(self):
        self.new(NAV, {"msg_key": KEY})
        def one(_):
            try:
                return self.post()
            except ApiError as error:
                return error.code
        with ThreadPoolExecutor(3) as executor:
            outcomes = list(executor.map(one, range(3)))
        self.assertEqual(outcomes.count({"sent": True, "id": str(KEY)}), 1)
        self.assertEqual(outcomes.count("dm_duplicate"), 2)
        self.assertEqual(len(self.source.calls), 2)
        path, params, opts = self.source.calls[-1]
        self.assertEqual((path, opts["service"]), (SEND, "dm"))
        self.assertEqual(params["w_receiver_id"], str(THEM))
        self.assertTrue(params["w_rid"])
        form = opts["form"]
        self.assertEqual(form["msg[sender_uid]"], ME)
        self.assertEqual(form["msg[receiver_id]"], THEM)
        self.assertEqual(json.loads(form["msg[content]"])["content"], REQUEST["text"])
        self.assertEqual(form["csrf"], self.source.csrf)
        saved = self.api.claims.read_text("utf8")
        for secret in (REQUEST["text"], REQUEST["request_id"], self.source.csrf):
            self.assertNotIn(secret, saved)
        self.new(NAV)
        self.assertEqual(one(3), "dm_duplicate")
        self.assertFalse(any("form" in opt for _, _, opt in self.source.calls))

    def test_post_error_is_not_replayed(self):
        self.new(NAV, ApiError("upstream_network", "timeout", 502))
        for code in ("dm_unconfirmed", "dm_duplicate"):
            with self.assertRaises(ApiError) as caught:
                self.post()
            self.assertEqual(caught.exception.code, code)
        self.assertEqual(len(self.source.calls), 2)

    def test_refused_and_missing_receipt(self):
        self.new(NAV, ApiError("upstream_code_25003", "privacy", 502), {})
        for i, code in enumerate(("dm_refused", "dm_unconfirmed")):
            with self.assertRaises(ApiError) as caught:
                self.post({**REQUEST, "request_id": REQUEST["request_id"]+str(i)})
            self.assertEqual(caught.exception.code, code)

    def test_recall_only_bound_own_fresh_message(self):
        self.new(NAV, {"messages": [event(mine=True)]}, PEERS, CURRENT, {"msg_key": KEY+1})
        self.get()
        for change in ({"id": "1"}, {"mid": THEM+1}, {"confirmed": False}):
            with self.assertRaises(ApiError):
                self.post({**RECALL, **change}, "recall")
        with patch("direct_messages.time.time", return_value=time.time()+121), self.assertRaises(ApiError):
            self.post(RECALL, "recall")
        self.assertEqual(self.post(RECALL, "recall"), {"recalled": True, "id": str(KEY)})
        self.assertEqual(self.source.calls[-1][2]["form"]["msg[msg_type]"], 5)
        self.assertEqual(self.source.calls[-1][2]["form"]["msg[content]"], str(KEY))
        with self.assertRaises(ApiError):
            self.post(RECALL, "recall")

    def test_pin_mute_noop_and_verify(self):
        body = {"account_mid": ME, "mid": THEM, "action": "pin", "value": True, "confirmed": True}
        self.new(CURRENT, {}, {**CURRENT, "top_ts": 123}, CURRENT, {}, {**CURRENT, "is_dnd": 0}, CURRENT)
        self.assertTrue(self.post(body, "settings")["confirmed"])
        self.assertEqual(self.source.calls[1][0], SESSION+"set_top")
        self.assertEqual(self.source.calls[1][2]["form"]["op_type"], 0)
        self.assertTrue(self.post({**body, "action": "mute", "value": False}, "settings")["confirmed"])
        self.assertEqual(self.source.calls[4][0], DND)
        self.assertEqual(self.source.calls[4][2]["form"]["setting"], 0)
        self.post({**body, "value": False}, "settings")
        self.assertEqual(len(self.source.calls), 7)

    def test_settings_missing_or_readback_differs(self):
        body = {"account_mid": ME, "mid": THEM, "action": "pin", "value": True, "confirmed": True}
        self.new({}, CURRENT, {}, CURRENT)
        for code in ("dm_setting_unavailable", "dm_unconfirmed"):
            with self.assertRaises(ApiError) as caught:
                self.post(body, "settings")
            self.assertEqual(caught.exception.code, code)

    def test_no_write_when_dedupe_record_unavailable(self):
        self.new(NAV)
        self.api.claims.write_text("{", encoding="utf8")
        with self.assertRaises(ApiError):
            self.post()
        self.assertTrue(all("form" not in opt for _, _, opt in self.source.calls))


class RouteTests(unittest.TestCase):
    setUp = test_backend.HTTPTests.setUp
    tearDown = test_backend.HTTPTests.tearDown
    request = test_backend.HTTPTests.request

    def test_all_dm_routes_are_https_and_bearer_only(self):
        proxy = {"X-Forwarded-Proto": "https"}
        with patch.object(self.app.dm, "dispatch", return_value={"ok": True}) as handler:
            for route in sorted(DM_ROUTES):
                method = "GET" if route.endswith(("sessions", "messages")) else "POST"
                self.app.trusted_tls_proxy = False
                self.assertEqual(self.request(method, route, headers=proxy, authorized=False)[0], 401)
                self.assertEqual(self.request(method, route, headers=proxy)[0], 403)
                self.app.trusted_tls_proxy = True
                self.assertEqual(self.request(method, route)[0], 403)
                self.assertEqual(self.request(method, route, headers=proxy)[0], 200)
            self.assertEqual(handler.call_count, len(DM_ROUTES))
            caps = self.request("GET", "/v1/health", authorized=False)[1]["data"]["capabilities"]
            for flag in ("direct_messages", "dm_recall", "dm_settings"):
                self.assertIs(caps[flag], True)


if __name__ == "__main__":
    unittest.main()
