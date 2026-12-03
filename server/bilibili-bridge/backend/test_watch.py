"""Contract tests for wearable lists; no account traffic or mutations."""

from collections import deque
from threading import RLock
import unittest
from unittest.mock import patch

from bili import BiliClient, wbi_parameters
from common import ApiError
from watch import WatchFeatures


VIDEO = "BV13x41117TL"
WBI_KEY = "a" * 32 + "b" * 32
NAV = {"wbi_img": {"img_url": "https://i0.hdslb.com/" + WBI_KEY[:32] + ".png",
                   "sub_url": "https://i0.hdslb.com/" + WBI_KEY[32:] + ".png"}}


class Source:
    cached = BiliClient.cached

    def __init__(self, *responses):
        self.responses = deque(responses)
        self.calls = []
        self.lock = RLock()
        self.cache = {}
        self.account = 22
        self.csrf = "fixture-csrf"
        self.session_cookie = "fixture-session"

    def request(self, path, params=None, form=None, allow_not_logged=False):
        self.calls.append((path, params, form))
        response = self.responses.popleft()
        if isinstance(response, ApiError):
            raise response
        return response

    def detail_raw(self, bvid):
        assert bvid == VIDEO
        return {"aid": 8, "bvid": VIDEO}

    def require_account(self):
        if not self.account:
            raise ApiError("login_required", "请扫码", 401)
        return {"mid": self.account}

    def cookie(self, name):
        return {"bili_jct": self.csrf, "SESSDATA": self.session_cookie}[name]


def watched(progress):
    return {"title": "视频", "progress": progress, "view_at": 25, "duration": 120, "author_name": "UP",
            "author_mid": 34, "history": {"bvid": VIDEO, "cid": 4, "business": "archive"}}


def dynamics(offset):
    return {"type": "DYNAMIC_TYPE_AV", "modules": {"module_author": {"mid": 22, "name": "UP"},
            "module_dynamic": {"major": {"archive": {"bvid": VIDEO, "title": f"视频{offset}", "duration_text": "05:16"}}}}}


