"""Read displayed public work links from an existing Douyin browser on this host.

Run with Python 3.10+ and Playwright under the browser worker's service account.
stdout is always a JSON list for a valid --tab. On failure stderr contains one
stable code and the exit status is 2 (page state) or 3 (service unavailable).
No HTTP API is exposed. Only the temporary tab opened by this command is closed.
"""
from __future__ import annotations

import argparse
from contextlib import contextmanager, suppress
import json
import os
import re
import sys
import time
from urllib.parse import parse_qs, quote, unquote, urlsplit


CDP_ENDPOINT = "http://127.0.0.1:19229"
ORIGIN = "https://www.douyin.com"
TABS = {"recommend": "/", "following": "/follow", "hot": "/hot", "search": "/search/"}
LIMIT = 16
MAX_SECONDS = 179
MAX_SCROLLS = 2
PAGE_ERRORS = {"login_required", "verification_required", "empty", "no_video_links",
               "unexpected_page", "invalid_query"}
VIDEO = re.compile(r"/video/([1-9][0-9]{18})/?")
WORK_ID = re.compile(r"[1-9][0-9]{18}")
TEXT_CONTROLS = re.compile(r"[\x00-\x1f\x7f-\x9f\u202a-\u202e\u2066-\u2069]")


class FeedError(Exception):
    pass


def official(url):
    if (not isinstance(url, str) or len(url) > 2048 or
            re.search(r"[\x00-\x20\\\x7f]", url)):
        return None
    try:
        parsed = urlsplit(url)
    except ValueError:
        return None
    if parsed.scheme == "https" and parsed.netloc == "www.douyin.com":
        return parsed
    return None


def work_id(link):
    parsed = official(link)
    if parsed is None:
        return None
    match = VIDEO.fullmatch(parsed.path)
    if match:
        return match[1]
    if (parsed.path.rstrip("/") not in ("", "/jingxuan", "/follow", "/hot", "/discover")
            and not re.fullmatch(r"/search/[^/]+/?", parsed.path)):
        return None
    try:
        modal = parse_qs(parsed.query, keep_blank_values=True, max_num_fields=20).get("modal_id", [])
    except ValueError:
        return None
    if len(modal) == 1 and WORK_ID.fullmatch(modal[0]):
        return modal[0]
    return None


def clean_text(text, limit):
    if not isinstance(text, str):
        return ""
    text = TEXT_CONTROLS.sub(" ", text[:512])
    return " ".join(text.encode("utf-8", "replace").decode().split())[:limit]


def visible_items(rows, tab=None):
    output = {}
    durations = {}
    for row in rows[:80*(MAX_SCROLLS+1)] if isinstance(rows, list) else ():
        uid = work_id(row.get("href")) if isinstance(row, dict) else None
        if not uid:
            continue
        duration = row.get("seconds")
        if type(duration) in (int, float) and duration > 0:
            durations[uid] = max(durations.get(uid, 0), duration)
        title = clean_text(row.get("title"), 120)
        author = clean_text(row.get("author"), 40).lstrip("@")
        if uid in output:
            for key, value in (("title", title), ("author", author)):
                if not output[uid][key]:
                    output[uid][key] = value
        else:
            output[uid] = {"id": uid, "title": title, "author": author}
    items = [item for uid, item in output.items() if durations.get(uid, 0) <= MAX_SECONDS]
    if tab == "recommend":
        # Prefer a measured short clip, but keep missing durations eligible for
        # the bridge's authoritative check against the actual media.
        items.sort(key=lambda item: durations.get(item["id"], MAX_SECONDS+1))
    return items[:3 if tab == "following" else LIMIT]


