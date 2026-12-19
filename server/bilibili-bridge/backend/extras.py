"""Bounded public and account discovery for the device's small screens."""

import json
import re
from urllib.error import URLError
from urllib.parse import urlencode, urljoin, urlsplit
from urllib.request import HTTPRedirectHandler, ProxyHandler, Request, build_opener

from bili import avatar_url, clean, cover_url, wbi_parameters
from catalog import _read_public_json
from common import ApiError, bvid, page, positive, require
from watch import number, obj, result, rows, split_items, utf8_limit, video, video_rows


EXTRA_ACCOUNT_ROUTES = {"/v1/dynamic-feed", "/v1/notifications", "/v1/social"}
EXTRA_ROUTES = EXTRA_ACCOUNT_ROUTES | {"/v1/suggestions", "/v1/dynamic", "/v1/live-list", "/v1/live-room",
                                       "/v1/pgc", "/v1/discovery", "/v1/search-extended", "/v1/article"}
SIZE = 10
DECIMAL_ID = re.compile(r"[1-9][0-9]{0,24}")
OPUS_PAGE = "https://www.bilibili.com"
ARTICLE_MAX_BYTES = 1024 * 1024


class ArticleRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        address = urlsplit(urljoin(req.full_url, newurl))
        if (address.scheme != "https" or address.netloc != "www.bilibili.com" or address.query or address.fragment
                or not re.fullmatch(r"/opus/[1-9][0-9]{0,24}/?", address.path)):
            return None
        return super().redirect_request(req, fp, code, msg, headers, address.geturl())


def article_body(identifier):
    opener = build_opener(ProxyHandler({}), ArticleRedirect())
    request = Request(f"{OPUS_PAGE}/read/cv{identifier}/", headers={"User-Agent": "Mozilla/5.0", "Accept-Encoding": "identity"})
    try:
        with opener.open(request, timeout=5) as response:
            page_data = response.read(ARTICLE_MAX_BYTES + 1)
        if len(page_data) > ARTICLE_MAX_BYTES:
            return "", []
        source = page_data.decode("utf-8")
        match = re.search(r"window\.__INITIAL_STATE__\s*=\s*", source)
        if match is None:
            return "", []
        state, _ = json.JSONDecoder().raw_decode(source, match.end())
    except (OSError, URLError, ValueError, RecursionError):
        return "", []
    detail = obj(obj(state).get("detail"))
    basic = obj(detail.get("basic"))
    if basic.get("comment_type") != 12 or str(basic.get("comment_id_str")) != str(identifier):
        return "", []
    lines, images = [], []
    for module in rows(detail.get("modules")):
        for paragraph in rows(obj(module.get("module_content")).get("paragraphs"))[:120]:
            for section in ("text", "heading"):
                nodes = rows(obj(paragraph.get(section)).get("nodes"))
                line = "".join(text(obj(node.get("word")).get("words") or obj(node.get("rich")).get("text")) for node in nodes[:48])
                if line:
                    lines.append(line)
            for image in rows(obj(paragraph.get("pic")).get("pics"))[:8]:
                images.append(image.get("url") or image.get("src"))
    return utf8_limit("\n\n".join(lines), 1800), pictures(images)


def bounded_id(value):
    require(isinstance(value, str) and DECIMAL_ID.fullmatch(value), message="编号不正确")
    return value


def text(value, maximum=384):
    return utf8_limit(clean(value, maximum), maximum)


def picture(value):
    url = cover_url(value)
    return url if len(url) < 384 else ""


def pictures(values):
    if not isinstance(values, list):
        return []
    return list(dict.fromkeys(url for value in values[:12] if (url := picture(value))))[:4]


def person(row):
    return {"mid": number(row.get("mid")), "name": text(row.get("uname") or row.get("name"), 95),
            "avatar": avatar_url(row.get("face") or row.get("upic") or row.get("avatar")),
            "description": text(row.get("sign") or row.get("usign"), 256)}


def season(row):
    return {"season_id": number(row.get("season_id")), "title": text(row.get("title"), 180),
            "description": text(row.get("evaluate") or row.get("desc"), 384), "cover": picture(row.get("cover"))}


