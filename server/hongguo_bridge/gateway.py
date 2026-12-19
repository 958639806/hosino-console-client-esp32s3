"""Single-owner Hongguo theatre for the ESP32. Uses the existing FLV transport.

The interactive web profile, catalogue, and media sources are independent.
Visible web choices do not grant permission to relay a protected video.
"""
from __future__ import annotations

import argparse
import base64
import io
from collections import OrderedDict
from concurrent.futures import ThreadPoolExecutor, TimeoutError as NotReady
from contextlib import closing
import hashlib
import hmac
import json
import logging
import os
from pathlib import Path
import re
import secrets
import sqlite3
import subprocess
import sys
import threading
import time
from urllib.parse import parse_qs, urlsplit

from source import Source, SourceError, SID, VID, RANKS, _allowed
from account_browser import BrowserAccount
from authorized import Authorized
from catalogue import Catalogue, PAGE_SIZE
from mobile import configured as mobile_source
from hg_web import configured as web_directory
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "douyin_bridge"))
try:
    import bridge as vod
    from catalog import NotPlayable, clean
finally:
    sys.path.pop(0)

LOG = logging.getLogger("hongguo")
SHELF, EPISODES = 6, PAGE_SIZE
CLOUD = {"cloud_history": "history", "cloud_favorites": "favorites", "cloud_likes": "likes"}
CLOUD_MAX = 120
ACCOUNT_STATES = frozenset(("unconfigured","guest","opening","pending","verification",
                            "signed_in","expired","unavailable"))


def _session_tag(owner):
    """Ignore unrelated cookie rotation on a routine same-account refresh."""
    blob = getattr(owner, "_session_blob", None)
    if not isinstance(blob,bytes):
        return None
    try:
        rows = json.loads(blob)["cookies"]
        tokens = sorted((name, value, path) for name,value,path,_ in rows
                        if name in ("sessionid","sessionid_ss") and value)
        if tokens:
            blob = json.dumps(tokens,separators=(",",":")).encode()
    except (TypeError,ValueError,KeyError,RecursionError):
        pass
    return hashlib.sha256(blob).digest()


def card(data):
    return dict(id=data["id"], title=clean(data.get("title"), 72),
                author=clean(data.get("author"), 32), total=data.get("total", 0),
                likes=clean(str(data.get("heat") or ""), 12), local=bool(data.get("local")))


def _cloud_card(row):
    """Explicitly select safe fields; cloud rows never confer playback rights."""
    if not isinstance(row,dict):
        raise ValueError("row")
    sid,vid=row.get("id"),row.get("vid","")
    title=clean(row.get("title"),72)
    total,number,ms=(row.get(k,0) for k in ("total","number","ms"))
    if (not isinstance(sid,str) or not SID.fullmatch(sid) or not title
            or not isinstance(vid,str) or (vid and not VID.fullmatch(vid))
            or any(type(v) is not int or not 0<=v<=4096 for v in (total,number))
            or (total and number>total) or type(ms) is not int or not 0<=ms<=86400000
            or (ms and not number)):
        raise ValueError("row")
    return dict(id=sid,title=title,author=clean(row.get("author"),32),total=total,
                number=number,ms=ms,vid=vid,playable=False)


class Episodes:
    """Implements the lookup/download interface of the shared encoder."""
    def __init__(self, gateway):
        self.gateway = gateway

    def lookup(self, eid):
        with self.gateway.lock:
            row = self.gateway.known.get(eid)
            if not row or not row.get("playable"):
                raise NotPlayable("official_only")
            item = dict(row)
            if eid.startswith("94"):
                item.pop("_continuing", None)
                origin = item.pop("_origin", None)
                if not origin:
                    raise NotPlayable("account_required")
                # Opt this clip into the transport's existing per-stream
                # checks. This is internal, not a publisher license badge.
                item["licensed"] = True
                return item, (origin,), []
            if eid.startswith("96"):
                # Reuse the shared transport's periodic ticket check, without
                # mislabelling this as an externally licensed file on the wire.
                item["licensed"] = True
            return item, (), []

    def download(self, uid, urls, video, cancel):
        try:
            if uid.startswith("94"):
                if self.gateway.restricted(uid):
                    raise NotPlayable("account_required")
                self.gateway.source.download(urls[0], video, cancel)
                if self.gateway.restricted(uid):
                    raise NotPlayable("account_required")
            elif uid.startswith("96"):
                if self.gateway.restricted(uid):
                    raise NotPlayable("expired")
                self.gateway.mobile.download(uid, video, cancel)
            elif uid.startswith("95"):
                denied = self.gateway.restricted(uid)
                if denied:
                    raise NotPlayable(denied)
                self.gateway.authorized.download(uid, video, cancel)
                denied = self.gateway.restricted(uid)
                if denied:
                    raise NotPlayable(denied)
            else:
                self.gateway.source.download(uid, video, cancel)
        except SourceError as exc:
            if uid.startswith("94") and str(exc) in ("account_required","verification_required","official_only"):
                with self.gateway.lock:
                    self.gateway._retire_private({uid})
            if str(exc) == "too_large":
                raise NotPlayable("source_too_large") from None
            raise NotPlayable(str(exc)) from None

    def close(self):
        pass


