'use strict';
// Read-only catalogue/search adapter for sunnysky123/hongguo-web v1.4.1,
// 0a6f58d7169a66f4381145c3ee27bcb2b944dc68. One process per JSON request.
// The caller serializes invocations for one persistent private HOME.
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const {createRequire} = require('node:module');
const vm = require('node:vm');

const FILES = {
  'LICENSE': 'de56096a239ba62f45642f1a45fb228b8725312070c7f708aa5f737768e44e5d',
  'package.json': 'a96618550f8122707ebb8c369a47408edfb068d3750a0d11aaffc86bf6b09641',
  'server/config/config.json': '3a8d02e759f9e96b56314a96fa0c5dab8731911f4e77922fbd803ef248e440ff',
  'server/src/core/device.js': '19fcc1db0cb4ac79230eabdae3845e41101a9f65cd097e51d22a07b4756443cc',
  'server/src/core/keystore.js': '4885a0866074ddf3c2b8a2682ba6e4a4745efe7b34430b80efa7c1e2a20b3ac3',
  'server/src/core/pure-sign.js': '4326b59cc7ecc33e46714b290674b870c75d1b40eab0ab9774b6f941babd21d9',
  'server/src/core/safeguards.js': 'fdeddf8fb03556828f8f2a27f4307f73ee747c0c44d0d665efd1f91f02b0d0b8',
  'server/src/core/thl-sign.js': '6b71fc626a28dec2f88f9601659e4bf163c21219166317eac481facd498d512a',
  'server/src/service/client.js': '0fce0d0e600ab7eaf70f947259f50735f96246c0e64eb17345ea1de69b605825',
  'server/src/util/common.js': '71568f04ea6889ed672eb2d255427e2974fe9cdd033de70f07d1946b95dacb33',
  'server/src/util/config.js': '8b29dbc12c4f1896c041c038d827e46d9fa8d836220370fb8950e11b48b45802',
  'server/src/util/crypto.js': '1883a3c96dbbf732fbc76a7e3695bca17d93e3bb3d5e6ad23b87bd4bc1def893',
  'server/src/util/http.js': '563717b5d0f5ec281b8f2e1b260d1dd62b1b8e2832ebfc9ea189c1a799d1ae61',
  'server/src/util/json.js': 'ca1794f1110083510200000ab67ac1634aa8a1d48fda3198d582882c8a40c977',
  'server/src/util/log.js': '2448a7558e71e217733b10b383af322ac6e34d153dda01fc0b2ab674afef4a5f',
  'server/src/util/season.js': '98adf1791c986648622ab315b53fb6b2e6841d43f0e28c18358edfaa5c7809ea',
};
const ID = /^[1-9][0-9]{18}$/;
const HOST = 'api5-normal-sinfonlinea.fqnovel.com';
const MAX = 4096;
const isID = value => typeof value === 'string' && ID.test(value);
const integer = (n, low, high) => Number.isSafeInteger(n) && n >= low && n <= high;
const record = obj => obj !== null && typeof obj === 'object' && !Array.isArray(obj);
const clean = (value, limit) => {
  if (typeof value !== 'string' || /(?:https?:\/\/|bearer\s+|(?:cookie|token|password)\s*[:=])/i.test(value)) return '';
  return Array.from(value.replace(/[\x00-\x1f\x7f-\x9f\u202a-\u202e\u2066-\u2069\ud800-\udfff]/gu, ' ')
    .replace(/\s+/gu, ' ').trim()).slice(0, limit).join('');
};
function coverURL(value) {
  if (typeof value !== 'string' || value.length > 2048 || /[\x00-\x20\x7f\\#]/.test(value)) return '';
  try {
    const u = new URL(value);
    if (u.protocol !== 'https:' || u.port || u.username || u.password ||
        !/^p[0-9]{1,3}-(?:novel(?:-sign|-seo)?\.byteimg\.com|reading-sign\.fqnovelpic\.com)$/.test(u.hostname) ||
        /\.(?:mp4|m3u8|mpd|webm|mov)(?:$|\/)/i.test(decodeURIComponent(u.pathname))) return '';
    for (const [name, param] of u.searchParams) {
      if (/token|cookie|password|authorization|session|secret|^key$/i.test(name) || /https?:\/\/|video[\/_]/i.test(param)) return '';
    }
    return value;
  } catch { return ''; }
}

class Failure extends Error {}
function check(ok, code = 'unavailable') {
  if (!ok) throw new Failure(code);
}
function errorReply(e) {
  let error = 'unavailable';
  if (e instanceof Failure) error = e.message;
  else if (['AuthExpiredError','RiskControlError'].includes(e?.name)) error = 'restricted';
  else if (e?.name === 'UpstreamResponseError' || /^(?:ETIMEDOUT|EAI_AGAIN|ECONNRESET|ECONNREFUSED|ENETUNREACH|ENOTFOUND|EPIPE)$/.test(e?.code)) error = 'retry';
  return {status:'error',error};
}
function validate(q) {
  check(record(q), 'bad_id');
  if (q.op === 'catalogue') {
    check(isID(q.series_id) && Object.keys(q).length === 2, 'bad_id');
  } else {
    check(q.op === 'search' && Object.keys(q).length === 4 &&
      typeof q.query === 'string' && q.query.trim() && Array.from(q.query).length <= 48 &&
      !/[\x00-\x1f\x7f-\x9f\ud800-\udfff]/u.test(q.query) &&
      integer(q.offset, 0, MAX) && integer(q.limit, 1, 40), 'bad_id');
  }
}

function catalogue(sid, result) {
  const meta = result?.meta, rows = result?.episodes;
  check(isID(sid) && meta?.series_id === sid && Array.isArray(rows) &&
    integer(rows.length, 1, MAX) && integer(meta.episode_cnt, 1, MAX));
  const ids = new Set(), numbers = new Set();
  const items = rows.map(row => {
    check(record(row) && isID(row.vid) && !ids.has(row.vid) &&
      integer(row.index, 1, meta.episode_cnt) && !numbers.has(row.index) &&
      (!Object.hasOwn(row, 'series_id') || row.series_id === sid));
    ids.add(row.vid);
    numbers.add(row.index);
    return {number:row.index, episode_id:row.vid,
      duration_ms:integer(row.duration, 1, 2147483) ? 1000 * row.duration : 0};
  }).sort((a,b) => a.number-b.number);
  const title = clean(meta.title, 84);
  check(title && title !== sid);
  return {status:'ready', series_id:sid, title, total:meta.episode_cnt, items};
}

function search(result, limit) {
  check(Array.isArray(result?.items));
  const items = [], ids = new Set();
  for (const row of result.items) {
    if (!isID(row?.series_id) || ids.has(row.series_id)) continue;
    const title = clean(row.title, 84);
    if (!title) continue;
    ids.add(row.series_id);
    items.push({id:row.series_id, title, author:clean(row.copyright, 64),
      intro:clean(row.abstract, 240), total:integer(row.episode_cnt, 1, MAX) ? row.episode_cnt : 0,
      cover:coverURL(row.cover)});
    if (items.length === limit) break;
  }
  return {status:'ready', items};
}

// Check the entire dependency closure, including extensionless resolution,
// before loading any module. --self-test does not initialize a guest profile.
function verify(root) {
  check(typeof root === 'string' && path.isAbsolute(root) && Number(process.versions.node.split('.')[0]) >= 18);
  const dir = fs.realpathSync(root);
  for (const [rel, expected] of Object.entries(FILES)) {
    const file = path.join(dir, rel);
    check(fs.realpathSync(file) === file && fs.lstatSync(file).isFile());
    const data = fs.readFileSync(file);
    check(crypto.createHash('sha256').update(data).digest('hex') === expected);
    if (!rel.endsWith('.js')) continue;
    const local = createRequire(file), src = data.toString('utf8');
    new vm.Script('(function(exports,require,module,__filename,__dirname){\n' + src + '\n})');
    for (const [,dep] of src.matchAll(/require\(['"](\.[^'"]+)['"]\)/g)) {
      const target = local.resolve(dep);
      check(target === path.resolve(path.dirname(file), dep + '.js') &&
        Object.hasOwn(FILES, path.relative(dir, target).split(path.sep).join('/')));
    }
  }
  return dir;
}

function stateFile(dir) {
  const home = fs.realpathSync(process.cwd());
  check(process.env.HOME && fs.realpathSync(process.env.HOME) === home &&
    home !== dir && !home.startsWith(dir+path.sep) && !dir.startsWith(home+path.sep));
  const state = path.join(home, 'server', 'config', 'apikeys.json');
  for (const p of [home, path.join(home,'server'), path.dirname(state), state]) {
    let st;
    try { st = fs.lstatSync(p); } catch (err) { if (err.code === 'ENOENT') break; throw err; }
    check(p === state ? st.isFile() && st.nlink === 1 && st.size <= 4096 : st.isDirectory());
    if (process.platform !== 'win32') check(st.uid === process.getuid() && (st.mode & 0o077) === 0);
  }
  // Never fall back to a different profile when the persistent file is broken.
  if (fs.existsSync(state)) checkGuest(state);
  return state;
}
function checkGuest(file) {
  const data = JSON.parse(fs.readFileSync(file,'utf8'));
  check(record(data) && Object.keys(data).length === 2 && Array.isArray(data.keys) && data.keys.length === 0 &&
    typeof data.device_id === 'string' && /^[0-9]{10,20}$/.test(data.device_id));
}

// The detail envelope carries an unquoted 64-bit series_id, while its
// dictionary key and individual episode rows use strings. Preserve the
// original decimal token *before* JSON.parse on Node 18. Consume complete
// strings too, so text that looks like a field inside a title is untouched.
function losslessSeries(text) {
  return text.replace(/("series_id"\s*:\s*)([1-9]\d{18})(?=\s*[,}])|"(?:[^"\\]|\\.)*"/g,
    (token, key, digits) => key ? key + '"' + digits + '"' : token);
}

