"""Explicit, single-submit account actions confirmed against upstream state."""

from bili import BiliClient
from common import ApiError, bvid, positive, require
from extras import bounded_id, dynamic_id
from watch import number, obj


VIDEO_INTERACTIONS = ("like", "coin", "triple", "follow", "dynamic_like")
ACTION_ROUTES = {"/v1/interaction", "/v1/video-interaction"}
ORIGINAL_SUBMIT = {
    "like": "/x/web-interface/archive/like",
    "coin": "/x/web-interface/coin/add",
    "triple": "/x/web-interface/archive/like/triple",
    "follow": "/x/relation/modify",
    "dynamic_like": "/x/dynamic/feed/dyn/thumb",
}


def unconfirmed():
    return ApiError("interaction_unconfirmed", "操作结果未确认，请刷新状态核对", 502)


class Interactions:
    def __init__(self, client: BiliClient):
        self.client = client

    def dispatch(self, method, path, query, body):
        if method == "GET" and path == "/v1/video-interaction":
            require(set(query) == {"bvid"}, message="请指定视频")
            identifier = bvid(query["bvid"])
            with self.client.lock:
                self.client.require_account()
                return self.video_state(self.video_aid(identifier))
        if method != "POST" or path != "/v1/interaction":
            raise ApiError("not_found", "接口不存在", 404)
        action, value = body.get("action"), body.get("value")
        require(not query and isinstance(action, str) and action in ORIGINAL_SUBMIT and body.get("confirmed") is True,
                message="请确认并选择操作")
        target = {"follow": "mid", "dynamic_like": "id"}.get(action, "bvid")
        fields = {"action", "confirmed", target} | (set() if action == "triple" else {"value"})
        require(set(body) == fields, message="操作字段不正确")
        identifiers = {"id": bounded_id, "mid": positive, "bvid": bvid}
        identifier = identifiers[target](body[target])
        if action in ("like", "follow", "dynamic_like"):
            require(type(value) is bool, message="操作状态需要布尔值")
        if action == "coin":
            require(type(value) is int and value in (1, 2), message="投币数量需要为1或2")
        with self.client.lock:
            self.client.require_account()
            csrf = self.client.cookie("bili_jct")
            require(bool(csrf), "csrf_missing", "登录信息缺少CSRF，请重新扫码", 401)
            if action == "follow":
                return self.set_follow(identifier, value, csrf)
            if action == "dynamic_like":
                return self.set_dynamic_like(identifier, value, csrf)
            return self.video_action(action, self.video_aid(identifier), value, csrf)

    def video_aid(self, identifier):
        detail = self.client.detail_raw(identifier)
        require(detail.get("bvid") == identifier, "interaction_target", "所选视频已变化，请重新打开", 404)
        return positive(detail.get("aid"), "aid")

    def video_state(self, aid):
        data = obj(self.client.request("/x/web-interface/archive/relation", {"aid": aid}))
        require(type(data.get("like")) is bool and type(data.get("favorite")) is bool
                and type(data.get("coin")) is int and 0 <= data["coin"] <= 2,
                "interaction_state", "B站未返回完整互动状态", 502)
        return {"liked": data["like"], "favorited": data["favorite"], "coins": data["coin"]}

    def submit(self, action, **options):
        try:
            self.client.request(ORIGINAL_SUBMIT[action], **options)
        except ApiError as exc:
            if exc.code in {"upstream_network", "upstream_json", "upstream_too_large"} or exc.code.startswith("upstream_http_5"):
                raise unconfirmed() from None
            raise

    def video_action(self, action, aid, value, csrf):
        before = self.video_state(aid)
        form = {"aid": aid, "csrf": csrf}
        if action == "like":
            if before["liked"] == value:
                return {"confirmed": True, "complete": True, "action": action, **before}
            form["like"] = 1 if value else 2
        if action == "coin":
            require(before["coins"] + value <= 2, "coin_maximum", "该视频投币数量已接近上限")
            form.update(multiply=value, select_like=0)
        self.submit(action, form=form)
        try:
            after = self.video_state(aid)
        except ApiError:
            raise unconfirmed() from None
        if action == "like" and after["liked"] != value:
            raise unconfirmed()
        if action == "coin" and after["coins"] != before["coins"] + value:
            raise unconfirmed()
        complete = action != "triple" or after["liked"] and after["favorited"] and after["coins"] > 0
        return {"confirmed": True, "complete": complete, "action": action, **after}

    def follow_state(self, mid):
        data = obj(self.client.request("/x/relation", {"fid": mid}))
        require(number(data.get("mid")) == mid and type(data.get("attribute")) is int and data["attribute"] in (0, 2, 6),
                "interaction_state", "B站未返回完整关注状态", 502)
        return data["attribute"] in (2, 6)

    def set_follow(self, mid, value, csrf):
        if self.follow_state(mid) != value:
            self.submit("follow", form={"fid": mid, "act": 1 if value else 2, "re_src": 11,
                                   "cross_domain": "true", "gaia_source": "main_web", "csrf": csrf})
            try:
                seen = self.follow_state(mid)
            except ApiError:
                raise unconfirmed() from None
            if seen != value:
                raise unconfirmed()
        return {"confirmed": True, "complete": True, "action": "follow", "mid": mid, "followed": value}

    def dynamic_like_state(self, identifier):
        data = self.client.request("/x/polymer/web-dynamic/v1/detail", {"id": identifier, "platform": "web"})
        item = obj(data.get("item"))
        like = obj(obj(obj(item.get("modules")).get("module_stat")).get("like"))
        status, count = like.get("status"), like.get("count")
        require(dynamic_id(item) == identifier and (type(status) is bool or type(status) is int and status in (0, 1))
                and type(count) is int and count >= 0, "interaction_state", "B站未返回完整动态状态", 502)
        return {"liked": bool(status), "likes": number(count)}

    def set_dynamic_like(self, identifier, value, csrf):
        info = self.dynamic_like_state(identifier)
        if info["liked"] != value:
            try:
                self.submit("dynamic_like", params={"csrf": csrf}, json_body={"dyn_id_str": identifier, "up": 1 if value else 2})
            finally:
                self.client.cache.pop(("dynamic", identifier), None)
            try:
                info = self.dynamic_like_state(identifier)
            except ApiError:
                raise unconfirmed() from None
            if info["liked"] != value:
                raise unconfirmed()
        return {"confirmed": True, "complete": True, "action": "dynamic_like", "id": identifier, **info}
