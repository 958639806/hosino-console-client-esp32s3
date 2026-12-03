// SPDX-License-Identifier: Apache-2.0
const http = require('node:http');
const fs = require('node:fs');
const crypto = require('node:crypto');
const {OfficialLogin} = require('./official.cjs');
const {createMedia, rememberTracks} = require('./media.cjs');
const {createArtistMirror} = require('./artist-mirror.cjs');
const {createPlaybackRelay} = require('./playback-relay.cjs');
const {createWebSessions} = require('./web-session.cjs');

const pageSize = 12;
const accountTtl = 12000;
const localBrowserBinds = new WeakSet();
const digest = value => crypto.createHash('sha256').update(value).digest();

function pageOf(rows, page) {
    const end = (page + 1) * pageSize;
    return {items:rows.slice(page * pageSize, end), more:end < rows.length};
}

function track(row) {
    return {id:row.originalId, name:row.name, duration:row.duration,
        artists:(row.artists || []).slice(0, 2).map(artist => ({name:artist.name}))};
}

function cached(cache, key, ttl, fetch) {
    const found = cache.get(key);
    if (found && Date.now() < found.until) return found.promise;
    cache.delete(key);
    // At most four HTTP requests can be in flight. Bound memory for arbitrary track pages.
    if (cache.size >= 64) cache.delete(cache.keys().next().value);
    const entry = {until:Infinity};
    entry.promise = fetch().then(value => {
        entry.until = Date.now() + ttl;
        return value;
    }, error => {
        if (cache.get(key) === entry) cache.delete(key);
        throw error;
    });
    cache.set(key, entry);
    return entry.promise;
}