// v1.4.1 can internally re-send a rejected request. Stop before its retry
// path, disallow redirects, and only accept distinct forward search pages.
function guard(q, http, device, safety) {
  const send = http.send, inspect = safety.checkResponse;
  let calls = 0, previous = -1, failed = null;
  const fail = code => { failed = new Failure(code); throw failed; };
  device.rotateDeviceId = () => fail('restricted');
  safety.sleep = () => fail('retry');
  safety.checkResponse = obj => {
    try { inspect(obj); } catch { fail('restricted'); }
    if (!record(obj) || !Object.keys(obj).length) fail('retry');
    if (obj.code != null && ![0,'0'].includes(obj.code)) fail('unavailable');
    // parseEpisodeDetail drops each row's optional series_id and coerces
    // vid/index. Check these on the original data before that information is lost.
    if (q.op === 'catalogue') {
      const entry = obj.data?.[q.series_id], detail = entry?.video_data;
      if (!Array.isArray(detail?.video_list) || !detail.video_list.length) fail('retry');
      if (detail.video_list.length > MAX) fail('unavailable');
      for (const row of [entry, detail, ...detail.video_list]) {
        if (!record(row) || (row.series_id != null && row.series_id !== '' && row.series_id !== q.series_id))
          fail('unavailable');
      }
      for (const row of detail.video_list) {
        if (!isID(row.vid) || !/^[1-9][0-9]{0,3}$/.test(String(row.vid_index))) fail('unavailable');
      }
    } else {
      if (!Array.isArray(obj.search_tabs)) fail('unavailable');
      for (const cell of obj.search_tabs[0]?.data ?? []) {
        const id = cell?.book_id ?? cell?.search_result_id;
        if (typeof id === 'number' && !Number.isSafeInteger(id)) fail('unavailable');
      }
    }
  };
  http.send = async req => {
    if (failed) throw failed;
    const u = new URL(req.url);
    const catalogue = q.op === 'catalogue';
    if (u.origin !== 'https://'+HOST || u.username || u.password || u.hash ||
        Object.keys(req.headers).some(key => /^(?:authorization|cookie|proxy-authorization)$/i.test(key)))
      fail('restricted');
    if (catalogue) {
      if (calls || req.method !== 'POST' || u.pathname !== '/novel/player/multi_video_detail/v1' ||
          JSON.parse(req.body.toString('utf8')).series_id !== q.series_id) fail('unavailable');
    } else {
      const offset = Number(u.searchParams.get('offset'));
      if (req.method !== 'GET' || u.pathname !== '/reading/bookapi/search/tab/v' ||
          u.searchParams.get('query') !== q.query || !integer(offset, 0, 100000) ||
          offset <= previous || calls >= 60) fail('unavailable');
      previous = offset;
    }
    calls++;
    let reply;
    try { reply = await send({...req, followRedirect:false, timeoutMs:9000}); }
    catch { fail('retry'); }
    if ([401,403,429].includes(reply.status)) fail('restricted');
    if (reply.status !== 200) fail(reply.status >= 500 ? 'retry' : 'unavailable');
    if (!reply.body.length) fail('retry');
    if (reply.body.length > 8*1024*1024) fail('unavailable');
    if (catalogue) {
      const raw = reply.text();
      reply.text = () => losslessSeries(raw);
    }
    return reply;
  };
  return () => { if (failed) throw failed; };
}

