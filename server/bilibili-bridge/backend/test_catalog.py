"""Offline tests for the bounded public watch discovery screens."""

from io import BytesIO
from urllib.error import HTTPError
import unittest
from unittest.mock import patch

from catalog import ANIME_SCHEDULE, HOT_SEARCH, SOURCE_LIMIT, _rows, get_anime_schedule, get_hot_search
from common import ApiError


class CatalogTests(unittest.TestCase):
    def setUp(self):
        _rows.cache_clear()
        self.addCleanup(_rows.cache_clear)

    def test_hot_search_normalizes_deduplicates_and_limits_items(self):
        data = {"list": [None, {}, {"keyword": "测试", "show_name": "<em>热搜</em>\n&amp; 文本"},
                         {"keyword": "测试", "show_name": "重复"},
                         {"keyword": "x" * 93 + "🙂"},
                         *({"keyword": str(index)} for index in range(15))]}
        with patch("catalog._read_public_json", return_value=data) as upstream:
            result = get_hot_search({})
            self.assertEqual(get_hot_search({}), result)
        upstream.assert_called_once_with(HOT_SEARCH)
        self.assertEqual(len(result["items"]), 10)
        self.assertEqual(result["items"][0], {"keyword": "测试", "label": "热搜 & 文本"})
        self.assertEqual(result["items"][1], {"keyword": "x" * 93, "label": "x" * 93})

    def test_timeline_rows_have_minimal_valid_fields(self):
        item = {"title": "番剧", "pub_index": "第2话", "season_id": 1234, "pub_time": "22:05",
                "published": 1, "cover": "https://example.invalid/not-forwarded"}
        data = {"result": {"latest": [item], "timeline": [
            {"date": "today", "episodes": [item]},
            {"date": "11-22", "episodes": [item, item, {**item, "season_id": True},
                                             {**item, "pub_time": "25:00"}]},
            {"date": "11-23", "episodes": [{**item, "pub_index": "第3话", "published": 0}]},
        ]}}
        with patch("catalog._read_public_json", return_value=data) as upstream:
            result = get_anime_schedule({})
        upstream.assert_called_once_with(ANIME_SCHEDULE)
        self.assertEqual(result, {"items": [
            {"title": "番剧", "episode": "第2话", "season_id": 1234, "date": "11-22", "time": "22:05", "published": True},
            {"title": "番剧", "episode": "第3话", "season_id": 1234, "date": "11-23", "time": "22:05", "published": False},
        ]})

    def test_query_cannot_override_upstream_or_load_count(self):
        with patch("catalog.build_opener") as opener:
            for fn in (get_hot_search, get_anime_schedule):
                with self.assertRaises(ApiError):
                    fn({"url": "https://example.invalid/", "limit": "500"})
            opener.assert_not_called()

    def test_upstream_challenge_is_an_explicit_failure(self):
        with patch("catalog.build_opener") as opener:
            open_url = opener.return_value.open
            open_url.side_effect = HTTPError(HOT_SEARCH, 412, "blocked", None, BytesIO())
            with self.assertRaises(ApiError) as caught:
                get_hot_search({})
        self.assertEqual(caught.exception.code, "catalog_http_412")
        self.assertEqual(open_url.call_count, 1)
        request = open_url.call_args.args[0]
        self.assertEqual(request.full_url, HOT_SEARCH)
        self.assertNotIn("Cookie", request.headers)
        self.assertNotIn("Authorization", request.headers)

    def test_network_read_is_bounded(self):
        with patch("catalog.build_opener") as opener:
            response = opener.return_value.open.return_value.__enter__.return_value
            response.read.return_value = b"x" * (SOURCE_LIMIT + 1)
            with self.assertRaises(ApiError) as caught:
                get_anime_schedule({})
        response.read.assert_called_once_with(SOURCE_LIMIT + 1)
        self.assertEqual(caught.exception.code, "catalog_size")


if __name__ == "__main__":
    unittest.main()
