// SPDX-License-Identifier: Apache-2.0
const test = require('node:test');
const assert = require('node:assert/strict');
const {once} = require('node:events');
const {createDeviceServer} = require('./device.cjs');

const pairing = 'test-device-pairing-value-only';
function deferred() {
    let resolve;
    const promise = new Promise(done => { resolve = done; });
    return {promise, resolve};
}

async function fixture(t) {
    const fs = require('node:fs'), path = require('node:path'), os = require('node:os');
    const directory = fs.mkdtempSync(path.join(os.tmpdir(),'ncm-device-test-'));
    t.after(() => fs.rmSync(directory,{recursive:true,force:true}));
    const calls = new Map();
    const auth = {
        user:1, revision:1, pending:null,
        credentialRevision() { return this.revision; },
        async status() { return {authenticated:Boolean(this.user)}; },
        async start() { return this.user ? this.status() : {authenticated:false, url:'https://163cn.tv/test'}; },
        async command(args) {
            const key = args.slice(0, 2).join(' ');
            calls.set(key, (calls.get(key) || 0) + 1);
            const user = this.user;
            if (args[0] === 'logout') {
                this.user = this.revision = null;
                return {success:true};
            }
            if (!user) return {code:401};
            if (key === 'user info') return {code:200, data:{originalId:user, nickname:'Fixture ' + user}};
            if (key === 'playlist created' || key === 'playlist collected') {
                const count = key === 'playlist created' ? 13 : 1;
                const base = key === 'playlist created' ? user * 100 : user * 100 + 13;
                const records = Array.from({length:count}, (_, i) => ({
                    originalId:base+i, id:'official-' + (base+i), name:'Fixture', trackCount:30,
                }));
                return {code:200, data:{records, recordCount:count}};
            }
            if (key === 'recommend daily' && this.beforeDaily) await this.beforeDaily();
            const start = args.includes('--offset') ? Number(args[args.indexOf('--offset') + 1]) : 0;
            const count = key === 'recommend daily' ? 28 : 13;
            return {code:200, data:Array.from({length:count}, (_, i) => ({
                originalId:user * 1000 + start + i, name:'Song', artists:[{name:'Artist'}], duration:1,
            }))};
        },
    };
    const server = createDeviceServer(auth, pairing,{webSession:{directory}}).listen(0, '127.0.0.1');
    await once(server, 'listening');
    t.after(() => new Promise(done => server.close(done)));
    const base = 'http://127.0.0.1:' + server.address().port + '/v1/';
    async function request(route, method = 'GET', token = pairing) {
        const res = await fetch(base + route, {method, headers:{Authorization:'Bearer ' + token}});
        return {status:res.status, body:await res.json()};
    }
    return {request, auth, calls};
}

test('paired reads preserve ordering and pages, and coalesce CLI calls', async t => {
    const {request, calls} = await fixture(t);
    assert.equal((await request('account', 'GET', 'unpaired')).status, 401);
    const libraries = await Promise.all([request('library'), request('library?page=1'), request('account')]);
    assert.equal(libraries[0].body.items.length, 12);
    assert.equal(libraries[0].body.more, true);
    assert.deepEqual(libraries[1].body.items.map(r => r.id), [112, 113]);
    assert.equal(libraries[1].body.more, false);
    assert.equal(calls.get('user info'), 1);
    assert.equal(calls.get('playlist created'), 1);
    assert.equal(calls.get('playlist collected'), 1);
    const [a, b, c] = await Promise.all([request('tracks?id=100'), request('tracks?id=100'), request('tracks?id=100&page=1')]);
    assert.deepEqual(a, b);
    assert.equal(a.body.items.length, 12);
    assert.equal(a.body.more, true);
    assert.equal(c.body.items[0].id, 1012);
    assert.equal(calls.get('playlist tracks'), 2);
    assert.equal((await request('tracks?id=999')).status, 404);
    const pages = await Promise.all([request('daily'), request('daily?page=2')]);
    assert.equal(pages[1].body.items.length, 4);
    assert.equal(pages[1].body.more, false);
    assert.equal(calls.get('recommend daily'), 1);
});

test('failed reads retry and replacing an account discards its library and daily pages', async t => {
    const {request, auth} = await fixture(t);
    auth.beforeDaily = async () => { throw Error('fixture failure'); };
    assert.equal((await request('daily')).status, 503);
    auth.beforeDaily = null;
    assert.equal((await request('daily')).body.items[0].id, 1000);
    assert.equal((await request('tracks?id=100')).status, 200);
    auth.user = auth.revision = 2;
    assert.equal((await request('tracks?id=100')).status, 404);
    assert.equal((await request('tracks?id=200')).body.items[0].id, 2000);
    assert.equal((await request('daily')).body.items[0].id, 2000);
});

test('logout invalidates in-flight results and QR sign-in can be polled again', async t => {
    const {request, auth} = await fixture(t);
    const reached = deferred(), release = deferred();
    auth.beforeDaily = async () => { reached.resolve(); await release.promise; };
    const oldRead = request('daily');
    await reached.promise;
    assert.deepEqual(await request('logout', 'POST'), {status:200, body:{authenticated:false}});
    release.resolve();
    assert.equal((await oldRead).status, 503);
    assert.deepEqual((await request('account')).body, {authenticated:false});
    assert.equal((await request('daily')).status, 503);
    assert.equal((await request('login', 'POST')).body.authenticated, false);
    auth.user = auth.revision = 2;
    assert.equal((await request('account')).body.id, 2);
    assert.equal((await request('daily')).body.items[0].id, 2000);
});

test('fresh official data renews access, cached-only reads periodically revalidate', async t => {
    const {request, auth, calls} = await fixture(t);
    let now = Date.now();
    t.mock.method(Date, 'now', () => now);
    assert.equal((await request('library')).status, 200);
    now += 13000;
    assert.equal((await request('tracks?id=100')).status, 200);
    assert.equal(calls.get('user info'), 1);
    now += 13000;
    assert.equal((await request('tracks?id=100')).status, 200);
    assert.equal(calls.get('user info'), 2);
    auth.user = null;
    now += 13000;
    assert.equal((await request('tracks?id=100')).status, 503);
});
