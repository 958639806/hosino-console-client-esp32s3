"""Prepare one bounded, indexed MJPEG/PCM download for the ESP32 card."""
from __future__ import annotations

from collections import deque
import hashlib
import json
from pathlib import Path
import re
import secrets
import struct
import subprocess
import tempfile
import threading
import time

from bili import clean, cover_url
from common import ApiError, bvid, positive, require
from playback import DEFAULT_AUDIO_KBPS, FRAME_RATES, PCM_SAMPLE_RATES, RATES, SourceServer


MAX_BYTES = 256 * 1024 * 1024
MAX_DURATION = 30 * 60
PREPARE_LIMIT = 25 * 60
READY_SECONDS = 20 * 60
TRANSFER_SOCKET_TIMEOUT = 10
TRANSFER_LOG_INTERVAL = 15
DEFAULT_FPS = 15
GEOMETRY = {"standard": (320, 180, 320), "clear": (480, 270, 360)}
QUALITY = {0: (8, 9), 800: (8, 12), 1200: (6, 9), 1800: (5, 7), 2500: (4, 6), 3500: (3, 5)}
JOB_PATH = re.compile(r"/v1/offline/([A-Za-z0-9_-]{24})(/file)?\Z")
RESUME_RANGE = re.compile(r"bytes=([0-9]{1,9})-\Z")


def indexed_avi(path, size):
    """Check the finalized RIFF and an actual legacy AVI index, not just its magic."""
    with path.open("rb") as source:
        head = source.read(12)
        if len(head) != 12 or head[:4] != b"RIFF" or head[8:] != b"AVI ":
            return False
        if struct.unpack_from("<I", head, 4)[0] + 8 != size:
            return False
        header_found = media_found = index_found = False
        while source.tell() + 8 <= size:
            tag, length = struct.unpack("<4sI", source.read(8))
            end = source.tell() + length + (length & 1)
            if end > size:
                return False
            if tag == b"LIST" and length >= 4:
                list_type = source.read(4)
                header_found |= list_type == b"hdrl"
                media_found |= list_type == b"movi"
            elif tag == b"idx1" and media_found and length >= 16 and length % 16 == 0:
                index_found = True
            source.seek(end)
        return header_found and media_found and index_found and source.tell() == size