function createDeviceServer(auth, deviceSecret, mediaOptions = {}) {
    if (deviceSecret.length < 24) throw Error('Device pairing missing');
    const expected = digest('Bearer ' + deviceSecret);
    let scope, changing = false, generation = 0, active = 0;

    function currentScope() {
        const revision = auth.credentialRevision();
        if (!scope || revision !== scope.revision) scope = {revision, cache:new Map()};
        return scope;
    }

    async function data(session, ...args) {
        const result = await auth.command([...args, '--output', 'json']);
        if (result.code !== 200 || !result.data) throw Error('Account data unavailable');
        if (['user','recommend','playlist'].includes(args[0])) session.authorizedUntil = Date.now() + accountTtl;
        return result.data;
    }
    const media = createMedia({cached, data, ...mediaOptions,
        accountDownload:(session,id,quality)=>webSessions.download(id,quality,webOwner(session.ownerScope || session))});
    const artistMirror = createArtistMirror();
    const relay = createPlaybackRelay(currentScope);
    const webSessions = createWebSessions(deviceSecret,mediaOptions.webSession);
    const mediaPaths = new Set(['/v1/song','/v1/cover','/v1/source']);

    async function loadProfile(session) {
        async function userInfo() {
            const row = await data(session, 'user', 'info');
            if (!Number.isSafeInteger(row.originalId) || row.originalId <= 0 || !row.nickname) {
                throw Error('Incomplete profile');
            }
            return {authenticated:true, id:row.originalId, nickname:row.nickname};
        }
        if (session.revision !== null) {
            // A successful personal profile read also establishes authentication.
            try { return await userInfo(); } catch (error) {
                if (!(await auth.status()).authenticated) return {authenticated:false};
                throw error;
            }
        }
        if (!(await auth.status()).authenticated) return {authenticated:false};
        return userInfo();
    }

    async function account(session) {
        const profile = await cached(session.cache, 'account', accountTtl, () => loadProfile(session));
        const owner = profile.authenticated ? profile.id : null;
        if (session.owner != null && session.owner !== owner && scope === session) scope = undefined;
        session.owner = owner;
        // Polls must see a newly completed QR sign-in.
        if (!profile.authenticated || session.revision === null) session.cache.clear();
        return profile;
    }

    function webOwner(session) {
        const atStart = generation;
        const current = () => !changing && generation === atStart && currentScope() === session;
        const owner = async () => {
            if (!current()) throw Error('Account changed');
            const profile = await loadProfile(session);
            return profile.authenticated ? profile.id : null;
        };
        return {owner,current};
    }

    async function playlistGroup(session, type) {
        const rows = [];
        for (let offset = 0; offset < 10000; offset += 100) {
            const group = await data(session, 'playlist', type, '--limit', '100', '--offset', String(offset));
            if (!Array.isArray(group.records) || !Number.isSafeInteger(group.recordCount)) {
                throw Error('Invalid playlist list');
            }
            rows.push(...group.records);
            if (!group.records.length || offset + 100 >= group.recordCount) return rows;
        }
        throw Error('Playlist count too large');
    }

    function library(session) {
        return cached(session.cache, 'library', 60000, async () => {
            const groups = await Promise.all(['created', 'collected'].map(type => playlistGroup(session, type)));
            const ids = new Map(), records = new Map();
            for (const rows of groups) {
                for (const row of rows) {
                    if (row.id && Number.isSafeInteger(row.originalId) && row.originalId > 0) {
                        ids.set(row.originalId, String(row.id));
                        records.set(row.originalId, {id:row.originalId, name:row.name, trackCount:row.trackCount});
                    }
                }
            }
            return {ids, items:Array.from(records.values())};
        });
    }

    async function readRoute(session, url, page) {
        if (url.pathname === '/v1/account') return [200, await account(session)];
        if (!session.owner || session.revision === null) {
            if (!(await account(session)).authenticated) throw Error('Account unavailable');
            // Missing credential metadata allows fresh reads only.
            if (session.revision === null) session = {cache:new Map(),ownerScope:session};
        }
        const result = await personalRoute(session, url, page);
        // Recent successful official reads already checked access. Cached-only navigation
        // must periodically revalidate instead of extending authorization on every cache hit.
        if (!(Date.now() < session.authorizedUntil) && !(await account(session)).authenticated) {
            throw Error('Account unavailable');
        }
        return result;
    }

    async function personalRoute(session, url, page) {
        if (mediaPaths.has(url.pathname)) return media(session,url);
        if (url.pathname === '/v1/daily') {
            const rows = await cached(session.cache, 'daily', 300000, async () => {
                const tracks = await data(session, 'recommend', 'daily', '--limit', '40');
                rememberTracks(session, tracks);
                return tracks.map(track);
            });
            return [200, pageOf(rows, page)];
        }
        const playlists = await library(session);
        if (url.pathname === '/v1/library') return [200, pageOf(playlists.items, page)];
        const id = Number(url.searchParams.get('id'));
        if (!playlists.ids.has(id)) return [404, {error:'unknown_playlist'}];
        const payload = await cached(session.cache, 'tracks/' + id + '/' + page, 60000, async () => {
            const tracks = await data(session, 'playlist', 'tracks', '--playlistId', playlists.ids.get(id),
                '--limit', String(pageSize + 1), '--offset', String(page * pageSize));
            rememberTracks(session, tracks);
            return {items:tracks.slice(0, pageSize).map(track), more:tracks.length > pageSize};
        });
        return [200, payload];
    }

    async function stableRead(url, page) {
        const atStart = generation;
        for (let attempt = 0; attempt < 2; attempt++) {
            const session = currentScope();
            const result = await readRoute(session, url, page);
            if (generation !== atStart) throw Error('Login state changed');
            if (currentScope() === session) {
                if (url.pathname === '/v1/source' && result[0] === 200) {
                    const source = result[1];
                    const use = url.searchParams.get('use');
                    if (use === 'play' || (use === 'download' && url.searchParams.get('relay') === '1' &&
                        source.provider === 'netease' && source.trial === false)) {
                        return [200,{...source,relayUrl:relay.issue(source,session)}];
                    }
                }
                return result;
            }
            // The CLI may have refreshed its token while handling the request. Re-read in the new scope.
            // A download URL can consume an account quota. Never automatically reissue it.
            if (url.pathname === '/v1/source' && url.searchParams.get('use') === 'download') break;
        }
        throw Error('Login state changed');
    }

    const routes = new Set(['/v1/account', '/v1/library', '/v1/tracks', '/v1/daily', ...mediaPaths]);
    return http.createServer(async (req, res) => {
        if (artistMirror(req,res)) return;
        if (relay.matches(req)) return relay.serve(req,res);
        const reply = (status, obj) => {
            if (Buffer.isBuffer(obj)) {
                res.writeHead(status, {'Content-Type':'application/octet-stream','Content-Length':obj.length,
                    'Cache-Control':'no-store'});
                return res.end(obj);
            }
            res.writeHead(status, {'Content-Type':'application/json; charset=utf-8', 'Cache-Control':'no-store'});
            res.end(JSON.stringify(obj));
        };
        const webRoute = req.url.startsWith('/v1/web/');
        if (!crypto.timingSafeEqual(digest(req.headers.authorization || ''), expected)) {
            return reply(401, webRoute ? {status:'retry',error:'unpaired'} : {error:'unpaired'});
        }
        if (active >= 4 || changing) return reply(429, webRoute ? {status:'retry',error:'busy'} : {error:'busy'});
        active++;
        try {
            const url = new URL(req.url, 'http://localhost');
            if (webRoute && url.pathname.startsWith('/v1/web/')) {
                const official = webOwner(currentScope());
                const result = await webSessions.handle(req,url,{...official,localBrowserBind:localBrowserBinds.has(req)});
                return reply(...(official.current() ? result : [200,{status:'retry'}]));
            }
            const page = Number(url.searchParams.get('page') || 0);
            if (!Number.isSafeInteger(page) || page < 0 || page > 9999) return reply(400, {error:'invalid_page'});
            if (req.method === 'POST' && ['/v1/login', '/v1/logout'].includes(url.pathname)) {
                if ((req.headers['content-length'] || '0') !== '0' || req.headers['transfer-encoding']) {
                    return reply(400, {error:'invalid_body'});
                }
                changing = true;
                generation++;
                relay.revoke();
                try {
                    if (url.pathname === '/v1/login') {
                        const result = await auth.start();
                        if (!result.authenticated) return reply(200, result);
                        return reply(...await stableRead(new URL('/v1/account', url), 0));
                    }
                    // Record the current owner before logout removes the CLI credential.
                    // If the owner cannot be confirmed, leave all UID-scoped web sessions intact.
                    let logoutOwner;
                    try {
                        const session = currentScope();
                        const profile = await loadProfile(session);
                        if (profile.authenticated && currentScope() === session) logoutOwner = profile.id;
                    } catch { /* The explicit CLI logout is still allowed to proceed. */ }
                    scope = undefined;
                    const result = await auth.command(['logout', '--output', 'json']);
                    if (!result.success) throw Error('Logout failed');
                    if (logoutOwner) webSessions.revokeOwner(logoutOwner);
                    auth.pending = null;
                    return reply(200, {authenticated:false});
                } finally {
                    changing = false;
                }
            }
            if (req.method === 'POST' && url.pathname === '/v1/source' && url.searchParams.get('use') === 'download' &&
                (req.headers['content-length'] || '0') === '0' && !req.headers['transfer-encoding']) {
                return reply(...await stableRead(url,page));
            }
            if (req.method !== 'GET') return reply(405, {error:'method'});
            if (!routes.has(url.pathname)) return reply(404, {error:'route'});
            return reply(...await stableRead(url, page));
        } catch {
            return webRoute ? reply(200,{status:'retry'}) : reply(503,{error:'netease_unavailable'});
        } finally {
            active--;
        }
    });
}

