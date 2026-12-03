"""HTTPS endpoint for a single paired ESP32 watch."""

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import hmac
import json
import os
from pathlib import Path
import re
import shutil
import ssl
import sys
import threading

from rpc import AppServer, RpcRejected, RpcUnavailable
from watch import Watch, WatchError, clip


class WatchHttpServer(ThreadingHTTPServer):
    def __init__(self, address, context, token, watch):
        super().__init__(address, Handler)
        self.context = context
        self.auth_header = ("Bearer " + token).encode("ascii")
        self.watch = watch
        self.slots = threading.BoundedSemaphore(12)

    def process_request(self, request, client_address):
        if not self.slots.acquire(blocking=False):
            self.close_request(request)
            return
        super().process_request(request, client_address)

    def process_request_thread(self, request, client_address):
        try:
            request.settimeout(8)
            with self.context.wrap_socket(request, server_side=True) as tls_socket:
                self.finish_request(tls_socket, client_address)
        except (OSError, ConnectionError):
            pass
        finally:
            self.close_request(request)
            self.slots.release()

    def handle_error(self, _request, _client_address):
        print("HTTPS 处理失败。", file=sys.stderr)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server_version = "HosinoCodexWatch/1"
    sys_version = ""

    def log_message(self, *_args):
        pass

    def reply(self, status, body):
        encoded = json.dumps(body, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        if len(encoded) > 12 * 1024:
            status = 502
            encoded = b'{"ok":false,"code":"response_limit","error":"Response exceeds limit"}'
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Connection", "close")
        self.send_header("Content-Length", str(len(encoded)))
        self.end_headers()
        self.wfile.write(encoded)
        self.close_connection = True

    def do_GET(self):
        if self.path == "/health":
            ready = self.server.watch.rpc.available
            self.reply(200 if ready else 503, {"ok": ready, "version": 1})
        else:
            self.reply(404, {"ok": False, "code": "route"})

    def do_POST(self):
        try:
            if self.path != "/v1":
                raise WatchError(404, "route", "接口路径无效")
            length = self.headers.get("Content-Length", "")
            if not re.fullmatch(r"[0-9]{1,6}", length) or self.headers.get("Transfer-Encoding"):
                raise WatchError(411, "length_required", "请求长度无效")
            if not 0 < int(length) <= 8192:
                raise WatchError(413, "input_limit", "请求超出大小限制")
            raw_body = self.rfile.read(int(length))
            if self.headers.get("Origin") is not None:
                raise WatchError(403, "origin", "此接口需要已配对的手表")
            presented = self.headers.get("Authorization", "").encode("latin1")
            if not hmac.compare_digest(presented, self.server.auth_header):
                raise WatchError(401, "pairing", "配对凭据无效，请重新导入")
            if self.headers.get_content_type() != "application/json":
                raise WatchError(415, "json_required", "需要 JSON 请求")
            try:
                body = json.loads(raw_body.decode("utf-8"))
            except (ValueError, RecursionError) as exc:
                raise WatchError(400, "bad_request", "JSON 格式无效") from exc
            if not isinstance(body, dict):
                raise WatchError(400, "bad_request", "JSON 格式无效")
            result = self.server.watch.dispatch(body)
        except WatchError as exc:
            self.reply(exc.status, {"ok": False, "code": exc.code, "error": str(exc)})
        except RpcRejected as exc:
            self.reply(409, {"ok": False, "code": "codex_rejected", "error": clip(str(exc), 420)})
        except RpcUnavailable as exc:
            self.reply(503, {"ok": False, "code": "codex_unavailable", "error": str(exc)})
        except (OSError, ConnectionError):
            self.close_connection = True
        except Exception:
            print("HTTPS 请求处理失败。", file=sys.stderr)
            self.reply(500, {"ok": False, "code": "internal", "error": "配对端处理失败"})
        else:
            self.reply(200, {"ok": True, **result})


def main():
    base_dir = Path(os.getenv("LOCALAPPDATA") or Path.home() / ".local/state")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--state-dir", type=Path, default=base_dir / "Hosino" / "CodexWatch")
    parser.add_argument("--codex", default=shutil.which("codex.exe") or shutil.which("codex"))
    parser.add_argument("--bind", default="127.0.0.1", help="IPv4 listener address")
    parser.add_argument("--port", type=int, default=8745)
    parser.add_argument("--thread", action="append", default=[], help="Limit access to these thread IDs")
    args = parser.parse_args()
    if not args.codex:
        parser.error("找不到 Codex，请用 --codex 指定本机可执行文件")
    if args.bind == "0.0.0.0":
        parser.error("请选择手表可达的指定网卡 IPv4 地址")
    try:
        pair = json.loads((args.state_dir / "codex-watch.json").read_text(encoding="utf-8"))
        token = pair["token"]
        if not re.fullmatch(r"[0-9a-f]{64}", token):
            raise ValueError("配对凭据无效")
        tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls.minimum_version = ssl.TLSVersion.TLSv1_2
        tls.load_cert_chain(args.state_dir / "bridge-cert.pem", args.state_dir / "bridge-key.pem")
    except (OSError, ValueError, TypeError, KeyError) as exc:
        parser.error(f"配对资料无法读取，请先运行 New-Pairing.ps1（{type(exc).__name__}）")
    watch = Watch(args.state_dir / "sends.sqlite3", allowed_threads=args.thread)
    try:
        watch.rpc = AppServer([args.codex, "app-server", "--listen", "stdio://"], watch.on_message)
        account = watch.rpc.call("account/read", {"refreshToken": False}).get("account")
        if not account:
            parser.error("本机 Codex 尚未登录")
        with WatchHttpServer((args.bind, args.port), tls, token, watch) as server:
            print(f"星野 Codex 配对端 https://{args.bind}:{server.server_port} 就绪", flush=True)
            server.serve_forever()
    except KeyboardInterrupt:
        pass
    except (OSError, RpcRejected, RpcUnavailable) as exc:
        print(f"配对端启动失败：{type(exc).__name__}", file=sys.stderr)
        return 1
    finally:
        watch.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