# This cheap readiness condition runs in the page. Repeated innerText, style
# and bounding-box reads while the SPA hydrates force synchronous layout.
# It never yields list data and cannot replace the checked snapshot below.
LIST_READY = r"""section => {
    if (!document.body || document.readyState === 'loading') return false;
    const has = selector => !!document.querySelector(selector);
    if (/安全验证|请先登录|滑动验证/.test(document.title) || has('[role="dialog"]')) return true;
    if (section === 'me') return has('[data-e2e="user-info"] h1');
    if (section === 'account')
        return has('[data-e2e="user-detail"] [data-e2e="scroll-list"] li a[href]');
    return has('a[href*="/video/"],a[href*="modal_id="],[id^="waterfall_item_"],' +
               '[data-e2e-aweme-id],[data-aweme-id],[data-awemeid],[data-video-id],[data-videoid]');
}"""


def wait_for_list(page, section, end):
    """Wait briefly for useful nodes before running a full, gated snapshot."""
    budget = min(4200, int(1000 * (end - time.monotonic())) - 350)
    if budget <= 0:
        return
    try:
        page.wait_for_function(LIST_READY, arg=section, polling=120, timeout=budget)
    except Exception as exc:
        # Empty, restricted and legacy layouts need the full reader too.
        # Don't suppress session, navigation or execution errors.
        if type(exc).__name__ != "TimeoutError":
            raise


