"""One request from a systemd-owned local Unix socket. No browser state leaves the host."""
import json
import os
import sys
from pathlib import Path
from tempfile import TemporaryDirectory
from browser_feed import collect, browser_slot, FeedError
from catalog import ID, clean

ACCOUNT_TABS = ("me", "my_posts", "my_likes", "my_favorites", "my_history")


def read(req):
    tab, query = req["tab"], req.get("query") or ""
    if tab in ACCOUNT_TABS:
        offset = req.get("offset", 0)
        if (set(req) - {"tab", "offset"} or type(offset) is not int or not 0 <= offset <= 120
                or offset % 12 or (tab == "me" and offset)):
            return {"error": "query"}
        from account_feed import collect_account
        return collect_account(tab, offset)
    if tab == "comments" and ID.fullmatch(query):
        sys.path.insert(0, os.environ["DOUYIN_READER_DIR"])
        from douyin_browser import collect as comments
        with browser_slot(), TemporaryDirectory() as folder:
            info = comments("https://www.douyin.com/video/" + query, Path(folder), max_comments=12)
        status = info["comments_status"]
        return {"items": [{"title": clean(c["text"], 82), "likes": str(c.get("likes", 0))[:10]}
                          for c in info.get("comments", [])[:12]],
                "error": "" if status == "ok" else status}
    if tab not in ("recommend", "following", "search", "hot") or len(query) > 60:
        raise ValueError()
    return {"items": collect(tab, query if tab == "search" else None)}


if __name__ == "__main__":
    try:
        result = read(json.loads(sys.stdin.buffer.readline(512)))
    except FeedError as ex:
        result = {"error": str(ex), "items": []}
    except Exception:
        result = {"error": "browser_unavailable", "items": []}
    print(json.dumps(result, ensure_ascii=True, separators=(",", ":")), flush=True)
