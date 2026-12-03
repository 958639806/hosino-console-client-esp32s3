"""Regression coverage for request replay and native watch approval handling."""

from pathlib import Path
from tempfile import TemporaryDirectory
import threading
import unittest

from rpc import RpcUnavailable
from watch import Watch, WatchError, chunks


class NativeStub:
    available = True

    def __init__(self, watch):
        self.watch = watch
        self.requests = []
        self.reply = []
        self.entered = threading.Event()
        self.release = threading.Event()
        self.release.set()
        self.fail_start = False
        self.history = []

    def call(self, method, params):
        self.requests.append((method, params))
        if method == "thread/list":
            return {"data": [{"id": "thread-a", "status": {"type": "idle"}}]}
        if method == "thread/turns/list":
            idx = int(params["cursor"]) if params["cursor"] else 0
            older = idx + 1
            return {
                "data": self.history[idx:older],
                "nextCursor": str(older) if older < len(self.history) else None,
            }
        if method == "thread/resume":
            return {"thread": {"status": {"type": "idle"}}}
        if method == "turn/start":
            self.entered.set()
            self.release.wait(5)
            if self.fail_start:
                raise RpcUnavailable("test disconnect")
            self.emit("turn/started", turn={"id": "turn-a"})
            return {"turn": {"id": "turn-a"}}
        if method == "turn/interrupt":
            return {}
        raise AssertionError(method)

    def emit(self, method, **params):
        self.watch.on_message(self, {
            "method": method, "params": {"threadId": "thread-a", **params},
        })

    def request_without_waiting(self, method, params):
        self.requests.append((method, params))

    def respond(self, request_id, *, decision=None):
        self.reply.append((request_id, decision))

    def close(self):
        pass


