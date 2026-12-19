"""Optional, private playback of explicitly free items in the local web player.

The player runs without the watch token, website login, a public listener or
an arbitrary destination. Only the episode already selected by the catalogue
can be staged. Its short-lived output is never returned as a download URL.
"""
from __future__ import annotations

from contextlib import contextmanager
import json
import logging
import os
from pathlib import Path
import shutil
import stat
import subprocess
import tempfile
import threading
import time

from source import SID, MAX_EPISODES, SourceError

HERE = Path(__file__).resolve().parent
LOG = logging.getLogger("hongguo.player")
MAX_BYTES = 24 * 1024**2
MAX_DURATION = 600
FORMAT = {"status", "series_id", "episode_id", "number", "seconds", "bytes"}


def _require(ok, error="unavailable"):
    if not ok:
        raise SourceError(error)


def _regular(p):
    st = p.lstat()
    _require(stat.S_ISREG(st.st_mode) and st.st_nlink == 1 and p.resolve() == p
             and not getattr(st,"st_file_attributes",0) & stat.FILE_ATTRIBUTE_REPARSE_POINT)
    return st


def _headroom():
    """Do not overlap the heavy player with a busy encoder on a small host."""
    try:
        group = next(x[3:] for x in Path("/proc/self/cgroup").read_text().splitlines()
                     if x.startswith("0::/"))
        if ".." in Path(group).parts:
            return True
        cg = Path("/sys/fs/cgroup") / group.lstrip("/")
        ceiling = (cg / "memory.max").read_text().strip()
        if ceiling == "max":
            return True
        stats = {name: int(value) for name, value in
                 (line.split() for line in (cg / "memory.stat").read_text().splitlines())}
        # Discardable file pages from an earlier transcode are not reserved RAM.
        used = stats["anon"] + stats.get("kernel",0) + stats.get("shmem",0)
        return int(ceiling) - used >= 100 * 1024**2
    except (KeyError, OSError, ValueError, StopIteration):
        return True


class Clip:
    """One already verified episode. On Linux its file has no directory entry."""
    def __init__(self, file, size, seconds):
        self.file, self.size, self.seconds = file, size, seconds
        self.lock = threading.Lock()

    @contextmanager
    def read(self):
        def blocks():
            offset = 0
            while offset < self.size:
                with self.lock:
                    if self.file.closed:
                        raise SourceError("expired")
                    self.file.seek(offset)
                    block = self.file.read(min(65536, self.size - offset))
                _require(block,"read_failed")
                yield block
                offset += len(block)
        yield blocks()

    def close(self):
        with self.lock:
            self.file.close()


def _receipt(reply, sid, item):
    _require(isinstance(reply,dict))
    if reply.get("status") != "ready":
        reason = reply.get("error")
        raise SourceError(reason if reason in ("restricted","retry","protected") else "unavailable")
    _require(reply.keys()==FORMAT and reply["series_id"]==sid and reply["episode_id"]==item.remote_id
             and type(reply["number"]) is int and reply["number"]==item.number
             and type(reply["seconds"]) is int and 1<=reply["seconds"]<=MAX_DURATION
             and type(reply["bytes"]) is int and 8192<reply["bytes"]<=MAX_BYTES)


def _probe(path, binary, seconds):
    # Limit the player to self-contained local video with its own soundtrack.
    result = subprocess.run([binary, "-v","error","-protocol_whitelist","file",
                             "-show_entries","format=duration,format_name:stream=codec_type,codec_name,codec_tag_string,width,height",
                             "-of","json",str(path)], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                            stderr=subprocess.DEVNULL,timeout=7,check=True,
                            creationflags=getattr(subprocess,"CREATE_NO_WINDOW",0))
    _require(len(result.stdout)<=65536)
    doc=json.loads(result.stdout)
    streams=doc["streams"]
    videos=[v for v in streams if v.get("codec_type")=="video"]
    _require("mp4" in doc["format"]["format_name"].split(",") and len(videos)==1 and
             any(t.get("codec_type")=="audio" for t in streams) and
             all(t.get("codec_tag_string") not in ("encv","enca") for t in streams))
    video=videos[0]
    duration=float(doc["format"]["duration"])
    # Older FFprobe builds recognize the MP4 sample type but not its codec.
    codec = video.get("codec_name")
    if not codec and video.get("codec_tag_string")=="vvc1":
        codec = "vvc"
    _require(codec in {"h264","hevc","vvc"} and
             int(video["width"])>0 and int(video["height"])>0 and
             int(video["width"])*int(video["height"]) <= 4200000 and
             0 < duration <= MAX_DURATION and abs(duration-seconds)<=2.5,"bad_video")