class WatchTests(unittest.TestCase):
    def test_video_detail_exposes_bounded_description_and_view_count(self):
        source = Source()
        source.detail_raw = lambda _: {"bvid": VIDEO, "desc": "🙂" * 200, "stat": {"view": 230},
                                       "owner": {"mid": 22, "name": "个人"}}
        detail = BiliClient.detail(source, VIDEO)
        self.assertEqual((detail["view_count"], detail["author_mid"]), (230, 22))
        self.assertEqual(len(detail["description"].encode("utf-8")), 512)

    def test_history_tracks_cid_and_resume_across_scoped_cursor_pages(self):
        cursor = {"max": 4, "view_at": 25, "business": "archive"}
        source = Source({"list": [watched(35), watched(-1)], "cursor": cursor},
                        {"list": [watched(300)], "cursor": cursor})
        watch = WatchFeatures(source)
        first = watch.history(1)
        self.assertTrue(first["has_more"])
        self.assertEqual([(row["cid"], row["resume_seconds"], row["author_mid"], row["watched_at"])
                          for row in first["items"]], [(4, 35, 34, 25), (4, 0, 34, 25)])
        source.account = 43
        with self.assertRaises(ApiError) as caught:
            watch.history(2)
        self.assertEqual(caught.exception.code, "page_expired")
        source.account = 22
        second = watch.history(2)
        self.assertEqual(second["items"][0]["resume_seconds"], 0)
        self.assertFalse(second["has_more"], "repeated upstream cursor must terminate paging")
        self.assertEqual(source.calls[1], ("/x/web-interface/history/cursor", {"type": "archive", "ps": 10, **cursor}, None))

    def test_dynamics_keeps_extra_video_rows_before_advancing_offset(self):
        items = [{"type": "DYNAMIC_TYPE_WORD"}, *[dynamics(i) for i in range(12)]]
        source = Source({"items": items, "offset": "opaque-1", "has_more": True},
                        {"items": [dynamics(12)], "has_more": False})
        watch = WatchFeatures(source)
        self.assertEqual(len(watch.dynamics(1)["items"]), 10)
        two = watch.dynamics(2)
        self.assertEqual([row["title"] for row in two["items"]], ["视频10", "视频11"])
        self.assertEqual(two["items"][0]["duration"], 316)
        self.assertTrue(two["has_more"])
        self.assertEqual(len(source.calls), 1)
        self.assertFalse(watch.dynamics(3)["has_more"])
        self.assertEqual(source.calls[-1][1]["offset"], "opaque-1")

    def test_watch_later_mutation_is_single_target_csrf_post_and_clears_cache(self):
        video = {"bvid": VIDEO, "cid": 4, "title": "测试"}
        source = Source({"list": [video] * 12}, {}, {"list": [video]}, {})
        watch = WatchFeatures(source)
        self.assertEqual(len(watch.watch_later(2)["items"]), 2)
        self.assertTrue(watch.change_watch_later(VIDEO, "remove")["changed"])
        self.assertEqual(source.calls[1], ("/x/v2/history/toview/del", None, {"aid": 8, "csrf": "fixture-csrf"}))
        self.assertEqual(len(watch.watch_later(1)["items"]), 1)
        self.assertTrue(watch.change_watch_later(VIDEO, "add")["changed"])
        self.assertEqual(source.calls[-1], ("/x/v2/history/toview/add", None, {"aid": 8, "csrf": "fixture-csrf"}))

    def test_missing_account_csrf_and_invalid_mutation_fall_short_of_upstream(self):
        source = Source()
        source.csrf = ""
        watch = WatchFeatures(source)
        for bvid, action in ((VIDEO, "add"), (VIDEO, "clear"), (VIDEO, []), ("bad", "remove")):
            with self.assertRaises(ApiError):
                watch.dispatch("POST", "/v1/watch-later", {}, {"bvid": bvid, "action": action})
        source.account = None
        for route in ("/v1/history", "/v1/watch-later", "/v1/dynamics"):
            with self.assertRaises(ApiError):
                watch.dispatch("GET", route, {}, {})
        self.assertEqual(source.calls, [])

    def test_related_comments_and_author_have_small_valid_utf8_fields(self):
        raw = {"bvid": VIDEO, "owner": {"mid": 22, "name": "🙂" * 40}, "title": "🙂" * 120}
        comment = {"rpid_str": "12345678901234567890", "content": {"message": "🙂" * 150},
                   "member": {"mid": "22", "uname": "🙂" * 30}, "like": 3, "rcount": 2, "ctime": 100}
        source = Source([raw] * 20, {"replies": [comment] * 20, "page": {"count": 20}},
                        {"card": {"mid": "22", "name": "视频作者", "sign": "签名"}})
        watch = WatchFeatures(source)
        related = watch.related(VIDEO, 1)
        self.assertEqual(len(related["items"]), 10)
        self.assertTrue(related["has_more"])
        row = related["items"][0]
        self.assertEqual(row["author_mid"], 22)
        self.assertLessEqual(len(row["author"].encode()), 95)
        self.assertLessEqual(len(row["title"].encode()), 255)
        comments = watch.comments(VIDEO, 1)
        self.assertEqual(len(comments["items"]), 10)
        self.assertTrue(comments["has_more"])
        row = comments["items"][0]
        self.assertEqual(row["id"], "12345678901234567890")
        self.assertEqual((row["author_mid"], row["likes"], row["replies"]), (22, 3, 2))
        self.assertLessEqual(len(row["text"].encode()), 384)
        self.assertEqual(watch.author(22)["description"], "签名")

    def test_published_videos_and_ranking_use_real_schema_and_keep_owner_scope(self):
        archive = {"bvid": VIDEO, "title": "作品", "duration": 40}
        source = Source({"archives": [{**archive, "upMid": 22}, {**archive, "upMid": 33}], "page": {"total": 11, "size": 5}},
                        {"list": [archive] * 12})
        watch = WatchFeatures(source)
        uploads = watch.dispatch("GET", "/v1/author-videos", {"mid": "22", "page": "2"}, {})
        self.assertEqual(len(uploads["items"]), 1)
        self.assertEqual((uploads["items"][0]["author_mid"], uploads["items"][0]["duration"]), (22, 40))
        self.assertTrue(uploads["has_more"])
        self.assertEqual(source.calls[0], ("/x/series/recArchivesByKeywords", {"mid": 22, "pn": 2, "ps": 10, "keywords": ""}, None))
        self.assertEqual(len(watch.ranking(2)["items"]), 2)

    def test_signed_out_comment_preview_does_not_offer_inaccessible_pages(self):
        rows = [{"rpid": key, "content": {"message": "评论"}} for key in range(1, 4)]
        source = Source({"replies": rows, "page": {"count": 17, "size": 10}})
        page = WatchFeatures(source).comments(VIDEO, 1)
        self.assertEqual(len(page["items"]), 3)
        self.assertFalse(page["has_more"])

    def test_comment_thread_keeps_decimal_precision_and_binds_video(self):
        root, reply = "12000000000000000000", "13000000000000000000"
        parent = {"type": 1, "oid": 8, "rpid_str": root}
        row = {"rpid_str": reply, "member": {"mid": 22}, "content": {"message": "楼中楼"}}
        source = Source({"root": parent, "replies": [row] * 10, "page": {"size": 10, "count": 24}},
                        {"root": {**parent, "oid": 9}, "replies": [row]})
        watch = WatchFeatures(source)
        route = "/v1/comment-replies"
        query = {"bvid": VIDEO, "root": root, "page": "1"}
        for value in ("0", 1, "1e6", "-1", "1" * 26):
            with self.assertRaises(ApiError):
                watch.dispatch("GET", route, {**query, "root": value}, {})
        self.assertFalse(source.calls)
        data = watch.dispatch("GET", route, query, {})
        self.assertEqual((data["root"], data["items"][0]["id"], len(data["items"])), (root, reply, 10))
        self.assertTrue(data["has_more"])
        self.assertEqual(source.calls[0], ("/x/v2/reply/reply", {"type": 1, "oid": 8, "root": root, "pn": 1, "ps": 10}, None))
        with self.assertRaises(ApiError) as caught:
            watch.dispatch("GET", route, {**query, "page": "2"}, {})
        self.assertEqual((caught.exception.status, caught.exception.code), (404, "comment_target"))

    def test_reply_page_with_omitted_root_uses_authoritative_root_lookup(self):
        row = {"rpid_str": "43", "content": {"message": "补充回应"}}
        source = Source({"replies": [row], "page": {"size": 10, "count": 11}},
                        {"root": {"type": 1, "oid": 8, "rpid_str": "42", "root_str": "0"}})
        page = WatchFeatures(source).comment_replies(VIDEO, "42", 2)
        self.assertEqual((page["root"], page["page"], len(page["items"]), page["has_more"]), ("42", 2, 1, False))
        self.assertEqual(source.calls[-1], ("/x/v2/reply/detail", {"type": 1, "oid": 8, "root": "42"}, None))

    def test_guest_reply_preview_does_not_offer_hidden_second_page(self):
        row = {"rpid_str": "43", "content": {"message": "公开预览"}}
        source = Source({"root": {"type": 1, "oid": 8, "rpid_str": "42"}, "replies": [row] * 10,
                         "page": {"size": 10, "count": 100}})
        source.session_cookie = ""
        page = WatchFeatures(source).comment_replies(VIDEO, "42", 1)
        self.assertEqual(len(page["items"]), 10)
        self.assertFalse(page["has_more"])

    def test_publish_uses_official_form_query_signature_and_verified_reply(self):
        root, parent = "12345678901234567890", "13000000000000000000"
        reply = {"type": 1, "oid": 8, "rpid_str": "38", "root_str": root, "parent_str": parent,
                 "content": {"message": "<你好>\n谢谢"}}
        source = Source({"root": {"type": 1, "oid": 8, "rpid_str": parent, "root_str": root}}, NAV, {"reply": reply})
        source.cache[("comments", VIDEO, 1)] = (100, {})
        source.cache[("comment-replies", VIDEO, root, 1)] = (100, {})
        source.cache[("comments", "BV1111111111", 1)] = (100, {})
        with patch("bili.time.time", return_value=1700000123):
            response = WatchFeatures(source).dispatch("POST", "/v1/comments", {}, {
                "bvid": VIDEO, "message": "<你好>\n谢谢", "root": root, "parent": parent})
        self.assertTrue(response["created"])
        self.assertEqual((response["item"]["id"], response["item"]["text"]), ("38", "<你好>\n谢谢"))
        self.assertEqual(source.calls, [
            ("/x/v2/reply/detail", {"type": 1, "oid": 8, "root": parent}, None),
            ("/x/web-interface/nav", None, None),
            ("/x/v2/reply/add", wbi_parameters({}, WBI_KEY, timestamp=1700000123), {
                "type": 1, "oid": 8, "message": "<你好>\n谢谢", "plat": 1, "csrf": "fixture-csrf",
                "gaia_source": "main_web", "statistics": '{"appId":100,"platform":5}', "root": root, "parent": parent,
            }),
        ])
        self.assertEqual(set(source.cache), {("comments", "BV1111111111", 1)})

    def test_publish_defaults_parent_to_root_and_never_retries_unknown_result(self):
        root = "12345678901234567890"
        source = Source({"root": {"type": 1, "oid": 8, "rpid_str": root, "root_str": "0"}}, NAV,
                        ApiError("upstream_network", "断开", 502))
        source.cache[("comments", VIDEO, 1)] = (100, {})
        with self.assertRaises(ApiError) as failure:
            WatchFeatures(source).dispatch("POST", "/v1/comments", {}, {"bvid": VIDEO, "message": "内容", "root": root})
        self.assertEqual(failure.exception.code, "comment_send_unconfirmed")
        self.assertEqual(len(source.calls), 3)
        self.assertEqual(source.calls[-1][2]["parent"], root)
        self.assertNotIn(("comments", VIDEO, 1), source.cache)

    def test_publish_rejects_foreign_parent_before_signing_and_post(self):
        body = {"bvid": VIDEO, "message": "答复", "root": "60", "parent": "61"}
        target = {"type": 1, "oid": 8, "rpid_str": "61", "root_str": "60"}
        for mismatch in ({"oid": 9}, {"type": 11}, {"root_str": "51"}, {"rpid_str": "62"}):
            with self.subTest(mismatch=mismatch):
                source = Source({"root": {**target, **mismatch}})
                with self.assertRaises(ApiError) as failure:
                    WatchFeatures(source).dispatch("POST", "/v1/comments", {}, body)
                self.assertEqual(failure.exception.code, "comment_target")
                self.assertEqual(source.calls, [("/x/v2/reply/detail", {"type": 1, "oid": 8, "root": "61"}, None)])

    def test_publish_does_not_treat_risk_verification_or_mismatched_target_as_success(self):
        publish = {"bvid": VIDEO, "message": "正文"}
        verification = ApiError("upstream_code_12015", "验证", 502)
        wrong_placement = {"reply": {"type": 1, "oid": 9, "rpid_str": "89", "content": {"message": "正文"}}}
        for response, expected in ((verification, "comment_verification_required"),
                                    ({"need_captcha": True}, "comment_verification_required"),
                                    (wrong_placement, "comment_send_unconfirmed")):
            with self.subTest(expected=expected):
                source = Source(NAV, response)
                with self.assertRaises(ApiError) as failure:
                    WatchFeatures(source).dispatch("POST", "/v1/comments", {}, publish)
                self.assertEqual(failure.exception.code, expected)
                self.assertEqual(len(source.calls), 2)
                self.assertNotIn("root", source.calls[-1][2])
                self.assertNotIn("parent", source.calls[-1][2])

    def test_publish_validation_csrf_and_account_gate_before_any_request(self):
        source = Source()
        watch = WatchFeatures(source)
        body = {"bvid": VIDEO, "message": "正常内容"}
        for draft in ({**body, "parent": "49"}, {**body, "root": 49}, {**body, "message": " "},
                      {**body, "message": "🙂" * 97}, {**body, "message": "\x00x"}, {**body, "extra": True}):
            with self.assertRaises(ApiError):
                watch.dispatch("POST", "/v1/comments", {}, draft)
        source.csrf = ""
        with self.assertRaises(ApiError) as failure:
            watch.dispatch("POST", "/v1/comments", {}, body)
        self.assertEqual(failure.exception.code, "csrf_missing")
        source.account = None
        with self.assertRaises(ApiError) as failure:
            watch.dispatch("POST", "/v1/comments", {}, body)
        self.assertEqual(failure.exception.code, "login_required")
        self.assertFalse(source.calls)


if __name__ == "__main__":
    unittest.main()