# The video src is not a post identifier. Only collect explicitly marked
# public works, their official permalinks, or a displayed work modal.
READ_PAGE = r"""() => {
    // Commit can precede the body and the login overlay. Never treat the
    // first partial shell as a valid list, even when it already has links.
    if (!document.body || document.readyState === 'loading') return {status:'pending'};
    const visible = e => {
        if (!e || e.closest('[hidden], [aria-hidden="true"]')) return false;
        const b = e.getBoundingClientRect(), css = getComputedStyle(e);
        return b.width > 0 && b.height > 0 && b.right > 0 && b.bottom > 0 &&
            b.left < innerWidth && b.top < innerHeight &&
            css.display !== 'none' && css.visibility === 'visible' && css.opacity !== '0';
    };
    const lines = (document.body?.innerText || '').slice(0, 18000);
    const gate = document.title + '\n' + lines;
    if (/安全验证|请完成验证|请先验证|验证码验证|拖动滑块|滑动验证|请完成以下验证|请进行验证/.test(gate))
        return {status:'verification_required'};
    if (/扫码登录抖音|登录后(?:即可|才可|才能)?(?:查看|浏览|看)(?:你|您|我的)?关注|请先登录后|登录后查看关注|手机号登录|登录后即可查看/.test(gate))
        return {status:'login_required'};
    const rows = [];
    let wheel;
    const publicTime = (card, words) => {
        const video = [...card.querySelectorAll('video')].find(visible);
        if (video && Number.isFinite(video.duration) && video.duration > 0) return video.duration;
        const times = [];
        for (const line of words) {
            const stamp = line.replace(/：/g, ':').split('/').pop().trim();
            if (!/^(?:\d{1,3}:)?\d{1,3}:[0-5]\d$/.test(stamp)) continue;
            const parts = stamp.split(':').map(Number);
            if (parts.length === 3 && parts[1] >= 60) continue;
            times.push(parts.reduce((total, part) => total * 60 + part, 0));
        }
        return times.length ? Math.max(...times) : null;
    };
    const active = '[data-e2e="feed-active-video"],[data-e2e="feed-video"],[data-e2e="search-result-video"],[data-e2e="video-card"],[data-e2e="user-post-list-item"]';
    const metadata = (card, anchor) => {
        const read = selector => {
            for (const el of card.querySelectorAll(selector))
                if (visible(el) && el.innerText?.trim()) return el.innerText.trim().slice(0, 256);
            return '';
        };
        const words = (anchor?.innerText || card.innerText || '').split('\n').map(s => s.trim()).filter(Boolean);
        if (!wheel) {
            const rect = card.getBoundingClientRect();
            wheel = {x:Math.round((Math.max(0,rect.left)+Math.min(innerWidth,rect.right))/2),
                     y:Math.round((Math.max(0,rect.top)+Math.min(innerHeight,rect.bottom))/2),
                     dy:Math.ceil(innerHeight*.87)};
        }
        const author = read('[data-e2e="feed-video-nickname"],[data-e2e="video-author"],[data-e2e="feed-video-author"],[data-e2e="video-user-name"],a[href*="/user/"]') ||
            words.find(line => /^@\S/.test(line)) || '';
        const title = read('[data-e2e="video-desc"],[data-e2e="feed-video-desc"],[data-e2e="video-title"],[data-e2e="search-card-desc"],h2,h3') ||
            words.find(s => s !== author && !/^(@|[\d.,:]+(?:万|亿|赞|万赞|亿赞|w|W)?$|\d+[年月日天分秒小时周个]+前$|\d{1,4}[-/]\d{1,2}(?:[-/]\d{1,2})?$|昨天|今天|刚刚|置顶$|广告$)/.test(s)) || '';
        return {title:title.slice(0,256),author:author.slice(0,100),seconds:publicTime(card,words)};
    };
    const ids = '[data-e2e-aweme-id],[data-aweme-id],[data-awemeid],[data-video-id],[data-videoid],[data-item-id]';
    for (const node of document.querySelectorAll(ids)) {
        if (!visible(node) || node.closest('header,nav,aside,[role="dialog"]')) continue;
        const card = node.closest(active) || node.closest('article,li') || node;
        const id = node.getAttribute('data-e2e-aweme-id') || node.dataset.awemeId || node.dataset.awemeid || node.dataset.videoId ||
            node.dataset.videoid || (node.closest(active) && node.dataset.itemId);
        if (id && /^[1-9]\d{18}$/.test(id))
            rows.push({href:'https://www.douyin.com/video/'+id,...metadata(card)});
        if (rows.length >= 80) break;
    }
    const here = new URL(document.baseURI);
    const modal = here.searchParams.getAll('modal_id');
    if (modal.length === 1 && /^[1-9]\d{18}$/.test(modal[0])) {
        const player = [...document.querySelectorAll('video')].find(visible);
        if (player) rows.push({href:'https://www.douyin.com/video/'+modal[0],
            ...metadata(player.closest(active) || player)});
    }
    for (const a of document.querySelectorAll('a[href*="/video/"],a[href*="modal_id="]')) {
        if (!visible(a) || a.closest('header,nav,aside,[role="dialog"]')) continue;
        const u = new URL(a.href, document.baseURI);
        if (u.origin !== 'https://www.douyin.com' || u.username || u.password) continue;
        let href = u.origin + u.pathname;
        if (!/^\/video\/[1-9]\d{18}\/?$/.test(u.pathname)) {
            const ids = u.searchParams.getAll('modal_id');
            if (ids.length !== 1 || !/^[1-9]\d{18}$/.test(ids[0])) continue;
            href += '?modal_id=' + ids[0];
        }
        const card = a.closest(active) || a.closest('article,li') || a;
        rows.push({href,...metadata(card,a)});
        if (rows.length >= 80) break;
    }
    // Some official search layouts expose visible waterfall cards without
    // anchors. A bare number is not proof of a video. The observed video
    // cards include both an author and a duration on separate visible lines.
    // The bridge still checks the ID, duration and source before playback.
    if (here.origin === 'https://www.douyin.com' && /^\/search\/[^/]+\/?$/.test(here.pathname)) {
        for (const card of document.querySelectorAll('[id^="waterfall_item_"]')) {
            if (rows.length >= 80) break;
            const id = /^waterfall_item_([1-9]\d{18})$/.exec(card.id)?.[1];
            if (!id || !visible(card) || card.closest('header,nav,aside,footer,[role="dialog"]')) continue;
            const words = (card.innerText || '').split('\n').map(t=>t.trim()).filter(Boolean);
            if (!words.some(t=>/^@\S/.test(t)) ||
                words.some(t=>/^(广告|推广|直播|直播中|图文|图集|商品|购物|赞助|付费推广)$/.test(t))) continue;
            const row = metadata(card);
            if (!row.author || !row.seconds || !row.title) continue;
            rows.push({href:here.origin+'/video/'+id, ...row});
        }
    }
    if (rows.length) return {status:'ok', rows, wheel};
    if (/暂无(?:作品|内容|视频|动态|搜索结果)|未找到相关|没有找到相关|还没有关注|暂时没有(?:作品|内容)|你还没有关注|尚未关注/.test(lines))
        return {status:'empty'};
    return {status:'no_video_links'};
}"""