class Player:
    def __init__(self, root, state, node, ffprobe, *, monotonic=time.monotonic):
        self.root = Path(os.path.abspath(root))
        self.state = Path(state).resolve()
        self.node = Path(node).resolve(strict=True)
        self.ffprobe = str(ffprobe)
        self.clock = monotonic
        self.retry_at = 0
        if (self.root.resolve(strict=True)!=self.root or not self.root.is_dir() or
                self.root==self.state or self.state in self.root.parents or self.root in self.state.parents):
            raise ValueError("The player and application state must be separate")
        self.script=HERE/"watch_player.cjs"
        self.home=self.state/"player-work"
        self.home.mkdir(mode=0o700,parents=True,exist_ok=True)
        info=self.home.lstat()
        if (not stat.S_ISDIR(info.st_mode) or self.home.resolve()!=self.home or
                (os.name=="posix" and (info.st_uid!=os.getuid() or info.st_mode & 0o077))):
            raise ValueError("A private, unlinked player directory is required")
        self._verify()

    def _command(self):
        return [str(self.node),"--no-addons","--no-global-search-paths","--max-old-space-size=56",
                str(self.script),str(self.root)]

    def _env(self,work):
        env={k:os.environ[k] for k in ("SYSTEMROOT","WINDIR") if k in os.environ}
        env.update(HOME=str(work),TMPDIR=str(work),TEMP=str(work),TMP=str(work),
                   USERPROFILE=str(work),LANG="C.UTF-8",UV_THREADPOOL_SIZE="2")
        return env

    def _verify(self):
        try:
            reply=subprocess.run([*self._command(),"--self-test"],cwd=self.home,env=self._env(self.home),
                                 stdin=subprocess.DEVNULL,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,
                                 timeout=6,check=True,creationflags=getattr(subprocess,"CREATE_NO_WINDOW",0))
            if json.loads(reply.stdout)=={"status":"ready","api":1}:
                return
        except (OSError,ValueError,subprocess.SubprocessError):
            pass
        raise ValueError("Local watch player failed its offline integrity check")

    def _render(self, work, request, revoked):
        # One subprocess per user selection. Never forward its diagnostics,
        # arguments containing media addresses, or the environment of the server.
        with subprocess.Popen(self._command(),cwd=work,env=self._env(work),stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,
                              creationflags=getattr(subprocess,"CREATE_NO_WINDOW",0)) as child:
            body=json.dumps(request,separators=(",",":")).encode()
            until=self.clock()+27
            try:
                while True:
                    _require(not revoked.is_set(),"expired")
                    _require(self.clock()<until,"retry")
                    try:
                        reply,_=child.communicate(body,timeout=.25)
                        break
                    except subprocess.TimeoutExpired:
                        body=None
                _require(child.returncode==0 and 0<len(reply)<=1024)
                return json.loads(reply)
            finally:
                if child.poll() is None:
                    child.kill()
                    child.communicate()

    def select(self, sid, item, revoked):
        _require(item.eligible is True and isinstance(sid,str) and SID.fullmatch(sid)
                 and type(item.number) is int and 1<=item.number<=MAX_EPISODES
                 and isinstance(item.remote_id,str) and SID.fullmatch(item.remote_id),"restricted")
        _require(not revoked.is_set(),"expired")
        _require(self.clock()>=self.retry_at,"retry")
        _require(_headroom(),"retry")
        request=dict(series_id=sid,episode_id=item.remote_id,number=item.number)
        try:
            with tempfile.TemporaryDirectory(dir=self.home,prefix="select-") as tmp:
                work=Path(tmp)
                receipt=self._render(work,request,revoked)
                if isinstance(receipt,dict) and receipt.get("status")=="error":
                    stage=receipt.get("stage")
                    code=receipt.get("http_status")
                    if stage in ("catalogue","startup","availability","transfer","setup") and type(code) is int:
                        LOG.info("player stage=%s http=%d",stage,code)
                    if code==429:
                        self.retry_at=self.clock()+60
                _receipt(receipt,sid,item)
                path=work/"selected.mp4"
                before=_regular(path)
                _require(before.st_size==receipt["bytes"])
                _probe(path,self.ffprobe,receipt["seconds"])
                _require(not revoked.is_set(),"expired")
                with path.open("rb") as src:
                    _require(os.path.samestat(before,os.fstat(src.fileno())) and src.read(8)[4:]==b"ftyp")
                    src.seek(0)
                    f=tempfile.TemporaryFile(dir=self.home,mode="w+b")
                    try:
                        shutil.copyfileobj(src,f,length=65536)
                        f.flush()
                        _require(f.tell()==before.st_size and not revoked.is_set(),"expired")
                        if hasattr(os,"posix_fadvise"):
                            try:
                                os.posix_fadvise(f.fileno(),0,0,os.POSIX_FADV_DONTNEED)
                            except OSError:
                                pass
                        return Clip(f,before.st_size,receipt["seconds"])
                    except BaseException:
                        f.close()
                        raise
        except SourceError as exc:
            if str(exc) in ("restricted","retry"):
                self.retry_at=max(self.retry_at,self.clock()+(60 if str(exc)=="restricted" else 4))
            raise
        except (OSError,subprocess.SubprocessError,ValueError,TypeError,KeyError,RecursionError,OverflowError):
            raise SourceError("unavailable") from None


def configure(cfg):
    """Activation requires a separate verified player, never just a catalogue."""
    if getattr(cfg,"no_watch_player",False) or getattr(cfg,"no_mobile",False):
        return None
    explicit=getattr(cfg,"watch_player_root",None)
    root=Path(explicit) if explicit else HERE/"watch-player"
    if not explicit and not root.exists():
        return None
    node=shutil.which("node")
    if not node:
        raise ValueError("The optional watch player requires Node.js")
    # A private codec pair can be installed alongside this bridge. Leave
    # shared services, the OS and the poster encoder untouched.
    binaries=HERE/"player-codecs"
    if binaries.exists():
        if binaries.resolve()!=binaries:
            raise ValueError("Unexpected codec directory")
        for name in ("ffmpeg","ffprobe"):
            tool=binaries/name
            _regular(tool)
            if not os.access(tool,os.X_OK):
                raise ValueError("Player codec not executable")
        if not getattr(cfg,"poster_ffmpeg",None):
            cfg.poster_ffmpeg=cfg.ffmpeg
        cfg.ffmpeg=str(binaries/"ffmpeg")
        cfg.ffprobe=str(binaries/"ffprobe")
        cfg.stock=False
    return Player(root,cfg.state,node,cfg.ffprobe)
