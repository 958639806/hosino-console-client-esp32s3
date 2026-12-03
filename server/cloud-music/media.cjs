// SPDX-License-Identifier: Apache-2.0
const {execFile} = require('node:child_process');
const path = require('node:path');
const releases = require('./artist-releases.json');

const bitrates = new Map([['standard',128000], ['higher',192000], ['exhigh',320000], ['lossless',999000]]);
const catalog = 'https://music.163.com/api/';
const failure = (status, error) => [status, {error}];

function musicCdn(value) {
    if (typeof value !== 'string' || value.length > 2048) return null;
    try {
        const url = new URL(value);
        if (!['http:', 'https:'].includes(url.protocol) || url.username || url.password || url.port ||
            !url.hostname.endsWith('.music.126.net')) return null;
        url.protocol = 'https:';
        return url;
    } catch { return null; }
}

async function readBounded(response, limit) {
    if (!response.ok || Number(response.headers.get('content-length')) > limit) {
        await response.body?.cancel();
        throw Error('Unexpected upstream response');
    }
    const parts = [];
    let total = 0;
    for await (const chunk of response.body) {
        total += chunk.length;
        if (total > limit) throw Error('Upstream response too large');
        parts.push(chunk);
    }
    return Buffer.concat(parts, total);
}

async function webData(route, params) {
    const url = new URL(route, catalog);
    url.search = new URLSearchParams(params);
    const response = await fetch(url, {headers:{Referer:'https://music.163.com/'},
        redirect:'error', signal:AbortSignal.timeout(8000)});
    return JSON.parse((await readBounded(response, 256 * 1024)).toString('utf8'));
}

async function convertCover(url) {
    url.searchParams.set('param', '128y128');
    const response = await fetch(url, {redirect:'error', signal:AbortSignal.timeout(8000)});
    const image = await readBounded(response, 512 * 1024);
    // Restrict the decoder to an in-memory picture.
    if (image[0] !== 0xff || image[1] !== 0xd8) {
        if (!image.subarray(0,8).equals(Buffer.from('89504e470d0a1a0a','hex')) &&
            !(image.toString('ascii',0,4) === 'RIFF' && image.toString('ascii',8,12) === 'WEBP')) {
            throw Error('Unknown cover format');
        }
    }
    return new Promise((resolve,reject) => {
        const child = execFile('python3', [path.join(__dirname,'cover.py')],
        {encoding:'buffer', timeout:5000, maxBuffer:65536, windowsHide:true}, (err,pixels) => {
            if (err || pixels.length !== 32768) return reject(Error('Cover conversion failed'));
            resolve(pixels);
        });
        child.stdin.on('error', () => {});
        child.stdin.end(image);
    });
}

function lyricLines(lrc) {
    if (typeof lrc !== 'string') return [];
    const offset = Number(lrc.match(/\[offset:\s*([+-]?\d+)\s*\]/i)?.[1] || 0);
    const lines = [];
    for (const line of lrc.split(/\r?\n/)) {
        const stamps = line.match(/^(?:\[\d{1,3}:\d{2}(?:[.:]\d{1,3})?\])+/)?.[0];
        if (!stamps) continue;
        const text = line.slice(stamps.length).trim();
        if (!text || Buffer.byteLength(text) > 384) continue;
        for (const m of stamps.matchAll(/\[(\d+):(\d{2})(?:[.:](\d{1,3}))?\]/g)) {
            if (Number(m[2]) >= 60) continue;
            const ms = Math.max(0, (Number(m[1])*60 + Number(m[2])) * 1000 +
                Number((m[3] || '').padEnd(3,'0')) - offset);
            if (ms <= 86400000) lines.push({ms,text});
        }
    }
    lines.sort((a,b) => a.ms - b.ms);
    let bytes = 0;
    const bounded = [];
    for (const line of lines) {
        bytes += Buffer.byteLength(JSON.stringify(line)) + 1;
        if (bounded.length === 400 || bytes > 90*1024) break;
        bounded.push(line);
    }
    return bounded;
}