def dynamic_id(row):
    raw = row.get("id_str") or row.get("id")
    return str(raw) if isinstance(raw, (str, int)) and DECIMAL_ID.fullmatch(str(raw)) else ""


def dynamic_item(row, allow_original=True):
    identifier = dynamic_id(row)
    if not identifier:
        return None
    kind = {"DYNAMIC_TYPE_AV": "video", "DYNAMIC_TYPE_WORD": "text", "DYNAMIC_TYPE_DRAW": "image",
            "DYNAMIC_TYPE_ARTICLE": "article", "DYNAMIC_TYPE_FORWARD": "repost", "DYNAMIC_TYPE_LIVE_RCMD": "live"}.get(row.get("type"), "text")
    modules = obj(row.get("modules"))
    author = obj(modules.get("module_author"))
    dynamic = obj(modules.get("module_dynamic"))
    statistic = obj(modules.get("module_stat"))
    major = obj(dynamic.get("major"))
    archive, opus, article = (obj(major.get(key)) for key in ("archive", "opus", "article"))
    body = obj(dynamic.get("desc")).get("text") or obj(opus.get("summary")).get("text") or article.get("desc")
    sources = [draw.get("src") for draw in rows(obj(major.get("draw")).get("items"))]
    sources += [photo.get("url") for photo in rows(opus.get("pics"))]
    if isinstance(article.get("covers"), list):
        sources += article["covers"][:4]
    bvid_value = archive.get("bvid")
    if not isinstance(bvid_value, str) or not re.fullmatch(r"BV[A-Za-z0-9]{10}", bvid_value):
        bvid_value = ""
    liked, repost, reply = (obj(statistic.get(key)) for key in ("like", "forward", "comment"))
    item = {"id": identifier, "kind": kind, "author": text(author.get("name"), 95),
            "avatar": avatar_url(author.get("face") or author.get("avatar")),
            "author_mid": number(author.get("mid")), "title": text(archive.get("title") or opus.get("title") or article.get("title"), 255),
            "text": text(body, 640), "images": pictures(sources), "bvid": bvid_value, "cover": picture(archive.get("cover")),
            "created_at": number(author.get("pub_ts")), "likes": number(liked.get("count")),
            "reposts": number(repost.get("count")), "replies": number(reply.get("count")), "liked": liked.get("status") is True}
    article_id = number(article.get("id"))
    if not article_id:
        jump = opus.get("jump_url") or article.get("jump_url")
        match = re.fullmatch(r"(?:https:)?//www\.bilibili\.com/read/cv([1-9][0-9]{0,15})/?", jump or "") if isinstance(jump, str) else None
        article_id = number(match[1]) if match else 0
    if article_id:
        item["article_id"] = str(article_id)
        if item["kind"] == "text":
            item["kind"] = "article"
    additional = obj(dynamic.get("additional"))
    vote = obj(additional.get("vote"))
    if vote:
        poll_id = dynamic_id(vote) or str(number(vote.get("vote_id")))
        if DECIMAL_ID.fullmatch(poll_id):
            item["poll"] = {"id": poll_id, "title": text(vote.get("desc"), 180), "votes": number(vote.get("join_num"))}
    original = obj(row.get("orig"))
    if allow_original and original and (child := dynamic_item(original, False)) is not None:
        item["original"] = child
    return item


def live_room(row):
    room = number(row.get("roomid") or row.get("room_id"))
    return {"room_id": room, "title": text(row.get("title"), 255), "author": text(row.get("uname"), 95),
            "author_mid": number(row.get("uid")), "cover": picture(row.get("cover") or row.get("user_cover") or row.get("keyframe")),
            "online": number(row.get("online")), "is_live": number(row.get("live_status", 1)) == 1}


