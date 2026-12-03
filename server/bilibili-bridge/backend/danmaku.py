"""Read a bounded sample of the public comment pool for the device overlay."""

from bisect import bisect_left
from functools import lru_cache
import json
import re
import time
from urllib.error import HTTPError
from urllib.request import HTTPRedirectHandler, ProxyHandler, Request, build_opener
import xml.etree.ElementTree as ET
import zlib

from common import ApiError, require


MAX_SOURCE_BYTES = 2_000_000
MAX_TIME_MS = 86_400_000
MAX_TEXT_BYTES = 96
FULL_COUNT, FULL_BYTES = 64, 7168
WINDOW_COUNT, WINDOW_BYTES = 36, 4096


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


def decode_source(raw, encoding):
    require(len(raw) <= MAX_SOURCE_BYTES, "danmaku_size", "弹幕数据过大", 502)
    if encoding in ("", "identity"):
        return raw
    windows = {"deflate": (zlib.MAX_WBITS, -zlib.MAX_WBITS), "gzip": (31,)}
    for window in windows.get(encoding, ()):
        try:
            decoder = zlib.decompressobj(window)
            decoded = decoder.decompress(raw, MAX_SOURCE_BYTES + 1)
        except zlib.error:
            continue
        require(len(decoded) <= MAX_SOURCE_BYTES, "danmaku_size", "弹幕数据过大", 502)
        if decoder.eof and not decoder.unused_data and not decoder.unconsumed_tail:
            return decoded
    raise ApiError("danmaku_encoding", "弹幕压缩数据不正确", 502)


def download(cid):
    request = Request(f"https://comment.bilibili.com/{cid}.xml", headers={
        "Accept": "application/xml,text/xml",
        "Accept-Encoding": "deflate, gzip",
        "User-Agent": "Mozilla/5.0",
        "Referer": "https://www.bilibili.com/",
    })
    # A separate direct request never forwards account cookies or device tokens.
    opener = build_opener(ProxyHandler({}), NoRedirect())
    try:
        with opener.open(request, timeout=6) as response:
            encoding = response.headers.get("Content-Encoding", "").strip().lower()
            return decode_source(response.read(MAX_SOURCE_BYTES + 1), encoding)
    except HTTPError as exc:
        exc.close()
        raise ApiError(f"danmaku_http_{exc.code}", "B站弹幕暂时不可用", 502) from None
    except OSError:
        raise ApiError("danmaku_network", "连接B站弹幕失败", 502) from None


def parse_items(raw):
    try:
        xml = raw.decode("utf-8-sig")
        require(not re.search(r"<!DOCTYPE|<!ENTITY", xml, re.IGNORECASE),
                "danmaku_xml", "弹幕格式不正确", 502)
        root = ET.fromstring(xml)
    except (ET.ParseError, UnicodeError):
        raise ApiError("danmaku_xml", "弹幕格式不正确", 502) from None
    require(root.tag == "i", "danmaku_xml", "弹幕格式不正确", 502)
    items = set()
    for node in root.findall("d"):
        fields = node.get("p", "").split(",", 2)
        if len(fields) < 2 or fields[1] not in {"1", "2", "3", "4", "5", "6"}:
            continue
        if not re.fullmatch(r"[0-9]{1,5}(?:\.[0-9]{1,6})?", fields[0]):
            continue
        at_ms = round(float(fields[0]) * 1000)
        if at_ms > MAX_TIME_MS:
            continue
        # Normalize whitespace and truncate cleanly at a UTF-8 boundary.
        text = " ".join((node.text or "").split())
        text = text.encode("utf-8")[:MAX_TEXT_BYTES].decode("utf-8", errors="ignore").rstrip()
        if text:
            items.add((at_ms, text))
    return tuple(sorted(items))


@lru_cache(maxsize=4)
def cached_items(cid, _bucket):
    return parse_items(download(cid))


def integer(value, name, low, high):
    require(isinstance(value, str) and len(value) <= len(str(high)) and re.fullmatch(r"[0-9]+", value),
            message=name + "必须是整数")
    number = int(value)
    require(low <= number <= high, message=name + "超出范围")
    return number


def sample(items, count):
    if len(items) <= count:
        return items
    return [items[index * (len(items) - 1) // (count - 1)] for index in range(count)]


def get_danmaku(query):
    require(not query.keys() - {"cid", "start", "seconds"}, message="弹幕请求字段不正确")
    cid = integer(query.get("cid"), "cid", 1, 2**53 - 1)
    window = "start" in query or "seconds" in query
    if window:
        start = integer(query.get("start", "0"), "start", 0, 86400) * 1000
        end = start + integer(query.get("seconds", "60"), "seconds", 1, 120) * 1000
        count, budget = WINDOW_COUNT, WINDOW_BYTES
    else:
        start = 0
        count, budget = FULL_COUNT, FULL_BYTES

    corpus = cached_items(cid, int(time.monotonic() // 120))
    if window:
        corpus = corpus[bisect_left(corpus, (start, "")):bisect_left(corpus, (end, ""))]
    else:
        end = corpus[-1][0] + 1 if corpus else 0

    while True:
        result = {"items": [{"time_ms": at_ms, "text": text} for at_ms, text in sample(corpus, count)],
                  "start_ms": start, "end_ms": end}
        size = len(json.dumps({"ok": True, "data": result}, ensure_ascii=False, separators=(",", ":")).encode("utf-8"))
        if size <= budget:
            return result
        count = max(2, len(result["items"]) * budget // size)
