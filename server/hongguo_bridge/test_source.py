"""Offline tests for catalogue, preview selection and owner-supplied media."""
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
from email.message import Message
import io
import json
import os
from pathlib import Path
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import patch
from urllib.error import HTTPError

sys.path.insert(0, str(Path(__file__).resolve().parent))
try:
    import source
finally:
    sys.path.pop(0)


S = "7712345678901234567"
V = "v1_example-video"
COVER = "https://p3-novel.byteimg.com/novel-pic/abc.image"
MP4 = b"\x00\x00\x00 ftypisom" + b"\x00"*110000


def page(data):
    value = {"loaderData": {"a_layout": None, "site/page": data}}
    return ("<script>_ROUTER_DATA = " + json.dumps(value) + ";</script>").encode()


def player(*, sid=S, vid=V, vids=None, owner=S, url=None, available=True, opened=3):
    html = page({"series_id": sid, "vid": vid, "protectedPlayback": True,
                 "publicVideoSeo": {"available": available, "seriesId": owner, "itemId": vid},
                 "seriesDetail": {"series_id": sid, "series_name": "例剧", "series_intro": "测试",
                                  "series_cover": COVER, "episode_cnt": 83, "accessible_episode_cnt": opened,
                                  "vid_list": vids if vids is not None else [V, "v1_second", "v1_third"]}})
    address = url or "/video/public/" + V + "/360p.mp4"
    return html + f'<video src="{address}" controls></video>'.encode()


def ranking(number):
    rows = [dict(seriesId=str(int(S)+i), title=f"剧名 {i}", episodeCount=90, cover=COVER,
                 tags=["真人剧", "古代"], openEpisodeCount=3)
            for i in range(20 * (number - 1), 20 * number)]
    return page({"pageNum": number, "content": {"rankList": rows}})


