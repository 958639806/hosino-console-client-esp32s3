"""Line-delimited client for the local Codex App Server."""

import itertools
import json
import queue
import subprocess
import threading


class RpcRejected(Exception):
    """The server returned a JSON-RPC error for this request."""

    def __init__(self, error):
        self.code = error.get("code")
        super().__init__(error.get("message", "App Server 拒绝了请求"))


class RpcUnavailable(Exception):
    """The request could not be confirmed on the stdio connection."""


class AppServer:
    def __init__(self, command, on_message):
        self.process = subprocess.Popen(
            command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
        )
        self.on_message = on_message
        self.pending = {}
        self.lock = threading.Lock()
        self.ids = itertools.count(1)
        self.closed = False
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()
        try:
            hello = self.call("initialize", {
                "clientInfo": {
                    "name": "hosino_codex_watch", "title": "星野 Codex 手表",
                    "version": "0.1.0",
                },
            })
            self.version = hello.get("userAgent", "")
            self._write({"method": "initialized"})
        except BaseException:
            self.close()
            raise

    @property
    def available(self):
        return not self.closed and self.process.poll() is None

    def _write(self, message):
        encoded = json.dumps(message, ensure_ascii=False).encode("utf-8") + b"\n"
        with self.lock:
            if self.closed:
                raise RpcUnavailable("App Server 已断开")
            try:
                self.process.stdin.write(encoded)
                self.process.stdin.flush()
            except (OSError, ValueError) as exc:
                raise RpcUnavailable("App Server 已断开") from exc

    def _read(self):
        try:
            while line := self.process.stdout.readline(16 * 1024 * 1024 + 1):
                if not line.endswith(b"\n"):
                    break
                message = json.loads(line)
                if "method" in message:
                    self.on_message(self, message)
                    continue
                with self.lock:
                    waiting = self.pending.get(message.get("id"))
                    if waiting is not None:
                        waiting.put_nowait(message)
        except (OSError, ValueError):
            pass
        finally:
            with self.lock:
                self.closed = True
                for waiting in self.pending.values():
                    if waiting.empty():
                        waiting.put_nowait(None)

    def call(self, method, params):
        waiting = queue.Queue(maxsize=1)
        with self.lock:
            request_id = next(self.ids)
            self.pending[request_id] = waiting
        try:
            self._write({"method": method, "params": params, "id": request_id})
            try:
                reply = waiting.get(timeout=20)
            except queue.Empty as exc:
                raise RpcUnavailable("App Server 响应超时") from exc
            if reply is None:
                raise RpcUnavailable("App Server 已断开")
            if "error" in reply:
                raise RpcRejected(reply["error"])
            return reply["result"]
        finally:
            with self.lock:
                self.pending.pop(request_id, None)

    def respond(self, request_id, *, decision=None):
        if decision is None:
            self._write({
                "id": request_id, "error": {
                    "code": -32601, "message": "This request requires a desktop client.",
                },
            })
        else:
            self._write({"id": request_id, "result": {"decision": decision}})

    def request_without_waiting(self, method, params):
        with self.lock:
            request_id = next(self.ids)
        self._write({"id": request_id, "method": method, "params": params})

    def close(self):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()
        self.reader.join(timeout=1)
        self.process.stdin.close()
        self.process.stdout.close()
