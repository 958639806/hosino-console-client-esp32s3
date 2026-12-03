"""Relay public Bilibili AVC live FLV through the device's MJPEG/PCM format."""

import re
import secrets
import subprocess
import threading
import time
from http.client import HTTPException
from urllib.error import HTTPError
from urllib.parse import urlsplit
from urllib.request import HTTPRedirectHandler, ProxyHandler, Request, build_opener

from common import ApiError, positive, require


WIDTH, HEIGHT, FPS = 320, 180, 20
LIVE_LIMIT_SECONDS = 1800
ROUTE = "/v1/live-playbacks"


def live_sources(client, room_id):
    data = client.request("/xlive/web-room/v2/index/getRoomPlayInfo", {
        "room_id": room_id, "protocol": 0, "format": 0, "codec": 0, "qn": 80,
        "platform": "web", "ptype": 8, "dolby": 0, "panorama": 0,
    }, service="live")
    require(data.get("live_status") == 1, "room_not_live", "直播间尚未开播", 409)
    streams = ((data.get("playurl_info") or {}).get("playurl") or {}).get("stream") or []
    sources = []
    for stream in streams:
        if stream.get("protocol_name") != "http_stream":
            continue
        for fmt in stream.get("format") or []:
            if fmt.get("format_name") != "flv":
                continue
            for codec in fmt.get("codec") or []:
                base = codec.get("base_url")
                if (codec.get("codec_name") != "avc" or not isinstance(base, str)
                        or not re.fullmatch(r"/live-[A-Za-z0-9]+/[A-Za-z0-9_.\-/]+\.flv\??", base)
                        or any(part in ("..", ".") for part in base.rstrip("?").split("/"))):
                    continue
                for part in codec.get("url_info") or []:
                    host, extra = part.get("host"), part.get("extra", "")
                    if not isinstance(host, str) or not isinstance(extra, str):
                        continue
                    query = extra if base.endswith("?") else extra[1:]
                    if (extra and base.endswith("?") == extra.startswith("?")
                            or extra and not re.fullmatch(r"[!-~]{1,4096}", query)
                            or any(char in host + extra for char in "\\#\r\n")):
                        continue
                    try:
                        target = urlsplit(host)
                        valid = (target.scheme == "https" and target.hostname and target.hostname.endswith(".bilivideo.com")
                                 and not target.username and not target.password and target.port in (None, 443)
                                 and target.path in ("", "/") and not target.query and not target.fragment)
                    except ValueError:
                        continue
                    if valid:
                        sources.append(host.rstrip("/") + base + extra)
    require(sources, "live_source_unavailable", "B站暂无可用的公开H264直播源", 422)
    return list(dict.fromkeys(sources))[:2]


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


def open_source(sources):
    opener = build_opener(ProxyHandler({}), NoRedirect())
    for address in sources:
        request = Request(address, headers={"Referer": "https://live.bilibili.com/", "User-Agent": "Mozilla/5.0",
                                            "Accept-Encoding": "identity"})
        try:
            response = opener.open(request, timeout=5)
            try:
                prefix = response.read(3)
            except (OSError, HTTPException):
                response.close()
                continue
            if response.status == 200 and prefix == b"FLV":
                return response, prefix
            response.close()
        except HTTPError as exc:
            exc.close()
        except (OSError, HTTPException):
            continue
    raise ApiError("live_source_network", "连接直播源失败，请稍后重试", 502)


def encode_command(ffmpeg):
    filters = (f"scale={WIDTH}:{HEIGHT}:flags=bilinear:force_original_aspect_ratio=decrease:"
               f"force_divisible_by=2:reset_sar=1,pad={WIDTH}:{HEIGHT}:(ow-iw)/2:(oh-ih)/2:black,fps={FPS}")
    return [ffmpeg, "-hide_banner", "-nostdin", "-v", "error", "-filter_threads", "1",
            "-protocol_whitelist", "pipe", "-f", "flv", "-i", "pipe:0", "-map", "0:v:0", "-map", "0:a:0",
            "-vf", filters, "-c:v", "mjpeg", "-threads:v", "2", "-q:v", "12", "-pix_fmt", "yuvj420p",
            "-c:a", "pcm_s16le", "-ar", "22050", "-ac", "1", "-t", str(LIVE_LIMIT_SECONDS),
            "-flvflags", "no_duration_filesize", "-flush_packets", "1", "-f", "flv", "pipe:1"]


