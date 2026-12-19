'use strict';
// Run one user-selected, free episode in the stock local player. No listener,
// browser, login profile, user cookies or raw playback URLs on the control pipe.
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const https = require('node:https');
const {createRequire} = require('node:module');

const SHA = '82a9a251efd799def65d29af18b2f31c7ed136009859e007bcb6c56534ed511e';
const ID = /^[1-9][0-9]{18}$/;
const MAX = 24 * 1024 * 1024;
const ok = (value, reason = 'unavailable') => { if (!value) throw new Failure(reason); };
class Failure extends Error {}
const record = v => !!v && typeof v === 'object' && !Array.isArray(v);
const id = v => typeof v === 'string' && ID.test(v);
const integer = (v, a, b) => Number.isSafeInteger(v) && v >= a && v <= b;
const hash = bytes => crypto.createHash('sha256').update(bytes).digest('hex');
const own = (o,k) => Object.prototype.hasOwnProperty.call(o,k);
// Only these aggregate diagnostics cross the process boundary. Never forward
// exception messages, headers, request bodies or addresses from the player.
let stage='setup', httpStatus=0, detail='none';
function guestState(work) {
  const dir = path.dirname(work);
  ok(path.basename(work).startsWith('select-') && fs.realpathSync(dir)===dir);
  const guest=path.join(dir,'guest');
  fs.mkdirSync(guest,{recursive:true,mode:0o700});
  const keys=path.join(guest,'server','config','apikeys.json');
  for (const name of [guest,path.join(guest,'server'),path.dirname(keys),keys]) {
    let st;
    try { st=fs.lstatSync(name); } catch(e) { if(e.code==='ENOENT') break; throw e; }
    ok(fs.realpathSync(name)===name &&
       (name===keys ? st.isFile() && st.nlink===1 && st.size<4096 : st.isDirectory()));
    if (process.platform!=='win32') ok(st.uid===process.getuid() && (st.mode & 0o077)===0);
    if (name===keys) {
      const data=JSON.parse(fs.readFileSync(keys,'utf8'));
      ok(record(data) && Object.keys(data).length===2 && Array.isArray(data.keys) && !data.keys.length &&
         typeof data.device_id==='string' && /^[0-9]{10,20}$/.test(data.device_id),'restricted');
    }
  }
  return guest;
}
function validate(q) {
  ok(record(q) && Object.keys(q).length === 3 && id(q.series_id) &&
    id(q.episode_id) && integer(q.number,1,4096),'bad_id');
}
function verify(dir) {
  ok(typeof dir === 'string' && path.isAbsolute(dir) && Number(process.versions.node.split('.')[0]) >= 18);
  const root = fs.realpathSync(dir);
  ok(root === dir && fs.lstatSync(root).isDirectory());
  const files = JSON.parse(fs.readFileSync(path.join(__dirname,'watch_player.lock.json'),'utf8'));
  ok(Object.keys(files).length === 30 && hash(JSON.stringify(files,Object.keys(files).sort())) === SHA);
  const allow = new Set();
  for (const [name,sha] of Object.entries(files)) {
    const f = path.join(root,name);
    const st = fs.lstatSync(f);
    ok(st.isFile() && st.nlink === 1 && st.size < 1024*1024 && fs.realpathSync(f) === f);
    const bytes = fs.readFileSync(f);
    ok(hash(bytes) === sha);
    for (let cur = f; cur !== root; cur = path.dirname(cur)) allow.add(cur);
    if (name.endsWith('.js')) {
      const local = createRequire(f);
      for (const [,dep] of bytes.toString('utf8').matchAll(/require\(['"](\.[^'"]+)['"]\)/g)) {
        const target = local.resolve(dep);
        ok(own(files,path.relative(root,target).split(path.sep).join('/')));
      }
    }
  }
  for (const folder of [root,...allow]) {
    if (!fs.lstatSync(folder).isDirectory()) continue;
    for (const name of fs.readdirSync(folder)) ok(allow.has(path.join(folder,name)));
  }
  return root;
}
// Node 18 rounds unquoted series IDs. Preserve exact integer tokens, ignoring quoted text.
function lossless(raw) {
  return raw.replace(/("series_id"\s*:\s*)([1-9]\d{18})(?=\s*[,}])|"(?:[^"\\]|\\.)*"/g,
    (text,prefix,num)=>prefix ? prefix+'"'+num+'"' : text);
}
function confirm(q, body) {
  validate(q);
  const x = JSON.parse(lossless(body));
  ok([0,'0'].includes(x?.code),'restricted');
  const entry = x?.data?.[q.series_id], d = entry?.video_data;
  ok(record(d) && d.series_id === q.series_id && (!entry.series_id || entry.series_id === q.series_id));
  const rows = d.video_list;
  ok(Array.isArray(rows) && rows.length > 0 && rows.length <= 4096);
  const ids = new Set(), numbers = new Set();
  let which;
  for (const row of rows) {
    ok(record(row) && id(row.vid) && !ids.has(row.vid) &&
      (row.series_id == null || row.series_id === '' || row.series_id === q.series_id) &&
      /^[1-9]\d{0,3}$/.test(String(row.vid_index)) && +row.vid_index <= 4096 &&
      !numbers.has(+row.vid_index));
    ids.add(row.vid); numbers.add(+row.vid_index);
    if (+row.vid_index === q.number) which = row;
  }
  ok(which && which.vid === q.episode_id);
  // An explicit free catalogue and a playable episode are both necessary.
  // Missing/unknown rights, payment, verification and age gates fail closed.
  const free = [d.pay_info?.pay_type,d.pay_type].filter(v=>v!=null);
  ok(free.length > 0 && free.every(v=>v===0) && which.disable_play === false,'restricted');
  for (const row of [d,which]) {
    for (const field of ['need_pay','pay_required','is_locked','need_login','age_gate','disable_play','vip_only','is_paid_only']) {
      ok(row[field]==null || row[field]===0 || row[field]===false,'restricted');
    }
    for (const v of [row.pay_type,row.pay_info?.pay_type]) ok(v==null || v===0,'restricted');
  }
  const seconds = Number(which.duration);
  ok(integer(seconds,1,600));
  return seconds;
}

