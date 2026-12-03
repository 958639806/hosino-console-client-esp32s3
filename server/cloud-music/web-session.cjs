// SPDX-License-Identifier: Apache-2.0
const crypto = require('node:crypto');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const {resolveDownload} = require('./web-download.cjs');

const rates = new Map([['standard',128000],['higher',192000],['exhigh',320000],['lossless',999000]]);
const state = status => ({status});
const unavailable = () => ({status:'ready',error:'unavailable'});
// The leading space cannot occur in a legacy cookie value. Only a paired,
// owner-checked browser grant can create this record.
const browserGrant = ' browser/v1';
const validOwner = value => Number.isSafeInteger(value) && value > 0;
const octets = /^[\x21\x23-\x2b\x2d-\x3a\x3c-\x5b\x5d-\x7e]+$/;
function validValue(value) {
    return typeof value === 'string' && value.length >= 1 && value.length <= 3959 &&
        !value.startsWith('MUSIC_U=') && octets.test(value);
}

// Only these local callers construct the URL. A redirect must never receive MUSIC_U.
async function requestWeb(route, params, value) {
    const url = new URL(route,'https://music.163.com/api/');
    url.search = new URLSearchParams(params);
    const res = await fetch(url,{headers:{Cookie:'MUSIC_U='+value,Referer:'https://music.163.com/'},
        redirect:'error',cache:'no-store',signal:AbortSignal.timeout(8000)});
    if (res.status !== 200 || Number(res.headers.get('content-length')) > 65536) {
        await res.body?.cancel();
        if (res.status === 401) return {code:401};
        throw Error('Web request unavailable');
    }
    let bytes = 0;
    const chunks = [];
    for await (const part of res.body) {
        bytes += part.length;
        if (bytes > 65536) throw Error('Unexpected web response size');
        chunks.push(part);
    }
    return JSON.parse(Buffer.concat(chunks,bytes).toString('utf8'));
}

function identity(response, owner) {
    if ([301,401].includes(response?.code)) return 'expired';
    if (response?.code !== 200) return 'retry';
    const profile = response.profile?.userId, account = response.account?.id;
    if (validOwner(profile) && validOwner(account) && profile !== account) return 'mismatch';
    const id = validOwner(profile) ? profile : account;
    if (validOwner(id)) return id === owner ? 'ready' : 'mismatch';
    // Only an explicit logged-out representation is evidence of expiration.
    return response.account === null && response.profile === null ? 'expired' : 'retry';
}