async function query(q, root) {
  validate(q);
  const dir = verify(root);
  const state = stateFile(dir);
  const config = path.join(dir, 'server/config/config.json');
  for (const key of Object.keys(process.env)) {
    if (/^(?:HG_|HONGGUO_|NODE_DEBUG|NODE_OPTIONS|ADMIN_TOKEN)/i.test(key)) delete process.env[key];
  }
  process.env.HONGGUO_CONFIG = config;
  process.umask(0o077);
  const load = name => require(path.join(dir,'server/src',name+'.js'));
  const log = load('util/log');
  log.info = log.warn = log.error = () => {};
  const done = guard(q, load('util/http'), load('core/device'), load('core/safeguards'));
  const client = load('service/client');
  check(client.HOST === HOST && !client.MANAGED);
  checkGuest(state);
  const raw = q.op === 'catalogue' ? await client.getEpisodes(q.series_id) :
    await client.searchPage(q.query, q.limit, q.offset);
  done();
  return q.op === 'catalogue' ? catalogue(q.series_id,raw) : search(raw,q.limit);
}

async function main([root, mode, ...rest], stream) {
  try {
    check(!rest.length,'bad_id');
    if (mode === '--self-test') {
      verify(root);
      return {status:'ready',api:1,version:'1.4.1'};
    }
    check(mode === undefined,'bad_id');
    let body = '';
    stream.setEncoding('utf8');
    for await (const chunk of stream) {
      body += chunk;
      check(body.length <= 4096,'bad_id');
    }
    let q;
    try { q = JSON.parse(body); } catch { throw new Failure('bad_id'); }
    return await query(q,root);
  } catch (e) { return errorReply(e); }
}
if (require.main === module) {
  main(process.argv.slice(2),process.stdin).then(result => process.stdout.write(JSON.stringify(result)+'\n'));
} else {
  module.exports = {main,query,verify,catalogue,search,guard,validate,errorReply,losslessSeries,FILES};
}