class LiveSession:
    def __init__(self, room_id, sources, ffmpeg):
        self.room_id, self.sources, self.ffmpeg = room_id, sources, ffmpeg
        self.identifier = "live_" + secrets.token_urlsafe(18)
        self.created = time.monotonic()
        self.lock = threading.Lock()
        self.stopped = threading.Event()
        self.process = None
        self.claimed = False
        self.status = "ready"
        self.error = None

    def public(self):
        with self.lock:
            return {"session_id": self.identifier, "stream_path": "/v1/streams/" + self.identifier,
                    "status": self.status, "error": self.error, "room_id": self.room_id, "live": True,
                    "profile": "standard", "video_width": WIDTH, "video_height": HEIGHT, "video_fps": FPS,
                    "duration": LIVE_LIMIT_SECONDS, "position_seconds": 0}

    def stop(self):
        self.stopped.set()
        with self.lock:
            process = self.process
            if self.status not in ("ended", "error"):
                self.status = "ended"
        if process is not None and process.poll() is None:
            try:
                process.terminate()
                process.wait(timeout=2)
            except subprocess.TimeoutExpired:
                process.kill()
            except ProcessLookupError:
                pass

    def feed(self, source, prefix, stdin):
        try:
            with source, stdin:
                stdin.write(prefix)
                while not self.stopped.is_set():
                    data = source.read1(16384)
                    if not data:
                        break
                    stdin.write(data)
                    stdin.flush()
        except (OSError, HTTPException):
            pass

    def stream(self, handler):
        with self.lock:
            require(not self.claimed and not self.stopped.is_set() and time.monotonic() - self.created <= 90,
                    "live_session_unavailable", "直播播放会话已经使用或过期", 409)
            self.claimed = True
        source = process = feeder = startup = lifetime = None
        try:
            source, prefix = open_source(self.sources)
            with self.lock:
                require(not self.stopped.is_set(), "live_session_stopped", "直播已停止", 409)
                process = subprocess.Popen(encode_command(self.ffmpeg), stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                           stderr=subprocess.DEVNULL)
                self.process = process
            feeder = threading.Thread(target=self.feed, args=(source, prefix, process.stdin), daemon=True)
            feeder.start()
            startup = threading.Timer(12, self.stop)
            startup.daemon = True
            startup.start()
            first = process.stdout.read(2048)
            startup.cancel()
            require(len(first) >= 2048 and first.startswith(b"FLV"),
                    "live_encode_failed", "直播转码未生成可播放的数据", 502)
            lifetime = threading.Timer(LIVE_LIMIT_SECONDS + 8, self.stop)
            lifetime.daemon = True
            lifetime.start()
            with self.lock:
                self.status = "playing"
            handler.send_response(200)
            handler.send_header("Content-Type", "video/x-flv")
            handler.send_header("Transfer-Encoding", "chunked")
            handler.send_header("Cache-Control", "no-store")
            handler.send_header("Connection", "close")
            handler.end_headers()
            handler.stream_started = True
            data = first
            while data and not self.stopped.is_set():
                handler.wfile.write(f"{len(data):X}\r\n".encode() + data + b"\r\n")
                handler.wfile.flush()
                data = process.stdout.read1(16384)
            if not self.stopped.is_set():
                handler.wfile.write(b"0\r\n\r\n")
        except ApiError as exc:
            with self.lock:
                self.status, self.error = "error", {"code": exc.code, "message": exc.message}
            raise
        finally:
            if startup is not None:
                startup.cancel()
            if lifetime is not None:
                lifetime.cancel()
            self.stop()
            if process is not None:
                process.stdout.close()
            if feeder is not None:
                feeder.join(0.25)
            elif source is not None:
                source.close()


class LiveManager:
    def __init__(self, client, ffmpeg):
        self.client, self.ffmpeg = client, ffmpeg
        self.lock = threading.RLock()
        self.current = None

    def create(self, body):
        require(set(body) == {"room_id"}, message="请选择直播间")
        room = positive(body["room_id"], "room_id")
        sources = live_sources(self.client, room)
        with self.lock:
            self.stop()
            self.current = LiveSession(room, sources, self.ffmpeg)
            return self.current.public()

    def owns(self, identifier):
        with self.lock:
            return bool(self.current and self.current.identifier == identifier)

    def get(self, identifier):
        with self.lock:
            require(self.owns(identifier), "not_found", "直播播放会话不存在", 404)
            return self.current

    def stop(self, identifier=None):
        with self.lock:
            if identifier is not None:
                self.get(identifier)
            if self.current:
                self.current.stop()
                self.current = None
        return {"stopped": True}
