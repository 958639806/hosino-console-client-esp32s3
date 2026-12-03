"""Map Codex's rich local thread protocol to a bounded watch interface."""

from collections import OrderedDict, deque
import hashlib
import json
import re
import secrets
import sqlite3
import threading
import time
import unicodedata

from rpc import RpcRejected, RpcUnavailable


class WatchError(Exception):
    def __init__(self, status, code, message):
        self.status = status
        self.code = code
        super().__init__(message)


def string(body, name, max_bytes=128, *, optional=False):
    result = body.get(name)
    if result is None and optional:
        return None
    if isinstance(result, str):
        try:
            if 0 < len(result.encode("utf-8")) <= max_bytes and "\x00" not in result:
                return result
        except UnicodeEncodeError:
            pass
    raise WatchError(400, "bad_request", f"参数无效（{name}）")


def clip(text, limit):
    if not isinstance(text, str):
        return ""
    encoded = text.encode("utf-8", errors="replace")
    if len(encoded) <= limit:
        return text
    return encoded[:limit - 3].decode("utf-8", errors="ignore") + "…"


def approval_preview(text):
    # Keep control characters visible, including direction overrides in shell commands.
    return "".join(
        f"\\u{ord(character):04x}"
        if unicodedata.category(character) in ("Cc", "Cf", "Cs")
        and character not in "\n\t" else character
        for character in text
    )


def chunks(text, limit):
    display = "".join(
        ch if ch >= " " or ch in "\n\r\t" else "�" for ch in text
    )
    buf = display.encode("utf-8", errors="replace")
    start = 0
    while start < len(buf):
        end = min(start + limit, len(buf))
        while end < len(buf) and buf[end] & 0xc0 == 0x80:
            end -= 1
        yield buf[start:end].decode("utf-8")
        start = end


def render_turn(turn):
    messages = []
    for item in turn["items"]:
        if item.get("type") == "userMessage":
            values = []
            for part in item.get("content", []):
                if part.get("type") == "text":
                    values.append(part.get("text", ""))
                elif part.get("type") in ("image", "localImage"):
                    values.append("[图片]")
            role, text = "user", "\n".join(values)
        elif item.get("type") in ("agentMessage", "plan"):
            role, text = "assistant", item.get("text", "")
        else:
            continue
        for section in chunks(text, 1000):
            if len(messages) == 240:
                messages.append({"role": role, "text": "这轮文字超出手表历史读取上限。"})
                return messages
            messages.append({"role": role, "text": section})
    return messages


class ThreadState:
    def __init__(self, sequence):
        self.sequence = sequence
        self.generation = sequence
        self.exposed = sequence
        self.baseline = sequence
        self.events = deque(maxlen=768)
        self.starting = False
        self.submitting = False
        self.subscribed = False
        self.active = None
        self.finished = None
        self.approvals = {}
        self.file_previews = {}
        self.streamed_items = set()

    def append(self, event_type, turn_id, **fields):
        if self.events and event_type == "delta":
            tail = self.events[-1]
            if tail["seq"] > self.exposed and tail["type"] == "delta" and tail["turnId"] == turn_id:
                merged = tail["text"] + fields["text"]
                if len(merged.encode("utf-8")) <= 700:
                    tail["text"] = merged
                    return
        self.sequence += 1
        self.events.append({
            "type": event_type, "turnId": turn_id, "seq": self.sequence, **fields,
        })