def notification(row, kind):
    payload = obj(row.get("item"))
    user = obj(row.get("user"))
    if not user:
        user = next(iter(rows(row.get("users"))), {})
    identifier = str(row.get("id_str") or row.get("id") or row.get("notify_id") or "")
    if not DECIMAL_ID.fullmatch(identifier):
        return None
    timestamp = row.get({"reply": "reply_time", "like": "like_time", "mention": "at_time", "system": "time_at"}[kind])
    uri = payload.get("uri") or payload.get("target_uri") or ""
    match = (re.match(r"(?:https:)?//www\.bilibili\.com/video/(BV[A-Za-z0-9]{10})(?:[/?#]|$)", uri)
             if isinstance(uri, str) else None)
    return {"id": identifier, "title": text(payload.get("title") or row.get("title"), 180),
            "text": text(payload.get("source_content") or payload.get("target_reply_content") or row.get("content"), 384),
            "author": text(user.get("nickname") or user.get("uname") or user.get("name"), 95),
            "author_mid": number(user.get("mid") or user.get("uid")),
            "avatar": avatar_url(user.get("avatar") or user.get("face") or user.get("avatar_url")),
            "created_at": number(timestamp or row.get("mtime")), "bvid": match[1] if match else ""}


def search_query(query):
    require(isinstance(query, str) and 0 < len(query.strip()) <= 80 and query.isprintable(), message="搜索词需要1至80个字")
    return query.strip()