function checkUrl(url) {
  ok(typeof url==='string' && url.length<=8192 && /^https:\/\/[^/@?#]+\/[^\x00-\x20\x7f\\#]*$/.test(url) &&
     !/[\x00-\x20\x7f\\]/.test(url),'restricted');
  const u = new URL(url);
  ok(u.protocol === 'https:' && !u.port && !u.username && !u.password && !u.hash,'restricted');
  return u;
}
// The watch renders at most 384x256 (or 256x426). The stock desktop
// preset selects the largest rendition. Request the smallest >= 360p
// instead, without changing codec support or source eligibility.
function watchQuality(source,expected) {
  const fetch=source.fetch;
  source.fetch=(vid,quality,options)=>{
    ok(String(vid)===expected);
    return fetch.call(source,vid,quality==='best'?'360p':quality,options);
  };
}
const cdn = host => /^(?:[a-z0-9][a-z0-9-]{0,62}\.)+(?:qznovelvod|fqnovelvod|douyinvod)\.com$/.test(host);
const edge = host => /^[a-f0-9]{32}\.v\.smtcdns\.com$/.test(host);
const redirect = status => [301,302,303,307,308].includes(status);
// This dispatcher prepends the original host and reorders the signed query.
// Compare every original name/value pair, keeping duplicates significant.
function dispatchedAsset(src,dst) {
  if (!/^v\d{1,3}(?:-[a-z0-9]{1,30}){1,3}\.qznovelvod\.com$/.test(src.hostname) ||
      !/^[a-z0-9][a-z0-9-]{41}[a-z0-9]\.(?:bdcgslb|vegslb)\.com$/.test(dst.hostname) ||
      !src.search || src.pathname.length<2 ||
      dst.pathname!=='/'+src.hostname+src.pathname) return false;
  const params=new URLSearchParams(dst.search);
  const routing = dst.hostname.endsWith('.vegslb.com')?'real_host':'jump_ttl';
  for (const key of ['bdcdn_rkey',routing]) {
    if (src.searchParams.has(key) || params.getAll(key).length!==1) return false;
    const value=params.get(key);
    if (!value || value.length>512 || /[\x00-\x20\x7f]/.test(value)) return false;
    if (key==='jump_ttl' && !/^\d{1,12}$/.test(value)) return false;
    if (key==='real_host' && value!==Buffer.from(src.hostname).toString('base64')) return false;
    params.delete(key);
  }
  const pairs=q=>JSON.stringify([...q].map(p=>JSON.stringify(p)).sort());
  return pairs(params)===pairs(src.searchParams);
}
// One CDN handoff for the *same* signed object. Never follow a transfer to
// another path, protocol, query, arbitrary host or a second redirect.
function mediaEdge(src,location,status=302) {
  detail='redirect_invalid';
  let dst;
  try { dst=checkUrl(location); } catch { throw new Failure('unavailable'); }
  const prefix='https://'+dst.hostname;
  ok(location.slice(0,prefix.length).toLowerCase()===prefix &&
     location.slice(prefix.length)===dst.pathname+dst.search);
  if (status===302 && /\.(?:bdcgslb|vegslb)\.com$/.test(dst.hostname)) {
    detail='redirect_asset';
    ok(dispatchedAsset(src,dst));
    detail='dispatch';
    return dst;
  }
  detail='redirect_host';
  ok(cdn(src.hostname) && (cdn(dst.hostname) || edge(dst.hostname)));
  detail='redirect_asset';
  ok(src.hostname!==dst.hostname && src.search.length>1 &&
     src.pathname===dst.pathname && src.search===dst.search);
  detail='handoff';
  return dst;
}
// The stock HTTP utility concatenates responses before checking their size.
// Bound receipt while reading and keep all catalogue headers off the CDN.
function mediaGet(url,timeoutMs) {
  return new Promise((resolve,reject)=>{
    const request=https.get(url,{headers:{'user-agent':'Mozilla/5.0'},timeout:timeoutMs},res=>{
      const status=res.statusCode;
      if (status!==200) {
        resolve({status,headers:res.headers,body:Buffer.alloc(0)});
        res.destroy();
        return;
      }
      const declared=res.headers['content-length'];
      const abort=()=>{reject(new Failure('unavailable'));res.destroy();};
      if (declared!=null && (!/^\d+$/.test(declared) || +declared>MAX)) return abort();
      let size=0;
      const blocks=[];
      res.on('error',reject);
      res.on('data',chunk=>{
        size+=chunk.length;
        if (size>MAX) return abort();
        blocks.push(chunk);
      });
      res.on('end',()=>{
        if (!res.complete || (declared!=null && size!==+declared)) return abort();
        resolve({status,headers:res.headers,body:Buffer.concat(blocks,size)});
      });
    });
    request.on('timeout',()=>request.destroy(new Failure('retry')));
    request.on('error',reject);
  });
}
// This is an outbound allowlist. Do not make extra requests, follow arbitrary
// redirects or retry with another identity if the upstream refuses playback.
function guard(q,transport,receive=mediaGet) {
  const send = transport.send;
  let duration=0, phase=0, stopped=null;
  const fail = reason => { stopped = new Failure(reason); throw stopped; };
  const check = () => { if (stopped) throw stopped; };
  transport.send = async request => {
    check();
    try {
      const u=checkUrl(request.url);
      ok(!Object.keys(request.headers||{}).some(k=>/^(?:cookie|authorization|proxy-authorization)$/i.test(k)), 'restricted');
      if (phase===0) {
        ok(request.method==='POST' && u.hostname==='api5-normal-sinfonlinea.fqnovel.com' &&
            u.pathname==='/novel/player/multi_video_detail/v1' && JSON.parse(request.body.toString()).series_id===q.series_id);
      } else if (phase===1) {
        ok(duration && request.method==='POST' && u.hostname==='log5-applog-lf.fqnovel.com' &&
           u.pathname.includes('device_register'));
      } else if (phase===2) {
        ok(request.method==='POST' && u.hostname==='reading.snssdk.com' &&
           u.pathname==='/novel/player/video_model/v1/' && String(JSON.parse(request.body.toString()).video_id)===q.episode_id);
      } else if (phase===3) {
        ok(request.method==='GET' && cdn(u.hostname));
      } else fail('restricted');
      const current = phase++;
      stage=['catalogue','startup','availability','transfer'][current];
      httpStatus=0;
      let result;
      if (current===3) {
        result=await receive(u,13500);
        if (redirect(result.status)) {
          httpStatus=result.status;
          const target=mediaEdge(u,result.headers?.location,result.status);
          result=await receive(target,13500);
          httpStatus=result.status;
          if (redirect(result.status)) { detail='redirect_chain'; fail('unavailable'); }
        }
      } else {
        result=await send({...request,followRedirect:false,timeoutMs:6000});
        if (redirect(result.status)) { httpStatus=result.status; fail('restricted'); }
      }
      httpStatus=result.status;
      if ([401,403].includes(result.status)) fail('restricted');
      if (result.status===429) { detail='limited'; fail('retry'); }
      if (result.status>=500) { detail='server'; fail('retry'); }
      if (!result.body?.length) { detail='empty'; fail('retry'); }
      ok(result.status===200 && result.body.length <= (current===3 ? MAX : 8*1024*1024));
      if (current===0) duration=confirm(q,result.text());
      return result;
    } catch (e) { fail(e instanceof Failure ? e.message : 'retry'); }
  };
  return {check,duration:()=>duration,complete:()=>phase===4 && !stopped};
}
async function run(q,dir) {
  validate(q);
  const root=verify(dir),home=fs.realpathSync(process.cwd());
  ok(home===process.env.HOME && root!==home && !home.startsWith(root+path.sep) &&
     !root.startsWith(home+path.sep) && fs.readdirSync(home).length===0);
  if (process.platform!=='win32') {
    const st=fs.statSync(home);
    ok(st.uid===process.getuid() && (st.mode & 0o077)===0);
  }
  process.umask(0o077);
  process.env.HONGGUO_CONFIG=path.join(root,'server/config/config.json');
  process.env.HONGGUO_STREAM_CACHE=path.join(home,'cache');
  process.env.HONGGUO_DOWNLOAD_DIR=path.join(home,'selected');
  process.env.HONGGUO_DOWNLOAD_CONCURRENCY='1';
  // Reuse the stock application's own anonymous catalogue state. The
  // per-selection directory, media and cache stay disposable.
  const guest=guestState(home);
  process.chdir(guest);
  const load = part => require(path.join(root,'server/src',part+'.js'));
  const log=load('util/log');
  log.info=log.warn=log.error=()=>{};
  const network=guard(q,load('util/http'));
  watchQuality(load('service/app-source'),q.episode_id);
  const client=load('service/client'), stock=load('service/download');
  guestState(home);
  const {series_id:sid,number:n,episode_id:eid}=q;
  let listing;
  try { listing=await client.getEpisodes(sid); } finally { network.check(); }
  ok(network.duration() && listing?.meta?.series_id===sid &&
     listing.episodes?.find(item=>item.index===n)?.vid===eid);
  // Use the upstream player's own single-episode staging contract. The
  // browser-only /stream route does not support VVC output.
  const task=await stock.start(sid,n,n);
  ok(task.seriesId===sid && task.total===1 && !task.reused);
  while(task.status==='running') {
    network.check();
    await new Promise(resolve=>setTimeout(resolve,80));
  }
  network.check();
  ok(network.complete() && task.status==='done' && task.done===1 && task.failed.length===0 &&
    task.files.length===1 && task.files[0].index===n);
  const output=path.join(home,'selected');
  ok(path.dirname(task.dir)===output && fs.realpathSync(task.dir)===task.dir);
  const target = path.join(task.dir,'第'+n+'集.mp4');
  const stat=fs.lstatSync(target);
  ok(stat.isFile() && stat.nlink===1 && fs.realpathSync(target)===target &&
      stat.size===task.files[0].size && stat.size>8192 && stat.size<=MAX);
  fs.renameSync(target,path.join(home,'selected.mp4'));
  return {status:'ready',series_id:sid,episode_id:eid,number:n,seconds:network.duration(),bytes:stat.size};
}

async function main() {
  const [dir,mode,...extra]=process.argv.slice(2);
  ok(!extra.length);
  if (mode==='--self-test') { verify(dir); return {status:'ready',api:1}; }
  ok(!mode);
  const input=fs.readFileSync(0,'utf8');
  ok(input.length<=256);
  return run(JSON.parse(input),dir);
}
if (require.main===module) {
  process.stdout.write=process.stderr.write=()=>true;
  const finish=value=>{fs.writeSync(1,JSON.stringify(value)+'\n');process.exit(0);};
  const error=e=>finish({status:'error',error:e instanceof Failure ? e.message : 'unavailable',
                         stage,http_status:httpStatus,detail});
  process.on('uncaughtException',error);process.on('unhandledRejection',error);
  setTimeout(()=>finish({status:'error',error:'retry'}),26000).unref();
  main().then(finish,error);
} else module.exports={validate,confirm,guard,verify,lossless,run,watchQuality,guestState,mediaEdge,mediaGet};
