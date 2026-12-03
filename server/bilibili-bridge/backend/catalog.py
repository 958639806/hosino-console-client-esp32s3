"""Bounded discovery lists from public Bilibili endpoints."""

from functools import lru_cache
import html
import json
import re
import time
from urllib.error import HTTPError
from urllib.request import HTTPRedirectHandler, ProxyHandler, Request, build_opener

from common import ApiError, require


HOT_SEARCH = "https://s.search.bilibili.com/main/hotword?limit=10"
ANIME_SCHEDULE = "https://api.bilibili.com/pgc/web/timeline/v2?season_type=1&day_before=0&day_after=6"
SOURCE_LIMIT = 256 * 1024
DATE = re.compile(r"(?:0[1-9]|1[0-2])-(?:0[1-9]|[12][0-9]|3[01])")
CLOCK = re.compile(r"(?:[01][0-9]|2[0-3]):[0-5][0-9]")


class _NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


def _read_public_json(url):
    request = Request(url, headers={"Accept": "application/json", "Accept-Encoding": "identity",
                                    "User-Agent": "HosinoPublicCatalog/1.0"})
    opener = build_opener(ProxyHandler({}), _NoRedirect())
    try:
        with opener.open(request, timeout=5) as response:
            raw = response.read(SOURCE_LIMIT + 1)
        require(len(raw) <= SOURCE_LIMIT, "catalog_size", "B站发现列表过大，请稍后重试", 502)
        result = json.loads(raw)
    except HTTPError as exc:
        status = exc.code
        exc.close()
        raise ApiError(f"catalog_http_{status}", "B站发现列表暂时不可用", 502) from None
    except OSError:
        raise ApiError("catalog_network", "连接B站发现接口失败", 502) from None
    except (ValueError, RecursionError):
        raise ApiError("catalog_json", "B站发现列表格式不正确", 502) from None
    require(isinstance(result, dict) and type(result.get("code")) is int and result["code"] == 0,
            "catalog_upstream", "B站暂时无法提供发现列表", 502)
    return result


def _text(value, limit):
    if not isinstance(value, str):
        return ""
    value = html.unescape(re.sub(r"<[^>]*>", "", value[:limit * 4]))
    text = " ".join("".join(char for char in value if char >= " " or char.isspace()).split())
    return text.encode("utf-8", errors="ignore")[:limit].decode("utf-8", errors="ignore").rstrip()


def _hot_rows(data):
    rows = data.get("list")
    require(isinstance(rows, list), "catalog_hot_shape", "B站热搜列表格式不正确", 502)
    result, seen = [], set()
    for item in rows:
        if not isinstance(item, dict):
            continue
        keyword = _text(item.get("keyword"), 96)
        if not keyword or keyword in seen:
            continue
        seen.add(keyword)
        result.append({"keyword": keyword, "label": _text(item.get("show_name"), 96) or keyword})
        if len(result) == 10:
            break
    return {"items": result}


def _schedule_rows(data):
    result = data.get("result")
    timeline = result.get("timeline") if isinstance(result, dict) else None
    require(isinstance(timeline, list), "catalog_schedule_shape", "B站番剧时间表格式不正确", 502)
    items, seen = [], set()
    for day in timeline[:7]:
        if not isinstance(day, dict) or not isinstance(day.get("date"), str) or not DATE.fullmatch(day["date"]):
            continue
        episodes = day.get("episodes")
        if not isinstance(episodes, list):
            continue
        for item in episodes:
            if not isinstance(item, dict):
                continue
            title, episode = _text(item.get("title"), 144), _text(item.get("pub_index"), 48)
            season, when = item.get("season_id"), item.get("pub_time")
            if (not title or type(season) is not int or not 0 < season <= 2**53 - 1
                    or not isinstance(when, str) or not CLOCK.fullmatch(when)):
                continue
            key = (season, day["date"], when, episode)
            if key in seen:
                continue
            seen.add(key)
            flag = item.get("published")
            items.append({"title": title, "episode": episode, "date": day["date"], "time": when,
                          "season_id": season, "published": type(flag) in (bool, int) and flag == 1})
            if len(items) == 12:
                return {"items": items}
    return {"items": items}


@lru_cache(maxsize=4)
def _rows(url, _bucket):
    result = _read_public_json(url)
    return _hot_rows(result) if url == HOT_SEARCH else _schedule_rows(result)


def get_hot_search(query):
    require(not query, message="热搜列表不需要查询参数")
    return _rows(HOT_SEARCH, int(time.monotonic() // 120))


def get_anime_schedule(query):
    require(not query, message="番剧时间表不需要查询参数")
    return _rows(ANIME_SCHEDULE, int(time.monotonic() // 300))