function songLyrics(reply, multilingual) {
    const original = lyricLines(reply.lyric);
    if (!multilingual || !original.length) return original;
    const roman = lyricLines(reply.romalrc), translation = lyricLines(reply.transLyric);
    // Each track's own LRC offset has already been applied. Only join the same cue,
    // so gaps (credits, instrumental passages) cannot shift the rest of the song.
    let r = 0, t = 0;
    let spare = 90*1024 - Buffer.byteLength(JSON.stringify(original));
    return original.map(line => {
        const parts = [line.text];
        while (r < roman.length && roman[r].ms < line.ms) ++r;
        if (r < roman.length && roman[r].ms === line.ms) parts.push(roman[r++].text);
        while (t < translation.length && translation[t].ms < line.ms) ++t;
        if (t < translation.length && translation[t].ms === line.ms) parts.push(translation[t++].text);
        if (parts.length === 1) return line;
        const text = parts.join('\n');
        const cost = Buffer.byteLength(JSON.stringify(text)) - Buffer.byteLength(JSON.stringify(line.text));
        if (cost > spare) return line;
        spare -= cost;
        return {ms:line.ms,text};
    });
}

function rememberTracks(session, rows) {
    if (!session.songs) session.songs = new Map();
    const until = Date.now() + 60000;
    for (const row of rows) {
        if (!Number.isSafeInteger(row.originalId) || row.originalId <= 0 || !row.id) continue;
        session.songs.delete(row.originalId);
        if (session.songs.size >= 256) session.songs.delete(session.songs.keys().next().value);
        session.songs.set(row.originalId, {until,row});
    }
}

function artistGrant(row, quality) {
    const artists = [...(row.artists || []), ...(row.fullArtists || [])].map(a => a.name);
    const release = releases.find(r => r.id === row.originalId && r.title === row.name &&
        artists.includes(r.artist) && Math.abs(row.duration - r.duration) <= 50);
    if (!release) return null;
    if (quality !== release.quality) return failure(409,'quality_unavailable');
    const {br, format, bytes, credit, license, licenseUrl, originUrl, sha256} = release;
    return [200, {url:release.mirror || release.url, br, format, bytes, trial:false, provider:'artist',
        credit, license, licenseUrl, originUrl, originalFileUrl:release.url, sha256}];
}

function sourceResult(row, reply, quality, use) {
    const download = use === 'download';
    const denied = () => failure(403,download ? 'web_download_login_required' : 'unavailable');
    const item = Array.isArray(reply.data) ? reply.data[0] : reply.data;
    if (download) {
        if (reply.code === 301 || reply.code === 401) return denied();
        if (reply.code !== 200 || !item || Number(item.id) !== row.originalId) return failure(503,'download_lookup_failed');
        if (item.code !== 200 && ![-110,403,404].includes(item.code)) return failure(503,'download_lookup_failed');
    }
    if (reply.code !== 200 || !item || item.code !== 200 || Number(item.id) !== row.originalId) return denied();
    const preview = item.freeTrialInfo || item.freeTrail;
    const trial = Boolean(preview);
    if (download && (trial || row.downloadFlag !== true || row.payDownloadFlag || row.vipFlag ||
        Number(item.fee) > 0 || Number(item.payed) > 0)) return denied();
    if (!download && !row.playFlag && !(row.freeTrailFlag && trial)) return denied();
    const url = musicCdn(item.url);
    if (!url) return denied();
    if (!/^m\d+\.music\.126\.net$/.test(url.hostname) || Buffer.byteLength(url.href) >= 512) {
        return failure(415,'unsupported_format');
    }
    const br = Number(item.br), bytes = Number(item.size);
    if (!Number.isSafeInteger(br) || br <= 0 || !Number.isSafeInteger(bytes) || bytes <= 0) return denied();
    const format = String(item.type || '').toLowerCase();
    if (!['flac','mp3'].includes(format)) return failure(415,'unsupported_format');
    const level = item.level || (format === 'flac' ? 'lossless' :
        [...bitrates].find(([,rate]) => Math.abs(br - rate) < 1500)?.[0]);
    if (quality !== level) return failure(409,'quality_unavailable');
    const result = {url:url.href, br, format, bytes, trial, provider:'netease'};
    if (!download && !trial && Number.isSafeInteger(row.duration) && row.duration>0 && row.duration<=0xffffffff)
        result.durationMs = row.duration;
    // NetEase gives positions in seconds on the full recording. A preview's media
    // stream starts at zero. Omit unknown bounds rather than inventing a duration.
    if (trial && Number.isFinite(preview.start) && Number.isFinite(preview.end) &&
        preview.start >= 0 && preview.end > preview.start && preview.end <= 86400) {
        result.trialStartMs = Math.round(preview.start * 1000);
        result.trialEndMs = Math.round(preview.end * 1000);
    }
    return [200, result];
}