function createBrowserAdminServer(device) {
    return http.createServer((req,res) => {
        if (req.method === 'POST' && req.url.startsWith('/v1/web/authorize-browser?')) {
            localBrowserBinds.add(req);
            device.emit('request',req,res);
        } else { res.writeHead(404); res.end(); }
    });
}

if (require.main === module) {
    const auth = new OfficialLogin(process.env.NCM_CLI_ENTRY);
    const secret = fs.readFileSync(process.env.NCM_DEVICE_TOKEN_FILE, 'utf8').trim();
    const socket = process.env.NCM_BROWSER_SOCKET;
    const webSession = socket ? {browserRead:require('./browser-session.cjs').reader(socket)} : {};
    const server = createDeviceServer(auth, secret,{webSession});
    if (socket) {
        const path = require('node:path');
        const adminSocket = path.join(require('node:os').homedir(),'.ncm-browser-admin.sock');
        if (fs.existsSync(adminSocket)) {
            if (!fs.lstatSync(adminSocket).isSocket()) throw Error('Unexpected local socket path');
            fs.unlinkSync(adminSocket);
        }
        createBrowserAdminServer(server).listen(adminSocket,()=>fs.chmodSync(adminSocket,0o600));
    }
    server.listen(18794, '127.0.0.1');
}
module.exports = {createDeviceServer,createBrowserAdminServer};
