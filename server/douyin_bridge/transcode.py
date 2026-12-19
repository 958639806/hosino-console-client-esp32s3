"""Produce the ESP32 player's MJPEG/PCM FLV from an authorized local clip.

The default uses the same FFmpeg build as the Bili bridge. With a stock
FFmpeg, native_flv=False wraps its interleaved AVI packets in the same FLV
extension. No network URLs, headers, or account data are handed to FFmpeg.
"""
from __future__ import annotations

from dataclasses import dataclass
from contextlib import closing
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import threading
import time


class TranscodeError(RuntimeError):
    """Errors are safe to pass to a local logger (no paths or FFmpeg output)."""


@dataclass(frozen=True)
class VideoInfo:
    duration_ms: int
    width: int
    height: int
    has_audio: bool
    codec: str
    rotation: int = 0
    sar: float = 1.0


def _source(path):
    path = Path(path)
    if not path.is_file() or path.is_symlink():
        raise TranscodeError("missing local video")
    return str(path.resolve())


def probe_video(path, ffprobe="ffprobe") -> VideoInfo:
    # Request stream metadata, including modern display matrices and the
    # legacy rotate tag. Do not request per-frame side data on long videos.
    try:
        result = subprocess.run([ffprobe, "-v", "error", "-protocol_whitelist", "file",
                                 "-show_streams", "-show_entries", "format=duration",
                                 "-of", "json", _source(path)], stdin=subprocess.DEVNULL,
                                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=10, check=True)
        data = json.loads(result.stdout)
        streams = data["streams"]
        video = next(s for s in streams if s.get("codec_type") == "video"
                     and not s.get("disposition", {}).get("attached_pic"))
        width, height = int(video["width"]), int(video["height"])
        duration = video.get("duration")
        if duration in (None, "N/A", "0.000000"):
            duration = data["format"]["duration"]
        millis = round(float(duration) * 1000)
        rotate = next((s["rotation"] for s in video.get("side_data_list", []) if "rotation" in s),
                      video.get("tags", {}).get("rotate", 0))
        rotate = round(float(rotate)) % 360
        ratio = video.get("sample_aspect_ratio", "1:1")
        sar = 1.0
        if ratio not in (None, "N/A", "0:1", "0:0"):
            x, y = map(int, ratio.split(":"))
            sar = x / y
        if (not 0 < millis <= 86400000 or not 0 < width <= 8192 or not 0 < height <= 8192
                or rotate % 90 or not 0.01 <= sar <= 100):
            raise TranscodeError("unsupported stream geometry or duration")
        return VideoInfo(millis, width, height, any(s.get("codec_type") == "audio" for s in streams),
                         str(video.get("codec_name", "unknown")), rotate, sar)
    except (OSError, subprocess.SubprocessError, ValueError, KeyError, TypeError,
            StopIteration, OverflowError, ZeroDivisionError) as exc:
        raise TranscodeError("video probe failed") from exc


def output_size(info: VideoInfo) -> tuple[int, int]:
    """Square-pixel, uncropped picture with a 16-pixel JPEG output stride."""
    aspect = info.width * info.sar / info.height
    if info.rotation in (90, 270):
        aspect = 1 / aspect
    max_w, max_h = (256, 426) if aspect < 1 else (384, 256)
    # A 9:16 source rounds from 239.625 to 240. Allow one pixel of
    # rounding at the upper bound, never stretch to a fixed frame shape.
    width = min(max_w, math.floor((max_h * aspect + 1) / 16) * 16)
    if width < 16:
        raise TranscodeError("unsupported aspect ratio")
    height = min(max_h, round(width / aspect / 2) * 2)
    if height < 16 or abs(width / height / aspect - 1) > 0.025:
        raise TranscodeError("unsupported aspect ratio")
    return width, height


