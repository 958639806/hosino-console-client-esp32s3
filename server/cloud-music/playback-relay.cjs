// SPDX-License-Identifier: Apache-2.0
const crypto = require('node:crypto');
const https = require('node:https');
const {pipeline} = require('node:stream/promises');
const {rangeOf} = require('./artist-mirror.cjs');

const prefix = '/v1/relay/';
function publicEndpoint() {
    const base = new URL(process.env.NCM_PUBLIC_BASE || '');
    if (base.protocol !== 'https:' || base.username || base.password || base.search || base.hash ||
        base.pathname !== '/ncm') throw Error('Set NCM_PUBLIC_BASE to the public HTTPS /ncm endpoint');
    return base.origin+base.pathname;
}
const maxAge = 180000;

function createPlaybackRelay(currentScope, upstream = https.request) {
    const publicBase = publicEndpoint();
    const tickets = new Map(), active = new Set();

    function issue(source, session) {
        const target = new URL(source.url);
        if (!session.revision || !session.owner || source.provider !== 'netease' ||
            !['mp3','flac'].includes(source.format) || !Number.isSafeInteger(source.bytes) || source.bytes < 1 ||
            target.protocol !== 'https:' || !/^m\d+\.music\.126\.net$/.test(target.hostname) ||
            target.username || target.password || target.port) return undefined;
        const now = Date.now();
        for (const [key,ticket] of tickets) if (ticket.until <= now) tickets.delete(key);
        if (tickets.size >= 64) tickets.delete(tickets.keys().next().value);
        const key = prefix+crypto.randomBytes(16).toString('hex')+'/audio.'+source.format;
        tickets.set(key,{target, bytes:source.bytes, format:source.format, session, until:now+maxAge});
        return publicBase+key;
    }

    function revoke() {
        tickets.clear();
        for (const controller of active) controller.abort();
    }

    function fail(res, code, extra = {}) {
        if (res.destroyed) return;
        if (res.headersSent) return res.destroy();
        res.writeHead(code,{'Content-Length':0,'Cache-Control':'private, no-store',...extra}).end();
    }

    async function serve(req,res) {
        const ticket = tickets.get(req.url);
        if (!ticket || ticket.until <= Date.now() || currentScope() !== ticket.session) return fail(res,404);
        if (!['GET','HEAD'].includes(req.method)) return fail(res,405,{Allow:'GET, HEAD'});
        if (active.size >= 3) return fail(res,429,{'Retry-After':1});
        const bytes = ticket.bytes;
        const range = req.headers.range ? rangeOf(req.headers.range,bytes) : null;
        if (req.headers.range && !range) return fail(res,416,{'Content-Range':'bytes */'+bytes});
        const headers = {'Accept-Encoding':'identity'};
        if (range) headers.Range = 'bytes='+range[0]+'-'+range[1];
        const control = new AbortController();
        const stop = () => control.abort();
        res.once('close',stop);
        active.add(control);
        const recheck = setInterval(() => {
            if (currentScope() !== ticket.session) stop();
        }, 5000);
        recheck.unref();
        try {
            // Native HTTPS performs no redirects or transparent decompression. Forward the
            // upstream stream directly; pipeline handles slow devices and disconnects.
            const remote = await new Promise((resolve,reject) => {
                const client = upstream(ticket.target,{method:req.method, headers, signal:control.signal},resolve);
                client.once('error',reject);
                client.setTimeout(45000,stop);
                client.end();
            });
            const size = range ? range[1]-range[0]+1 : bytes;
            const status = range ? 206 : 200;
            const contentRange = range ? 'bytes '+range[0]+'-'+range[1]+'/'+bytes : undefined;
            const h = remote.headers;
            const type = String(h['content-type'] || '').split(';')[0].trim().toLowerCase();
            if (remote.statusCode !== status || h['content-length'] !== String(size) ||
                h['content-range'] !== contentRange || (h['content-encoding'] && h['content-encoding'] !== 'identity') ||
                !['audio/mpeg','audio/mp3','audio/flac','audio/x-flac','application/octet-stream'].includes(type)) {
                remote.destroy();
                return fail(res,502);
            }
            if (control.signal.aborted || ticket.session !== currentScope()) { remote.destroy(); return fail(res,404); }
            const out = {'Content-Type':ticket.format === 'mp3' ? 'audio/mpeg' : 'audio/flac',
                'Content-Length':size,'Accept-Ranges':'bytes','Cache-Control':'private, no-store',
                'X-Content-Type-Options':'nosniff'};
            if (range) out['Content-Range'] = contentRange;
            res.writeHead(status,out);
            if (req.method === 'HEAD') { remote.resume(); res.end(); return; }
            await pipeline(remote,res,{signal:control.signal});
        } catch { fail(res,502); }
        finally { clearInterval(recheck); res.removeListener('close',stop); active.delete(control); }
    }

    return {issue, revoke, serve, matches:req => req.url.startsWith(prefix)};
}
module.exports = {createPlaybackRelay};
