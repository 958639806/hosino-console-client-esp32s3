"""Bounded lists for the small-screen Bilibili client."""

from collections import OrderedDict
import re
import time
from urllib.parse import urlsplit

from bili import avatar_url, clean, cover_url, video_row, wbi_parameters
from common import ApiError, bvid, page, positive, require


PAGE_SIZE = 10
WATCH_ACCOUNT_ROUTES = {"/v1/history", "/v1/watch-later", "/v1/dynamics"}
WATCH_ACCOUNT_POST_ROUTES = {"/v1/comments"}
WATCH_ROUTES = WATCH_ACCOUNT_ROUTES | {"/v1/popular", "/v1/ranking", "/v1/related", "/v1/author",
                                      "/v1/author-videos", "/v1/comments", "/v1/comment-replies"}
COMMENT_ID = re.compile(r"[1-9][0-9]{0,24}")
COMMENT_BYTES = 384


def obj(value):
    return value if isinstance(value, dict) else {}


def rows(value):
    return [row for row in value if isinstance(row, dict)] if isinstance(value, list) else []


def number(value):
    if type(value) is int and 0 <= value <= 2**53 - 1:
        return value
    if isinstance(value, str) and re.fullmatch(r"[0-9]{1,16}", value):
        numeric = int(value)
        return numeric if numeric <= 2**53 - 1 else 0
    return 0


def utf8_limit(value, limit):
    return value.encode("utf-8")[:limit].decode("utf-8", errors="ignore")


def video(raw):
    identifier = raw.get("bvid")
    if not isinstance(identifier, str) or not re.fullmatch(r"BV[A-Za-z0-9]{10}", identifier):
        return None
    item = video_row(raw)
    item["cid"] = number(item.get("cid"))
    item["title"], item["author"] = utf8_limit(item["title"], 255), utf8_limit(item["author"], 95)
    if len(item["cover"]) >= 384:
        item["cover"] = ""
    return item


def video_rows(raw):
    return [item for row in rows(raw) if (item := video(row)) is not None]


def result(items, index, has_more):
    return {"items": items, "page": index, "has_more": has_more}


def split_items(items, index):
    end = index * PAGE_SIZE
    return result(items[end - PAGE_SIZE:end], index, len(items) > end)


def history_row(row):
    details = obj(row.get("history"))
    if details.get("business") != "archive":
        return None
    item = video({**row, "bvid": details.get("bvid"), "cid": number(details.get("cid")),
                  "author": row.get("author_name"), "author_mid": number(row.get("author_mid"))})
    if item is None:
        return None
    offset = min(number(row.get("progress")), 86400)
    length = item.get("duration")
    if length and offset >= length:
        offset = 0
    return {**item, "resume_seconds": offset, "watched_at": number(row.get("view_at"))}


def dynamic_row(row):
    if row.get("type") != "DYNAMIC_TYPE_AV":
        return None
    modules = obj(row.get("modules"))
    author = obj(modules.get("module_author"))
    archive = obj(obj(obj(modules.get("module_dynamic")).get("major")).get("archive"))
    return video({"bvid": archive.get("bvid"), "title": archive.get("title"),
                  "author": author.get("name"), "author_mid": number(author.get("mid")),
                  "author_face": author.get("face"), "stat": archive.get("stat"),
                  "cover": archive.get("cover"), "duration": archive.get("duration_text")})


def comment_row(row):
    identifier = str(row.get("rpid_str") or row.get("rpid") or "")
    if not COMMENT_ID.fullmatch(identifier):
        return None
    author = obj(row.get("member"))
    content = obj(row.get("content"))
    message = content.get("message")
    images = [url for picture in rows(content.get("pictures"))[:4]
              if (url := cover_url(picture.get("img_src"))) and len(url) < 384]
    if (not isinstance(message, str) or not message.strip()) and not images:
        return None
    text = utf8_limit("".join(char for char in (message if isinstance(message, str) else "")
                              if char >= " " or char == "\n"), COMMENT_BYTES)
    return {"id": identifier, "text": text, "author": utf8_limit(clean(author.get("uname"), 40), 79),
            "avatar": avatar_url(author.get("avatar") or author.get("face")),
            "author_mid": number(author.get("mid")), "likes": number(row.get("like")),
            "created_at": number(row.get("ctime")), "replies": number(row.get("rcount")), "images": images}


def comment_id(value):
    require(isinstance(value, str) and COMMENT_ID.fullmatch(value), message="评论编号不正确")
    return value