class Watch:
    def __init__(self, journal_path, *, allowed_threads=()):
        self.rpc = None
        self.lock = threading.RLock()
        self.states = OrderedDict()
        self.history_pages = OrderedDict()
        self.allowed_threads = frozenset(allowed_threads)
        self.sequence = secrets.randbelow(1_000_000_000) + 1
        self.inflight = {}
        self.journal = sqlite3.connect(journal_path, check_same_thread=False)
        self.journal.execute("""
            CREATE TABLE IF NOT EXISTS sends (
                id TEXT PRIMARY KEY, digest TEXT NOT NULL,
                turn_id TEXT, event_after INTEGER, rejected INTEGER DEFAULT 0
            )
        """)
        self.journal.commit()

    def close(self):
        if self.rpc is not None:
            self.rpc.close()
        with self.lock:
            self.journal.close()

    def state(self, thread_id, *, create=False):
        value = self.states.get(thread_id)
        if value is None and create:
            for old_id, old in list(self.states.items()):
                if len(self.states) < 16:
                    break
                if not old.active and not old.starting:
                    self.states.pop(old_id)
            if len(self.states) >= 16:
                raise WatchError(409, "busy", "配对端同时处理的会话过多")
            value = self.states[thread_id] = ThreadState(self.sequence)
            self.sequence += 100_000
        if value is not None:
            self.states.move_to_end(thread_id)
        return value

    def dispatch(self, payload):
        action = string(payload, "action")
        if action == "list":
            return self.thread_list(string(payload, "cursor", 512, optional=True))
        thread_id = string(payload, "threadId")
        if not re.fullmatch(r"[a-zA-Z0-9_-]+", thread_id):
            raise WatchError(400, "bad_request", "会话编号无效")
        if self.allowed_threads and thread_id not in self.allowed_threads:
            raise WatchError(404, "thread_unlisted", "未在配对端授权该会话")
        if action == "history":
            return self.history(thread_id, string(payload, "before", optional=True))
        if action == "start":
            return self.start(thread_id, string(payload, "text", 1024), string(payload, "requestId"))
        if action == "events":
            after = payload.get("after", 0)
            if type(after) is not int or not 0 <= after <= 2**31 - 1:
                raise WatchError(400, "bad_request", "进度位置无效")
            return self.events(thread_id, after)
        if action == "interrupt":
            return self.interrupt(thread_id, string(payload, "turnId"))
        if action == "approve":
            accept = payload.get("accept")
            if type(accept) is not bool:
                raise WatchError(400, "bad_request", "请选择是否批准")
            return self.approve(thread_id, string(payload, "approvalId"), accept)
        raise WatchError(400, "bad_request", "此配对端不支持该操作")

    def list_native(self, *, cursor=None, thread_id=None):
        args = {
            "limit": 12, "currentAccountOnly": True, "modelProviders": [],
            "sourceKinds": ["cli", "vscode", "appServer"],
        }
        if self.allowed_threads:
            args["includedThreadIds"] = sorted(self.allowed_threads)
        if thread_id is not None:
            args["includedThreadIds"] = [thread_id]
        if cursor:
            args["cursor"] = cursor
        return self.rpc.call("thread/list", args)

    def thread_list(self, cursor):
        result = self.list_native(cursor=cursor)
        entries = []
        with self.lock:
            for thread in result["data"]:
                thread_id = thread["id"]
                if self.allowed_threads and thread_id not in self.allowed_threads:
                    continue
                state = self.state(thread_id)
                entries.append({
                    "id": thread_id,
                    "title": clip(thread.get("name") or thread.get("preview") or "未命名会话", 180),
                    "active": bool(state and (state.starting or state.active)),
                })
        return {"threads": entries, "cursor": result.get("nextCursor")}

    def require_thread(self, thread_id):
        try:
            result = self.list_native(thread_id=thread_id)
        except RpcRejected as exc:
            if exc.code != -32602:
                raise
            raise WatchError(404, "thread_unlisted", "找不到当前账户的本机会话") from exc
        for thread in result["data"]:
            if thread["id"] == thread_id and not thread.get("ephemeral"):
                return thread
        raise WatchError(404, "thread_unlisted", "找不到当前账户的本机会话")

    def turns(self, thread_id, cursor=None, *, items_view):
        return self.rpc.call("thread/turns/list", {
            "threadId": thread_id, "sortDirection": "desc", "limit": 1,
            "itemsView": items_view, "cursor": cursor,
        })

    def history(self, thread_id, before):
        if before:
            with self.lock:
                page = self.history_pages.get(before)
                if page is None or page[0] != thread_id or page[1] < time.monotonic():
                    raise WatchError(409, "history_expired", "旧历史位置已失效，请重载此会话")
                self.history_pages.move_to_end(before)
            _, _, pending, cursor = page
            busy = False
        else:
            meta = self.require_thread(thread_id)
            pending, cursor = [], None
            busy = meta.get("status", {}).get("type") == "active"

        messages = pending[-5:]
        pending = pending[:-5]
        for _ in range(3):
            if len(messages) >= 5 or (before and not cursor):
                break
            result = self.turns(thread_id, cursor, items_view="full")
            cursor = result.get("nextCursor")
            for turn in result["data"]:
                with self.lock:
                    state = self.state(thread_id)
                    watch_active = state and state.active == turn["id"]
                if not before and turn["status"] == "inProgress":
                    busy = True
                if not watch_active:
                    page = render_turn(turn)
                    amount = 5 - len(messages)
                    pending = page[:-amount]
                    messages = page[-amount:] + messages
            if not cursor:
                break

        with self.lock:
            state = self.state(thread_id)
            if state is not None and state.active:
                earliest = state.events[0]["seq"] - 1 if state.events else state.sequence
                after = max(state.baseline, earliest)
            else:
                after = state.sequence if state else 0
            next_before = None
            if pending or cursor:
                next_before = secrets.token_urlsafe(15)
                self.history_pages[next_before] = (
                    thread_id, time.monotonic() + 1200, pending, cursor,
                )
                if len(self.history_pages) > 24:
                    self.history_pages.popitem(last=False)
            return {
                "messages": messages, "before": next_before,
                "busy": bool(busy or (state and (state.active or state.starting))),
                "turnId": state.active if state else None,
                "after": after,
            }

    def start(self, thread_id, prompt, request_id):
        if not prompt.strip() or not re.fullmatch(r"[a-zA-Z0-9_-]+", request_id):
            raise WatchError(400, "bad_request", "消息或发送编号无效")
        digest = hashlib.sha256(json.dumps([thread_id, prompt]).encode()).hexdigest()
        with self.lock:
            still_processing = self.inflight.get(request_id)
            prior = self.journal.execute(
                "SELECT digest, turn_id, event_after, rejected FROM sends WHERE id = ?",
                (request_id,),
            ).fetchone()
            if prior:
                old_digest, turn_id, after, rejected = prior
                if old_digest != digest:
                    raise WatchError(409, "request_conflict", "发送编号已用于不同内容")
                if turn_id:
                    return {"turnId": turn_id, "after": after}
                if rejected:
                    raise WatchError(409, "send_rejected", "App Server 已拒绝消息")
                if not still_processing:
                    raise WatchError(409, "send_uncertain", "发送状态待确认，请先刷新历史")
            if still_processing:
                raise WatchError(409, "send_pending", "正在确认发送结果，请稍后重试")
            state = self.state(thread_id, create=True)
            if state.starting or state.active:
                raise WatchError(409, "busy", "此会话正在运行")
            state.starting = True
            self.inflight[request_id] = thread_id
        try:
            return self.submit(thread_id, prompt, request_id, digest, state)
        finally:
            with self.lock:
                state.starting = False
                state.submitting = False
                self.inflight.pop(request_id, None)
                if not state.active and state.subscribed:
                    self.unsubscribe(self.rpc, thread_id, state)

    def submit(self, thread_id, prompt, request_id, digest, state):
        meta = self.require_thread(thread_id)
        latest = self.turns(thread_id, items_view="notLoaded")["data"]
        if meta.get("status", {}).get("type") == "active" or any(
            turn["status"] == "inProgress" for turn in latest
        ):
            raise WatchError(409, "busy", "此会话已有进行中的操作，请在电脑上处理")
        resumed = self.rpc.call("thread/resume", {
            "threadId": thread_id, "excludeTurns": True,
        })
        with self.lock:
            state.subscribed = True
            if resumed["thread"].get("status", {}).get("type") == "active":
                raise WatchError(409, "busy", "此会话正在运行")
            state.baseline = state.sequence
            state.finished = None
            state.file_previews.clear()
            state.streamed_items.clear()
            self.journal.execute(
                "INSERT INTO sends (id, digest) VALUES (?, ?)", (request_id, digest),
            )
            self.journal.commit()
            state.submitting = True
        try:
            result = self.rpc.call("turn/start", {
                "threadId": thread_id, "clientUserMessageId": request_id,
                "approvalsReviewer": "user",
                "input": [{"type": "text", "text": prompt, "text_elements": []}],
            })
        except RpcRejected:
            with self.lock:
                self.journal.execute("UPDATE sends SET rejected=1 WHERE id=?", (request_id,))
                self.journal.commit()
            raise
        except RpcUnavailable as exc:
            raise WatchError(503, "send_uncertain", "发送状态待确认，请先刷新历史") from exc
        turn_id = result["turn"]["id"]
        with self.lock:
            if not state.active and state.finished != turn_id:
                state.active = turn_id
            self.journal.execute(
                "UPDATE sends SET turn_id=?, event_after=? WHERE id=?",
                (turn_id, state.baseline, request_id),
            )
            self.journal.commit()
            return {"turnId": turn_id, "after": state.baseline}

    def unsubscribe(self, rpc, thread_id, state):
        state.subscribed = False
        try:
            rpc.request_without_waiting("thread/unsubscribe", {"threadId": thread_id})
        except RpcUnavailable:
            pass

    def events(self, thread_id, after):
        with self.lock:
            state = self.state(thread_id)
            if state is None:
                return {"events": [], "after": 0, "busy": False, "reset": bool(after)}
            if state.active and not self.rpc.available:
                state.append("completed", state.active, text="配对端与 Codex 的连接已中断")
                state.finished = state.active
                state.active = None
                state.approvals.clear()
            earliest = state.events[0]["seq"] - 1 if state.events else state.sequence
            reset = bool(after and (after < earliest or after > state.sequence))
            if reset and state.generation <= after <= state.sequence:
                # Keep terminal events when an otherwise valid cursor falls off the ring.
                after = max(earliest, state.baseline, state.sequence - 36)
            elif after == 0 or reset:
                after = max(earliest, state.baseline) if state.active else state.sequence
            available = [event for event in state.events if event["seq"] > after]
            page = available[:6]
            while len(page) > 1 and len(json.dumps(page, ensure_ascii=False).encode()) > 8500:
                page.pop()
            approval = next((row["visible"] for row in state.approvals.values()
                             if not row["sent"]), None)
            next_after = page[-1]["seq"] if page else after
            state.exposed = max(state.exposed, next_after)
            return {
                "events": [dict(event) for event in page], "after": next_after,
                "busy": bool(state.active or state.starting),
                "turnId": state.active, "more": len(page) < len(available), "reset": reset,
                "approval": approval,
            }

    def interrupt(self, thread_id, turn_id):
        with self.lock:
            state = self.state(thread_id)
            if state and state.finished == turn_id:
                return {}
            if not state or state.active != turn_id:
                raise WatchError(409, "no_turn", "当前没有可中断的手表请求")
        self.rpc.call("turn/interrupt", {"threadId": thread_id, "turnId": turn_id})
        return {}

    def approve(self, thread_id, approval_id, accept):
        with self.lock:
            state = self.state(thread_id)
            request = state.approvals.get(approval_id) if state else None
            if request is None:
                raise WatchError(409, "approval_resolved", "审批已结束或失效")
            if request["sent"]:
                if request["decision"] == accept:
                    return {}
                raise WatchError(409, "approval_resolved", "已提交审批结果")
            if accept and not request["visible"]["canAccept"]:
                raise WatchError(409, "approval_unavailable", "请在电脑上查看完整审批内容")
            self.rpc.respond(request["native_id"], decision="accept" if accept else "decline")
            request.update(sent=True, decision=accept)
        return {}

    def on_message(self, rpc, message):
        params = message.get("params") or {}
        thread_id = params.get("threadId")
        method = message["method"]
        with self.lock:
            state = self.state(thread_id)
            if "id" in message:
                self.on_server_request(rpc, state, method, message["id"], params)
                return
            if state is None:
                return
            if method == "turn/started" and (state.submitting or state.active == params["turn"]["id"]):
                turn_id = params["turn"]["id"]
                state.active = turn_id
                state.append("status", turn_id, text="已开始")
            elif method == "turn/completed" and state.active == params["turn"]["id"]:
                turn = params["turn"]
                labels = {"completed": "已完成", "interrupted": "已中断", "failed": "运行失败"}
                summary = labels.get(turn["status"], "已结束")
                if turn["status"] == "failed" and (reason := (turn.get("error") or {}).get("message")):
                    summary += " " + clip(reason, 400)
                state.append("completed", turn["id"], text=summary)
                state.active = None
                state.finished = turn["id"]
                state.approvals.clear()
                if not state.starting and state.subscribed:
                    self.unsubscribe(rpc, thread_id, state)
            elif method == "serverRequest/resolved":
                for approval_id, approval in list(state.approvals.items()):
                    if approval["native_id"] == params.get("requestId"):
                        state.approvals.pop(approval_id)
                        state.append("approvalResolved", approval["visible"]["turnId"],
                                     approvalId=approval_id)
            elif state.active and state.active == params.get("turnId"):
                self.on_turn_message(state, method, params)

    def on_turn_message(self, state, method, params):
        labels = {
            "commandExecution": "执行命令", "fileChange": "修改文件",
            "mcpToolCall": "调用工具", "dynamicToolCall": "调用工具",
            "webSearch": "搜索网页", "collabToolCall": "协作任务",
            "plan": "更新计划", "reasoning": "处理中",
        }
        if method == "item/agentMessage/delta":
            state.streamed_items.add(params.get("itemId"))
            for delta in chunks(params.get("delta", ""), 700):
                state.append("delta", state.active, text=delta)
        elif method == "item/started":
            item = params["item"]
            item_type = item.get("type")
            if item_type in labels:
                state.append("status", state.active, text=labels[item_type])
            if item_type == "fileChange":
                parts = []
                for change in item.get("changes", []):
                    kind = change.get("kind") or {}
                    if not change.get("path") or not change.get("diff") or not kind.get("type"):
                        break
                    path = change["path"]
                    if target := kind.get("move_path"):
                        path += " → " + target
                    parts.append(kind["type"] + " " + path + "\n" + change["diff"])
                    if len(parts) > 8 or sum(len(part) for part in parts) > 1100:
                        break
                else:
                    if parts and len(state.file_previews) < 8:
                        state.file_previews[item["id"]] = "\n".join(parts)
        elif method == "item/completed":
            item = params["item"]
            if item.get("type") == "agentMessage" and item["id"] not in state.streamed_items:
                for delta in chunks(item.get("text", ""), 700):
                    state.append("delta", state.active, text=delta)

    def on_server_request(self, rpc, state, method, native_id, params):
        try:
            self._server_request(rpc, state, method, native_id, params)
        except RpcUnavailable:
            pass

    def _server_request(self, rpc, state, method, native_id, params):
        supported = ("item/commandExecution/requestApproval", "item/fileChange/requestApproval")
        if not state or not state.active or params.get("turnId") != state.active:
            rpc.respond(native_id)
            return
        if method not in supported:
            rpc.respond(native_id)
            state.append("status", state.active, text="此交互需要桌面客户端")
            return
        if len(state.approvals) >= 8:
            rpc.respond(native_id)
            return
        if method == supported[0]:
            network = params.get("networkApprovalContext") or {}
            command = params.get("command")
            cwd = params.get("cwd")
            if network:
                host, proto = network.get("host"), network.get("protocol")
                title = f"允许网络请求？\n{proto} {host}"
                complete = bool(proto and host)
            else:
                title = f"允许执行命令？\n目录：{cwd or '未知'}\n{command or '未知命令'}"
                complete = bool(command and cwd)
            complete = complete and not params.get("additionalPermissions")
            decisions = params.get("availableDecisions")
            complete = complete and (decisions is None or "accept" in decisions)
        else:
            root = params.get("grantRoot")
            preview = state.file_previews.get(params.get("itemId"))
            title = f"文件变更审批\n{preview or root or '当前审批缺少完整差异'}"
            complete = bool(preview and not root)
        reason = params.get("reason")
        if reason:
            title += f"\n{reason}"
        title = approval_preview(title)
        visible = {
            "approvalId": secrets.token_urlsafe(16), "turnId": state.active,
            "text": clip(title, 1100),
            "canAccept": complete and len(title.encode()) <= 1100,
        }
        state.approvals[visible["approvalId"]] = {"native_id": native_id, "visible": visible, "sent": False}
        state.append("approval", state.active, **{
            key: val for key, val in visible.items() if key != "turnId"
        })
