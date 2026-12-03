"""Offline tests for the fixed-source and device-memory boundaries."""

import gzip
import json
import unittest
from unittest.mock import patch
import zlib

from common import ApiError
from danmaku import MAX_SOURCE_BYTES, decode_source, get_danmaku, parse_items


class DanmakuTests(unittest.TestCase):
    def test_plain_comments_sorted_and_normalized(self):
        contents = ('<?xml version="1.0" encoding="UTF-8"?><i><d p="3.125,1">第二条</d>'
                    '<d p="1.234,5">你好\n 世界 &amp; B站</d><d p="1.234,5">你好 世界 &amp; B站</d>'
                    '<d p="4,1">' + '🙂' * 30 + '</d>'
                    '<d p="1,7">复杂弹幕</d><d p="-1,1">错位</d><d p="NaN,1">坏时间</d>'
                    '<d p="99999,1">超过一天</d><d p="4,1"> </d></i>')
        self.assertEqual(parse_items(contents.encode()), ((1234, "你好 世界 & B站"), (3125, "第二条"), (4000, "🙂" * 24)))

    def test_xml_has_no_entities_or_foreign_root(self):
        for bad in (b'<!DOCTYPE i [<!ENTITY x "unsafe">]><i><d p="0,1">&x;</d></i>', b'<html/>', b'<i><d>'):
            with self.subTest(bad=bad), self.assertRaises(ApiError) as failure:
                parse_items(bad)
            self.assertEqual(failure.exception.code, "danmaku_xml")

    def test_deflate_and_gzip_are_bounded(self):
        xml = b'<i><d p="2,1">x</d></i>'
        raw_deflater = zlib.compressobj(wbits=-15)
        raw_deflated = raw_deflater.compress(xml) + raw_deflater.flush()
        self.assertEqual(decode_source(raw_deflated, "deflate"), xml)
        self.assertEqual(decode_source(zlib.compress(xml), "deflate"), xml)
        self.assertEqual(decode_source(gzip.compress(xml), "gzip"), xml)
        self.assertEqual(decode_source(xml, "identity"), xml)
        with self.assertRaises(ApiError) as failure:
            decode_source(gzip.compress(b"x" * (MAX_SOURCE_BYTES + 1)), "gzip")
        self.assertEqual(failure.exception.code, "danmaku_size")
        with self.assertRaises(ApiError):
            decode_source(gzip.compress(xml)[:-4], "gzip")

    def test_full_sample_covers_timeline_under_encoded_wire_budget(self):
        comments = tuple((i * 1000, '"' * 96) for i in range(120))
        with patch("danmaku.cached_items", return_value=comments):
            data = get_danmaku({"cid": "42"})
        self.assertLessEqual(len(data["items"]), 64)
        self.assertGreater(len(data["items"]), 20)
        self.assertEqual((data["start_ms"], data["end_ms"]), (0, 119001))
        self.assertEqual((data["items"][0]["time_ms"], data["items"][-1]["time_ms"]), (0, 119000))
        size = len(json.dumps({"ok": True, "data": data}, ensure_ascii=False, separators=(",", ":")).encode())
        self.assertLessEqual(size, 7168)

    def test_window_is_half_open_and_empty_full_has_zero_coverage(self):
        with patch("danmaku.cached_items", return_value=((0, "outside"), (5000, "inside"), (8000, "outside"))):
            data = get_danmaku({"cid": "42", "start": "5", "seconds": "3"})
        self.assertEqual(data, {"items": [{"time_ms": 5000, "text": "inside"}], "start_ms": 5000, "end_ms": 8000})
        with patch("danmaku.cached_items", return_value=()):
            self.assertEqual(get_danmaku({"cid": "42"}), {"items": [], "start_ms": 0, "end_ms": 0})

    def test_bad_input_fails_before_upstream(self):
        with patch("danmaku.cached_items") as source:
            for bad in ({}, {"cid": "0"}, {"cid": "42.xml"}, {"cid": "42", "start": "1.2"},
                        {"cid": "42", "seconds": "121"}, {"cid": "42", "extra": "1"}):
                with self.subTest(bad=bad), self.assertRaises(ApiError):
                    get_danmaku(bad)
            source.assert_not_called()


if __name__ == "__main__":
    unittest.main()