class ExtraFeatures:
    def __init__(self, client, watch):
        self.client, self.watch = client, watch

    def dispatch(self, method, path, query, body):
        if method != "GET":
            raise ApiError("not_found", "接口不存在", 404)
        fields = {
            "/v1/suggestions": {"q"}, "/v1/dynamic-feed": {"page"}, "/v1/dynamic": {"id"},
            "/v1/notifications": {"kind", "page"}, "/v1/live-list": {"scope", "page"}, "/v1/live-room": {"room_id"},
            "/v1/pgc": {"season_id"}, "/v1/discovery": {"kind", "page", "category"}, "/v1/social": {"mid", "kind", "page"},
            "/v1/search-extended": {"q", "kind", "page"}, "/v1/article": {"id"},
        }
        require(path in fields and not query.keys() - fields[path], message="读取参数不正确")
        index = page(query.get("page", "1"))
        if path == "/v1/suggestions":
            return self.suggestions(search_query(query.get("q")))
        if path == "/v1/dynamic-feed":
            return self.dynamics(index)
        if path == "/v1/dynamic":
            return self.dynamic(bounded_id(query.get("id")))
        if path == "/v1/notifications":
            return self.notifications(query.get("kind", "reply"), index)
        if path == "/v1/live-list":
            return self.live_list(query.get("scope", "recommended"), index)
        if path == "/v1/live-room":
            return self.room(positive(query.get("room_id"), "room_id"))
        if path == "/v1/pgc":
            return self.pgc(positive(query.get("season_id"), "season_id"))
        if path == "/v1/discovery":
            return self.discovery(query.get("kind", "must"), index, query.get("category"))
        if path == "/v1/social":
            mid = positive(query["mid"], "mid") if "mid" in query else None
            return self.social(query.get("kind", "following"), index, mid)
        if path == "/v1/search-extended":
            return self.search(search_query(query.get("q")), query.get("kind", "creator"), index)
        return self.article(positive(query.get("id"), "id"))

    def suggestions(self, query):
        def fetch():
            url = "https://s.search.bilibili.com/main/suggest?" + urlencode({"term": query, "highlight": 0})
            source = _read_public_json(url)
            tags = rows(obj(source.get("result")).get("tag"))
            choices = [text(row.get("value") or row.get("term") or row.get("name"), 96) for row in tags[:SIZE]]
            return {"items": [{"keyword": value, "label": value} for value in dict.fromkeys(choices) if value]}

        return self.client.cached(("suggestions", query), 30, fetch)

    def dynamic(self, identifier):
        def fetch():
            data = self.client.request("/x/polymer/web-dynamic/v1/detail", {"id": identifier, "platform": "web"})
            item = dynamic_item(obj(data.get("item")))
            require(item and item["id"] == identifier, "dynamic_unavailable", "动态暂时不可用", 404)
            return item

        return self.client.cached(("dynamic", identifier), 30, fetch)

    def dynamics(self, index):
        def fetch(cursor):
            params = {"type": "all", "platform": "web", "features": "itemOpusStyle,opusBigCover,ugcDelete"}
            if cursor:
                params["offset"] = cursor
            data = self.client.request("/x/polymer/web-dynamic/v1/feed/all", params)
            items = [item for row in rows(data.get("items")) if (item := dynamic_item(row)) is not None]
            offset = data.get("offset")
            return items, offset if data.get("has_more") and isinstance(offset, str) and 0 < len(offset) <= 1024 and offset != cursor else None

        with self.client.lock:
            account = positive(self.client.require_account().get("mid"), "mid")
            return self.watch.cursor_page(account, "dynamic-full", index, fetch)

    def notifications(self, kind, index):
        paths = {"reply": ("/x/msgfeed/reply", "reply_time"), "like": ("/x/msgfeed/like", "like_time"),
                 "mention": ("/x/msgfeed/at", "at_time"), "system": ("/x/sys-msg/query_notify_list", None)}
        require(kind in paths, message="通知类型不正确")
        endpoint, cursor_time = paths[kind]

        def fetch(cursor):
            params = {"platform": "web", "build": 0, "mobi_app": "web", "ps": SIZE}
            if cursor:
                params.update(cursor)
            data = self.client.request(endpoint, params)
            section = obj(data.get("total")) if kind == "like" and isinstance(data.get("total"), dict) else data
            source = rows(section.get("items"))
            items = [item for row in source if (item := notification(row, kind)) is not None]
            paging = obj(section.get("cursor"))
            next_id = number(paging.get("id"))
            next_time = number(paging.get("time") or paging.get(cursor_time))
            next_cursor = ({"id": next_id, cursor_time: next_time}
                           if source and not paging.get("is_end") and next_id and next_time else None)
            return items, next_cursor if next_cursor != cursor else None

        with self.client.lock:
            account = positive(self.client.require_account().get("mid"), "mid")
            if kind == "system":
                data = self.client.cached(("system-notifications", account), 30, lambda: self.client.request(
                    endpoint, {"page_size": SIZE, "build": 0, "mobi_app": "web"}, service="message"))
                source = rows(data if isinstance(data, list) else data.get("items") or data.get("list"))
                items = [item for row in source if (item := notification(row, kind)) is not None]
                return split_items(items, index)
            return self.watch.cursor_page(account, "notification-" + kind, index, fetch)

    def social(self, kind, index, mid=None):
        require(kind in ("following", "followers"), message="关系列表类型不正确")
        endpoint = "/x/relation/followings" if kind == "following" else "/x/relation/fans"
        with self.client.lock:
            account = positive(self.client.require_account().get("mid"), "mid")
            target = mid or account
            data = self.client.cached(("social-list", account, target, kind, index), 25, lambda: self.client.request(
                endpoint, {"vmid": target, "pn": index, "ps": SIZE, "order_type": ""}))
            items = [entry for row in rows(data.get("list"))[:SIZE] if (entry := person(row))["mid"]]
            return result(items, index, bool(items) and index * SIZE < number(data.get("total")))

    def live_list(self, scope, index):
        require(scope in ("recommended", "following"), message="直播列表类型不正确")
        if scope == "following":
            with self.client.lock:
                account = positive(self.client.require_account().get("mid"), "mid")
                source = self.client.cached(("live-following", account), 25, lambda: self.client.request(
                    "/xlive/web-ucenter/v1/xfetter/GetWebList", {"hit_ab": "true"}, service="live"))
            items = [entry for row in rows(source.get("rooms") or source.get("list")) if (entry := live_room(row))["room_id"]]
            return split_items(items, index)
        items = self.client.cached(("live-recommended",), 25, lambda: [entry for row in rows(self.client.request(
            "/xlive/web-interface/v1/webMain/getList", {"platform": "web"}, service="live").get("recommend_room_list"))
            if (entry := live_room(row))["room_id"]])
        return split_items(items, index)

    def room(self, room_id):
        def fetch():
            data = self.client.request("/room/v1/Room/get_info", {"room_id": room_id}, service="live")
            item = live_room(data)
            require(item["room_id"], "live_room", "直播间不可用", 404)
            return item

        return self.client.cached(("live-room", room_id), 20, fetch)

    def pgc(self, season_id):
        def fetch():
            source = self.client.request("/pgc/view/web/season", {"season_id": season_id}, payload="result")
            metadata = season(source)
            require(metadata["season_id"] == season_id, "season_unavailable", "番剧暂时不可用", 404)
            output = []
            for episode in rows(source.get("episodes"))[:40]:
                item = video({**episode, "title": episode.get("long_title") or episode.get("title"),
                              "duration": number(episode.get("duration")) / 1000})
                episode_id = number(episode.get("id"))
                if item is not None and episode_id and item["cid"]:
                    output.append({**item, "episode_id": episode_id})
            return {**metadata, "episodes": output}

        return self.client.cached(("pgc-season", season_id), 120, fetch)

    def discovery(self, kind, index, category=None):
        require(kind in ("weekly", "must", "category") and (category is None or kind == "category"), message="发现分类不正确")
        if kind == "category":
            rid = positive(category or "1", "category", 1000)
            data = self.client.cached(("discovery-category", rid, index), 45, lambda: self.client.request(
                "/x/web-interface/newlist", {"rid": rid, "pn": index, "ps": SIZE}))
            items = video_rows(rows(data.get("archives"))[:SIZE])
            return result(items, index, bool(items) and index * SIZE < number(obj(data.get("page")).get("count")))
        if kind == "must":
            items = self.client.cached(("discovery-must",), 90, lambda: video_rows(self.client.request(
                "/x/web-interface/popular/precious", {"page_size": SIZE, "page": 1}).get("list")))
            return split_items(items, index)

        def latest_week():
            weeks = rows(self.client.request("/x/web-interface/popular/series/list").get("list"))
            require(weeks and number(weeks[0].get("number")), "weekly_unavailable", "每周必看暂时不可用", 502)
            try:
                chosen = self.client.request("/x/web-interface/popular/series/one", {"number": number(weeks[0]["number"])})
            except ApiError as exc:
                if exc.code in {"upstream_code_-352", "upstream_http_412", "upstream_http_429"}:
                    raise ApiError("weekly_upstream_restricted", "B站暂时限制每周必看，请稍后重试", 503) from None
                raise
            return video_rows(chosen.get("list"))

        return split_items(self.client.cached(("discovery-weekly",), 120, latest_week), index)

    def search(self, query, kind, index):
        require(kind in ("creator", "pgc"), message="搜索类型不正确")
        search_type = "bili_user" if kind == "creator" else "media_bangumi"

        def fetch():
            nav = self.client.request("/x/web-interface/nav", allow_not_logged=True)
            images = obj(nav.get("wbi_img"))
            key = "".join(urlsplit(images.get(field) or "").path.rsplit("/", 1)[-1].split(".")[0]
                          for field in ("img_url", "sub_url"))
            upstream_page, offset = (index + 1) // 2, 0 if index % 2 else SIZE
            data = self.client.request("/x/web-interface/wbi/search/type", wbi_parameters(
                {"search_type": search_type, "keyword": query, "page": upstream_page, "page_size": 2 * SIZE}, key))
            normalizer, field = (person, "mid") if kind == "creator" else (season, "season_id")
            items = [record for row in rows(data.get("result"))[offset:offset + SIZE] if (record := normalizer(row))[field]]
            return result(items, index, bool(items) and index * SIZE < number(data.get("numResults")))

        return self.client.cached(("search-extended", query, kind, index), 25, fetch)

    def article(self, identifier):
        def fetch():
            data = self.client.request("/x/article/viewinfo", {"id": identifier, "mobi_app": "pc", "from": "web"})
            require(data.get("title"), "article_unavailable", "专栏文章暂时不可用", 404)
            body, images = article_body(identifier)
            preview = text(data.get("summary"), 1800) or "B站暂未提供正文，请扫码打开原页。"
            return {"id": str(identifier), "title": text(data.get("title"), 240), "author": text(data.get("author_name"), 95),
                    "author_mid": number(data.get("mid")), "text": body or preview,
                    "images": pictures(images + list(data.get("image_urls") or [])), "preview_only": not bool(body)}

        return self.client.cached(("article-preview", identifier), 60, fetch)
