"""Owner-only Douyin lists from the self page of the paired browser.

The only navigation target is the site's own self page. Never return browser
credentials, arbitrary profile URLs, account IDs or unscoped page text.
"""
from __future__ import annotations

import hashlib
import re
import time

from browser_feed import (browser_slot, CDP_ENDPOINT, ORIGIN, FeedError, official,
                          clean_text, guarded_list, wait_for_list)
from catalog import MAX_MS

PAGE_SIZE = 12
PROFILE_GRACE = 3.0
SECTIONS = {"me": "post", "my_posts": "post", "my_likes": "like",
            "my_favorites": "favorite_collection", "my_history": "record"}
PATH = "/user/self"
WORK = re.compile(r"/(video|note)/([1-9][0-9]{18})/?")
COUNT = re.compile(r"[0-9]+(?:\.[0-9]+)?(?:万|亿|[wWkK])?\+?")


def _count(value):
    if type(value) not in (str, int):
        return ""
    text = str(value).replace(",", "").strip()
    return text if len(text) < 20 and COUNT.fullmatch(text) else ""


def _profile(profile):
    nick = clean_text(profile.get("nickname"), 36)
    key = clean_text(profile.get("identity"), 120)
    if not nick or not key:
        raise FeedError("profile_unavailable")
    public = {"nickname": nick, "signature": clean_text(profile.get("signature"), 100)}
    for k in ("following", "followers", "liked", "works"):
        public[k] = _count(profile.get(k))
    return public, hashlib.sha256(key.encode("utf8")).hexdigest()


def _rows(rows, own="", result=None):
    if result is None:
        result = {}
    for raw in rows if isinstance(rows, list) else ():
        url = official(raw.get("href")) if isinstance(raw, dict) else None
        match = url and WORK.fullmatch(url.path)
        if not match:
            continue
        category, uid = match.groups()
        sec = raw.get("seconds")
        ms = sec*1000 if type(sec) is int and 0 < sec <= 86_400 else 0
        playable = (category == "video" and not raw.get("restricted") and
                    (sec is None or (type(sec) is int and 0 <= sec*1000 <= MAX_MS)))
        if uid in result:
            prev = result[uid]
            prev["ms"] = max(prev["ms"], ms)
            prev["playable"] = prev["playable"] and playable
            continue
        result[uid] = {"id": uid, "title": clean_text(raw.get("title"), 112) or
                       ("图文作品" if category == "note" else "抖音作品"),
                       "author": own or clean_text(raw.get("author"), 36).lstrip("@"),
                       "ms":ms, "likes":_count(raw.get("likes")),
                       "playable":playable}
    return result


def _gate(url):
    site = official(url)
    if not site:
        return "unexpected_page"
    path = site.path.rstrip("/")
    if path == PATH:
        return None
    if path.startswith(("/passport","/login")):
        return "login_required"
    if path.startswith(("/captcha","/verify")):
        return "verification_required"
    return "unexpected_page"


