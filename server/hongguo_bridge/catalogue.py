"""Join episode metadata by series + actual episode number, never by list index.

Feed callers obtain a page of identities. Only a requested episode can trigger
a mobile media lookup. A mobile catalogue entry is not playback permission.
"""
from __future__ import annotations

from dataclasses import dataclass
import hashlib

from source import Source, SourceError, TRANSIENT, MISSING_CATALOGUE, MAX_EPISODES

PAGE_SIZE = 15


@dataclass(frozen=True)
class Page:
    info: dict
    all_rows: list
    rows: list
    offset: int
    web_count: int
    mobile_count: int
    catalogue: str
    directory_source: str = ""

    @property
    def more(self):
        return self.offset + len(self.rows) < len(self.all_rows)


def _listing_id(sid, item):
    raw = f"listing:{sid}:{item.number}:{item.remote_id}".encode("ascii")
    return "97" + f"{int.from_bytes(hashlib.sha256(raw).digest()[:12], 'big') % 10**17:017d}"


def _annotate(row, local):
    entry = dict(row)
    if entry.get("licensed"):
        origin = "licensed"
    elif local or entry["id"].startswith(("90","91")):
        origin = "local"
    else:
        origin = "web"
    if entry.get("playable"):
        status = "preview" if entry.get("preview") else "full"
    else:
        status = "retry" if entry.get("retryable") else "unavailable"
    entry.update(availability=status, origin=origin)
    return entry


def _select_mobile(source, sid, item, previous, requested, *, web_pending=False):
    if previous and previous["availability"] == "full":
        return previous
    # Keep an explicit web-only sample available if mobile cannot supply a
    # playable video. Never borrow an ID, time or permission from that sample.
    check = None
    if item.eligible:
        check = source.lookup(sid, item) if requested else source.peek(sid, item)
    state = check.status if check else "listed" if item.eligible else "restricted"
    if state != "full" and previous and previous["availability"] == "preview":
        # Keep the independent sample opt-in. A cached negative mobile result
        # cannot turn the sample into a full episode or authorize autoplay.
        if item.eligible and state not in ("protected", "restricted"):
            return dict(previous, can_check_full=True)
        return previous
    # A refusal only describes the source that returned it. In particular, a
    # cached mobile refusal must not suppress a temporary web error for 10 min.
    if state != "full":
        if previous and previous.get("retryable"):
            return previous
        if web_pending and state not in ("listed", "retry"):
            state = "retry"
    full = state == "full"
    row = dict(id=check.ticket if full else _listing_id(sid,item), number=item.number,
               title=f"第{item.number}集", ms=0, playable=full, preview=False,
               web=bool(previous and previous.get("web")), vid=(previous or {}).get("vid",""),
               origin="mobile" if full else "catalogue", availability=state)
    if state == "retry":
        row["retryable"] = True
    return row


class Catalogue:
    def __init__(self, source, mobile):
        self.source = source
        self.mobile = mobile

    def _sources(self, sid, offset, episode, signed, authorized):
        source = self.source
        # A local series with its own manifest is intentionally self-contained.
        standalone = isinstance(source, Source) and source.has_manifest(sid)
        index = self.mobile.index(sid) if self.mobile and not standalone else None
        if index and index.sid != sid:
            index = None
        grants = authorized.episodes(sid) if authorized and signed and not standalone else ()
        try:
            if getattr(source,"public_episodes",False):
                params = dict(page_offset=offset, locate=episode, signed=signed)
                if isinstance(source, Source) and (index or grants):
                    positions = {e.number for e in index.items} if index else set()
                    params["catalogue_numbers"] = positions | {g["number"] for g in grants}
                info = source.detail(sid, **params)
            else:
                info = source.detail(sid)
        except SourceError as exc:
            if not index or str(exc) not in MISSING_CATALOGUE:
                raise
            # An empty website shell cannot authorize a web stream. The
            # independent SDK catalogue still has a usable title and numbers.
            info = dict(id=sid, episodes=[], intro="", web_visible=[], web_unavailable=True,
                        web_pending=str(exc) in TRANSIENT)
        if info["id"] != sid:
            raise SourceError("not_found")
        if info.get("local"):
            index = None
        if index:
            if info.get("web_unavailable"):
                # Source.detail may already have registered the user's local
                # files. Only replace missing metadata, never their identities.
                info = dict(info, title=index.title, author="红果短剧")
            # Some shows are still being updated. Never populate gaps or
            # fabricate IDs from either total; use only the returned entries.
            info = dict(info, web_total=info.get("total",0), total=max(index.total, info.get("total",0)))
        return info, index, grants

    def page(self, sid, offset, episode, signed, account, web_choices, authorized=None):
        info, index, grants = self._sources(sid, offset, episode, signed, authorized)
        base, web_count = web_choices(sid, info, account, grants)
        if info.get("web_unavailable"):
            web_count = -1
        rows = {r["number"]:_annotate(r, info.get("local")) for r in base}
        kind = "local" if info.get("local") else "web"
        if info.get("web_unavailable") and not index and rows:
            kind = "local" if all(r["origin"] == "local" for r in rows.values()) else "merged"
        mobile_count = -1
        if index:
            mobile_count = len(index.items)
            # Keep this value stable across the two HTTP halves of one UI page.
            kind = "merged" if getattr(self.source, "public_episodes", False) or base else "mobile"
            for item in index.items:
                n = item.number
                rows[n] = _select_mobile(self.mobile, sid, item, rows.get(n), n == episode,
                                         web_pending=info.get("web_pending", False))
        numbers = sorted(rows)
        if len(numbers) > MAX_EPISODES or (numbers and (numbers[0]<1 or numbers[-1]>MAX_EPISODES)):
            raise SourceError("bad_page")
        if episode:
            at = numbers.index(episode) if episode in rows else 0
            offset = at // PAGE_SIZE * PAGE_SIZE
        elif offset >= len(numbers):
            offset = 0
        ordered = [rows[n] for n in numbers]
        return Page(info, ordered, ordered[offset:offset+PAGE_SIZE], offset, web_count,
                    mobile_count, kind, getattr(index, "provider", ""))