class WatchTests(unittest.TestCase):
    def setUp(self):
        self.directory = TemporaryDirectory()
        self.journal = Path(self.directory.name) / "sends.sqlite3"
        self.watch = Watch(self.journal, allowed_threads=["thread-a"])
        self.watch.rpc = NativeStub(self.watch)
        self.addCleanup(self.directory.cleanup)
        self.addCleanup(self.watch.close)

    def test_same_request_concurrency_and_replay(self):
        rpc = self.watch.rpc
        rpc.release.clear()
        results = []
        sender = threading.Thread(
            target=lambda: results.append(self.watch.start("thread-a", "你好", "request1")),
        )
        sender.start()
        try:
            self.assertTrue(rpc.entered.wait(4))
            with self.assertRaises(WatchError) as status:
                self.watch.start("thread-a", "你好", "request1")
            self.assertEqual(status.exception.code, "send_pending")
        finally:
            rpc.release.set()
            sender.join(5)
        self.assertEqual(self.watch.start("thread-a", "你好", "request1"), results[0])
        self.assertEqual(len([row for row in rpc.requests if row[0] == "turn/start"]), 1)
        with self.assertRaises(WatchError) as status:
            self.watch.start("thread-a", "另一条消息", "request1")
        self.assertEqual(status.exception.code, "request_conflict")

    def test_uncertain_send_is_never_replayed_after_restart(self):
        self.watch.rpc.fail_start = True
        with self.assertRaises(WatchError) as status:
            self.watch.start("thread-a", "测试", "request2")
        self.assertEqual(status.exception.code, "send_uncertain")
        restarted = Watch(self.journal)
        try:
            restarted.rpc = NativeStub(restarted)
            with self.assertRaises(WatchError) as status:
                restarted.start("thread-a", "测试", "request2")
            self.assertEqual(status.exception.code, "send_uncertain")
            self.assertFalse(restarted.rpc.requests)
        finally:
            restarted.close()

    def test_disconnected_event_stream_ends_and_requires_history(self):
        turn = self.watch.start("thread-a", "测试", "request3")
        rpc = self.watch.rpc
        rpc.emit("item/agentMessage/delta", turnId=turn["turnId"], itemId="msg", delta="中文")
        page = self.watch.events("thread-a", turn["after"])
        self.assertEqual([event["type"] for event in page["events"]], ["status", "delta"])
        self.assertTrue(page["busy"])
        rpc.available = False
        end = self.watch.events("thread-a", page["after"])
        self.assertEqual(end["events"][0]["type"], "completed")
        self.assertFalse(end["busy"])

    def test_overrun_keeps_terminal_event_and_deltas_do_not_mutate_after_delivery(self):
        turn = self.watch.start("thread-a", "测试", "overrun")
        rpc = self.watch.rpc
        for piece in ("第一", "段"):
            rpc.emit("item/agentMessage/delta", turnId=turn["turnId"], itemId="msg", delta=piece)
        first = self.watch.events("thread-a", turn["after"])
        self.assertEqual([ev["text"] for ev in first["events"] if ev["type"] == "delta"], ["第一段"])
        rpc.emit("item/agentMessage/delta", turnId=turn["turnId"], itemId="msg", delta="第二段")
        self.assertEqual(self.watch.events("thread-a", first["after"])["events"][0]["text"], "第二段")
        for _ in range(900):
            rpc.emit("item/agentMessage/delta", turnId=turn["turnId"], itemId="msg", delta="x" * 700)
        rpc.emit("turn/completed", turn={"id": turn["turnId"], "status": "interrupted"})
        after = first["after"]
        response = self.watch.events("thread-a", after)
        self.assertTrue(response["reset"])
        if response["more"]:
            for _ in range(6):
                response = self.watch.events("thread-a", response["after"])
                if not response["more"]:
                    break
        self.assertEqual(response["events"][-1]["type"], "completed")
        self.assertEqual(response["events"][-1]["text"], "已中断")

    def test_approval_requires_explicit_click_and_complete_context(self):
        turn = self.watch.start("thread-a", "测试", "request4")
        rpc = self.watch.rpc
        request = {
            "method": "item/commandExecution/requestApproval", "id": 123,
            "params": {
                "threadId": "thread-a", "turnId": turn["turnId"], "command": "Get-Date",
                "cwd": r"C:\sandbox",
            },
        }
        self.watch.on_message(rpc, request)
        self.assertEqual(rpc.reply, [])
        approval = self.watch.events("thread-a", turn["after"])["approval"]
        self.assertTrue(approval["canAccept"])
        self.watch.approve("thread-a", approval["approvalId"], True)
        self.watch.approve("thread-a", approval["approvalId"], True)
        self.assertEqual(rpc.reply, [(123, "accept")])
        rpc.emit("serverRequest/resolved", requestId=123)
        request["id"] = 124
        request["params"]["command"] = "A" * 1500
        self.watch.on_message(rpc, request)
        approval = self.watch.events("thread-a", turn["after"])["approval"]
        self.assertFalse(approval["canAccept"])
        with self.assertRaises(WatchError):
            self.watch.approve("thread-a", approval["approvalId"], True)
        self.watch.approve("thread-a", approval["approvalId"], False)
        self.assertEqual(rpc.reply[-1], (124, "decline"))
        self.watch.interrupt("thread-a", turn["turnId"])
        rpc.emit("turn/completed", turn={"id": turn["turnId"], "status": "interrupted"})
        self.assertFalse(self.watch.events("thread-a", turn["after"])["busy"])
        self.assertEqual(rpc.requests[-1][0], "thread/unsubscribe")

    def test_paging_keeps_full_utf8_chunks_in_order(self):
        original = "中文🙂" * 805
        self.watch.rpc.history = [{
            "id": "turn-b", "status": "completed",
            "items": [{"type": "agentMessage", "text": original}],
        }]
        latest = self.watch.history("thread-a", None)
        self.assertEqual(len(latest["messages"]), 5)
        older = self.watch.history("thread-a", latest["before"])
        messages = older["messages"] + latest["messages"]
        self.assertIsNone(older["before"])
        self.assertEqual("".join(row["text"] for row in messages), original)
        self.assertEqual("".join(chunks(original, 700)), original)


if __name__ == "__main__":
    unittest.main()