class PublicSourceTest(unittest.TestCase):
    def setUp(self):
        self.source = source.Source()
        swap = patch.object(source, "_fetch", return_value=player())
        self.fetch = swap.start()
        self.addCleanup(swap.stop)

    def test_previews_only_for_explicit_selected_video(self):
        result = self.source.detail(S)
        self.assertEqual((result["total"], result["open_count"]), (83, 3))
        first, second, third = result["episodes"]
        self.assertEqual(first["ms"], 10000)
        self.assertTrue(first["preview"] and first["playable"])
        self.assertIn("试看", first["title"])
        self.assertRegex(first["id"], source.SID)
        self.assertEqual(self.source.resolve(first["id"]), source.SITE + "/video/public/" + V + "/360p.mp4")
        self.assertEqual(first["id"], source.Source().detail(S)["episodes"][0]["id"])
        for row in (second, third):
            self.assertFalse(row["playable"])
            self.assertFalse(row["preview"])
            self.assertTrue(row["vid"])
            with self.assertRaisesRegex(source.SourceError, "^official_only$"):
                self.source.resolve(row["id"])
        self.assertEqual(self.fetch.call_count, 2)

    def test_overlay_episode_and_public_preview_have_disjoint_cache_keys(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / S
            folder.mkdir()
            s = source.Source(tmp)
            preview = s.detail(S)["episodes"][0]
            old_url = s.resolve(preview["id"])
            track = folder / "1.mp4"
            track.write_bytes(MP4)
            local = s.detail(S)["episodes"][0]
            self.assertTrue(preview["preview"])
            self.assertTrue(local["playable"] and not local["preview"])
            self.assertNotEqual(preview["id"], local["id"])
            self.assertEqual(s.resolve(preview["id"]), old_url)
            self.assertEqual(s.resolve(local["id"]), track.resolve())
            track.unlink()
            self.assertEqual(s.detail(S)["episodes"][0]["id"], preview["id"])
            with self.assertRaisesRegex(source.SourceError, "not_found"):
                s.resolve(local["id"])

    def test_no_generated_urls_or_cross_title_samples(self):
        for bad in (dict(owner="7"*19), dict(available=False), dict(vid="v1_other"),
                    dict(url="/video/public/v1_other/360p.mp4"),
                    dict(url="https://other.invalid/video/public/" + V + "/360p.mp4"),
                    dict(url="/video/protected/" + V + "/360p.mp4"),
                    dict(url="/video/public/" + V + "/360p.mp4?token=untrusted")):
            self.fetch.return_value = player(**bad)
            self.assertFalse(any(x["playable"] for x in source.Source().detail(S)["episodes"]), bad)
        self.fetch.return_value = player(opened=0)
        self.assertEqual(source.Source().detail(S)["episodes"], [])
        self.fetch.return_value = player(vids=[V, "../../host", "a?b=1", "a"*48], opened=4)
        self.assertEqual(len(source.Source().detail(S)["episodes"]), 1)

    def test_wrong_series_never_used(self):
        self.fetch.return_value = player(sid="7"*19)
        with self.assertRaisesRegex(source.SourceError, "not_found"):
            self.source.detail(S)

    def test_detail_fallback_without_playback(self):
        self.fetch.side_effect = [source.SourceError("page_unavailable"), player()]
        result = self.source.detail(S)
        self.assertEqual(result["title"], "例剧")
        self.assertFalse(any(x["playable"] for x in result["episodes"]))

    def test_category_rank_pages_and_bounds(self):
        self.fetch.side_effect = [ranking(1), ranking(2)]
        first = self.source.home("real", "", 0, 16)
        second = self.source.home("real", "", 16, 16)
        self.assertEqual([x["title"] for x in first+second], [f"剧名 {i}" for i in range(32)])
        self.assertEqual(self.fetch.call_count, 2)
        self.assertEqual(self.source.home("real", offset=100), [])
        self.assertIn("/rank/hot-real-drama?page=2", self.fetch.call_args.args[0])
        for kw in [dict(category="../"), dict(offset=-1), dict(limit=65), dict(limit=False)]:
            with self.assertRaises(source.SourceError):
                self.source.home(**kw)

    def test_search_shell_falls_back_to_real_rankings(self):
        self.fetch.side_effect = lambda addr: b"<html></html>" if "/search/" in addr else ranking(1)
        reply = self.source.home("search", "剧名 12", 0, 3)
        self.assertEqual([r["title"] for r in reply], ["剧名 12"])
        self.assertEqual(self.fetch.call_count, 7)
        self.source.home("search", "剧名 12", 0, 3)
        self.assertEqual(self.fetch.call_count, 7)

    def test_search_html_and_numeric_lookup(self):
        self.fetch.return_value = page({"query": "戏", "searchList": [
            {"video_data": {"series_id": S, "series_title": "好戏", "episode_cnt": 3}},
            {"actors": []}]})
        self.assertEqual(self.source.home("search", "戏")[0]["title"], "好戏")
        self.fetch.return_value = player()
        result = self.source.home("search", S)[0]
        self.assertEqual(result["title"], "例剧")
        self.assertNotIn("episodes", result)

    def test_home_coalesces_multiple_clients(self):
        self.fetch.return_value = ranking(1)
        with ThreadPoolExecutor(max_workers=4) as pool:
            result = list(pool.map(lambda _: self.source.home("hot"), range(12)))
        self.assertEqual(self.fetch.call_count, 1)
        self.assertEqual(len(result[-1]), 16)
        result[0][0]["id"] = ""
        self.assertEqual(self.source.home()[0]["id"], S)

    def test_origin_restrictions_and_no_unknown_ids(self):
        self.assertTrue(source._allowed(COVER, "image"))
        self.assertTrue(source._allowed(source.SITE + "/player/" + S, "page"))
        for addr in ["http://p3-novel.byteimg.com/a", "https://foo.p3-novel.byteimg.com/a",
                     "https://p3-novel.byteimg.com@127.0.0.1/a", "https://p3-novel.byteimg.com:99/a",
                     "https://p3-novel.byteimg.com/a#fragment", "https://[::1]/a", "file:///a",
                     "https://p3-novel.byteimg.com/a b", "https://p3-novel.byteimg.com\\@example.org/a"]:
            self.assertFalse(source._allowed(addr, "image"), addr)
        for sid in [S + "/", S + "\n", "0" * 19, "９" * 19, "../file", ""]:
            with self.assertRaisesRegex(source.SourceError, "bad_id"):
                self.source.detail(sid)
        with self.assertRaisesRegex(source.SourceError, "not_found"):
            self.source.resolve(S)
        self.fetch.assert_not_called()

    def test_cover_keeps_metadata_on_server(self):
        self.fetch.side_effect = [ranking(1), b"\xff\xd8\xffimage", b"<html></html>"]
        self.source.home("hot", limit=1)
        self.assertEqual(self.source.cover(S), b"\xff\xd8\xffimage")
        self.assertEqual(self.fetch.call_args.args, (COVER, "image"))
        with self.assertRaisesRegex(source.SourceError, "bad_image"):
            self.source.cover(S)

    def test_redirect_cannot_swap_episode_or_contact_another_origin(self):
        url = source.SITE + "/video/public/" + V + "/360p.mp4"
        for target in ("https://example.org/a.mp4", "http://127.0.0.1/", "https://[invalid",
                       "/video/public/v1_second/360p.mp4"):
            with patch.object(source, "build_opener") as make:
                fake = make.return_value
                fake.open.side_effect = HTTPError(url, 302, "redirect", {"Location":target}, io.BytesIO())
                with self.assertRaisesRegex(source.SourceError, "bad_url"):
                    with source._open(url, "preview"):
                        self.fail("unexpected redirect")
                self.assertEqual(fake.open.call_count, 1)
                headers = dict(fake.open.call_args.args[0].header_items())
                self.assertNotIn("Authorization", headers)
                self.assertNotIn("Cookie", headers)

    def test_video_edge_is_a_single_origin_bound_handoff(self):
        url = "https://v11-hgweb.qznovelvod.com/episode.mp4?sig=abc"
        edge = "https://" + "a"*32 + ".v.smtcdns.com/episode.mp4?sig=abc"
        self.assertFalse(source._allowed(edge,"stream"))
        self.assertTrue(source._media_edge(url,edge))
        for target in (edge.replace("https:", "http:"), edge.replace(".com/",".com.invalid/"),
                       edge.replace("episode", "different"), edge.replace("abc", "def"),
                       edge.replace("https://","https://user@"), edge + "#frag",
                       edge.replace(".com/",".com:8443/"),edge.replace("a"*32,"host")):
            self.assertFalse(source._media_edge(url,target))
        self.assertFalse(source._media_edge(url.replace("v11-hgweb","other"),edge))
        def redirect(u):
            return HTTPError(u,302,"redirect",{"Location":edge},io.BytesIO())
        with patch.object(source,"build_opener") as make:
            opener=make.return_value
            reply=io.BytesIO(MP4)
            reply.getcode=lambda:200
            opener.open.side_effect=[redirect(url),reply]
            with source._open(url,"stream") as (r,_):
                self.assertEqual(r.read(),MP4)
            self.assertEqual(opener.open.call_count,2)
            req=opener.open.call_args.args[0]
            self.assertEqual(req.full_url,edge)
            self.assertFalse(req.has_header("Cookie") or req.has_header("Authorization"))
            opener.open.reset_mock()
            opener.open.side_effect=[redirect(url),redirect(edge)]
            with self.assertRaisesRegex(source.SourceError,"bad_url"):
                with source._open(url,"stream"):
                    self.fail("a second redirect must not be followed")
            self.assertEqual(opener.open.call_count,2)

    def test_cancelled_before_http_does_not_start_transfer(self):
        event = threading.Event()
        event.set()
        with patch.object(source, "build_opener") as make:
            with self.assertRaisesRegex(source.SourceError, "cancelled"):
                with source._open(COVER, "image", event):
                    self.fail("unexpected request")
            make.return_value.open.assert_not_called()

    def test_preview_atomic_copy_and_reject_truncation(self):
        first = self.source.detail(S)["episodes"][0]["id"]
        content = io.BytesIO(MP4)
        content.headers = Message()
        content.headers["Content-Type"] = "video/mp4"
        content.headers["Content-Length"] = str(len(MP4))

        @contextmanager
        def fake(*args):
            content.seek(0)
            yield content, time.monotonic()+3
        with tempfile.TemporaryDirectory() as tmp, patch.object(source, "_open", fake):
            path = Path(tmp) / "clip.mp4"
            self.source.download(first, path)
            self.assertEqual(path.read_bytes(), MP4)
            content.headers.replace_header("Content-Length", str(len(MP4)+100))
            with self.assertRaisesRegex(source.SourceError, "read_failed"):
                self.source.download(first, path)
            self.assertEqual(path.read_bytes(), MP4)
            self.assertEqual(list(Path(tmp).iterdir()), [path])
            content.headers.replace_header("Content-Length", "10000000000")
            with self.assertRaisesRegex(source.SourceError, "too_large"):
                self.source.download(first, path)


class LocalSourceTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.sid = self.root / S
        self.sid.mkdir()
        (self.sid / "series.json").write_text('{"title":"旅途","author":"纪录","total":8}', "utf8")
        (self.sid / "cover.jpg").write_bytes(b"\xff\xd8\xfftest")
        for n in (1, 3, 5):
            (self.sid / f"{n}.mp4").write_bytes(MP4)
        self.s = source.Source(self.root)
        verifier = patch.object(source, "_fetch", side_effect=AssertionError("network unexpected"))
        verifier.start()
        self.addCleanup(verifier.stop)

    def test_owner_library(self):
        row, = self.s.home("local")
        self.assertEqual((row["title"], row["author"], row["total"]), ("旅途", "纪录", 8))
        self.assertEqual(self.s.cover(S), b"\xff\xd8\xfftest")
        items = self.s.detail(S)["episodes"]
        self.assertEqual([x["number"] for x in items], [1,3,5])
        self.assertTrue(all(x["playable"] and not x["preview"] and not x["vid"] for x in items))
        self.assertEqual(len(set(x["id"] for x in items)), 3)
        out = self.root / "out.mp4"
        self.s.download(items[0]["id"], out)
        self.assertEqual(out.read_bytes(), MP4)

    def test_stable_ids_and_atomic_replace_with_preserved_mtime(self):
        before = self.s.detail(S)["episodes"]
        eid = before[0]["id"]
        self.assertEqual(before, self.s.detail(S)["episodes"])
        self.assertEqual(before, source.Source(self.root).detail(S)["episodes"])
        for row in before:
            self.assertRegex(row["id"], source.SID)
            self.assertLess(int(row["id"]), 2**63)
        track = self.sid / "1.mp4"
        stamp = track.stat().st_mtime_ns
        replacement = self.sid / "next.tmp"
        replacement.write_bytes(MP4[:-1]+b"\x01")
        os.utime(replacement, ns=(stamp,stamp))
        os.replace(replacement, track)
        self.assertEqual(track.stat().st_mtime_ns, stamp)
        after = self.s.detail(S)["episodes"]
        self.assertNotEqual(eid, after[0]["id"])
        self.assertEqual(before[1:], after[1:])
        out = self.root / "out.mp4"
        with self.assertRaisesRegex(source.SourceError, "not_found"):
            self.s.download(eid, out)
        self.assertFalse(out.exists())
        self.s.download(after[0]["id"], out)
        self.assertEqual(out.read_bytes(), MP4[:-1]+b"\x01")

    def test_replacement_after_resolve_never_publishes_new_bytes_as_old(self):
        track = self.sid / "1.mp4"
        eid = self.s.detail(S)["episodes"][0]["id"]
        original = self.s.resolve

        def swap(key):
            selected = original(key)
            track.write_bytes(MP4 + b"changed")
            return selected

        out = self.root / "out.mp4"
        with patch.object(self.s, "resolve", side_effect=swap):
            with self.assertRaisesRegex(source.SourceError, "not_found"):
                self.s.download(eid, out)
        self.assertFalse(out.exists())
        self.assertFalse(list(self.root.glob(".hg-*")))
        self.assertNotEqual(self.s.detail(S)["episodes"][0]["id"], eid)

    def test_in_place_edit_during_copy_does_not_replace_previous_output(self):
        track = self.sid / "1.mp4"
        eid = self.s.detail(S)["episodes"][0]["id"]
        original = source._blocks

        def rewrite(*args):
            yield from original(*args)
            track.write_bytes(MP4 + b"appended")

        out = self.root / "out.mp4"
        out.write_bytes(b"previous")
        with patch.object(source, "_blocks", side_effect=rewrite):
            with self.assertRaisesRegex(source.SourceError, "not_found"):
                self.s.download(eid, out)
        self.assertEqual(out.read_bytes(), b"previous")
        self.assertFalse(list(self.root.glob(".hg-*")))

    def test_cancel_and_missing_file(self):
        eid = self.s.detail(S)["episodes"][0]["id"]
        out = self.root / "out.mp4"
        cancelled = threading.Event()
        cancelled.set()
        with self.assertRaisesRegex(source.SourceError, "cancelled"):
            self.s.download(eid, out, cancelled)
        self.assertFalse(out.exists())
        self.assertFalse(list(self.root.glob(".hg-*")))
        (self.sid / "1.mp4").unlink()
        with self.assertRaisesRegex(source.SourceError, "not_found"):
            self.s.download(eid, out)

    def test_corrupt_file_never_replaces_existing(self):
        (self.sid / "3.mp4").write_bytes(b"<!doctype html>Unavailable")
        out = self.root / "out.mp4"
        out.write_bytes(MP4)
        with self.assertRaisesRegex(source.SourceError, "bad_video"):
            self.s.download(self.s.detail(S)["episodes"][1]["id"], out)
        self.assertEqual(out.read_bytes(), MP4)
        (self.sid / "series.json").write_text("[]", "utf8")
        self.assertEqual(self.s.home("local"), [])
        with self.assertRaisesRegex(source.SourceError, "bad_library"):
            self.s.detail(S)


if __name__ == "__main__":
    unittest.main()