def comment_subject(row):
    identifier = str(row.get("rpid_str") or row.get("rpid") or "")
    return identifier if COMMENT_ID.fullmatch(identifier) else "", number(row.get("oid")), number(row.get("type"))


def comment_message(value):
    require(isinstance(value, str) and bool(value.strip()), message="请输入评论内容")
    try:
        size = len(value.encode("utf-8"))
    except UnicodeEncodeError:
        raise ApiError("invalid_request", "评论字符不正确") from None
    require(size <= COMMENT_BYTES and all((char >= " " and char != "\x7f") or char == "\n" for char in value),
            message="评论最多384字节，只支持普通文字和换行")
    return value


def comment_page(data, index):
    raw = rows(data.get("replies"))
    items = [item for row in raw[:PAGE_SIZE] if (item := comment_row(row)) is not None]
    pagination = obj(data.get("page"))
    step = number(pagination.get("size")) or PAGE_SIZE
    return result(items, index, index * step < number(pagination.get("count")) and len(raw) >= step)


class WatchFeatures:
    def __init__(self, client):
        self.client = client
        self.cursors = OrderedDict()

    def dispatch(self, method, path, query, body):
        if method == "POST" and path == "/v1/watch-later":
            require(not query and set(body) == {"bvid", "action"}, message="稍后再看请求字段不正确")
            return self.change_watch_later(bvid(body["bvid"]), body["action"])
        if method == "POST" and path == "/v1/comments":
            require(not query and {"bvid", "message"} <= body.keys() <= {"bvid", "message", "root", "parent"},
                    message="评论发送字段不正确")
            require("parent" not in body or "root" in body, message="回复必须包含所属评论楼层")
            root = comment_id(body["root"]) if "root" in body else None
            parent = comment_id(body["parent"]) if "parent" in body else root
            return self.publish_comment(bvid(body["bvid"]), comment_message(body["message"]), root, parent)
        if method != "GET":
            raise ApiError("not_found", "接口不存在", 404)

        allowed = {"/v1/author": {"mid"}, "/v1/author-videos": {"mid", "page"},
                   "/v1/comments": {"bvid", "page", "sort"}, "/v1/related": {"bvid", "page"},
                   "/v1/comment-replies": {"bvid", "root", "page"}}
        require(not query.keys() - allowed.get(path, {"page"}), message="列表请求字段不正确")
        index = page(query.get("page", "1"))
        if path == "/v1/popular":
            return self.client.feed(index)
        if path == "/v1/ranking":
            return self.ranking(index)
        if path == "/v1/history":
            return self.history(index)
        if path == "/v1/watch-later":
            return self.watch_later(index)
        if path == "/v1/dynamics":
            return self.dynamics(index)
        if path == "/v1/related":
            return self.related(bvid(query.get("bvid")), index)
        if path == "/v1/comments":
            order = query.get("sort", "hot")
            require(order in ("hot", "new"), message="评论排序选项不正确")
            return self.comments(bvid(query.get("bvid")), index, order)
        if path == "/v1/comment-replies":
            return self.comment_replies(bvid(query.get("bvid")), comment_id(query.get("root")), index)
        mid = positive(query.get("mid"), "mid")
        if path == "/v1/author":
            return self.author(mid)
        return self.author_videos(mid, index)

    def cursor_page(self, account, name, index, load):
        key = (account, name, index)
        if index == 1:
            cursor, pending = None, []
        else:
            entry = self.cursors.get(key)
            require(entry is not None and entry[0] > time.monotonic(), "page_expired",
                    "请从第一页重新打开列表", 409)
            _, cursor, pending = entry
        if pending:
            items, next_cursor = pending, cursor
        else:
            items, next_cursor = load(cursor)
        pending = items[PAGE_SIZE:]
        has_more = bool(pending or next_cursor)
        next_key = (account, name, index + 1)
        if has_more:
            self.cursors[next_key] = (time.monotonic() + 600, next_cursor, pending)
            self.cursors.move_to_end(next_key)
            if len(self.cursors) > 64:
                self.cursors.popitem(last=False)
        else:
            self.cursors.pop(next_key, None)
        return result(items[:PAGE_SIZE], index, has_more)

    def history(self, index):
        def fetch(cursor):
            request = {"type": "archive", "ps": PAGE_SIZE}
            if cursor:
                request.update(cursor)
            data = self.client.request("/x/web-interface/history/cursor", request)
            source = rows(data.get("list"))
            items = [item for row in source if (item := history_row(row)) is not None]
            next_page = obj(data.get("cursor"))
            end_id, end_time = number(next_page.get("max")), number(next_page.get("view_at"))
            business = next_page.get("business")
            next_cursor = ({"max": end_id, "view_at": end_time, "business": business}
                           if source and end_id and end_time and business == "archive" else None)
            return items, next_cursor if next_cursor != cursor else None

        with self.client.lock:
            account = positive(self.client.require_account().get("mid"), "mid")
            return self.cursor_page(account, "history", index, fetch)

    def watch_later(self, index):
        with self.client.lock:
            account = positive(self.client.require_account().get("mid"), "mid")
            queue = self.client.cached(("watch-later", account), 15, lambda: video_rows(
                self.client.request("/x/v2/history/toview").get("list")))
            return split_items(queue, index)

    def change_watch_later(self, identifier, action):
        targets = {"add": "/x/v2/history/toview/add", "remove": "/x/v2/history/toview/del"}
        require(isinstance(action, str) and action in targets, message="稍后再看操作不正确")
        with self.client.lock:
            account = positive(self.client.require_account().get("mid"), "mid")
            csrf = self.client.cookie("bili_jct")
            require(bool(csrf), "csrf_missing", "登录信息缺少CSRF，请重新扫码", 401)
            aid = positive(self.client.detail_raw(identifier).get("aid"), "aid")
            self.client.request(targets[action], form={"aid": aid, "csrf": csrf})
            self.client.cache.pop(("watch-later", account), None)
        return {"bvid": identifier, "action": action, "changed": True}

    def dynamics(self, index):
        def fetch(cursor):
            request = {"type": "video", "platform": "web"}
            if cursor:
                request["offset"] = cursor
            data = self.client.request("/x/polymer/web-dynamic/v1/feed/all", request)
            items = [item for row in rows(data.get("items")) if (item := dynamic_row(row)) is not None]
            offset = data.get("offset")
            next_cursor = (offset if data.get("has_more") and isinstance(offset, str)
                           and 0 < len(offset) <= 1024 and offset.isascii() and offset != cursor else None)
            return items, next_cursor

        with self.client.lock:
            account = positive(self.client.require_account().get("mid"), "mid")
            return self.cursor_page(account, "dynamics", index, fetch)

    def related(self, identifier, index):
        items = self.client.cached(("related", identifier), 90, lambda: video_rows(
            self.client.request("/x/web-interface/archive/related", {"bvid": identifier})))
        return split_items(items, index)

    def ranking(self, index):
        items = self.client.cached(("ranking",), 60, lambda: video_rows(
            self.client.request("/x/web-interface/ranking", {"rid": 0, "day": 3, "type": 1, "arc_type": 0}).get("list")))
        return split_items(items, index)

    def comments(self, identifier, index, order="hot"):
        def fetch():
            aid = positive(self.client.detail_raw(identifier).get("aid"), "aid")
            data = self.client.request("/x/v2/reply", {"type": 1, "oid": aid, "pn": index, "ps": PAGE_SIZE,
                                                           "sort": 1 if order == "hot" else 0})
            return comment_page(data, index)

        return self.client.cached(("comments", identifier, index, order), 30, fetch)

    def comment_replies(self, identifier, root, index):
        def fetch():
            aid = positive(self.client.detail_raw(identifier).get("aid"), "aid")
            data = self.client.request("/x/v2/reply/reply", {"type": 1, "oid": aid, "root": root,
                                                            "pn": index, "ps": PAGE_SIZE})
            actual, expected = comment_subject(obj(data.get("root"))), (root, aid, 1)
            if actual != expected:
                require(all(not value or value == identity for value, identity in zip(actual, expected)),
                        "comment_target", "找不到这条视频下的评论", 404)
                confirmed = self.lookup_comment(aid, root)
                require(str(confirmed.get("root_str") or confirmed.get("root") or "0") == "0",
                        "comment_target", "所选评论楼层已变化", 404)
            page = comment_page(data, index)
            # Bilibili can advertise the full count to guests while serving the
            # first page only. Avoid a next-page action for that preview.
            page["has_more"] = page["has_more"] and bool(self.client.cookie("SESSDATA"))
            return {**page, "root": root}

        return self.client.cached(("comment-replies", identifier, root, index), 25, fetch)

    def lookup_comment(self, aid, identifier):
        data = self.client.request("/x/v2/reply/detail", {"type": 1, "oid": aid, "root": identifier})
        target = obj(data.get("root"))
        require(comment_subject(target) == (identifier, aid, 1), "comment_target", "所选评论已变化，请重新打开", 404)
        return target

    def comment_signing_key(self):
        nav = self.client.request("/x/web-interface/nav")
        images = obj(nav.get("wbi_img"))
        urls = [images.get(field) for field in ("img_url", "sub_url")]
        require(all(isinstance(url, str) for url in urls), "wbi_key_invalid", "B站签名参数不可用", 502)
        return "".join(urlsplit(url).path.rsplit("/", 1)[-1].split(".")[0] for url in urls)

    def publish_comment(self, identifier, message, root, parent):
        with self.client.lock:
            self.client.require_account()
            csrf = self.client.cookie("bili_jct")
            require(bool(csrf), "csrf_missing", "登录信息缺少CSRF，请重新扫码", 401)
            video = self.client.detail_raw(identifier)
            require(video.get("bvid") == identifier, "comment_target", "所选视频已变化，请重新打开", 404)
            aid = positive(video.get("aid"), "aid")
            if root:
                target = self.lookup_comment(aid, parent)
                expected_root = "0" if parent == root else root
                require(str(target.get("root_str") or target.get("root") or "0") == expected_root,
                        "comment_target", "所选回复已变化，请重新打开楼层", 404)
            params = wbi_parameters({}, self.comment_signing_key())
            form = {"type": 1, "oid": aid, "message": message, "plat": 1, "csrf": csrf,
                    "gaia_source": "main_web", "statistics": '{"appId":100,"platform":5}'}
            if root:
                form.update(root=root, parent=parent)
            try:
                data = self.client.request("/x/v2/reply/add", params=params, form=form)
            except ApiError as exc:
                if exc.code in {"upstream_code_12015", "upstream_code_12074", "upstream_code_61001"}:
                    raise ApiError("comment_verification_required", "B站需要验证，请在官方客户端完成后再发送", 403) from None
                if exc.code in {"upstream_network", "upstream_json", "upstream_too_large"} or exc.code.startswith("upstream_http_5"):
                    raise ApiError("comment_send_unconfirmed", "发送结果未确认，请先刷新评论核对", 502) from None
                raise
            finally:
                self.client.cache.pop(("detail", identifier), None)
                for key in list(self.client.cache):
                    if key[0] in {"comments", "comment-replies"} and key[1] == identifier:
                        self.client.cache.pop(key)

            require(not data.get("need_captcha") and not data.get("need_captcha_v2"), "comment_verification_required",
                    "B站需要验证，请在官方客户端完成后再发送", 403)
            reply = obj(data.get("reply"))
            item = comment_row(reply)
            require(item is not None and number(reply.get("oid")) == aid and number(reply.get("type")) == 1
                    and str(reply.get("root_str") or reply.get("root") or "0") == (root or "0")
                    and str(reply.get("parent_str") or reply.get("parent") or "0") == (parent or "0"),
                    "comment_send_unconfirmed", "发送结果未确认，请先刷新评论核对", 502)
        return {"created": True, "item": item}

    def author(self, mid):
        def fetch():
            data = self.client.request("/x/web-interface/card", {"mid": mid, "photo": "false"})
            card = obj(data.get("card"))
            require(number(card.get("mid")) == mid, "author_response", "UP主信息暂时不可用", 502)
            return {"mid": mid, "name": utf8_limit(clean(card.get("name"), 40), 95),
                    "avatar": avatar_url(card.get("face")),
                    "description": utf8_limit(clean(card.get("sign"), 160), 256)}

        return self.client.cached(("author", mid), 120, fetch)

    def author_videos(self, mid, index):
        def fetch():
            data = self.client.request("/x/series/recArchivesByKeywords", {"mid": mid, "pn": index,
                                                                           "ps": PAGE_SIZE, "keywords": ""})
            raw = rows(data.get("archives"))
            items = video_rows([{**row, "author_mid": mid} for row in raw[:PAGE_SIZE]
                                if number(row.get("upMid")) in (0, mid)])
            pagination = obj(data.get("page"))
            step = number(pagination.get("size")) or PAGE_SIZE
            return result(items, index, index * step < number(pagination.get("total")) and bool(raw))

        return self.client.cached(("author-videos", mid, index), 60, fetch)