class OfflineJob:
    # The next FFmpeg range can arrive while the preceding handler still owns
    # a slot. The upstream read has an eight-second timeout.
    relay_slot_wait_seconds = 9

    def __init__(self, manager, identifier, cid, profile, rate, frame_rate=DEFAULT_FPS, audio_kbps=DEFAULT_AUDIO_KBPS):
        self.manager, self.bvid, self.cid = manager, identifier, cid
        self.profile, self.rate = profile, rate
        self.frame_rate, self.audio_kbps = frame_rate, audio_kbps
        self.sample_rate = PCM_SAMPLE_RATES[audio_kbps]
        self.identifier, self.nonce = secrets.token_urlsafe(18), secrets.token_hex(16)
        self.lock = threading.RLock()
        self.source_condition = threading.Condition(self.lock)
        self.source_active_connections = self.source_bytes = 0
        self.stopped, self.done = threading.Event(), threading.Event()
        self.relay_slots = manager.relay_slots
        self.report = {"cdn_requests": deque(maxlen=16)}
        self.status, self.error = "preparing", None
        self.duration = self.progress = self.file_bytes = 0
        self.title, self.cover, self.sha256 = "", "", ""
        self.deadline = time.monotonic() + PREPARE_LIMIT
        self.directory = tempfile.TemporaryDirectory(prefix="avi-", dir=manager.directory)
        self.path = Path(self.directory.name) / "video.avi"
        self.serving = self.expired = False
        self.expiry = None

    def public(self):
        with self.lock:
            return {"id": self.identifier, "status": self.status, "bvid": self.bvid, "cid": self.cid,
                    "profile": self.profile, "video_kbps": self.rate, "frame_rate": self.frame_rate,
                    "audio_kbps": self.audio_kbps, "audio_sample_rate": self.sample_rate,
                    "title": self.title, "cover_url": self.cover, "progress_seconds": self.progress,
                    "duration_seconds": self.duration, "file_bytes": self.file_bytes, "sha256": self.sha256,
                    "file_path": "/v1/offline/" + self.identifier + "/file" if self.status == "ready" else "",
                    "error": self.error}

    def encode_command(self, video, audio, progress):
        width, height, portrait_limit = GEOMETRY[self.profile]
        quality = QUALITY[self.rate][self.profile == "clear"]
        filters = (f"scale=w='if(gte(dar,1),{width},{height})':"
                   f"h='if(gte(dar,1),{height},{portrait_limit})':"
                   "flags=bilinear:force_original_aspect_ratio=decrease:force_divisible_by=2:reset_sar=1"
                   f",fps={self.frame_rate}")
        input_options = ["-threads", "1", "-protocol_whitelist", "http,tcp", "-rw_timeout", "15000000"]
        return [self.manager.ffmpeg, "-hide_banner", "-nostdin", "-loglevel", "error", "-xerror", "-y",
                "-filter_threads", "1", "-progress", str(progress), "-stats_period", "1", "-nostats",
                *input_options, "-i", video, *input_options, "-i", audio,
                "-map", "0:v:0", "-map", "1:a:0", "-vf", filters,
                "-c:v", "mjpeg", "-vtag", "MJPG", "-threads:v", "2", "-q:v", str(quality), "-pix_fmt", "yuvj420p",
                "-c:a", "pcm_s16le", "-ar", str(self.sample_rate), "-ac", "1",
                "-t", str(self.duration), "-fs", str(MAX_BYTES - 131072), "-f", "avi", str(self.path)]

    def active(self):
        require(not self.stopped.is_set(), "offline_cancelled", "已取消下载", 409)
        require(time.monotonic() < self.deadline, "offline_timeout", "准备离线视频超时", 504)

    def encode(self, video, audio):
        progress = self.path.with_name("progress.txt")
        with subprocess.Popen(self.encode_command(video, audio, progress), stdout=subprocess.DEVNULL,
                              stderr=subprocess.DEVNULL) as process:
            offset = 0
            try:
                while process.poll() is None:
                    self.active()
                    if progress.exists():
                        with progress.open("rb") as updates:
                            updates.seek(offset)
                            for line in updates:
                                if not line.endswith(b"\n"):
                                    break
                                offset += len(line)
                                match = re.fullmatch(rb"out_time_us=(\d+)\r?\n", line)
                                if match:
                                    with self.lock:
                                        self.progress = min(self.duration, int(match[1]) // 1_000_000)
                    self.stopped.wait(0.35)
                self.active()
                require(process.returncode == 0, "offline_encode", "离线视频转码失败，请重试", 502)
            finally:
                if process.poll() is None:
                    process.kill()

    def validate(self):
        size = self.path.stat().st_size
        require(1024 <= size <= MAX_BYTES and indexed_avi(self.path, size), "offline_index", "离线视频索引不完整", 502)
        probe = subprocess.run([self.manager.ffprobe, "-v", "error", "-protocol_whitelist", "file",
                                "-show_entries", "format=duration:stream=codec_name,width,height,avg_frame_rate,sample_rate,channels",
                                "-of", "json", str(self.path)], capture_output=True, check=True, timeout=10)
        info = json.loads(probe.stdout)
        streams = info.get("streams", [])
        require(len(streams) == 2, "offline_codec", "离线视频轨道不完整", 502)
        video, audio = streams
        width, height = video.get("width", 0), video.get("height", 0)
        wide, short, portrait = GEOMETRY[self.profile]
        require(video.get("codec_name") == "mjpeg" and width % 2 == height % 2 == 0
                and video.get("avg_frame_rate") == f"{self.frame_rate}/1"
                and ((2 <= height <= short and 2 <= width <= wide)
                     or (2 <= width <= short and 2 <= height <= portrait))
                and audio.get("codec_name") == "pcm_s16le" and audio.get("channels") == 1
                and audio.get("sample_rate") == str(self.sample_rate),
                "offline_codec", "离线视频编码和设备不兼容", 502)
        require(abs(float(info["format"]["duration"]) - self.duration) <= 2.0,
                "offline_incomplete", "离线视频未转完，试试较低的清晰度或码率", 422)
        digest = hashlib.sha256()
        with self.path.open("rb") as source:
            while data := source.read(256 * 1024):
                self.active()
                digest.update(data)
        return size, digest.hexdigest()

    def prepare(self):
        relay = None
        try:
            raw = self.manager.client.detail_raw(self.bvid)
            parts = raw.get("pages") or []
            part = next((row for row in parts if row.get("cid") == self.cid), None)
            require(part is not None, "cid_mismatch", "该分P不属于所选视频")
            duration = positive(part.get("duration"), "duration", 86400)
            require(duration <= MAX_DURATION, "offline_duration", "单个离线视频最长支持30分钟", 422)
            title = clean(raw.get("title"), 96)
            if len(parts) > 1 and part.get("part"):
                title = clean(f"{title} · {part['part']}", 112)
            with self.lock:
                self.duration, self.title, self.cover = duration, title, cover_url(raw.get("pic")) or ""
            self.active()
            self.sources = self.manager.client.sources(self.bvid, self.cid)
            self.active()
            relay = SourceServer(self)
            threading.Thread(target=relay.serve_forever, kwargs={"poll_interval": 0.25}, daemon=True).start()
            base = f"http://127.0.0.1:{relay.server_address[1]}/{self.nonce}/"
            self.encode(base + "video", base + "audio")
            size, digest = self.validate()
            with self.lock:
                self.active()
                self.file_bytes, self.sha256, self.progress = size, digest, self.duration
                self.status = "ready"
        except ApiError as exc:
            with self.lock:
                self.status, self.error = "failed", {"code": exc.code, "message": exc.message}
                print(f"bili-offline prepare code={exc.code} progress={self.progress} duration={self.duration}", flush=True)
        except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError):
            with self.lock:
                self.status, self.error = "failed", {"code": "offline_encode", "message": "离线视频准备失败"}
        finally:
            if relay is not None:
                relay.shutdown()
                relay.server_close()
            self.done.set()
            self.manager.finished(self)