# The tab panel referenced by aria-controls is an empty layout placeholder on
# some versions of the site. Match BOTH the active tab and its live list. Footer,
# navigation, hidden panels and unrelated recommendations are never candidates.
SNAPSHOT = r"""(section) => {
  if (!document.body || document.readyState === 'loading') return {pending:true};
  const vis = e => !!(e && e.offsetWidth && e.offsetHeight &&
      !e.closest('[hidden],[aria-hidden="true"],footer,aside,nav') &&
      getComputedStyle(e).visibility !== 'hidden');
  const q = (node, selector) => [...(node?.querySelectorAll(selector)||[])].find(vis);
  const body = (document.body?.innerText||'').slice(0,2200);
  const dialog = [...document.querySelectorAll('[role=dialog]')].filter(vis).map(e=>e.innerText).join(' ');
  const page = document.title+' '+dialog+' '+body.slice(0,480);
  if (/安全验证|验证码验证|请完成验证|拖动滑块|滑动验证|请进行验证/.test(page)) return {error:'verification_required'};
  if (/扫码登录抖音|手机号登录|请先登录|登录后即可查看|登录后查看个人/.test(page)) return {error:'login_required'};
  const detail=q(document,'[data-e2e="user-detail"]');
  const info=q(detail,'[data-e2e="user-info"]');
  const tab=q(detail,'[role=tab][id="semiTab'+section+'"]');
  if (!info || !tab) return {pending:true};
  const text=e=>(e?.innerText||'').trim();
  const number=e=>text(e).match(/[0-9][0-9,]*(?:\.[0-9]+)?(?:万|亿|[wWkK])?\+?/)?.[0]||'';
  const metric=k=>number(q(info,'[data-e2e="user-info-'+k+'"]'));
  const identity=text(info.querySelector('p')).match(/抖音号[：:]\s*([^\s]+)/)?.[1]||'';
  const nickname=text(q(info,'h1'));
  if (!identity || !nickname) return {pending:true};
  const signatureEl=q(info,'p + div span');
  const profile={identity,nickname,signature:text(signatureEl).slice(0,150),
     following:metric('follow'), followers:metric('fans'),liked:metric('like'),
     works:number(q(detail,'#semiTabpost'))};
  const active=tab.getAttribute('aria-selected')==='true';
  if(!active)return {active:false,profile};
  const lists=[...detail.querySelectorAll('[data-e2e="scroll-list"]')].filter(vis).filter(el=>{
    const inside=s=>!!el.closest('[data-e2e="'+s+'"]');
    const fav=inside('user-favorite-list'),posts=inside('user-post-list'),likes=inside('user-like-list');
    if(section==='favorite_collection')return fav;
    if(section==='post')return posts&&!fav&&!likes;
    if(section==='like')return likes&&!fav;
    return section==='record'&&!posts&&!fav&&!likes;
  });
  const empty=/暂无作品|还没有发布作品|暂时没有作品|还没有喜欢的作品|暂无喜欢|尚未收藏|还没有收藏|暂无收藏|暂无观看记录|暂无观看历史|暂无历史记录|暂无内容/.test(text(detail).slice(-400));
  const disabled=section==='record'&&/观看历史已关闭|已关闭观看历史|未开启观看历史/.test(text(detail).slice(0,600));
  if(lists.length!==1)return {active,profile,empty,disabled};
  const list=lists[0], rows=[];
  for(const a of list.querySelectorAll('li a[href]')){
    if(!vis(a)||a.closest('[role=dialog]'))continue;
    let u;try{u=new URL(a.href,location.href);}catch{continue;}
    if(u.origin!=='https://www.douyin.com'||u.username||u.password||!/^\/(video|note)\/[1-9]\d{18}\/?$/.test(u.pathname))continue;
    const lines=text(a).split('\n').map(t=>t.trim()).filter(Boolean);
    const title=text(q(a,'p'))||a.querySelector('img')?.alt||'';
    const author=lines.find(t=>/^@\S/.test(t))||'';
    const clock=lines.find(t=>/^\d{1,2}:\d\d(:\d\d)?$/.test(t));
    const seconds=clock?clock.split(':').reduce((s,n)=>60*s+Number(n),0):0;
    const likes=lines.find(t=>/^[\d.,]+[万亿wW]?\+?$/.test(t))||'';
    rows.push({href:u.origin+u.pathname,title:title.slice(0,200),author:author.slice(0,60),seconds,likes,
       restricted:lines.some(s=>/^(私密|仅自己可见|作品已删除|作品不可见|已失效|审核中)$/.test(s))});
    if(rows.length>=180)break;
  }
  return {active,profile,empty,disabled,rows,end:/没有更多了|已经到底了|暂时没有更多/.test(text(list.parentElement).slice(-80))};
}"""

SCROLL = r"""() => {
 const lists=[...document.querySelectorAll('[data-e2e="user-detail"] [data-e2e="scroll-list"]')].filter(e=>e.offsetHeight>0);
 if(lists.length!==1)return false;
 for(let e=lists[0].parentElement;e;e=e.parentElement){
   if(e.scrollHeight>e.clientHeight+8&&/auto|scroll/.test(getComputedStyle(e).overflowY)){
     e.scrollTop=Math.min(e.scrollHeight,e.scrollTop+Math.max(e.clientHeight,1000));
     return true;
   }
 }
 return false;
}"""


