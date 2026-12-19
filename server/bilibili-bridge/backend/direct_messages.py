"""Bounded one-to-one Bilibili messages. Never log or persist message contents."""
from __future__ import annotations

from collections import OrderedDict
import hashlib
import json
import re
import time
import uuid

from bili import avatar_url, clean, cover_url, statistic, wbi_parameters
from common import ApiError, page, positive, private_read, private_write, require
from watch import PAGE_SIZE, number, obj, rows, utf8_limit

DM_ROUTES = {"/v1/dm/" + name for name in ("sessions", "messages", "send", "read", "settings", "recall")}
SESSION = "/session_svr/v1/session_svr/"
HISTORY = "/svr_sync/v1/svr_sync/fetch_session_msgs"
SEND = "/web_im/v1/web_im/send_msg"
DND = "/link_setting/v1/link_setting/set_msg_dnd"
WEB = {"build": 0, "mobi_app": "web"}
IDENTIFIER = re.compile(r"[1-9][0-9]{0,24}")
REQUEST_ID = re.compile(r"[0-9A-Za-z_-]{16,64}")
ERR_UNKNOWN = "操作结果未确认，请刷新会话核对，不要重复提交"
DENIED = {
    "21015": "B站要求账号绑定手机后才能发送私信",
    "21020": "私信发送过于频繁，请稍后重试",
    "21026": "不能给自己发送私信",
    "21028": "B站暂时停止发送私信",
    "21035": "B站不允许发送此类消息",
    "21041": "消息已超过撤回时限",
    "21042": "消息已撤回",
    "21046": "已达到B站今日私信发送限制",
    "21047": "对方回复或关注你之前，最多可发一条私信",
    "25003": "对方的隐私设置不允许发送私信",
    "25005": "对方在你的黑名单中，不能发送私信",
    "-352": "B站要求验证，请在官方客户端完成",
    "-403": "当前账号没有此项私信权限",
}


def decimal(value):
    if type(value) in (int, str) and IDENTIFIER.fullmatch(str(value)):
        return str(value)
    return ""


def photo(value):
    # Keep the watch's fixed CDN allowlist, including for IM-hosted BFS images.
    if isinstance(value, str) and len(value) <= 1024:
        value = re.sub(r"^(?:https?:)?//message\.biliimg\.com(/bfs/im(?:_new)?/)",
                       r"https://i0.hdslb.com\1", value)
    url = cover_url(value)
    return url if len(url) < 384 else ""


def text(value, limit=768):
    if not isinstance(value, str):
        return ""
    value = "".join(c for c in value if c in "\n\t" or c.isprintable() or c == "\u200d")
    return utf8_limit(value, limit)


def content(row):
    value = row.get("content")
    if isinstance(value, str) and len(value) <= 16384:
        try:
            return obj(json.loads(value))
        except (ValueError, RecursionError):
            return {}
    return obj(value)


def message(row, account, mid):
    """Reject unrelated recipients and revoked bodies before inspecting content."""
    sender, recipient = number(row.get("sender_uid")), number(row.get("receiver_id"))
    seq = decimal(row.get("msg_seqno"))
    if (not seq or number(row.get("receiver_type")) != 1
            or (sender, recipient) not in ((mid, account), (account, mid))):
        return None
    status = statistic(row.get("msg_status", 0))
    kind = number(row.get("msg_type"))
    if row.get("sys_cancel") or status == 2 or kind == 5:
        # Type 5 is a separate recall packet. Its target already has status 1.
        return None
    key = decimal(row.get("msg_key"))
    sent = number(row.get("timestamp"))
    item = {"seq": seq, "id": key, "mine": sender == account, "created_at": sent,
            "bvid": "", "image": "", "kind": "other", "text": "[暂不支持的消息]", "can_recall": False}
    if status != 0:
        if status == 1:
            item.update(kind="withdrawn", text="消息已撤回")
        elif status == 50:
            item.update(text="[图片已失效]")
        return item
    body = content(row)
    if kind == 1:
        value = text(body.get("content"))
        if value:
            item.update(kind="text", text=value)
    elif kind in (2, 6):
        image = photo(body.get("url"))
        item.update(kind="image" if image else "other", image=image, text="[图片]" if image else "[图片不可用]")
    elif kind in (7, 11, 14):
        title = text(body.get("title") or body.get("headline") or body.get("desc"))
        bvid = body.get("bvid")
        if isinstance(bvid, str) and re.fullmatch(r"BV[A-Za-z0-9]{10}", bvid):
            item.update(kind="video", bvid=bvid, text=title or "[视频]",
                        image=photo(body.get("cover") or body.get("thumb")))
        else:
            item.update(text=title or "[分享]")
    elif kind in (9, 10, 12, 13, 16, 18, 19):
        item.update(text=text(body.get("title") or body.get("content") or body.get("text")
                              or body.get("desc")) or "[通知]")
    item["can_recall"] = bool(sender == account and key and kind in (1, 2) and 0 <= time.time() - sent < 120)
    return item