class SeriesLibrary:
    """Store catalogue fields only. Each bridge instance serves one owner."""
    def __init__(self, state):
        self.path = state / "theatre.db"
        if self.path.is_symlink():
            raise ValueError("invalid theatre database")
        with closing(sqlite3.connect(self.path)) as db, db:
            db.execute("""CREATE TABLE IF NOT EXISTS cards (
                        tab TEXT, sid TEXT, title TEXT, author TEXT, total INTEGER,
                        local INTEGER, touched INTEGER, PRIMARY KEY(tab, sid))""")

    def _keep(self, tab, item, enabled):
        sid = item["id"]
        if not SID.fullmatch(sid):
            raise ValueError("invalid series")
        with closing(sqlite3.connect(self.path)) as db, db:
            db.execute("DELETE FROM cards WHERE tab=? AND sid=?", (tab,sid))
            if enabled:
                db.execute("INSERT INTO cards VALUES(?,?,?,?,?,?,?)",
                           (tab,sid,item["title"],item["author"],item["total"],bool(item["local"]),time.time_ns()))
                db.execute("""DELETE FROM cards WHERE tab=? AND sid NOT IN
                           (SELECT sid FROM cards WHERE tab=? ORDER BY touched DESC LIMIT 120)""",
                           (tab,tab))

    def list(self, tab):
        with closing(sqlite3.connect(self.path)) as db:
            return [dict(id=sid,title=title,author=author,total=total,local=bool(local))
                    for sid,title,author,total,local in db.execute(
                    "SELECT sid,title,author,total,local FROM cards WHERE tab=? ORDER BY touched DESC",(tab,))]

    def mark(self, entry, enabled):
        self._keep("saved",entry,enabled)
        return enabled

    def seen(self, entry):
        # Preserve the series identity in history, even when switching episodes.
        self._keep("history",dict(id=entry["series_id"],title=entry["series_title"],
                                  author=entry.get("author",""),total=entry["total"],local=entry["local"]),True)

    def is_saved(self, sid):
        with closing(sqlite3.connect(self.path)) as db:
            return bool(db.execute("SELECT 1 FROM cards WHERE tab='saved' AND sid=?",(sid,)).fetchone())