def _command(path, info, ffmpeg, start_ms, fps, video_kbps, native_flv):
    if type(start_ms) is not int or not 0 <= start_ms < info.duration_ms:
        raise TranscodeError("invalid playback position")
    if (type(fps) is not int or fps not in (12, 15, 20, 24, 30)
            or type(video_kbps) is not int or not 300 <= video_kbps <= 3500):
        raise TranscodeError("invalid video profile")
    width, height = output_size(info)
    cmd = [ffmpeg, "-nostdin", "-hide_banner", "-v", "error", "-filter_threads", "1",
           "-threads", "1" if info.codec == "vvc" else "2", "-protocol_whitelist", "file"]
    if info.codec == "vvc":
        # FFmpeg's VVC decoder otherwise allocates a frame context per CPU,
        # independently of -threads. A watch needs only one in flight.
        cmd += ["-flags:v", "+low_delay"]
    if start_ms:
        cmd += ["-ss", f"{start_ms / 1000:.3f}"]
    cmd += ["-i", _source(path)]
    if not info.has_audio:
        # The small custom build includes sine but not anullsrc.
        cmd += ["-f", "lavfi", "-i", "sine=frequency=0:sample_rate=22050"]
    scale = f"scale={width}:{height}:flags=bilinear"
    if native_flv:
        scale += ":reset_sar=1"  # Available in the pinned FFmpeg 9 build.
    else:
        scale += ",setsar=1"
    # A brief buffer and a quantizer floor limit the first GOP-sized burst.
    # MJPEG has no inter-frame compression. Complex frames may exceed this
    # budget, but must not turn a playable clip into a preparation error.
    qmin = min(26, max(3, round(11 * width * height / (240 * 426) * (fps / 20) * 800 / video_kbps)))
    cmd += ["-t", f"{(info.duration_ms-start_ms)/1000:.3f}", "-map", "0:V:0",
            "-map", "0:a:0" if info.has_audio else "1:a:0", "-map_metadata", "-1", "-map_chapters", "-1",
            "-vf", f"fps={fps}:start_time=0,{scale}", "-c:v", "mjpeg", "-threads:v", "2",
            "-pix_fmt", "yuvj420p", "-b:v", f"{video_kbps}k",
            "-maxrate:v", f"{video_kbps}k", "-bufsize:v", f"{video_kbps//3}k",
            "-qmin:v", str(qmin), "-qmax:v", "31",
            "-af", "aresample=22050:async=1:first_pts=0", "-c:a", "pcm_s16le", "-ac", "1", "-ar", "22050",
            "-flush_packets", "1"]
    return cmd + (["-flvflags", "no_duration_filesize", "-f", "flv"] if native_flv else ["-f", "avi"]) + ["pipe:1"]


def _read(pipe, n):
    data = pipe.read(n)
    if len(data) != n:
        raise TranscodeError("truncated encoder output")
    return data


def _flv_tags(pipe):
    header = _read(pipe, 13)
    if header != b"FLV\x01\x05\0\0\0\x09\0\0\0\0":
        raise TranscodeError("expected a two-track FLV header")
    while tag := pipe.read(11):
        if len(tag) != 11 or tag[0] not in (8, 9, 18) or tag[8:] != bytes(3):
            raise TranscodeError("invalid FLV tag")
        length = int.from_bytes(tag[1:4], "big")
        pts = int.from_bytes(tag[4:7], "big") + (tag[7] << 24)
        if not 0 < length <= 256 * 1024:
            raise TranscodeError("invalid FLV packet size")
        body = _read(pipe, length)
        if int.from_bytes(_read(pipe, 4), "big") != length + 11:
            raise TranscodeError("invalid FLV trailer")
        yield tag[0], pts, body


def _avi_tags(pipe, fps):
    """Fallback for stock FFmpeg's AVI pipe. Never spool a second copy."""
    riff = _read(pipe, 12)
    if riff[:4] != b"RIFF" or riff[8:] != b"AVI ":
        raise TranscodeError("missing AVI pipe header")
    for _ in range(64):
        kind, size = struct.unpack("<4sI", _read(pipe, 8))
        if kind == b"LIST":
            if _read(pipe, 4) == b"movi":
                break
            size -= 4
        if not 0 <= size <= 1 << 20:
            raise TranscodeError("invalid AVI stream header")
        _read(pipe, size + size % 2)
    else:
        raise TranscodeError("missing AVI media")
    frames = samples = 0
    while header := pipe.read(8):
        if len(header) != 8:
            raise TranscodeError("short AVI packet")
        kind, size = struct.unpack("<4sI", header)
        if size > 256 * 1024:
            raise TranscodeError("invalid AVI packet size")
        raw = _read(pipe, size + size % 2)[:size]
        if kind in (b"00dc", b"00db"):
            if raw:
                yield 9, round(frames * 1000 / fps), b"\x11" + raw
            frames += 1
        elif kind == b"01wb" and size % 2 == 0:
            if raw:
                yield 8, round(samples * 1000 / 22050), b"\x3a" + raw
            samples += size // 2
        else:
            raise TranscodeError("unexpected AVI stream")


