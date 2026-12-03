"""Offline request contracts for expanded watch features and account writes."""

from collections import deque
from threading import RLock
import unittest
from unittest.mock import patch

from bili import BiliClient
from common import ApiError
from extras import ExtraFeatures, dynamic_item
from interactions import Interactions
from live_playback import LiveManager
from watch import WatchFeatures, comment_row


VIDEO = "BV1GJ411x7h7"
DYNAMIC = "1009127267764736001"


class Source:
    cached = BiliClient.cached

    def __init__(self, *responses):
        self.lock = RLock()
        self.cache = {}
        self.responses = deque(responses)
        self.calls = []
        self.signed_in = True
        self.csrf = "test-csrf"

    def request(self, path, params=None, **options):
        self.calls.append((path, params, options))
        response = self.responses.popleft()
        if isinstance(response, ApiError):
            raise response
        return response

    def require_account(self):
        if not self.signed_in:
            raise ApiError("login_required", "请登录", 401)
        return {"mid": 12}

    def cookie(self, name):
        return self.csrf if name == "bili_jct" else ""

    def detail_raw(self, identifier):
        return {"bvid": identifier, "aid": 77}


def relation(liked=False, coins=0, favorited=False):
    return {"like": liked, "coin": coins, "favorite": favorited}


def dynamic(liked=False, likes=3):
    return {"id_str": DYNAMIC, "modules": {"module_stat": {"like": {"status": liked, "count": likes}}}}


def room_source(base, urls):
    return {"live_status": 1, "playurl_info": {"playurl": {"stream": [
        {"protocol_name": "http_stream", "format": [{"format_name": "flv", "codec": [
            {"codec_name": "avc", "base_url": base, "url_info": urls}]}]}]}}}


class LiveTests(unittest.TestCase):
    def test_signed_query_keeps_the_upstream_delimiter_and_targets_the_live_route(self):
        fixture = Source(room_source("/live-bvc/live/stream.flv?", [
            {"host": "https://cdn.bilivideo.com", "extra": "expires=123&signature=network-sample"}]))
        manager = LiveManager(fixture, "ffmpeg")
        item = manager.create({"room_id": 123})
        self.assertTrue(item["live"])
        self.assertEqual((item["video_width"], item["video_height"], item["video_fps"]), (320, 180, 20))
        self.assertEqual(item["stream_path"], "/v1/streams/" + item["session_id"])
        self.assertEqual(manager.get(item["session_id"]).sources,
                         ["https://cdn.bilivideo.com/live-bvc/live/stream.flv?expires=123&signature=network-sample"])
        self.assertTrue(manager.stop(item["session_id"])["stopped"])
        with self.assertRaises(ApiError):
            manager.get(item["session_id"])

    def test_live_source_rejects_bad_origin_and_malformed_upstream_values(self):
        bad_data = room_source("/live-cdn/some.flv?", [
            {"host": "https://cdn.bilivideo.com.test.invalid", "extra": "key=1"},
            {"host": "https://user@cdn.bilivideo.com", "extra": "key=1"},
            {"host": "https://cdn.bilivideo.com:4000", "extra": "key=1"},
            {"host": "https://cdn.bilivideo.com", "extra": True},
            {"host": "http://cdn.bilivideo.com", "extra": "key=1"},
            {"host": "https://cdn.bilivideo.com#fragment", "extra": "key=1"}])
        manager = LiveManager(Source(bad_data), "ffmpeg")
        with self.assertRaises(ApiError) as caught:
            manager.create({"room_id": 123})
        self.assertEqual(caught.exception.code, "live_source_unavailable")