function createMedia({cached, data, lookup = webData, cover = convertCover, accountDownload}) {
    async function song(session, id) {
        const saved = session.songs?.get(id);
        if (saved && saved.until > Date.now()) return saved.row;
        return cached(session.cache,'identity/'+id,60000,async () => {
            // The official CLI accepts encrypted catalogue IDs. Recover a historic numeric
            // ID via its public title, then bind only an exact ID returned by logged-in search.
            const detail = await lookup('song/detail/', {ids:JSON.stringify([id])});
            const publicRow = detail.songs?.find(r => Number(r.id) === id);
            if (!publicRow?.name) return null;
            const keywords = [publicRow.name];
            if (publicRow.artists?.[0]?.name) keywords.push(publicRow.name+' '+publicRow.artists[0].name);
            for (const keyword of keywords) {
                const result = await data(session,'search','song','--keyword',keyword,'--limit','30');
                const found = result.records?.find(row => row.originalId === id);
                if (found) { rememberTracks(session,[found]); return found; }
            }
            return null;
        });
    }
    return async function route(session,url) {
        const id = Number(url.searchParams.get('id'));
        if (!Number.isSafeInteger(id) || id <= 0) return failure(400,'invalid_id');
        const use = url.searchParams.get('use'), quality = url.searchParams.get('quality');
        if (url.pathname === '/v1/source' && (!bitrates.has(quality) || !['play','download'].includes(use))) {
            return failure(400,'invalid_source');
        }
        if (url.pathname === '/v1/source' && use === 'download' && accountDownload) {
            // An artist grant has its own recording/quality binding and attribution.
            // For normal recordings CLI catalogue flags do not represent a browser member's dl rights.
            if (releases.some(r=>r.id===id)) {
                const row = await song(session,id);
                const grant = row && artistGrant(row,quality);
                if (grant?.[0] === 200) return grant;
            }
            const result = await accountDownload(session,id,quality);
            if (result.status === 'ready') {
                if (result.url && !result.error) return [200,result];
                const status = {web_download_denied:403,web_download_refused:403,
                    quality_unavailable:409,unsupported_download_format:415}[result.error];
                return status ? failure(status,result.error) : failure(503,'download_lookup_failed');
            }
            if (result.status === 'expired') return failure(401,'web_download_login_expired');
            if (result.status === 'mismatch') return failure(409,'web_download_owner_mismatch');
            if (result.status !== 'missing') return failure(503,'download_lookup_failed');
            // Older pairings without a web session may still download an independently
            // granted public file. The public endpoint must issue its own download URL.
        }
        const row = await song(session,id);
        if (!row) return use==='download' ? failure(403,'web_download_login_required') : failure(404,'unavailable');
        const image = musicCdn(row.coverImgUrl);
        if (url.pathname === '/v1/song') {
            const multilingual = url.searchParams.get('lyricTracks') === '3';
            const lyrics = await cached(session.cache,(multilingual?'lyrics3/':'lyrics/')+id,300000,async () => {
                const result = await data(session,'song','lyric','--songId',String(row.id));
                return songLyrics(result,multilingual);
            }).catch(() => []);
            return [200,{cover:Boolean(image),lyrics}];
        }
        if (url.pathname === '/v1/cover') {
            if (!image) return failure(404,'cover_unavailable');
            return [200,await cached(session.cache,'cover/'+id,300000,() => cover(image))];
        }
        if (use === 'download') {
            const grant = artistGrant(row,quality);
            if (grant) return grant;
            if (!row.downloadFlag || row.payDownloadFlag || row.vipFlag) return failure(403,'web_download_login_required');
        } else if (!row.playFlag && !row.freeTrailFlag) {
            return failure(403,'unavailable');
        } else if (row.playFlag && Number(row.userMaxBr) > 0 && bitrates.get(quality) > Number(row.userMaxBr)) {
            return failure(409,'quality_unavailable');
        }
        // Personal CLI has no URL export or library download command. The web service
        // independently grants public sources; never replay CLI credentials as a web login.
        const download = use === 'download';
        const params = download ? {id} : {ids:JSON.stringify([id])};
        params.br = bitrates.get(quality);
        const reply = await lookup('song/enhance/'+(download?'download':'player')+'/url',params);
        return sourceResult(row,reply,quality,use);
    };
}

module.exports = {createMedia, rememberTracks, lyricLines, artistGrant, sourceResult, musicCdn};