def read_self(context, tab, offset, budget=23):
    if (not isinstance(tab, str) or tab not in SECTIONS or type(offset) is not int or not 0 <= offset <= 120
            or offset % PAGE_SIZE or (tab == "me" and offset)):
        raise FeedError("invalid_query")
    section = SECTIONS[tab]
    end = time.monotonic()+budget
    url=ORIGIN+PATH+("?showTab="+section if section!="post" else "")
    with guarded_list(context,url,_gate,min(int(1000*budget),11500)) as (page,blocked):
        if not blocked and not _gate(page.url):
            wait_for_list(page,"me" if tab=="me" else "account",end)
        seen={}
        account=None
        profile={}
        last_growth=last_scroll=first_ready=0
        clicks=scrolls=0
        polls=0
        saw_profile=False
        while time.monotonic()<end:
            error=blocked[0] if blocked else _gate(page.url)
            if error:raise FeedError(error)
            snap=page.evaluate(SNAPSHOT,section)
            error=blocked[0] if blocked else _gate(page.url)
            if error:raise FeedError(error)
            if not isinstance(snap,dict):raise FeedError("unexpected_page")
            if snap.get("error"):raise FeedError(snap["error"])
            now=time.monotonic()
            if not snap.get("profile"):
                page.wait_for_timeout(120 if polls<6 else 250)
                polls+=1
                continue
            current,identity=_profile(snap["profile"])
            saw_profile=True
            if account and account!=identity:raise FeedError("profile_unavailable")
            account=identity
            first_ready=first_ready or now
            # Douyin hydrates the three counters in a later render. Keep good
            # fields across intermediate skeletons of this *same* account.
            profile.update((k,v) for k,v in current.items() if v or k not in profile)
            hydrated=(all(profile[k] for k in ("works","followers","following","liked"))
                      or now-first_ready >= PROFILE_GRACE or now > end-1.2)
            base=dict(profile=profile,account_key=identity,offset=offset,items=[],more=False)
            if tab=="me":
                if hydrated:return base
            elif not snap.get("active"):
                if clicks<2 and now-first_ready>.50+clicks*1.5:
                    page.locator('#semiTab'+section+':visible').first.click(timeout=1800)
                    clicks+=1
            else:
                if snap.get("disabled"):raise FeedError("history_disabled")
                before=len(seen)
                _rows(snap.get("rows"),profile["nickname"] if tab=="my_posts" else "",seen)
                if len(seen)!=before:last_growth=now
                empty=snap.get("empty") or (tab=="my_posts" and profile["works"]=="0")
                if not seen and empty and hydrated and now-first_ready>.65:return base
                if seen:
                    # Wait for a real extra row before advertising a next page.
                    # Once the final partial list has settled, stop polling
                    # immediately if its public work count confirms the end.
                    complete=(tab=="my_posts" and profile["works"].isdigit()
                              and len(seen)==int(profile["works"]) and now-last_growth>.32)
                    if (len(seen)>offset+PAGE_SIZE or snap.get("end") or complete or now-last_growth>2.2 or
                            now>end-1.2 or scrolls>=16):
                        if hydrated:
                            rows=list(seen.values())
                            base.update(items=rows[offset:offset+PAGE_SIZE],more=len(rows)>offset+PAGE_SIZE and offset<120)
                            return base
                    elif now-last_scroll>.40 and now-last_growth>.22:
                        page.evaluate(SCROLL)
                        scrolls+=1
                        last_scroll=now
            page.wait_for_timeout(210)
        raise FeedError("section_unavailable" if saw_profile else "profile_unavailable")


def collect_account(tab,offset=0):
    if not isinstance(tab,str) or tab not in SECTIONS:raise FeedError("invalid_query")
    from playwright.sync_api import sync_playwright,TimeoutError as BrowserTimeout
    try:
        with browser_slot(),sync_playwright() as pw:
            browser=pw.chromium.connect_over_cdp(CDP_ENDPOINT,timeout=4000)
            if len(browser.contexts)!=1:raise FeedError("browser_unavailable")
            return read_self(browser.contexts[0],tab,offset)
    except BrowserTimeout:
        raise FeedError("browser_timeout") from None