class InteractionTests(unittest.TestCase):
    def test_only_explicit_confirmed_actions_can_write(self):
        fixture = Source()
        action = Interactions(fixture)
        cases = ({"action": "coin", "confirmed": 1, "bvid": VIDEO, "value": 1},
                 {"action": "coin", "confirmed": True, "bvid": VIDEO, "value": True},
                 {"action": "like", "confirmed": True, "bvid": VIDEO, "value": 1},
                 {"action": "follow", "confirmed": True, "bvid": VIDEO, "value": True},
                 {"action": "dynamic_like", "confirmed": True, "id": 1, "value": True},
                 {"action": "triple", "confirmed": True, "bvid": VIDEO, "value": True})
        for body in cases:
            with self.subTest(body=body), self.assertRaises(ApiError):
                action.dispatch("POST", "/v1/interaction", {}, body)
        fixture.signed_in = False
        with self.assertRaises(ApiError) as caught:
            action.dispatch("POST", "/v1/interaction", {}, {"action": "coin", "confirmed": True, "bvid": VIDEO, "value": 1})
        self.assertEqual(caught.exception.code, "login_required")
        self.assertFalse(fixture.calls)

    def test_coin_is_once_and_result_is_authoritative(self):
        fixture = Source(relation(), {}, relation(coins=2))
        response = Interactions(fixture).dispatch("POST", "/v1/interaction", {}, {
            "action": "coin", "confirmed": True, "bvid": VIDEO, "value": 2})
        self.assertEqual(response, {"confirmed": True, "complete": True, "action": "coin", "liked": False,
                                    "favorited": False, "coins": 2})
        writes = [call for call in fixture.calls if call[2]]
        self.assertEqual(writes, [("/x/web-interface/coin/add", None, {
            "form": {"aid": 77, "csrf": "test-csrf", "multiply": 2, "select_like": 0}})])

    def test_timeout_and_readback_mismatch_do_not_replay(self):
        for payload in ((ApiError("upstream_network", "断开", 502),), ({}, relation())):
            fixture = Source(relation(), *payload)
            with self.assertRaises(ApiError) as caught:
                Interactions(fixture).dispatch("POST", "/v1/interaction", {}, {
                    "action": "coin", "confirmed": True, "bvid": VIDEO, "value": 1})
            self.assertEqual(caught.exception.code, "interaction_unconfirmed")
            self.assertEqual(sum(path == "/x/web-interface/coin/add" for path, _, _ in fixture.calls), 1)

    def test_like_and_follow_noop_when_already_at_requested_state(self):
        fixture = Source(relation(liked=True), {"mid": 45, "attribute": 0})
        action = Interactions(fixture)
        like = action.dispatch("POST", "/v1/interaction", {}, {"action": "like", "bvid": VIDEO, "confirmed": True, "value": True})
        follow = action.dispatch("POST", "/v1/interaction", {}, {"action": "follow", "mid": 45, "confirmed": True, "value": False})
        self.assertTrue(like["liked"])
        self.assertFalse(follow["followed"])
        self.assertTrue(all(not options for _, _, options in fixture.calls))

    def test_triple_reports_partial_instead_of_claiming_completed(self):
        fixture = Source(relation(), {"like": True}, relation(liked=True))
        triple = Interactions(fixture).dispatch("POST", "/v1/interaction", {}, {
            "action": "triple", "bvid": VIDEO, "confirmed": True})
        self.assertTrue(triple["confirmed"])
        self.assertFalse(triple["complete"])
        self.assertTrue(triple["liked"])

    def test_dynamic_like_carries_decimal_id_json_and_readback(self):
        fixture = Source({"item": dynamic()}, {}, {"item": dynamic(liked=True, likes=4)})
        fixture.cache[("dynamic", DYNAMIC)] = (100, {})
        data = Interactions(fixture).dispatch("POST", "/v1/interaction", {}, {
            "action": "dynamic_like", "id": DYNAMIC, "confirmed": True, "value": True})
        self.assertTrue(data["liked"])
        self.assertEqual(data["likes"], 4)
        self.assertEqual(fixture.calls[1], ("/x/dynamic/feed/dyn/thumb", {"csrf": "test-csrf"}, {
            "json_body": {"dyn_id_str": DYNAMIC, "up": 1}}))
        self.assertNotIn(("dynamic", DYNAMIC), fixture.cache)