class OfflineManager:
    def __init__(self, client, ffmpeg, ffprobe, directory):
        self.client, self.ffmpeg, self.ffprobe, self.directory = client, ffmpeg, ffprobe, Path(directory)
        self.lock, self.job = threading.RLock(), None
        self.relay_slots = threading.BoundedSemaphore(2)
        self.global_source_condition = threading.Condition()
        self.global_source_active_connections = 0

    def dispatch(self, method, path, query, body):
        require(not query, message="离线接口不接受查询参数")
        if path == "/v1/offline" and method == "POST":
            return self.create(body)
        match = JOB_PATH.fullmatch(path)
        require(match and not match[2] and method in {"GET", "DELETE"}, "offline_not_found", "离线任务不存在", 404)
        with self.lock:
            job = self.get(match[1])
            if method == "DELETE":
                self.stop()
                return {"stopped": True}
            return job.public()

    def get(self, identifier):
        require(self.job is not None and self.job.identifier == identifier and not self.job.stopped.is_set(),
                "offline_not_found", "离线任务已结束或不存在", 404)
        return self.job

    def create(self, body):
        require(set(body) <= {"bvid", "cid", "profile", "video_kbps", "frame_rate", "audio_kbps"}, message="离线请求字段不正确")
        identifier, cid = bvid(body.get("bvid")), positive(body.get("cid"), "cid")
        profile, rate = body.get("profile", "standard"), body.get("video_kbps", 800)
        require(isinstance(profile, str) and profile in GEOMETRY and type(rate) is int and rate in RATES,
                message="清晰度或码率不正确")
        frame_rate, audio_kbps = body.get("frame_rate", DEFAULT_FPS), body.get("audio_kbps", DEFAULT_AUDIO_KBPS)
        require(type(frame_rate) is int and frame_rate in FRAME_RATES, message="离线帧率不正确")
        require(type(audio_kbps) is int and audio_kbps in PCM_SAMPLE_RATES, message="离线音频码率不正确")
        settings = identifier, cid, profile, rate, frame_rate, audio_kbps
        with self.lock:
            if self.job is not None:
                job = self.job
                result = job.public()
                if not job.stopped.is_set() and result["status"] in {"preparing", "ready"} and (
                        job.bvid, job.cid, job.profile, job.rate, job.frame_rate, job.audio_kbps) == settings:
                    return result
                require(job.done.is_set() and not job.serving, "offline_busy", "已有离线下载正在运行", 409)
                self.remove(job)
            job = self.job = OfflineJob(self, *settings)
            threading.Thread(target=job.prepare, daemon=True).start()
            return job.public()

    def finished(self, job):
        with self.lock:
            if self.job is not job:
                return
            if job.stopped.is_set():
                if not job.serving:
                    self.remove(job)
                return
            if job.status != "ready":
                job.directory.cleanup()
            job.expiry = threading.Timer(READY_SECONDS, self.expire, (job,))
            job.expiry.daemon = True
            job.expiry.start()

    def expire(self, job):
        with self.lock:
            if self.job is job:
                job.expired = True
                if not job.serving:
                    self.remove(job)

    def remove(self, job):
        if job.expiry:
            job.expiry.cancel()
        job.directory.cleanup()
        self.job = None

    def stop(self):
        with self.lock:
            if self.job is not None:
                self.job.stopped.set()
                if self.job.done.is_set() and not self.job.serving:
                    self.remove(self.job)

    def stream(self, path, handler, ranges=()):
        match = JOB_PATH.fullmatch(path)
        require(match and match[2], "offline_not_found", "离线文件不存在", 404)
        started = time.monotonic()
        with self.lock:
            job = self.get(match[1])
            require(job.status == "ready", "offline_not_ready", "离线视频还在准备中", 409)
            total = job.file_bytes
            requested = RESUME_RANGE.fullmatch(ranges[0]) if len(ranges) == 1 else None
            offset = int(requested[1]) if requested else 0
            valid_range = not ranges or (requested is not None and offset < total)
            if valid_range:
                require(not job.serving, "offline_busy", "该离线视频正在下载", 409)
                source = job.path.open("rb")
                job.serving = True
        if not valid_range:
            handler.stream_started = True
            handler.send_response(416)
            handler.send_header("Accept-Ranges", "bytes")
            handler.send_header("Content-Range", f"bytes */{total}")
            handler.send_header("Content-Length", "0")
            handler.send_header("Cache-Control", "no-store")
            handler.send_header("Connection", "close")
            handler.end_headers()
            return
        deadline = started + READY_SECONDS
        report_at = started + TRANSFER_LOG_INTERVAL
        sent, reason = 0, "aborted"
        remaining = total - offset
        try:
            with source:
                source.seek(offset)
                handler.connection.settimeout(TRANSFER_SOCKET_TIMEOUT)
                handler.stream_started = True
                handler.send_response(206 if ranges else 200)
                handler.send_header("Content-Type", "video/x-msvideo")
                handler.send_header("Content-Length", str(remaining))
                handler.send_header("Accept-Ranges", "bytes")
                if ranges:
                    handler.send_header("Content-Range", f"bytes {offset}-{total - 1}/{total}")
                handler.send_header("Cache-Control", "no-store")
                handler.send_header("Connection", "close")
                handler.end_headers()
                while sent < remaining:
                    now = time.monotonic()
                    if job.stopped.is_set():
                        reason = "cancelled"
                        break
                    if now >= deadline:
                        reason = "transfer_deadline"
                        break
                    data = source.read(min(64 * 1024, remaining - sent))
                    if not data:
                        reason = "source_short"
                        break
                    handler.wfile.write(data)
                    sent += len(data)
                    if now >= report_at:
                        self.log_transfer("progress", offset, sent, total, started)
                        report_at = now + TRANSFER_LOG_INTERVAL
                if sent == remaining:
                    reason = "complete"
        except TimeoutError:
            reason = "socket_timeout"
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            reason = "peer_closed"
        except OSError:
            reason = "local_io_error"
        finally:
            with self.lock:
                job.serving = False
                if job.stopped.is_set() or job.expired:
                    self.remove(job)
            self.log_transfer(reason, offset, sent, total, started)

    @staticmethod
    def log_transfer(reason, offset, sent, total, started):
        elapsed = int((time.monotonic() - started) * 1000)
        print(f"bili-offline file reason={reason} offset={offset} sent={sent} total={total} elapsed_ms={elapsed}", flush=True)
