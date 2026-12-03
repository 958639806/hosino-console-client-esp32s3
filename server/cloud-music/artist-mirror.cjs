// SPDX-License-Identifier: Apache-2.0
const fs = require('node:fs/promises');
const path = require('node:path');
const {createHash} = require('node:crypto');
const releases = require('./artist-releases.json');

function rangeOf(header, length) {
    const m = /^bytes=(\d*)-(\d*)$/.exec(header);
    if (!m || (!m[1] && !m[2])) return null;
    const start = m[1] ? Number(m[1]) : Math.max(0, length - Number(m[2]));
    const end = m[1] && m[2] ? Math.min(length - 1, Number(m[2])) : length - 1;
    return Number.isSafeInteger(start) && Number.isSafeInteger(end) && start <= end && start < length
        ? [start,end] : null;
}

function createArtistMirror(directory = path.join(__dirname,'artist-files')) {
    // Fixed routes from the licensed manifest. No request data is used as a filename.
    const allowed = new Map(releases.filter(r => r.mirror).map(release => [
        '/v1/artist/'+release.id+'.mp3', {release,file:path.join(directory,release.id+'.mp3')}
    ]));
    return function serve(req, res) {
        const entry = allowed.get(req.url);
        if (!entry) return false;
        if (req.method !== 'GET' && req.method !== 'HEAD') {
            res.writeHead(405, {Allow:'GET, HEAD'}).end();
            return true;
        }
        const r = entry.release;
        if (!entry.verified) {
            entry.verified = fs.readFile(entry.file).then(body => {
                if (body.length !== r.bytes || createHash('sha256').update(body).digest('hex') !== r.sha256) {
                    throw Error('Licensed media integrity mismatch');
                }
                return body;
            }).catch(error => { entry.verified = null; throw error; });
        }
        entry.verified.then(body => {
            if (res.destroyed) return;
            const headers = {'Content-Type':'audio/mpeg','Accept-Ranges':'bytes','ETag':'"'+r.sha256+'"',
                'X-Content-Type-Options':'nosniff','Cache-Control':'public, max-age=86400',
                'Link':'<'+r.licenseUrl+'>; rel="license", <'+r.originUrl+'>; rel="describedby"',
                'X-Music-Credit':r.title+' - '+r.artist+' ('+r.license+')'};
            let status = 200;
            if (req.headers.range && (!req.headers['if-range'] || req.headers['if-range'] === headers.ETag)) {
                const range = rangeOf(req.headers.range,body.length);
                if (!range) {
                    res.writeHead(416,{...headers,'Content-Range':'bytes */'+body.length,'Content-Length':0}).end();
                    return;
                }
                const [start,end] = range;
                headers['Content-Range'] = 'bytes '+start+'-'+end+'/'+body.length;
                status = 206;
                body = body.subarray(start,end+1);
            }
            res.writeHead(status,{...headers,'Content-Length':body.length});
            res.end(req.method === 'HEAD' ? undefined : body);
        }).catch(() => { if (!res.destroyed) res.writeHead(503,{'Cache-Control':'no-store'}).end(); });
        return true;
    };
}
module.exports = {createArtistMirror, rangeOf};