def search_text(query):
    if (not isinstance(query, str) or not 0 < len(query.strip()) <= 60 or
            TEXT_CONTROLS.search(query) or any(c in query for c in "/\\") or query.strip() in {".", ".."}):
        raise FeedError("invalid_query")
    return query.strip()


def tab_url(tab, query=None, *, mixed=False):
    if tab == "search":
        suffix = "" if mixed else "?type=video"
        return ORIGIN + TABS[tab] + quote(search_text(query), safe="") + suffix
    if query is not None or tab not in TABS:
        raise FeedError("invalid_query")
    return ORIGIN + TABS[tab]


def page_error(url, tab, query=None):
    parsed = official(url)
    if parsed:
        path = parsed.path.rstrip("/") or "/"
        if tab == "search" and unquote(path) == TABS[tab] + search_text(query):
            return None
        if path == TABS[tab] or (tab == "recommend" and path in {"/jingxuan", "/recommend"}):
            return None
        if path.startswith(("/login", "/passport")):
            return "login_required"
        if path.startswith(("/verify", "/captcha")):
            return "verification_required"
    return "unexpected_page"


def list_navigation(context, page, check, blocked):
    """Guard this one temporary page without proxying every script and XHR.

    Playwright routing disables the HTTP cache. On Chromium, ask only for
    documents and the resource types that are not needed to read a list.
    Never change the browser context, account storage or the owner's tabs.
    """
    discard = ("Image", "Media", "Font")
    session = None
    try:
        session = context.new_cdp_session(page)
        main = session.send("Page.getFrameTree")["frameTree"]["frame"]["id"]
        if not isinstance(main, str) or not main:
            raise ValueError("missing main frame")

        def paused(event):
            kind = event.get("resourceType")
            params = {"requestId": event["requestId"]}
            deny = kind in discard
            if kind == "Document" and event.get("frameId") in (None, main):
                issue = check(event["request"].get("url"))
                if issue:
                    blocked.append(issue)
                    deny = True
            # A page close or redirect can race the response for an obsolete
            # request. Let the outer navigation and DOM checks handle errors.
            with suppress(Exception):
                if deny:
                    session.send("Fetch.failRequest", {**params, "errorReason": "BlockedByClient"})
                else:
                    session.send("Fetch.continueRequest", params)

        session.on("Fetch.requestPaused", paused)
        session.send("Fetch.enable", {"patterns": [
            {"resourceType": kind, "requestStage": "Request"} for kind in ("Document", *discard)
        ]})
    except Exception:
        # Unsupported Chromium sessions still have to enforce all navigation
        # checks before the first goto. No unguarded fallback is allowed.
        if session is not None:
            with suppress(Exception):
                session.detach()
        session = None

        def navigate(route):
            req = route.request
            if req.is_navigation_request() and req.frame == page.main_frame:
                issue = check(req.url)
                if issue:
                    blocked.append(issue)
                    route.abort()
                    return
            if req.resource_type in ("image", "media", "font"):
                route.abort()
            else:
                route.continue_()

        page.route("**/*", navigate)
    return session


@contextmanager
def guarded_list(context, url, check, timeout_ms):
    """Yield the committed document, without waiting for deferred scripts."""
    page = context.new_page()
    blocked = []
    session = None
    try:
        session = list_navigation(context, page, check, blocked)
        try:
            page.goto(url, wait_until="commit", timeout=max(1, timeout_ms))
        except Exception:
            if blocked:
                raise FeedError(blocked[0]) from None
            raise
        yield page, blocked
    finally:
        # Close the temporary target while its navigation guard is still live.
        with suppress(Exception):
            page.close()
        if session is not None:
            with suppress(Exception):
                session.detach()