def settings(row):
    top = statistic(row.get("top_ts"))
    dnd = row.get("is_dnd")
    return {"pinned": None if top is None else top > 0,
            "muted": bool(dnd) if type(dnd) in (int, bool) and dnd in (0, 1) else None}


def session_info(row, mid):
    return (number(row.get("talker_id")) == mid and number(row.get("session_type")) == 1
            and not number(row.get("system_msg_type")) and not row.get("is_intercept"))


class DirectMessages:
    def __init__(self, client, watch, state_dir):
        self.client, self.watch = client, watch
        self.claims = state_dir / "dm-request-digests.json"
        self.device = str(uuid.uuid4()).upper()

    def dispatch(self, method, path, query, body):
        action = path.removeprefix("/v1/dm/")
        if method == "GET" and action in ("sessions", "messages"):
            fields = {"page"} if action == "sessions" else {"mid", "page"}
            require(not body and not query.keys() - fields, message="私信查询参数不正确")
            index = page(query.get("page", "1"))
            mid = positive(query.get("mid"), "mid") if action == "messages" else None
            with self.client.lock:
                account = self.identity()
                if mid is None:
                    return self.sessions(account, index)
                require(mid != account, message="请选择其他用户")
                return self.messages(account, mid, index)
        fields = {"send": {"text", "request_id", "confirmed"}, "read": {"seq"},
                  "recall": {"id", "request_id", "confirmed"}, "settings": {"action", "value", "confirmed"}}
        require(method == "POST" and action in fields, "not_found", "接口不存在", 404)
        require(not query and set(body) == fields[action] | {"account_mid", "mid"}, message="私信操作字段不正确")
        mid, expected = positive(body["mid"], "mid"), positive(body["account_mid"], "account_mid")
        require(mid != expected, message="请选择其他用户")
        if action != "read":
            require(body["confirmed"] is True, message="请先确认本次私信操作")
        if action in ("send", "recall"):
            require(isinstance(body["request_id"], str) and REQUEST_ID.fullmatch(body["request_id"]),
                    message="本次操作编号无效")
        with self.client.lock:
            account = self.identity()
            require(expected == account, "dm_account_changed", "账号已切换，请刷新我的账号", 409)
            csrf = self.client.cookie("bili_jct")
            require(bool(csrf), "csrf_missing", "登录信息不完整，请重新扫码", 401)
            if action == "read":
                return self.read(account, mid, body["seq"], csrf)
            if action == "settings":
                return self.set_setting(account, mid, body["action"], body["value"], csrf)
            return self.send(account, mid, body, action == "recall", csrf)

    def identity(self):
        account = positive(self.client.require_account().get("mid"), "account_mid")
        require(self.client.cookie("DedeUserID") == str(account) and self.client.cookie("SESSDATA"),
                "login_required", "请重新扫码登录B站", 401)
        return account

    def state(self, account):
        # Kept only in memory. Logout and account changes clear the cache.
        return self.client.cached(("dm-state", account), 600, OrderedDict)

    def signing_key(self, account):
        return self.client.cached(("dm-key", account), 300, self.watch.comment_signing_key)

    def cards(self, account, mids):
        if not mids:
            return {}
        pool = self.client.cached(("dm-cards", account), 180, OrderedDict)
        missing = list(dict.fromkeys(mid for mid in mids if mid not in pool))
        if missing:
            try:
                raw = self.client.request("/x/polymer/pc-electron/v1/user/cards",
                                          {"uids": ",".join(map(str, missing))})
            except ApiError as error:
                if error.status in (401, 429) or error.code == "upstream_cooldown":
                    raise
                # A temporary profile error must not hide the conversation.
                raw = {}
            for card in rows(list(raw.values()) if isinstance(raw, dict) else raw):
                mid = number(card.get("mid"))
                if mid in missing:
                    pool[mid] = {"name": utf8_limit(clean(card.get("name"), 64), 95),
                                 "avatar": avatar_url(card.get("face"))}
                    if len(pool) > 120:
                        pool.popitem(last=False)
        return {mid: pool.get(mid, {"name": "", "avatar": ""}) for mid in mids}

    def sessions(self, account, index):
        def fetch(cursor):
            params = {**WEB, "session_type": 4, "group_fold": 1, "unfollow_fold": 0,
                      "sort_rule": 2, "size": PAGE_SIZE}
            if cursor:
                params["end_ts"] = cursor
            data = obj(self.client.request(SESSION + "get_sessions", params, service="dm"))
            require("session_list" in data and (data["session_list"] is None or isinstance(data["session_list"], list)),
                    "dm_sessions_invalid", "B站未返回有效会话列表", 502)
            recent = rows(data.get("session_list"))[:PAGE_SIZE]
            items, seen, stamps = [], set(), []
            for row in recent:
                mid, stamp = number(row.get("talker_id")), number(row.get("session_ts"))
                if cursor and stamp >= cursor:
                    continue
                if stamp:
                    stamps.append(stamp)
                if not mid or mid == account or mid in seen or not session_info(row, mid):
                    continue
                seen.add(mid)
                last = message(obj(row.get("last_msg")), account, mid) or {}
                items.append({"mid": mid, "text": utf8_limit(last.get("text", ""), 180),
                              "seq": last.get("seq") or decimal(row.get("max_seqno")),
                              "mine": bool(last.get("mine")), "unread": number(row.get("unread_count")),
                              "created_at": last.get("created_at") or stamp // 1_000_000, **settings(row)})
            next_ts = min(stamps) if stamps and data.get("has_more") else None
            return items, next_ts
        result = self.watch.cursor_page(account, "dm-sessions", index, fetch)
        cards = self.cards(account, [item["mid"] for item in result["items"]])
        for item in result["items"]:
            item.update(cards[item["mid"]])
        return {**result, "account_mid": account}

    def current_settings(self, mid):
        row = obj(self.client.request(SESSION + "session_detail", {**WEB, "session_type": 1, "talker_id": mid},
                                      service="dm"))
        return settings(row if session_info(row, mid) else {})

    def messages(self, account, mid, index):
        def fetch(cursor):
            params = {**WEB, "session_type": 1, "talker_id": mid, "size": PAGE_SIZE}
            if cursor:
                params["end_seqno"] = cursor
            data = obj(self.client.request(HISTORY, wbi_parameters(params, self.signing_key(account)), service="dm"))
            require("messages" in data and (data["messages"] is None or isinstance(data["messages"], list)),
                    "dm_history_invalid", "B站未返回有效私信记录", 502)
            raw = rows(data.get("messages"))[:PAGE_SIZE]
            unique, positions = {}, []
            for row in raw:
                seq = decimal(row.get("msg_seqno"))
                if not seq or cursor and int(seq) >= int(cursor):
                    continue
                positions.append(int(seq))
                item = message(row, account, mid)
                if item:
                    unique[item["seq"]] = item
            seq = str(min(positions)) if positions and data.get("has_more") else None
            return sorted(unique.values(), key=lambda item: int(item["seq"])), seq

        result = self.watch.cursor_page(account, ("dm-history", mid), index, fetch)
        cards = self.cards(account, [mid])
        scope = self.state(account)
        observed = scope.setdefault(mid, {"seq": "", "recall": {}, "pinned": None, "muted": None})
        scope.move_to_end(mid)
        if len(scope) > 64:
            scope.popitem(last=False)
        if index == 1:
            try:
                state = self.current_settings(mid)
            except ApiError as error:
                if error.status in (401, 429) or error.code == "upstream_cooldown":
                    raise
                state = settings({})
            observed.update(state)
            observed["seq"] = result["items"][-1]["seq"] if result["items"] else ""
            observed["recall"].clear()
        for item in result["items"]:
            if item["can_recall"]:
                observed["recall"][item["id"]] = item["created_at"]
        return {**result, "mid": mid, "account_mid": account, "latest_seq": observed["seq"],
                "pinned": observed["pinned"], "muted": observed["muted"], **cards[mid]}

    def claim(self, account, request_id):
        # Serialized by the account lock. Persist before POST so even a process
        # restart after a lost response cannot repeat the same submission.
        digest = hashlib.sha256(f"{account}:{request_id}".encode("ascii")).hexdigest()
        try:
            active = json.loads(private_read(self.claims)) if self.claims.exists() else {}
            require(isinstance(active, dict) and all(isinstance(key, str) and re.fullmatch("[0-9a-f]{64}", key)
                    and type(stamp) is int for key, stamp in active.items()), "dm_journal",
                    "发送记录异常，请检查服务端存储", 503)
            now = int(time.time())
            active = {key: stamp for key, stamp in active.items() if now - stamp < 86400}
            require(digest not in active, "dm_duplicate", "操作已提交过，请刷新会话核对", 409)
            require(len(active) < 640, "dm_busy", "当日私信操作较多，请稍后再试", 429)
            active[digest] = now
            private_write(self.claims, active)
        except (ValueError, OSError):
            raise ApiError("dm_journal", "无法保存发送记录，操作未提交", 503) from None

    def submit(self, path, form, csrf, params=None):
        try:
            return self.client.request(path, params=params, form={**WEB, **form, "csrf": csrf, "csrf_token": csrf},
                                       service="dm")
        except ApiError as error:
            code = error.code.removeprefix("upstream_code_")
            if code in DENIED:
                raise ApiError("dm_refused", DENIED[code], 403) from None
            if error.code.startswith("upstream_code_") or error.status in (401, 429):
                raise
            raise ApiError("dm_unconfirmed", ERR_UNKNOWN, 502) from None

    def read(self, account, mid, seq, csrf):
        seen = self.state(account).get(mid, {})
        require(isinstance(seq, str) and decimal(seq) and seq == seen.get("seq"),
                "dm_read_stale", "请先刷新当前会话再标为已读", 409)
        form = {"session_type": 1, "talker_id": mid, "ack_seqno": seq}
        self.submit(SESSION + "update_ack", form, csrf)
        return {"read": True}

    def send(self, account, mid, body, recall, csrf):
        if recall:
            key = body["id"]
            observed = self.state(account).get(mid, {}).get("recall", {})
            require(isinstance(key, str) and decimal(key) and key in observed
                    and 0 <= time.time() - observed[key] < 120, "dm_recall_stale",
                    "只能撤回当前会话中两分钟内自己发出的消息", 409)
            payload = key
        else:
            value = body["text"]
            require(isinstance(value, str) and bool(value.strip()) and text(value) == value,
                    message="请输入有效的私信内容，最多768字节")
            payload = json.dumps({"content": value}, ensure_ascii=False, separators=(",", ":"))
            require(len(payload.encode()) <= 2000, message="消息内容过长")
        params = wbi_parameters({"w_sender_uid": account, "w_receiver_id": mid, "w_dev_id": self.device},
                                self.signing_key(account))
        form = {"msg[sender_uid]": account, "msg[receiver_id]": mid, "msg[receiver_type]": 1,
                "msg[msg_type]": 5 if recall else 1, "msg[msg_status]": 0, "msg[dev_id]": self.device,
                "msg[timestamp]": int(time.time()), "msg[new_face_version]": 1, "msg[content]": payload}
        self.claim(account, body["request_id"])
        if recall:
            observed.pop(key)
        data = obj(self.submit(SEND, form, csrf, params))
        sent_id = decimal(data.get("msg_key"))
        require(sent_id, "dm_unconfirmed", ERR_UNKNOWN, 502)
        return {"recalled": True, "id": key} if recall else {"sent": True, "id": sent_id}

    def set_setting(self, account, mid, action, value, csrf):
        require(isinstance(action, str) and action in ("pin", "mute") and type(value) is bool,
                message="请指定置顶或免打扰状态")
        field = "pinned" if action == "pin" else "muted"
        before = self.current_settings(mid)
        require(before[field] is not None, "dm_setting_unavailable", "B站未返回此会话的设置", 409)
        if before[field] != value:
            if action == "pin":
                self.submit(SESSION + "set_top", {"session_type": 1, "talker_id": mid, "op_type": 0 if value else 1}, csrf)
            else:
                self.submit(DND, {"uid": account, "dnd_uid": mid, "setting": int(value)}, csrf)
            try:
                after = self.current_settings(mid)
            except ApiError:
                raise ApiError("dm_unconfirmed", ERR_UNKNOWN, 502) from None
            require(after[field] == value, "dm_unconfirmed", ERR_UNKNOWN, 502)
        return {"action": action, "value": value, "confirmed": True}
