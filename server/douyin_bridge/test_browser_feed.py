"""Offline tests for the read-only feed adapter. No account or browser needed."""
import contextlib
import io
import json
from pathlib import Path
import shutil
import subprocess
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import browser_feed as feed


UID = "7708571677428356537"
WORK = feed.ORIGIN + "/video/" + UID


class BrowserFeedTests(unittest.TestCase):
    def guarded(self):
        context = Mock()
        page = context.new_page.return_value
        session = context.new_cdp_session.return_value
        page.url = feed.ORIGIN + "/hot"
        session.send.return_value = {"frameTree": {"frame": {"id": "main"}}}
        return context, page, session

    def test_list_targets_own_session_and_keeps_script_api_and_style_routes_native(self):
        context, page, session = self.guarded()
        def goto(*args, **kwargs):
            self.assertEqual(kwargs["wait_until"], "commit")
            self.assertEqual(session.on.call_args.args[0], "Fetch.requestPaused")
            paused = session.on.call_args.args[1]
            patterns = session.send.call_args.args[1]["patterns"]
            self.assertEqual({v["resourceType"] for v in patterns}, {"Document", "Media", "Image", "Font"})
            for kind in ("Document", "Media", "Image", "Font"):
                paused({"requestId": kind, "resourceType": kind, "frameId": "main",
                        "request": {"url": page.url}})
                response, params = session.send.call_args.args
                self.assertEqual(response, "Fetch.continueRequest" if kind=="Document" else "Fetch.failRequest")
                self.assertEqual(params["requestId"], kind)
            # An unrelated iframe isn't the requested main-frame navigation.
            paused({"requestId":"frame", "resourceType":"Document", "frameId":"iframe",
                    "request":{"url":"https://example.invalid/"}})
            session.send.assert_called_with("Fetch.continueRequest", {"requestId":"frame"})
        page.goto.side_effect = goto
        page.evaluate.side_effect = [{"status":"pending"},
                                     {"status":"ok","rows":[{"href":WORK,"author":"公开作者"}]}]
        self.assertEqual(feed.read_tab(context,"hot")[0]["id"],UID)
        page.wait_for_timeout.assert_called_once_with(120)
        context.new_cdp_session.assert_called_once_with(page)
        context.route.assert_not_called()
        page.route.assert_not_called()
        session.detach.assert_called_once_with()
        page.close.assert_called_once_with()

    def test_fast_path_rejects_redirects_even_if_dom_has_video(self):
        for request, code in [(feed.ORIGIN+"/verify","verification_required"),
                              (feed.ORIGIN+"/passport","login_required"),
                              (feed.ORIGIN+"/follow","unexpected_page"),
                              ("https://www.douyin.com.example.invalid/hot","unexpected_page")]:
            context,page,session=self.guarded()
            def snapshot(*_):
                session.on.call_args.args[1]({"requestId":"r","frameId":"main",
                    "resourceType":"Document","request":{"url":request}})
                session.send.assert_called_with("Fetch.failRequest",
                                                {"requestId":"r","errorReason":"BlockedByClient"})
                return {"status":"ok","rows":[{"href":WORK,"author":"公开作者"}]}
            page.evaluate.side_effect=snapshot
            with self.assertRaisesRegex(feed.FeedError,code):
                feed.read_tab(context,"hot")
            page.close.assert_called_once_with()
            session.detach.assert_called_once_with()

    def test_guard_fallback_blocks_heavy_assets_and_keeps_navigation_checks(self):
        context,page,session=self.guarded()
        session.send.side_effect=RuntimeError("unsupported")
        def goto(*args,**kwargs):
            for kind in ("image","media","font","stylesheet","script","xhr","fetch"):
                route=Mock()
                route.request.is_navigation_request.return_value=False
                route.request.resource_type=kind
                page.route.call_args.args[1](route)
                self.assertEqual(route.abort.called,kind in ("image","media","font"))
                self.assertNotEqual(route.abort.called,route.continue_.called)
            bad=Mock()
            bad.request.is_navigation_request.return_value=True
            bad.request.frame=page.main_frame
            bad.request.url="https://example.invalid/"
            page.route.call_args.args[1](bad)
            bad.abort.assert_called_once()
        page.goto.side_effect=goto
        with self.assertRaisesRegex(feed.FeedError,"unexpected_page"):
            feed.read_tab(context,"hot")
        page.evaluate.assert_not_called()
        page.close.assert_called_once_with()
        session.detach.assert_called_once_with()

    def test_broken_guard_never_navigates(self):
        context,page,session=self.guarded()
        session.send.side_effect=RuntimeError("unsupported")
        page.route.side_effect=RuntimeError("registration")
        with self.assertRaisesRegex(RuntimeError,"registration"):
            feed.read_tab(context,"hot")
        page.goto.assert_not_called()
        page.close.assert_called_once_with()

    def test_missing_author_grace_and_empty_page_respect_deadline(self):
        context,page,_=self.guarded()
        now=[1.0]
        page.wait_for_timeout.side_effect=lambda ms:now.__setitem__(0,now[0]+ms/1000)
        page.evaluate.return_value={"status":"ok","rows":[{"href":WORK}]}
        with patch.object(feed.time,"monotonic",side_effect=lambda:now[0]):
            self.assertEqual(feed.read_tab(context,"hot")[0]["id"],UID)
        self.assertLessEqual(now[0]-1,.36)

    def test_only_official_public_video_links_are_used(self):
        self.assertEqual(feed.work_id(WORK + "?from=share"), UID)
        self.assertEqual(feed.work_id(feed.ORIGIN + "/follow?modal_id=" + UID), UID)
        for url in (WORK.replace("https:", "http:"), WORK.replace(".com/", ".com.example/"),
                    WORK.replace("www.", "x@www."), WORK.replace(".com/", ".com:8443/"),
                    WORK + "0", WORK[:-1], WORK.replace("video", "note"), WORK + "/comments",
                    feed.ORIGIN + "/?modal_id=" + UID + "&modal_id=" + UID,
                    feed.ORIGIN + "/private?modal_id=" + UID, WORK + "\n", {}, None):
            with self.subTest(url=url):
                self.assertIsNone(feed.work_id(url))

    def test_output_metadata_deduplicated_and_bounded(self):
        rows = [{"href": WORK + "?tracking=unused", "other": "irrelevant", "author": "@作者"},
                {"href": WORK, "title": "示例\u202e\n 标题", "author": "不同作者"}]
        self.assertEqual(feed.visible_items(rows), [{"id": UID, "title": "示例 标题", "author": "作者"}])
        items = feed.visible_items([{"href": feed.ORIGIN + "/video/" + str(int(UID)+i),
                                     "title": "A"*300, "author": "B"*300} for i in range(50)])
        self.assertEqual(len(items), feed.LIMIT)
        self.assertEqual(len(items[0]["author"]), 40)
        self.assertEqual(len(items[0]["title"]), 120)

    def test_recommended_order_and_duplicate_unknown_duration(self):
        rows = [{"href": feed.ORIGIN + "/video/" + str(int(UID)+i), "seconds": seconds}
                for i, seconds in enumerate([None, 179, 180, 22, 7, None, 179.01])]
        rows.extend([{"href": rows[2]["href"]}, {"href": rows[5]["href"], "seconds": 241}])
        self.assertEqual([r["id"] for r in feed.visible_items(rows, "recommend")],
                         [str(int(UID)+i) for i in (4, 3, 1, 0)])
        self.assertEqual([r["id"] for r in feed.visible_items(rows, "search")],
                         [str(int(UID)+i) for i in (0, 1, 3, 4)])

    def test_recommend_scrolls_twice_when_all_loaded_clips_are_long(self):
        context = Mock()
        page = context.new_page.return_value
        page.url = feed.ORIGIN + "/"
        def screen(i, seconds):
            return {"status":"ok", "wheel":{"x":100, "y":90, "dy":720},
                    "rows":[{"href":feed.ORIGIN + "/video/" + str(int(UID)+i),
                             "seconds":seconds, "author":"作者"}]}
        page.evaluate.side_effect = [screen(i, 200) for i in range(3)]
        with self.assertRaisesRegex(feed.FeedError, "empty"):
            feed.read_tab(context, "recommend")
        self.assertEqual(page.mouse.wheel.call_count, 2)
        page.reset_mock()
        page.evaluate.side_effect = [screen(0, 200), screen(1, 21)]
        self.assertEqual(feed.read_tab(context, "recommend")[0]["id"], str(int(UID)+1))
        page.mouse.wheel.assert_called_once_with(0, 720)
        page.reset_mock()
        page.url = feed.ORIGIN + "/follow"
        page.evaluate.side_effect = [screen(0, 12), screen(1, 25), screen(1, None)]
        self.assertEqual([row["id"] for row in feed.read_tab(context, "following")],
                         [UID, str(int(UID)+1)])
        self.assertEqual(page.mouse.wheel.call_count, 2)

    def test_search_uses_the_exact_query_and_video_page(self):
        query = "猫咪 & 旅行"
        url = feed.tab_url("search", query)
        self.assertEqual(url, feed.ORIGIN + "/search/%E7%8C%AB%E5%92%AA%20%26%20%E6%97%85%E8%A1%8C?type=video")
        self.assertIsNone(feed.page_error(url, "search", query))
        self.assertEqual(feed.page_error(url, "search", "别的"), "unexpected_page")
        for bad in (None, "/", "..", "  ", "x\x00y", "a"*61):
            with self.assertRaisesRegex(feed.FeedError, "invalid_query"):
                feed.tab_url("search", bad)
        with self.assertRaisesRegex(feed.FeedError, "invalid_query"):
            feed.tab_url("following", query)
        self.assertEqual(feed.work_id(url + "&modal_id=" + UID), UID)

    def test_single_search_navigation_waits_for_nodes_then_checks_real_content(self):
        context, page, _ = self.guarded()
        query = "旅行 & 雪山"
        page.url = feed.tab_url("search",query,mixed=True)
        self.assertNotIn("?",page.url)
        page.evaluate.return_value = {"status":"ok","rows":[{"href":WORK,"author":"山"}]}
        self.assertEqual(feed.read_tab(context,"search",query=query)[0]["id"],UID)
        page.goto.assert_called_once_with(page.url,wait_until="commit",timeout=10000)
        page.wait_for_function.assert_called_once_with(feed.LIST_READY,arg="search",polling=120,timeout=4200)
        page.evaluate.assert_called_once_with(feed.READ_PAGE)

    def test_readiness_timeout_is_not_a_gate_bypass_or_a_second_request(self):
        context,page,_ = self.guarded()
        page.url=feed.tab_url("search","旅行",mixed=True)
        page.wait_for_function.side_effect=TimeoutError()
        page.evaluate.return_value={"status":"verification_required","rows":[{"href":WORK}]}
        with self.assertRaisesRegex(feed.FeedError,"verification_required"):
            feed.read_tab(context,"search",query="旅行")
        self.assertEqual(page.goto.call_count,1)
        page.close.assert_called_once_with()

    @unittest.skipUnless(shutil.which("node"),"Node is optional for the JS fixture")
    def test_visible_search_waterfall_requires_video_evidence(self):
        script = r"""
const read = """+feed.READ_PAGE+r""";
const ready = """+feed.LIST_READY+r""";
global.innerWidth=800;global.innerHeight=480;
global.getComputedStyle=()=>({display:'block',visibility:'visible',opacity:'1'});
function row(n,s='00:24\n山海\n@旅行者',y=5,hidden=false){
 return {id:'waterfall_item_'+(1000000000000000000n+BigInt(n)),innerText:s,
 closest:(q)=>hidden&&q.includes('dialog')?{}:null,querySelectorAll:()=>[],
 getBoundingClientRect:()=>({width:135,height:94,left:1,top:y,right:136,bottom:y+94})}
}
const cards=[row(1),row(2,'图文\n@旅行者'),row(3,'00:44\n直播中\n@旅行者'),
 row(4,'00:41\n广告\n@旅人'),row(5,undefined,820),row(6,undefined,5,true),
 row(7,'00:11\n无作者'), {...row(8),id:'waterfall_item_123'},row(9,'02:12\n湖光\n@山')];
global.document={body:{innerText:''},title:'',baseURI:'https://www.douyin.com/search/test',readyState:'interactive',
  querySelector:s=>s.includes('waterfall')?cards[0]:null,querySelectorAll:s=>s.includes('waterfall')?cards:[]};
const result=read(),seen=ready('search');
document.baseURI='https://www.douyin.com/hot';const unrelated=read();
document.baseURI='https://www.douyin.com/search/test';document.body.innerText='请完成验证';const gate=read();
document.readyState='loading';const pending=ready('search');
console.log(JSON.stringify([result,seen,unrelated,gate,pending]));
"""
        result=subprocess.run(["node","-"],input=script.encode(),capture_output=True,check=True,timeout=8)
        data,seen,unrelated,gate,pending=json.loads(result.stdout)
        self.assertTrue(seen)
        self.assertEqual([r["seconds"] for r in data["rows"]],[24,132])
        self.assertEqual([feed.work_id(r["href"]) for r in data["rows"]], [str(10**18+1),str(10**18+9)])
        self.assertEqual(unrelated["status"],"no_video_links")
        self.assertEqual(gate["status"],"verification_required")
        self.assertFalse(pending)

    def test_follows_only_the_requested_tab_and_closes_its_own_page(self):
        context, existing = Mock(), Mock()
        context.pages = [existing]
        page = context.new_page.return_value
        page.url = feed.ORIGIN + "/follow"
        page.evaluate.side_effect = [{"status": "no_video_links"},
                                     {"status": "ok", "rows": [{"href": WORK, "title": "样例"}]}]
        self.assertEqual(feed.read_tab(context, "following", timeout_ms=200)[0]["id"], UID)
        self.assertEqual(page.goto.call_args.args[0], feed.ORIGIN + "/follow")
        existing.close.assert_not_called()
        page.close.assert_called_once_with()
        page.url = feed.ORIGIN + "/jingxuan"
        with self.assertRaisesRegex(feed.FeedError, "unexpected_page"):
            feed.read_tab(context, "following")
        self.assertEqual(page.evaluate.call_count, 2)

    def test_blocked_or_empty_view_never_reports_cards_underneath(self):
        for state in ("empty", "verification_required", "login_required", "no_video_links"):
            context = Mock()
            page = context.new_page.return_value
            page.url = feed.ORIGIN + "/hot"
            page.evaluate.return_value = {"status": state, "rows": [] if state == "no_video_links"
                                          else [{"href": WORK}]}
            with self.assertRaisesRegex(feed.FeedError, state):
                feed.read_tab(context, "hot", timeout_ms=0)
            page.close.assert_called_once_with()

    def test_external_navigation_not_followed(self):
        context = Mock()
        page = context.new_page.return_value
        def navigate(*args, **kwargs):
            route = Mock()
            route.request.url = "https://example.com/"
            route.request.is_navigation_request.return_value = True
            route.request.frame = page.main_frame
            page.route.call_args.args[1](route)
            route.abort.assert_called_once_with()
            route.continue_.assert_not_called()
            raise RuntimeError("browser navigation aborted")
        page.goto.side_effect = navigate
        with self.assertRaisesRegex(feed.FeedError, "unexpected_page"):
            feed.read_tab(context, "recommend")
        page.evaluate.assert_not_called()
        page.close.assert_called_once_with()

    def test_cli_errors_do_not_include_upstream_or_browser_contents(self):
        for error, expected, status in ((RuntimeError("private debug text"), "browser_unavailable", 3),
                                        (feed.FeedError("login_required"), "login_required", 2)):
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err), \
                 patch.object(feed, "collect", side_effect=error):
                self.assertEqual(feed.main(["--tab", "recommend"]), status)
            self.assertEqual(json.loads(out.getvalue()), [])
            self.assertEqual(err.getvalue().strip(), expected)

    @unittest.skipUnless(shutil.which("node"), "Node is optional for the JS fixture")
    def test_javascript_accepts_displayed_anchors_only(self):
        code = r"""
const read = """ + feed.READ_PAGE + r""";
global.innerWidth=800; global.innerHeight=480;
global.getComputedStyle = e => ({display:'block',visibility:'visible',opacity:'1'});
const link = (href, top=5) => ({href, closest:()=>null, querySelectorAll:()=>[],
  getBoundingClientRect:()=>({width:100,height:32,top,bottom:top+32,left:4,right:104}),
  innerText:'0:15\n行走的光'});
const origin = 'https://www.douyin.com', id='7708571677428356537';
global.document={title:'抖音',baseURI:origin,body:{innerText:''},querySelectorAll:s=>s.startsWith('a[href') ? [
  link(origin+'/video/'+id+'?source=tracking'),
  link('https://example.org/video/'+id),link(origin+'/video/'+id,910),
  link(origin+'/follow?modal_id='+id+'&source=tracking')] : []};
const rows=read().rows;
const author={...link(''),innerText:'@作者'};
const player={...link(''),dataset:{},getAttribute:key=>key==='data-e2e-aweme-id'?id:null,
  querySelectorAll:s=>s.includes('feed-video-nickname')?[author]:[]};
const card={...link(''),dataset:{awemeId:id},getAttribute:()=>null,
    innerText:'0:19\n1.2万\n日出时分\n@旅人\n1小时前'};
document.querySelectorAll=s=>s.startsWith('[data-e2e-aweme-id]')?[player,card]:[];
const metadata=read().rows;
document.body.innerText='请完成验证';
console.log(JSON.stringify([rows,read().status,metadata]));
"""
        result = subprocess.run(["node", "-"], input=code.encode(), stdout=subprocess.PIPE,
                                check=True, timeout=8)
        rows, status, metadata = json.loads(result.stdout)
        self.assertEqual([row["href"] for row in rows], [WORK, feed.ORIGIN + "/follow?modal_id=" + UID])
        self.assertEqual(rows[0]["title"], "行走的光")
        self.assertEqual(status, "verification_required")
        self.assertEqual(metadata[0]["author"], "@作者")
        self.assertEqual(metadata[1], {"href": WORK, "title": "日出时分", "author": "@旅人", "seconds": 19})


if __name__ == "__main__":
    unittest.main()