def _mux(pipe, native_flv, fps, duration_ms):
    packets = _flv_tags(pipe) if native_flv else _avi_tags(pipe, fps)
    block = bytearray(b"FLV\x01\x05\0\0\0\x09\0\0\0\0")
    last = {8: -1, 9: -1}
    first = True
    for kind, pts, payload in packets:
        if kind == 9 and (payload[:3] != b"\x11\xff\xd8" or not payload.endswith(b"\xff\xd9")):
            raise TranscodeError("expected an MJPEG keyframe")
        if kind == 8 and (payload[0] != 0x3A or len(payload) < 3 or len(payload) % 2 != 1):
            raise TranscodeError("expected mono PCM16 at 22050 Hz")
        if kind in last:
            if pts < last[kind]:
                raise TranscodeError("backwards stream timestamps")
            last[kind] = pts
        n = len(payload)
        block += bytes([kind]) + n.to_bytes(3, "big") + (pts & 0xffffff).to_bytes(3, "big")
        block += bytes([pts >> 24, 0, 0, 0]) + payload + (n+11).to_bytes(4, "big")
        if first and len(block) > 96 * 1024:
            raise TranscodeError("tracks exceed player startup budget")
        if (first and min(last.values()) >= 0) or (not first and len(block) >= 16384):
            yield bytes(block)
            block.clear()
            first = False
    if first or min(last.values()) + max(350, duration_ms * 0.02) < duration_ms:
        raise TranscodeError("incomplete audio or video")
    if block:
        yield bytes(block)


def stream_flv(path, info, ffmpeg="ffmpeg", *, start_ms=0, fps=20, video_kbps=800,
               cancel=None, native_flv=True):
    """Yield FLV chunks as fast as consumed. Call close() on disconnect."""
    def cancelled():
        return cancel is not None and cancel.is_set()

    if cancelled():
        raise TranscodeError("cancelled")
    cmd = _command(path, info, ffmpeg, start_ms, fps, video_kbps, native_flv)
    try:
        proc = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    except OSError as exc:
        raise TranscodeError("could not start video encoder") from exc
    finished = threading.Event()
    deadline = time.monotonic() + 20

    def watch():
        while not finished.wait(0.1):
            if cancelled() or time.monotonic() > deadline:
                if proc.poll() is None:
                    proc.kill()
                return

    watcher = threading.Thread(target=watch, daemon=True)
    watcher.start()
    try:
        for chunk in _mux(proc.stdout, native_flv, fps, info.duration_ms - start_ms):
            if cancelled():
                raise TranscodeError("cancelled")
            deadline = time.monotonic() + 30
            yield chunk
        if proc.wait(timeout=5) or cancelled():
            raise TranscodeError("cancelled" if cancelled() else "encoder failed")
    except (subprocess.TimeoutExpired, OSError) as exc:
        raise TranscodeError("encoder interrupted") from exc
    finally:
        finished.set()
        watcher.join()
        if proc.poll() is None:
            proc.kill()
        proc.stdout.close()
        proc.wait()


def cache_flv(path, info, destination, *, max_bytes=64 << 20, **options) -> int:
    """Only publish a verified two-track file. Leave an older cache intact on failure."""
    dest = Path(destination)
    if dest.resolve() == Path(path).resolve():
        raise TranscodeError("input and cache must differ")
    temp = tempfile.NamedTemporaryFile(dir=dest.parent, prefix=".clip-", suffix=".part", delete=False)
    size = 0
    try:
        with temp, closing(stream_flv(path, info, **options)) as chunks:
            for block in chunks:
                size += len(block)
                if size > max_bytes:
                    raise TranscodeError("cache size limit")
                temp.write(block)
        if options.get("cancel") is not None and options["cancel"].is_set():
            raise TranscodeError("cancelled")
        os.replace(temp.name, dest)
        return size
    finally:
        Path(temp.name).unlink(missing_ok=True)