class ReadTests(unittest.TestCase):
    def test_article_distinguishes_body_summary_and_qr_fallback(self):
        for original, summary, expected in (("正文", "摘要", "正文"), ("", "摘要", "摘要"),
                                            ("", "", "B站暂未提供正文，请扫码打开原页。")):
            with self.subTest(body=original, summary=summary):
                article = ExtraFeatures(Source({"title": "专栏", "summary": summary}), None)
                with patch("extras.article_body", return_value=(original, [])):
                    result = article.dispatch("GET", "/v1/article", {"id": "123"}, {})
                self.assertEqual(result["text"], expected)
                self.assertEqual(result["preview_only"], not bool(original))

    def test_dynamic_repost_keeps_only_allowlisted_images(self):
        image = "//i0.hdslb.com/bfs/new_dyn/picture.jpg"
        raw = {"id_str": DYNAMIC, "type": "DYNAMIC_TYPE_FORWARD", "modules": {"module_author": {"mid": 12, "name": "作者"}},
               "orig": {"id_str": "19", "type": "DYNAMIC_TYPE_DRAW", "modules": {"module_dynamic": {
                   "desc": {"text": "图片说明"}, "major": {"draw": {"items": [
                       {"src": image}, {"src": "https://example.org/blocked.jpg"}]}}}}}}
        item = dynamic_item(raw)
        self.assertEqual(item["original"]["images"], ["https:" + image])
        self.assertEqual(item["original"]["text"], "图片说明")
        self.assertEqual(item["kind"], "repost")
        pictures_only = {"rpid": 5, "content": {"pictures": [{"img_src": image}]}}
        self.assertEqual(comment_row(pictures_only)["images"], ["https:" + image])

    def test_suggestions_use_fixed_host_and_reject_extra_parameters(self):
        fixture = Source()
        api = ExtraFeatures(fixture, WatchFeatures(fixture))
        with patch("extras._read_public_json", return_value={"result": {"tag": [{"value": "联合搜索"}]}}) as remote:
            data = api.dispatch("GET", "/v1/suggestions", {"q": "空 格&字"}, {})
            self.assertEqual(data["items"][0]["keyword"], "联合搜索")
            self.assertTrue(remote.call_args.args[0].startswith("https://s.search.bilibili.com/main/suggest?"))
            self.assertIn("%26", remote.call_args.args[0])
            with self.assertRaises(ApiError):
                api.dispatch("GET", "/v1/suggestions", {"q": "你好", "url": "https://elsewhere.invalid"}, {})

    def test_pgc_and_live_rooms_keep_current_device_geometry_independent(self):
        season = {"season_id": 8, "title": "动画", "episodes": [{"bvid": VIDEO, "cid": 42, "id": 23, "duration": 71000,
                                                                       "long_title": "一话"}]}
        room = {"roomid": 7, "uid": 9, "title": "公开房间", "online": 2, "uname": "主播"}
        fixture = Source(season, {"recommend_room_list": [room]})
        api = ExtraFeatures(fixture, WatchFeatures(fixture))
        series = api.pgc(8)
        self.assertEqual((series["episodes"][0]["episode_id"], series["episodes"][0]["duration"]), (23, 71))
        self.assertEqual(fixture.calls[0][2], {"payload": "result"})
        self.assertEqual(api.live_list("recommended", 1)["items"][0]["room_id"], 7)
        self.assertEqual(fixture.calls[1][2], {"service": "live"})

    def test_account_notification_pages_use_cursor_and_no_writes(self):
        row = {"id": 13, "reply_time": 42, "user": {"nickname": "来信人"},
               "item": {"title": "回复", "source_content": "文本", "uri": "https://www.bilibili.com/video/" + VIDEO}}
        fixture = Source({"items": [row], "cursor": {"id": 13, "time": 42, "is_end": False}}, {"items": []})
        api = ExtraFeatures(fixture, WatchFeatures(fixture))
        first = api.notifications("reply", 1)
        self.assertTrue(first["has_more"])
        self.assertEqual(first["items"][0]["bvid"], VIDEO)
        self.assertFalse(api.notifications("reply", 2)["has_more"])
        self.assertEqual(fixture.calls[1][1]["reply_time"], 42)
        self.assertTrue(all(path == "/x/msgfeed/reply" and not options for path, _, options in fixture.calls))


if __name__ == "__main__":
    unittest.main()