def read_tab(context, tab, timeout_ms=12000, query=None):
    # The standard search landing page may render either video anchors or
    # waterfall cards. Avoid a separate navigation to the slower video SPA.
    url = tab_url(tab, query, mixed=tab=="search")
    end = time.monotonic() + timeout_ms / 1000
    first_link = None
    collected = []
    scrolls = 0
    polls = 0
    def check(address):
        return page_error(address, tab, query)

    with guarded_list(context, url, check, min(timeout_ms, 10000)) as (page, blocked):
        if not blocked and not check(page.url):
            wait_for_list(page, tab, end)
        while True:
            issue = blocked[0] if blocked else check(page.url)
            if issue:
                raise FeedError(issue)
            snapshot = page.evaluate(READ_PAGE)
            issue = blocked[0] if blocked else check(page.url)
            if issue:
                raise FeedError(issue)
            if not isinstance(snapshot, dict):
                raise FeedError("unexpected_page")
            status = snapshot.get("status")
            if status in ("login_required", "verification_required"):
                raise FeedError(status)
            if status == "empty":
                items = visible_items(collected, tab)
                if items:
                    return items
                raise FeedError("empty")
            rows = snapshot.get("rows")
            if isinstance(rows, list) and rows:
                items = visible_items(rows, tab)
                first_link = first_link or time.monotonic()
                if items and time.monotonic() < min(first_link+.24, end-.3) and not any(row['author'] for row in items):
                    page.wait_for_timeout(120)
                    continue
                collected.extend(rows[:80])
                items = visible_items(collected, tab)
                more = (tab == "following" and len(items) < 3) or (tab == "recommend" and not items)
                wheel = snapshot.get("wheel")
                if more and scrolls < MAX_SCROLLS and isinstance(wheel, dict) and end - time.monotonic() > 1:
                    page.mouse.move(wheel["x"], wheel["y"])
                    page.mouse.wheel(0, wheel["dy"])
                    scrolls += 1
                    first_link = None
                    page.wait_for_timeout(560)
                    continue
                if items:
                    return items
                raise FeedError("empty")
            remaining = int((end - time.monotonic()) * 1000)
            if remaining <= 0:
                items = visible_items(collected, tab)
                if items:
                    return items
                raise FeedError("empty" if collected else "no_video_links")
            page.wait_for_timeout(min(120 if polls < 6 else 280, remaining))
            polls += 1


@contextmanager
def browser_slot():
    lock_path = os.environ.get("HOSHINO_DOUYIN_LOCK")
    if not lock_path:
        yield
        return
    import fcntl
    with open(lock_path, "rb") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise FeedError("browser_busy") from None
        yield


def collect(tab, query=None):
    tab_url(tab, query)
    if tab not in TABS:
        raise FeedError("unexpected_page")
    try:
        from playwright.sync_api import sync_playwright, TimeoutError as PlaywrightTimeout
    except ImportError:
        raise FeedError("browser_dependency_missing") from None
    try:
        with browser_slot(), sync_playwright() as playwright:
            browser = playwright.chromium.connect_over_cdp(CDP_ENDPOINT, timeout=4000)
            if len(browser.contexts) != 1:
                raise FeedError("browser_unavailable")
            return read_tab(browser.contexts[0], tab, query=query)
    except PlaywrightTimeout:
        raise FeedError("browser_timeout") from None


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tab", choices=tuple(TABS), required=True)
    parser.add_argument("--query")
    args = parser.parse_args(argv)
    try:
        rows = collect(args.tab, args.query)
    except Exception as exc:
        code = str(exc) if isinstance(exc, FeedError) else "browser_unavailable"
        print("[]")
        print(code, file=sys.stderr)
        return 2 if code in PAGE_ERRORS else 3
    print(json.dumps(rows, ensure_ascii=True, separators=(",", ":")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