async function resolveSource(request, value, id, quality) {
    const rate = rates.get(quality);
    const rights = await request('v3/song/detail',{c:JSON.stringify([{id}])},value);
    if ([301,401].includes(rights?.code)) return state('expired');
    const grant = rights?.privileges?.[0];
    if (rights?.code !== 200 || grant?.id !== id || !Number.isFinite(grant.st) || !Number.isFinite(grant.pl)) {
        return state('retry');
    }
    if (grant.st !== 0 || (grant.pl > 0 && grant.pl < rate)) return unavailable();
    const previewOnly = grant.pl <= 0;
    if (previewOnly && !(grant.freeTrialPrivilege?.resConsumable === true &&
        grant.freeTrialPrivilege?.userConsumable === true)) return unavailable();

    const reply = await request('song/enhance/player/url',{ids:JSON.stringify([id]),br:String(rate)},value);
    if ([301,401].includes(reply?.code)) return state('expired');
    const item = reply?.data?.[0];
    if (reply?.code !== 200 || item?.id !== id) return state('retry');
    if (item.code === -110) return unavailable();
    if (item.code !== 200) return state('retry');
    const trial = item.freeTrialInfo !== null && typeof item.freeTrialInfo === 'object' &&
        !Array.isArray(item.freeTrialInfo);
    if (previewOnly && !trial) return state('retry');
    if (!Number.isSafeInteger(item.br) || item.br <= 0 || item.br > 20000000 ||
        !Number.isSafeInteger(item.size) || item.size <= 0) return state('retry');
    if (!['flac','mp3'].includes(item.type)) return unavailable();
    if (item.level) {
        if (item.level !== quality) return unavailable();
    } else if (quality === 'lossless' ? item.type !== 'flac' :
        item.type !== 'mp3' || Math.abs(item.br-rate) >= 1500) return unavailable();
    if (typeof item.url !== 'string') return state('retry');
    const url = item.url.replace(/^http:\/\//,'https://');
    if (Buffer.byteLength(url) >= 512 || !/^https:\/\/m\d+\.music\.126\.net\//.test(url) ||
        /[\s\\#\x00-\x1f\x7f]/.test(url)) return state('retry');
    const start = item.freeTrialInfo?.start, end = item.freeTrialInfo?.end;
    const result = {status:'ready',url,br:item.br,format:item.type,trial,
        trialStartMs:trial && Number.isFinite(start) && start>=0 && start<=86400 ? Math.round(start*1000) : 0};
    if (trial) {
        if (Number.isFinite(start) && Number.isFinite(end) && start>=0 && end>start && end<=86400)
            result.durationMs = Math.round(end*1000) - result.trialStartMs;
    } else {
        const track = rights.songs?.[0];
        if (track?.id === id && Number.isSafeInteger(track.dt) && track.dt>0 && track.dt<=0xffffffff)
            result.durationMs = track.dt;
    }
    return result;
}

async function sessionBody(req) {
    if ((req.headers['content-type'] || '').split(';')[0].trim().toLowerCase() !==
        'application/x-www-form-urlencoded') return null;
    const limit = 3*3959+8;
    if (Number(req.headers['content-length']) > limit) return null;
    const parts = [];
    let size = 0;
    for await (const part of req) {
        size += part.length;
        if (size > limit) return null;
        parts.push(part);
    }
    const body = Buffer.concat(parts,size).toString('utf8');
    if (!body.startsWith('session=') || body.includes('&')) return null;
    try {
        const value = decodeURIComponent(body.slice(8).replace(/\+/g,' '));
        return validValue(value) ? value : null;
    } catch { return null; }
}

function createWebSessions(pairing, options = {}) {
    const root = options.directory || path.join(os.homedir(),'.config','hosino-ncm','web');
    const pairId = crypto.createHmac('sha256',pairing).update('web-session/directory/v1').digest('hex');
    const key = crypto.createHmac('sha256',pairing).update('web-session/encryption/v1').digest();
    const dir = path.join(root,pairId);
    const request = options.request || requestWeb;
    const filename = owner => path.join(dir,owner+'.json');
    let generation = 0;

    function syncDirectory() {
        if (process.platform !== 'linux') return;
        const fd = fs.openSync(dir,fs.constants.O_RDONLY | fs.constants.O_DIRECTORY);
        try { fs.fsyncSync(fd); } finally { fs.closeSync(fd); }
    }
    function load(owner) {
        let record;
        try { record = JSON.parse(fs.readFileSync(filename(owner),'utf8')); }
        catch (e) { if (e.code === 'ENOENT') return null; throw e; }
        const dec = crypto.createDecipheriv('aes-256-gcm',key,Buffer.from(record.iv,'base64'));
        dec.setAAD(Buffer.from(String(owner)));
        dec.setAuthTag(Buffer.from(record.tag,'base64'));
        const value = Buffer.concat([dec.update(Buffer.from(record.secret,'base64')),dec.final()]).toString('utf8');
        if (value !== browserGrant && !validValue(value)) throw Error('Invalid web credential');
        return value;
    }

    function save(owner, value) {
        const iv = crypto.randomBytes(12);
        const enc = crypto.createCipheriv('aes-256-gcm',key,iv);
        enc.setAAD(Buffer.from(String(owner)));
        const secret = Buffer.concat([enc.update(value,'utf8'),enc.final()]);
        const body = JSON.stringify({iv:iv.toString('base64'),tag:enc.getAuthTag().toString('base64'),
            secret:secret.toString('base64')});
        fs.mkdirSync(dir,{recursive:true,mode:0o700});
        const dest = filename(owner), temp = dest+'.'+crypto.randomBytes(12).toString('hex')+'.tmp';
        const fd = fs.openSync(temp,'wx',0o600);
        try {
            try { fs.writeFileSync(fd,body); fs.fsyncSync(fd); } finally { fs.closeSync(fd); }
            fs.renameSync(temp,dest);
        } finally { fs.rmSync(temp,{force:true}); }
        generation++;
        syncDirectory();
    }

    function revokeOwner(owner) {
        if (!validOwner(owner)) throw Error('Invalid web owner');
        generation++;
        try { fs.unlinkSync(filename(owner)); }
        catch (e) { if (e.code === 'ENOENT') return; throw e; }
        syncDirectory();
    }

    async function handle(req,url,official) {
        const action = url.pathname.slice('/v1/web/'.length);
        const bindBrowser = action === 'authorize-browser' && Boolean(options.browserRead) &&
            official.localBrowserBind === true;
        if (!bindBrowser && !['status','authorize','forget','source'].includes(action)) return [404,{status:'retry',error:'route'}];
        const post = bindBrowser || action === 'authorize' || action === 'forget';
        if (req.method !== (post?'POST':'GET')) return [405,{status:'retry',error:'method'}];
        const bad = () => [400,{status:'retry',error:'invalid_request'}];
        const start = generation;
        const ownerText = url.searchParams.get('owner'), idText = url.searchParams.get('id');
        const expected = Number(ownerText), id = Number(idText), quality = url.searchParams.get('quality');
        const params = [...url.searchParams.keys()].sort().join(',');
        if (action === 'source') {
            if (params !== 'id,quality' || !validOwner(id) || String(id) !== idText || !rates.has(quality)) return bad();
        } else if (action === 'forget' || bindBrowser) {
            if (params !== 'owner' || !validOwner(expected) || String(expected) !== ownerText) return bad();
        } else if (params !== '') return bad();
        let value;
        if (action === 'authorize') {
            value = await sessionBody(req);
            if (!value) return bad();
        } else if ((req.headers['content-length'] || '0') !== '0' || req.headers['transfer-encoding']) return bad();

        return perform(action,official,start,{expected,id,quality,value,bindBrowser});
    }

    // The device download route enters here after checking independent artist
    // grants. Use the same owner, generation and revocation checks as playback.
    async function perform(action,official,start,{expected,id,quality,value,bindBrowser}) {
        const owner = await official.owner();
        if (!official.current() || generation !== start) return [200,state('retry')];
        if (!owner) return [200,state(action === 'forget' ? 'mismatch' : 'missing')];
        if ((action === 'forget' || bindBrowser) && expected !== owner) return [200,state('mismatch')];
        // Re-check the CLI after network waits. Commit and return synchronously with the
        // epoch check, so a concurrently forgotten/replaced credential cannot be revived.
        async function verifyOwner() {
            const latest = await official.owner();
            if (!official.current() || generation !== start) return 'retry';
            return latest === owner ? 'ready' : 'mismatch';
        }
        if (action === 'forget') {
            const verified = await verifyOwner();
            if (verified !== 'ready') return [200,state(verified)];
            if (generation !== start || !official.current()) return [200,state('retry')];
            revokeOwner(owner);
            return [200,state('missing')];
        }
        if (bindBrowser) value = browserGrant;
        if (!value) value = load(owner);
        if (!value) return [200,state('missing')];
        let result;
        if (value === browserGrant) {
            if (!options.browserRead) return [200,state('retry')];
            const source = action === 'download' ? {id,quality,download:true} : action === 'source' ? {id,quality} : null;
            result = await options.browserRead(owner,source);
        } else {
            const response = await request('w/nuser/account/get',{t:String(Date.now())},value);
            result = state(identity(response,owner));
            if (result.status === 'ready' && action === 'source') result = await resolveSource(request,value,id,quality);
            if (result.status === 'ready' && action === 'download') result = await resolveDownload(request,value,id,quality);
        }
        const verified = await verifyOwner();
        if (verified !== 'ready') return [200,state(verified)];
        if (!official.current() || generation !== start) return [200,state('retry')];
        if (result.status === 'ready' && (bindBrowser || action === 'authorize')) save(owner,value);
        return [200,result];
    }
    async function download(id,quality,official) {
        const [,result] = await perform('download',official,generation,{id,quality});
        return result;
    }
    return {handle,revokeOwner,download};
}
module.exports = {createWebSessions,identity,resolveSource};