def qr_bits(data):
    """Rasterise only the paired owner's current QR. Never return the upstream URL."""
    if not isinstance(data,bytes) or not 32<=len(data)<=1024*1024 or not data.startswith(b"\x89PNG\r\n\x1a\n"):
        return None
    try:
        from PIL import Image
        with Image.open(io.BytesIO(data),formats=["PNG"]) as src:
            if not 64<=src.width<=1536 or src.width!=src.height or getattr(src,"n_frames",1)!=1:
                return None
            rgba=src.convert("RGBA")
            gray=Image.new("L",src.size,255)
            gray.paste(rgba.convert("L"),mask=rgba.getchannel("A"))
            # Preserve aspect and the native quiet zone. Add a small white
            # border for scanners when the source has no margin of its own.
            symbol=gray.point(lambda p:255 if p<128 else 0, mode="1")
            bounds=symbol.getbbox()
            if not bounds or min(bounds[2]-bounds[0],bounds[3]-bounds[1])<30:
                return None
            side=max(bounds[2]-bounds[0],bounds[3]-bounds[1])
            qr=Image.new("1",(208,208),0)
            n=180
            mark=symbol.crop(bounds)
            if abs(mark.width-mark.height)>side//16:return None
            # Align QR modules to whole pixels when the finder row is
            # intact. This prevents spurious one-pixel modules on small LCDs.
            row=next((i for i in range(mark.width) if not mark.getpixel((i,0))),0)
            if row:
                modules=min(range(21,178,4),key=lambda k:abs(k-7*mark.width/row))
                step=208//(modules+8)
                if step>=2 and abs(modules*row-7*mark.width)<=modules:
                    n=step*modules
            qr.paste(mark.resize((n,n),0),((208-n)//2,(208-n)//2))
            return base64.b64encode(qr.tobytes()).decode("ascii")
    except Exception:
        return None


class Gateway(vod.Gateway):
    max_duration_ms = 600_000
    max_encoded_bytes = 192 * 1024 * 1024
    resolution_error = "too_many_pixels"
    output_error = "encoded_too_large"
    # Retain the previous aggregate cache budget (12 × 48 MiB), reserving
    # space for unfinished jobs. Never evict a reader or the requested pair.
    cache_budget = 576 * 1024 * 1024

    def _start(self, uid, profile, speculative=False):
        # Called with the gateway lock held by prepare().
        if uid.startswith("94") and not self._may_continue(uid, profile):
            return None
        key = uid, profile
        prior = self.jobs.get(key)
        if not prior or (prior.end and prior.failed_at):
            reserved = sum(j.written if j.end else self.max_encoded_bytes
                           for k,j in self.jobs.items() if k != key)
            for k, job in list(self.jobs.items()):
                if reserved + self.max_encoded_bytes <= self.cache_budget:
                    break
                if k == key or k in self.demand or job.readers or not job.end:
                    continue
                try:
                    job.path.unlink(missing_ok=True)
                except OSError:
                    continue
                del self.jobs[k]
                reserved -= job.written
            if reserved + self.max_encoded_bytes > self.cache_budget:
                return None
        return super()._start(uid, profile, speculative)

    def __init__(self, cfg, source=None, *, account=None, authorized=None, mobile=None, directory=None):
        profile=getattr(cfg,"browser_profile",None)
        web=getattr(cfg,"web_account",None)
        if profile and web:raise ValueError("choose one login method")
        grants=getattr(cfg,"authorized_directory",None)
        directories=[Path(p).resolve() for p in (cfg.state, cfg.library, profile, grants, web) if p]
        if any(a==b or a in b.parents or b in a.parents
               for i,a in enumerate(directories) for b in directories[i+1:]):
            raise ValueError("use separate state, library, profile and provider directories")
        self.mobile = mobile if mobile is not None else mobile_source(cfg)
        self.web_directory = directory if directory is not None else web_directory(cfg, self.mobile)
        super().__init__(cfg)
        self.details.close()
        self.source = source or Source(cfg.library,public_episodes=getattr(cfg,"public_episodes",False))
        self.catalogue = Catalogue(self.source, self.web_directory or self.mobile)
        if web and account is None:
            from web_account import WebAccount
            account=WebAccount(web)
        self.account = account if account is not None else BrowserAccount(profile)
        if isinstance(self.source,Source) and hasattr(self.account,"episode_info"):
            self.source.web=self.account
        self.authorized = authorized if authorized is not None else (Authorized(grants) if grants else None)
        self.catalog = self.details = Episodes(self)
        self.known.clear()
        self.lib = SeriesLibrary(cfg.state)
        self.series = OrderedDict()
        self.posters = OrderedDict()
        self.pictures = ThreadPoolExecutor(max_workers=2,thread_name_prefix="poster")
        self.reader_slots = threading.BoundedSemaphore(4)
        self._observed = "unconfigured" if not profile and account is None else "unknown"
        self._epoch = 0
        self._cloud_owner = self.account
        self._cloud_epoch = 0
        self._cloud_images = OrderedDict()
        self._session_tag = None

    def remember(self, items):
        # The shared encoder re-registers metadata after lookup, outside
        # the catalogue lock. Never let a late worker restore a retired ID.
        super().remember([row for row in items if not row["id"].startswith(("94","96"))])

    def _retire_private(self, ids):
        """Caller holds self.lock. Active readers recheck their own old ID."""
        for eid in ids:
            self.known.pop(eid, None)
        for key, job in list(self.jobs.items()):
            if key[0] not in ids:
                continue
            job.cancel.set()
            self.demand.discard(key)
            # Keep running jobs in the shared concurrency budget. Their
            # unique file paths cannot conflict with the next login.
            if job.end and not job.readers:
                try:
                    job.path.unlink(missing_ok=True)
                except OSError:
                    # A filesystem error must never prevent revocation.
                    LOG.warning("retired media cleanup failed")
                del self.jobs[key]

    def _expire_media(self):
        # Also discard queued catalogue replies carrying a previous ticket.
        self._epoch += 1
        if self.mobile:
            self.mobile.invalidate()
        self._retire_private({uid for uid in self.known if uid.startswith(("94","96"))} |
                             {uid for uid,_ in self.jobs if uid.startswith(("94","96"))})
        for key in list(self.pages):
            if key[0]=="episodes":
                del self.pages[key]

    def _may_continue(self, eid, profile=None):
        """Under self.lock, limit a pending recheck to the original jobs."""
        row = self.known.get(eid)
        if not row:
            return False
        active = row.get("_continuing")
        if active is None:
            return True
        now = time.monotonic()
        for name, deadline in list(active.items()):
            job = self.jobs.get((eid, name))
            if (not job or job.cancel.is_set() or job.failed_at or
                    (job.end and not job.readers and now >= deadline)):
                del active[name]
            elif job.readers:
                active[name] = 0  # The handoff to the first reader is complete.
        if not active:
            self._retire_private({eid})
            return False
        return profile is None or profile in active

    def _register_episodes(self, sid, all_eps, rows, info, owner_pending):
        """Expose session-local playback IDs; the source keeps its stable IDs."""
        offered = {ep["number"]:ep for ep in all_eps}
        checked = {ep["number"] for ep in rows}
        keep, retired = {}, set()
        for eid, old in self.known.items():
            if not eid.startswith("94") or old.get("series_id") != sid:
                continue
            number = old["number"]
            ep = offered.get(number)
            # A neighbouring episode can trigger a refresh of this entire
            # page. An inconclusive account check must not kill an active
            # stream for the same video. Never advertise the old ID as a
            # fresh result. Session changes and explicit denials still revoke.
            if (ep and old.get("vid") and old["vid"] == ep.get("vid") == owner_pending.get(number)
                    and self._observed == "signed_in" and self.account is self._cloud_owner):
                # Allow an in-flight encode a short handoff to its first reader.
                # Repeated timeouts cannot renew it or introduce another profile.
                now = time.monotonic()
                prior = old.get("_continuing")
                active = {}
                for (uid, name), job in self.jobs.items():
                    if (uid != eid or job.cancel.is_set() or job.failed_at
                            or (prior is not None and name not in prior)):
                        continue
                    deadline = (prior or {}).get(name, 0)
                    if job.readers:
                        deadline = 0
                    elif not job.end and prior is None:
                        deadline = now + 15
                    if job.readers or not job.end or now < deadline:
                        active[name] = deadline
                if active:
                    old["_continuing"] = active
                    continue
            if (not ep or old.get("vid") != ep.get("vid") or
                    (number in checked and (not ep.get("playable") or old.get("_origin") != ep["id"]))):
                retired.add(eid)
            else:
                keep[old["_origin"]] = eid
        self._retire_private(retired)
        registered = []
        for ep in rows:
            register = dict(ep, series_id=sid, series_title=info["title"], total=info["total"],
                            local=info["local"], author=info["author"])
            source_id = ep["id"]
            if source_id.startswith("94"):
                if self._observed != "signed_in" or not ep.get("playable"):
                    raise SourceError("account_required")
                # A new grant must not alias a completed job, queued worker,
                # open reader or old stream URL, even for the very same vid.
                ticket = keep.get(source_id)
                if not ticket:
                    ticket = "94" + f"{secrets.randbelow(10**17):017d}"
                else:
                    self.known[ticket].pop("_continuing", None)
                ep["id"] = register["id"] = ticket
                register["_origin"] = source_id
            registered.append(register)
        super().remember(registered)

    def _purge_cloud(self, invalidate=False):
        # Caller owns self.lock. A reader from a discarded session cannot
        # republish its results or revive an earlier user's poster task.
        if invalidate:
            self._cloud_owner = self.account
            self._cloud_epoch += 1
        now = time.monotonic()
        for key,(data,until) in list(self.pages.items()):
            if key[0] in CLOUD and (invalidate or (data is not vod.WAIT and until<=now)):
                del self.pages[key]
        for sid,(task,until) in list(self._cloud_images.items()):
            if invalidate or until<=now:
                del self._cloud_images[sid]
                task.cancel()

    def account_status(self, action="status", refresh=False):
        busy=False
        owner = self.account
        try:
            if action=="begin":
                result=owner.begin()
            elif action=="cancel":
                result=owner.cancel()
            else:
                result=owner.status(refresh=refresh)
            state=result.get("state")
            busy=result.get("checking") is True
            if state not in ACCOUNT_STATES:
                state="unavailable"
        except Exception:
            state="unavailable"
        with self.lock:
            if owner is not self.account:
                return dict(status="ready",account="unavailable",checking=True)
            # WebAccount may restore a different persisted session while
            # keeping the same provider object and signed_in status. Compare
            # a process-only digest; no credentials enter the media metadata.
            tag = _session_tag(owner) if state=="signed_in" else None
            changed = (owner is not self._cloud_owner or self._observed!=state or tag!=self._session_tag)
            self._purge_cloud(changed or busy or (refresh and state=="signed_in"))
            if changed:
                self._session_tag = tag
                self._observed=state
                self._expire_media()
                if isinstance(self.source,Source):
                    self.source.web=owner if hasattr(owner,"episode_info") else None
                if state!="signed_in":
                    for (uid,_),job in self.jobs.items():
                        if uid.startswith("95") and not job.end:
                            job.cancel.set()
        # No profile identifier, phone, login challenge or browser detail leaves the server.
        return dict(status="ready",account=state,checking=busy)

    def paired_status(self, action="status", refresh=False):
        result=self.account_status(action,refresh)
        qr=getattr(self.account,"qr_png",None)
        if callable(qr):
            result["auth_kind"]="qr"
            if action!="cancel" and result["account"]=="pending":
                image=qr_bits(qr())
                if image and self.account_status()["account"]=="pending":
                    result["qr_bits"]=image
        return result

    def verified_account(self):
        state=self.account_status()
        if state["checking"]:
            # A stale success is not proof of a still-active browser login.
            state=self.account_status(refresh=True)
            # WebAccount's periodic check may take longer than the 650 ms
            # UI poll. Wait for this same verification, never initiate
            # repeated refreshes or send bytes based on a stale success.
            if (state["checking"] and state["account"]=="signed_in" and
                    self._session_tag is not None):
                until = time.monotonic()+5.85
                while state["checking"] and state["account"]=="signed_in":
                    remaining = until-time.monotonic()
                    if remaining<=0:
                        return False
                    time.sleep(min(.08,remaining))
                    state=self.account_status()
        return not state["checking"] and state["account"]=="signed_in"

    def restricted(self, eid, profile=None):
        if eid.startswith("96"):
            with self.lock:
                if not self.mobile or self.known.get(eid,{}).get("origin") != "mobile":
                    return "expired"
                return None if self.mobile.valid(eid) else "expired"
        if eid.startswith("94"):
            if not self.verified_account():
                return "account_required"
            with self.lock:
                return None if (self._observed=="signed_in" and self.account is self._cloud_owner
                                and self.known.get(eid,{}).get("_origin")
                                and self._may_continue(eid, profile)) else "account_required"
        if not eid.startswith("95"):
            return None
        if not self.verified_account():
            return "account_required"
        if self.authorized is None or not self.authorized.valid(eid):
            return "license_invalid"
        return None

    def stream_guard(self, eid):
        return self.restricted(eid) is None

    def open_official(self, sid, eid):
        with self.lock:
            known=self.series.get(sid)
            episode=self.known.get(eid) if eid else None
            if (not known or known.get("local") or
                    (eid and (not episode or episode["series_id"]!=sid or not episode.get("vid")))):
                return vod.error("not_found")
            vid=episode["vid"] if episode else ""
        if not self.verified_account():
            return vod.error("account_required")
        try:
            answer=self.account.open_series(sid,vid)
        except Exception:
            return vod.error("browser_busy")
        state=answer.get("state")
        return dict(status="ready",account=state if state in ACCOUNT_STATES else "unavailable",
                    opened=state=="signed_in" and answer.get("opened") is True)

    def _choices(self, sid, info, account, grants=()):
        rows={row["number"]:dict(row) for row in info["episodes"]}
        web_total=info.get("web_total",info["total"])
        visible=set()
        count=-1
        if not info.get("local") and account=="signed_in" and self.verified_account():
            try:
                if "web_visible" in info:
                    web=dict(state="signed_in",visible=info["web_visible"],total=web_total)
                else:
                    web=self.account.inspect_series(sid)
                if (web.get("state")=="signed_in" and web.get("total")==web_total
                        and type(web.get("visible")) is list):
                    visible={n for n in web["visible"] if type(n) is int and 1<=n<=web_total}
                    count=len(visible)
            except Exception:
                pass
            if grants and self.authorized is not None and self.verified_account():
                for ep in grants:
                    old=rows.get(ep["number"],{})
                    if ep["number"]>info["total"] or (old.get("playable") and not old.get("preview")):
                        continue
                    rows[ep["number"]]=dict(ep,vid=old.get("vid",""))
        return [dict(rows[n],web=n in visible) for n in sorted(rows)],count

    def _picture(self, sid, cloud_url=None):
        try:
            image = self.source.cover(sid) if cloud_url is None else self.source.account_cover(cloud_url)
            command = [getattr(self.cfg,"poster_ffmpeg",None) or self.cfg.ffmpeg, "-nostdin", "-hide_banner",
                       "-loglevel","error","-protocol_whitelist","pipe","-threads","1","-filter_threads","1",
                       "-f","image2pipe","-i","pipe:0","-frames:v","1","-vf",
                       "scale=128:168:force_original_aspect_ratio=increase,crop=128:168",
                       "-an","-pix_fmt","rgb565le","-f","rawvideo","pipe:1"]
            result = subprocess.run(command,input=image,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,
                                    timeout=6,check=True).stdout
            if len(result) == 128*168*2:
                return result
        except (SourceError, OSError, ValueError, subprocess.SubprocessError):
            pass
        return None

    def _poster(self, sid):
        with self.lock:
            if sid not in self.series:
                return None
            now = time.monotonic()
            old = self.posters.get(sid)
            if old and (now < old[1] or not old[0].done()):
                self.posters.move_to_end(sid)
                return old[0]
            while len(self.posters) >= 48:
                _, (task, _) = self.posters.popitem(last=False)
                task.cancel()
            task = self.pictures.submit(self._picture,sid)
            self.posters[sid] = task, now+600
            return task

    def poster(self, sid):
        with self.lock:
            self._purge_cloud()
            private=self._cloud_images.get(sid)
        if private:
            if not self.verified_account():
                return None
            try:
                image=private[0].result(timeout=1.4)
            except NotReady:
                return vod.WAIT
            except Exception:
                return None
            if not self.verified_account():
                return None
            with self.lock:
                return image if self._cloud_images.get(sid) is private else None
        task = self._poster(sid)
        if task:
            try:
                return task.result(timeout=1.4)
            except NotReady:
                return vod.WAIT
        return None

    def _cloud_catalogue(self, tab, offset, epoch):
        """Prepare one paired page. Do not mix this with public series metadata."""
        try:
            if not self.verified_account():
                return vod.error("account_required")
            with self.lock:
                if epoch != self._cloud_epoch:
                    return vod.error("account_required")
                owner=self.account
            result=owner.library(CLOUD[tab],offset,SHELF)
            rows,more=result["items"],result["more"]
            if (type(more) is not bool or not isinstance(rows,list) or len(rows)>SHELF
                    or (more and len(rows)!=SHELF)):
                return vod.error("page_unavailable")
            items=[_cloud_card(row) for row in rows]
            if not self.verified_account():
                return vod.error("account_required")
            with self.lock:
                if epoch!=self._cloud_epoch or owner is not self.account:
                    return vod.error("account_required")
                now=time.monotonic()
                for row in rows:
                    sid,url=row["id"],row.get("cover")
                    if not _allowed(url,"image") or sid in self._cloud_images:
                        continue
                    while len(self._cloud_images)>=18:
                        _,(old,_)=self._cloud_images.popitem(last=False)
                        old.cancel()
                    self._cloud_images[sid]=(self.pictures.submit(self._picture,sid,url),now+60)
            return dict(status="ready",account="signed_in",tab=tab,offset=offset,
                        items=items,more=more and offset+SHELF<CLOUD_MAX)
        except Exception as exc:
            denied=isinstance(exc,RuntimeError) and exc.args==("account_required",)
            return vod.error("account_required" if denied else "page_unavailable")

    def _catalogue(self, key):
        tab, query, offset, episode, epoch = key
        try:
            if tab in CLOUD:
                data=self._cloud_catalogue(tab,offset,epoch)
            elif tab == "episodes":
                signed=self._observed=="signed_in" and self.verified_account()
                account=self.account_status()["account"]
                page=self.catalogue.page(query,offset,episode,signed,account,self._choices,self.authorized)
                info_card = card(page.info)
                info_card["saved"] = self.lib.is_saved(query)
                if self.account_status()["account"]!=account or epoch!=self._epoch:
                    # A slow catalogue must not reinstate an expired session.
                    with self.lock:
                        self.pages.pop(key,None)
                    return
                with self.lock:
                    if epoch!=self._epoch or self.account is not self._cloud_owner:
                        self.pages.pop(key,None)
                        return
                    self.series[query] = info_card
                    self._register_episodes(query,page.all_rows,page.rows,info_card,
                                            page.info.get("_owner_pending", {}))
                    while len(self.series)>512:
                        self.series.popitem(last=False)
                data = dict(status="ready",tab=tab,series=info_card,intro=clean(page.info.get("intro"), 240),
                            account=account,web_count=page.web_count,mobile_count=page.mobile_count,
                            catalogue=page.catalogue,items=page.rows,more=page.more,offset=page.offset)
                if page.directory_source:
                    data["directory_source"] = page.directory_source
            else:
                provider = None
                if tab in ("saved","history"):
                    rows = self.lib.list(tab)[offset:offset+SHELF+1]
                    with self.lock:
                        rows = [dict(self.series.get(row["id"],row)) for row in rows]
                else:
                    rows = None
                    if tab == "search" and self.web_directory and isinstance(self.source, Source):
                        rows = self.web_directory.search(self.source, query, offset, SHELF+1)
                    if rows is None:
                        rows = self.source.home(tab if tab!="search" else "hot",query,offset,SHELF+1)
                    else:
                        provider = "hongguo-web"
                items = [card(row) for row in rows[:SHELF]]
                with self.lock:
                    for item in items:
                        self.series[item["id"]] = item
                        self.series.move_to_end(item["id"])
                    while len(self.series)>512:
                        self.series.popitem(last=False)
                for item in items:
                    self._poster(item["id"])
                data = dict(status="ready",tab=tab,items=items,more=len(rows)>SHELF)
                if provider:
                    data["directory_source"] = provider
        except Exception as exc:
            LOG.info("catalogue failure %s",type(exc).__name__)
            data = vod.error(str(exc) if isinstance(exc,SourceError) else "source_error")
        finally:
            self.reader_slots.release()
        with self.lock:
            if tab in CLOUD:
                if epoch==self._cloud_epoch and key in self.pages:
                    if data.get("error")=="account_required":
                        self._purge_cloud(True)
                        self._expire_media()
                        key=(*key[:4],self._cloud_epoch)
                    self.pages[key]=data,time.monotonic()+8
                return
            if tab=="episodes" and epoch!=self._epoch:
                self.pages.pop(key,None)
                return
            if tab=="episodes" and data.get("error") in ("account_required","verification_required"):
                # The official endpoint can expire a session before the next
                # periodic account check. Deliver the error in the new epoch.
                self._expire_media()
                self._purge_cloud(True)
                key=(*key[:4],self._epoch)
            # A watch needs a brief delivery window to collect its queued
            # result. Do not let an abandoned partial page mask a recovery.
            partial=tab=="episodes" and any(row.get("retryable") is True for row in data.get("items",()))
            ttl=3 if data.get("error") or partial else 90
            self.pages[key] = data,time.monotonic()+ttl

    def feed(self, tab, query="", refresh=False, offset=0, episode=0):
        if tab not in (*RANKS,*CLOUD,"episodes","saved","history","local","search"):
            return vod.error("bad_tab")
        if tab in CLOUD:
            if type(offset) is not int or offset<0 or offset>=CLOUD_MAX or offset%SHELF:
                return vod.error("bad_page")
            if query or episode:
                return vod.error("query")
            account=self.account_status()
            if account["checking"]:
                return vod.WAIT
            if account["account"]!="signed_in":
                return vod.error("page_unavailable" if account["account"]=="unavailable" else "account_required")
            if not callable(getattr(self.account,"library",None)):
                return vod.error("page_unavailable")
        if not 0<=offset<=4096 or not 0<=episode<=4096:
            return vod.error("bad_page")
        if tab=="episodes":
            if not SID.fullmatch(query):
                return vod.error("bad_id")
        elif tab=="search":
            if not 1<=len(query)<=48:
                return vod.error("query")
        else:
            query=""
        session=self.account_status() if tab=="episodes" else None
        if session and session["checking"] and getattr(self.source,"web",None) is not None:
            return vod.WAIT
        with self.lock:
            if tab in CLOUD and (self._observed!="signed_in" or self.account is not self._cloud_owner):
                return vod.error("account_required")
            key = tab,query,offset,episode,self._cloud_epoch if tab in CLOUD else self._epoch if tab=="episodes" else -1
            for k in list(self.pages):
                if k[0]=="episodes" and k[-1]!=self._epoch:
                    del self.pages[k]
            prior = self.pages.get(key)
            if tab in CLOUD and prior:
                if prior[0] is not vod.WAIT:
                    self.pages.pop(key,None)
                return prior[0]
            if prior and (prior[0] is vod.WAIT or (not refresh and time.monotonic()<prior[1])):
                value = prior[0]
                if (session and session["checking"] and value is not vod.WAIT
                        and any(r.get("licensed") for r in value.get("items",()))):
                    return vod.WAIT
                if tab in ("episodes","history","saved","local") and value is not vod.WAIT:
                    self.pages.pop(key,None)
                    if tab=="episodes" and "series" in value:
                        value["series"]["saved"]=self.lib.is_saved(query)
                if tab!="episodes" and value is not vod.WAIT:
                    value=dict(value,account=self._observed if self._observed in ACCOUNT_STATES else "guest")
                    if value.get("items"):
                        saved={r["id"] for r in self.lib.list("saved")}
                        value["items"]=[dict(r,saved=r["id"] in saved) for r in value["items"]]
                return value
            if not self.reader_slots.acquire(blocking=False):
                return vod.error("page_unavailable" if tab in CLOUD else "busy")
            while len(self.pages)>=32:
                for k, (data,_) in self.pages.items():
                    if data is not vod.WAIT:
                        del self.pages[k]
                        break
                else:
                    self.reader_slots.release()
                    return vod.error("busy")
            self.pages[key] = vod.WAIT,0
            self.readers.submit(self._catalogue,key)
            return vod.WAIT

    def mark(self, sid, value):
        with self.lock:
            entry = self.series.get(sid)
            if not entry:
                return vod.error("not_found")
            saved = self.lib.mark(entry,value)
            entry["saved"]=saved
            for key in list(self.pages):
                if key[0]=="saved" and self.pages[key][0] is not vod.WAIT:
                    del self.pages[key]
            return dict(status="ready",saved=saved)

    def prepare(self, uid, profile, following):
        reason=self.restricted(uid, profile)
        if reason:
            return vod.error(reason)
        if following and self.restricted(following, profile):
            following=""
        with self.lock:
            row=self.known.get(uid)
            if not row:
                return vod.error("not_found")
            if not row.get("playable"):
                return vod.error("official_only")
            candidate=self.known.get(following,{})
            if (row.get("preview") or not candidate.get("playable") or candidate.get("preview")
                    or candidate["series_id"]!=row["series_id"] or candidate["number"]!=row["number"]+1):
                following=""
        data = super().prepare(uid,profile,following)
        if data.get("status")=="ready":
            denied=self.restricted(uid, profile)
            if denied:
                return vod.error(denied)
            if uid.startswith(("94","96")):
                data.pop("licensed",None)
            data["saved"]=self.lib.is_saved(row["series_id"])
        return data

    def close(self):
        with self.lock:
            self._purge_cloud(True)
            if self.mobile:
                self.mobile.invalidate()
        self.account.close()
        super().close()
        self.pictures.shutdown(wait=True,cancel_futures=True)


class Handler(vod.Handler):
    record_seeks = True
    def dispatch(self):
        self.connection.settimeout(18)
        app=self.server.gateway
        if self.path=="/v1/health" and self.command=="GET":
            return self.reply(200,dict(ok=True,version=2,app="hongguo"))
        key=hashlib.sha256(self.headers.get("Authorization","").encode()).digest()
        if not hmac.compare_digest(key,self.server.auth):
            self.close_connection=True
            return self.reply(401,vod.error("unpaired"))
        if len(self.path)>1024 or self.headers.get("Content-Length","0")!="0" or self.headers.get("Transfer-Encoding"):
            self.close_connection=True
            return self.reply(400,vod.error("request"))
        u=urlsplit(self.path)
        args=parse_qs(u.query,max_num_fields=6)
        q=lambda k,default="":args.get(k,[default])[0]
        if self.command=="GET":
            if u.path=="/v1/account/status":
                return self.reply(200,app.paired_status(refresh=q("refresh")=="1"))
            if u.path=="/v1/feed":
                if any(tab in CLOUD for tab in args.get("tab",())):
                    fields=parse_qs(u.query,keep_blank_values=True,max_num_fields=6)
                    if (set(fields)-{"tab","q","offset","fresh"} or any(len(v)!=1 for v in fields.values())
                            or fields.get("q",[""])!=[""] or fields.get("fresh",["0"])[0] not in ("0","1")):
                        return self.reply(400,vod.error("query"))
                    value=fields.get("offset",["0"])[0]
                    if not re.fullmatch(r"(?:0|[1-9][0-9]{0,2})",value) or int(value)>=CLOUD_MAX or int(value)%SHELF:
                        return self.reply(400,vod.error("bad_page"))
                    return self.reply(200,app.feed(q("tab"),"",q("fresh")=="1",int(value)))
                return self.reply(200,app.feed(q("tab","hot"),clean(q("q"),49),q("fresh")=="1",
                                               int(q("offset","0")),int(q("episode","0"))))
            m=re.fullmatch(r"/v1/posters/([1-9][0-9]{18})\.rgb",u.path)
            if m:
                data=app.poster(m[1])
                if data is vod.WAIT:
                    return self.reply(202,vod.WAIT)
                if not data:
                    return self.reply(404,vod.error("no_cover"))
                self.send_response(200)
                self.send_header("Content-Type","application/octet-stream")
                self.send_header("Content-Length",str(len(data)))
                self.send_header("Cache-Control","private, no-store")
                self.end_headers()
                self.wfile.write(data)
                return
            m=re.fullmatch(r"/v1/prepare/([1-9][0-9]{18})",u.path)
            if m:
                return self.reply(200,app.prepare(m[1],q("profile","standard"),q("next")))
            m=re.fullmatch(r"/v1/streams/([1-9][0-9]{18})-(standard|lite|clear)(?:-([0-9]{1,9}))?\.flv",u.path)
            if m and not u.query:
                denied=app.restricted(m[1], m[2])
                if denied:
                    return self.reply(403,vod.error(denied))
                return self.send_stream(m[1],m[2],int(m[3] or "0"))
        elif self.command=="POST":
            if u.path in ("/v1/account/begin","/v1/account/cancel") and not u.query:
                return self.reply(200,app.paired_status(u.path.rsplit("/",1)[1]))
            m=re.fullmatch(r"/v1/account/open/([1-9][0-9]{18})(?:/([1-9][0-9]{18}))?",u.path)
            if m and not u.query:
                return self.reply(200,app.open_official(m[1],m[2] or ""))
            m=re.fullmatch(r"/v1/saved/([1-9][0-9]{18})/(add|remove)",u.path)
            if m:
                return self.reply(200,app.mark(m[1],m[2]=="add"))
        self.reply(404,vod.error("route"))


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument("--state",type=Path,required=True)
    parser.add_argument("--token-file",type=Path,required=True)
    parser.add_argument("--library",type=Path)
    parser.add_argument("--public-episodes",action="store_true",help="Validate individually listed public episodes on the official guest player")
    helper=Path(__file__).with_name("hongguo-mobile.exe" if os.name=="nt" else "hongguo-mobile")
    providers=parser.add_mutually_exclusive_group()
    providers.add_argument("--mobile-helper",type=Path,default=helper if helper.is_file() else None,
                           help="Local catalogue and clear MP4 helper; defaults to the sibling hongguo-mobile")
    providers.add_argument("--no-mobile",action="store_true",help="Disable the optional mobile source")
    player=parser.add_mutually_exclusive_group()
    player.add_argument("--watch-player-root",type=Path,
                        help="Pinned private player for eligible free episodes (default: sibling watch-player)")
    player.add_argument("--no-watch-player",action="store_true",help="Use only the original mobile provider")
    directory=parser.add_mutually_exclusive_group()
    directory.add_argument("--hongguo-web-root",type=Path,
                           help="Pinned hongguo-web catalogue subset (default: sibling hongguo-web)")
    directory.add_argument("--no-hongguo-web",action="store_true",help="Disable Node catalogue and search")
    parser.add_argument("--web-account",type=Path,help="Private official QR session directory, separate from the media state")
    parser.add_argument("--browser-profile",type=Path,help="New dedicated official login profile on an interactive desktop")
    parser.add_argument("--authorized-directory",type=Path,help="Read-only licensed clear media delivery from a trusted provider")
    parser.add_argument("--port",type=int,default=18797)
    parser.add_argument("--ffmpeg",default="ffmpeg")
    parser.add_argument("--poster-ffmpeg",default=None)
    parser.add_argument("--ffprobe",default="ffprobe")
    parser.add_argument("--stock",action="store_true")
    cfg=parser.parse_args()
    os.umask(0o077)
    logging.basicConfig(level=logging.INFO)
    cfg.state.mkdir(parents=True,mode=0o700,exist_ok=True)
    token=cfg.token_file.read_text("utf8").strip()
    if not re.fullmatch(r"[!-~]{24,192}",token):
        raise SystemExit("Invalid device pairing")
    with vod.Server(("127.0.0.1",cfg.port),Handler) as server:
        server.auth=hashlib.sha256(("Bearer "+token).encode()).digest()
        server.gateway=Gateway(cfg)
        try:
            server.serve_forever()
        finally:
            server.gateway.close()


if __name__=="__main__":
    main()
