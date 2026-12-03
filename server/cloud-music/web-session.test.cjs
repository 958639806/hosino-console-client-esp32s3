// SPDX-License-Identifier: Apache-2.0
const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const {once} = require('node:events');
const {createDeviceServer,createBrowserAdminServer} = require('./device.cjs');
const {createBrowserServer} = require('./browser-session.cjs');

const pairing = 'test-device-a-not-a-real-pairing-token';
const otherPair = 'test-device-b-not-a-real-pairing-token';
const fakeValue = 'fixture+only/example%with=padding';

test('browser reads expose only the paired owner and withhold a source if the browser switches accounts',async t => {
    let uid=101, reads=0;
    const browser=createBrowserServer(async (route) => {
        if (route==='w/nuser/account/get') {reads++;return {code:200,account:{id:uid}};}
        if (route==='v3/song/detail') return {code:200,privileges:[{id:42,st:0,pl:128000}]};
        assert.equal(route,'song/enhance/player/url');
        uid=202;
        return {code:200,data:[{id:42,code:200,br:128000,size:9000,type:'mp3',level:'standard',
            url:'https://m1.music.126.net/fixture/private.mp3',freeTrialInfo:null}]};
    }).listen(0,'127.0.0.1');
    await once(browser,'listening');t.after(()=>{browser.close();browser.closeAllConnections();});
    const base='http://127.0.0.1:'+browser.address().port;
    assert.equal((await fetch(base+'/status?owner=101&url=example')).status,400);
    assert.equal(reads,0);
    assert.deepEqual(await (await fetch(base+'/status?owner=101')).json(),{status:'ready'});
    assert.deepEqual(await (await fetch(base+'/source?owner=101&id=42&quality=standard')).json(),{status:'mismatch'});
    assert.equal(reads,3);
});
function deferred() { let resolve; const promise = new Promise(done => {resolve=done;}); return {resolve,promise}; }

async function fixture(t, useHttpTransport = false) {
    const directory = fs.mkdtempSync(path.join(os.tmpdir(),'music-web-fixture-'));
    const auth = {
        uid:101, revision:'initial',
        credentialRevision() {return this.revision;},
        async status() {
            if (this.cliFailure) throw Error('CLI unavailable');
            return {authenticated:Boolean(this.uid)};
        },
        async command(args) {
            if (args[0]==='logout') {
                if (this.logoutFailure) return {success:false};
                this.uid=null; this.revision=null; return {success:true};
            }
            if (this.cliFailure) throw Error('CLI unavailable');
            assert.deepEqual(args,['user','info','--output','json']);
            return this.uid ? {code:200,data:{originalId:this.uid,nickname:'Fixture'}} : {code:401};
        }
    };
    const state = {
        account:{code:200,profile:{userId:101},account:{id:101}},
        grant:{id:42,st:0,pl:999000},
        song:{id:42,code:200,br:128000,size:4000000,type:'mp3',level:'standard',url:'http://m1.music.126.net/fixture/audio.mp3'},
        calls:[], async lookup(route,params,value) {
            this.calls.push(route);
            assert.equal(value,fakeValue);
            if (this.hook) await this.hook(route);
            if (route==='w/nuser/account/get') return this.account;
            if (route==='v3/song/detail') {
                assert.equal(params.c,'[{"id":42}]');
                return this.rightsReply || {code:200,privileges:[this.grant]};
            }
            if (route==='song/enhance/download/url') {
                assert.equal(params.id,'42');
                return this.downloadReply || {code:200,data:this.song};
            }
            assert.equal(route,'song/enhance/player/url');
            assert.equal(params.ids,'[42]');
            return this.sourceReply || {code:200,data:[this.song]};
        }
    };
    let server, url, token;
    async function close() {
        if (!server) return;
        const closing = new Promise(resolve => server.close(resolve));
        server.closeAllConnections();
        await closing; server=null;
    }
    async function start(pair=pairing) {
        await close();token=pair;
        const webSession = {directory};
        webSession.browserRead = (owner,source) => state.browserRead(owner,source);
        if (!useHttpTransport) webSession.request = state.lookup.bind(state);
        server=createDeviceServer(auth,pair,{webSession}).listen(0,'127.0.0.1');
        await once(server,'listening');url='http://127.0.0.1:'+server.address().port+'/v1/';
    }
    async function call(route,method='GET',body,options={}) {
        const headers={Authorization:'Bearer '+token,...options.headers};
        if (body!==undefined && !headers['Content-Type']) headers['Content-Type']='application/x-www-form-urlencoded';
        const r=await fetch(url+route,{method,headers,body});
        const payload=await r.text();
        assert.ok(!payload.includes(fakeValue) && !payload.includes('MUSIC_U='));
        return {code:r.status,body:JSON.parse(payload)};
    }
    await start();
    t.after(async () => {await close();fs.rmSync(directory,{recursive:true,force:true});});
    async function bindBrowser() {
        const admin=createBrowserAdminServer(server).listen(0,'127.0.0.1');
        await once(admin,'listening');
        try {
            const result=await fetch('http://127.0.0.1:'+admin.address().port+'/v1/web/authorize-browser?owner=101',{
                method:'POST',headers:{Authorization:'Bearer '+token}
            });
            return (await result.json()).status;
        } finally { admin.close();admin.closeAllConnections(); }
    }
    return {auth,state,start,directory,call,bindBrowser,
        status:async ()=>(await call('web/status')).body.status,
        grant:async ()=>(await call('web/authorize','POST',new URLSearchParams({session:fakeValue}).toString())).body.status,
        forget:async owner=>(await call('web/forget?owner='+owner,'POST','')).body.status,
        source:async (q='standard')=>(await call('web/source?id=42&quality='+q)).body};
}

test('device downloads use the paired download entitlement, exact quality and dedicated URL',async t => {
    const f=await fixture(t);
    await f.grant();
    const download=(q='standard',method='POST',relay=false)=>
        f.call('source?id=42&quality='+q+'&use=download'+(relay?'&relay=1':''),method);
    f.state.grant={id:42,st:0,pl:999000,dl:0};
    assert.equal((await download()).body.error,'web_download_denied');
    f.state.grant.dl=128000;
    assert.equal((await download('higher')).body.error,'quality_unavailable');
    assert.ok(!f.state.calls.includes('song/enhance/download/url'));
    f.state.grant.pl=0;f.state.song.fee=1;f.state.song.payed=1;
    const accepted=await download();
    assert.equal(accepted.code,200);
    assert.equal(accepted.body.bytes,f.state.song.size);
    assert.equal(accepted.body.br,f.state.song.br);
    assert.equal(accepted.body.trial,false);
    assert.equal(accepted.body.url,'https://m1.music.126.net/fixture/audio.mp3');
    assert.equal(accepted.body.relayUrl,undefined);
    const relayed=await download('standard','POST',true);
    assert.equal(relayed.code,200);
    assert.equal(relayed.body.url,accepted.body.url);
    assert.match(relayed.body.relayUrl,/^https:\/\/media\.example\.com\/ncm\/v1\/relay\/[0-9a-f]{32}\/audio\.mp3$/);
    for (const [override,reason] of [
        [{type:'ncm'},'unsupported_download_format'],[{encrypted:true},'unsupported_download_format'],
        [{url:'http://m1.music.126.net/fixture/song.ncm'},'unsupported_download_format'],
        [{freeTrialInfo:{start:0,end:30}},'web_download_refused'],[{level:'exhigh'},'quality_unavailable'],
        [{code:403},'web_download_refused'],[{id:43},'download_lookup_failed']]) {
        f.state.downloadReply={code:200,data:{...f.state.song,...override}};
        const rejected=await download('standard','POST',true);
        assert.equal(rejected.body.error,reason);
        assert.equal(rejected.body.relayUrl,undefined);
    }
    f.state.downloadReply={code:301};assert.equal((await download()).body.error,'web_download_login_expired');
    f.state.downloadReply={code:503};assert.equal((await download()).body.error,'download_lookup_failed');
    delete f.state.downloadReply;assert.equal((await download('standard','GET')).code,200);
    assert.ok(!f.state.calls.includes('song/enhance/player/url'));
    f.state.calls.length=0;
    f.state.hook=async route=>{
        if (route==='song/enhance/download/url') f.auth.revision='refreshed-during-download';
    };
    const stale=await download();
    assert.equal(stale.code,503);assert.equal(stale.body.url,undefined);
    assert.equal(f.state.calls.filter(route=>route==='song/enhance/download/url').length,1);
});

test('browser download never delivers a grant when the browser switches owners',async t => {
    let uid=101,grants=0;
    const browser=createBrowserServer(async route=>{
        if (route==='w/nuser/account/get') return {code:200,account:{id:uid}};
        if (route==='v3/song/detail') return {code:200,privileges:[{id:42,st:0,pl:0,dl:320000}]};
        assert.equal(route,'song/enhance/download/url');grants++;uid=202;
        return {code:200,data:{id:42,code:200,br:320000,size:9000,type:'mp3',url:'https://m1.music.126.net/fixture.mp3'}};
    }).listen(0,'127.0.0.1');
    await once(browser,'listening');t.after(()=>{browser.close();browser.closeAllConnections();});
    const url='http://127.0.0.1:'+browser.address().port+'/download?owner=101&id=42&quality=exhigh';
    assert.equal((await fetch(url)).status,400);assert.equal(grants,0);
    assert.deepEqual(await (await fetch(url,{method:'POST'})).json(),{status:'mismatch'});
    assert.equal(grants,1);
});

test('paired import is owner-bound, survives restart, and never stores or returns a plaintext cookie',async t => {
    const f=await fixture(t);
    assert.equal((await f.call('web/status','GET',undefined,{headers:{Authorization:'Bearer wrong'}})).code,401);
    assert.equal(await f.status(),'missing');
    assert.equal(await f.grant(),'ready');
    const file=path.join(f.directory,fs.readdirSync(f.directory)[0],'101.json');
    assert.ok(!fs.readFileSync(file,'utf8').includes(fakeValue));
    if (process.platform!=='win32') assert.equal(fs.statSync(file).mode & 0o777,0o600);
    await f.start();assert.equal(await f.status(),'ready');
    f.auth.revision='transparent-token-refresh';assert.equal(await f.status(),'ready');
    await f.start(otherPair);assert.equal(await f.status(),'missing');assert.equal(await f.forget(101),'missing');
    await f.start();assert.equal(await f.status(),'ready');
    f.auth.uid=202;f.auth.revision='new';assert.equal(await f.status(),'missing');
    assert.equal(await f.grant(),'mismatch');assert.equal(await f.forget(101),'mismatch');
    f.auth.uid=101;f.auth.revision='again';assert.equal(await f.status(),'ready');
    assert.equal(await f.forget(101),'missing');await f.start();assert.equal(await f.status(),'missing');
});

test('local browser binding requires matching owners, survives restart and stays revoked after forget',async t => {
    const f=await fixture(t);
    f.state.browserRead=async () => ({status:'mismatch'});
    assert.equal((await f.call('web/authorize-browser?owner=101','POST','')).code,404);
    assert.equal(await f.bindBrowser(),'mismatch');
    assert.equal(await f.status(),'missing');
    f.state.browserRead=async (owner,source) => {
        assert.equal(owner,101);
        return source ? {status:'ready',error:'unavailable'} : {status:'ready'};
    };
    assert.equal(await f.bindBrowser(),'ready');
    await f.start();
    assert.equal(await f.status(),'ready');
    assert.equal((await f.source()).error,'unavailable');
    f.auth.uid=202;f.auth.revision='switched';
    assert.equal(await f.status(),'missing');
    f.auth.uid=101;f.auth.revision='back';
    assert.equal(await f.forget(101),'missing');
    await f.start();
    assert.equal(await f.status(),'missing');
});

test('explicit login expiry, account mismatch, CLI interruption and forbidden/transient responses remain distinct',async t => {
    const f=await fixture(t);await f.grant();
    const good=f.state.account;
    for (const [reply,status] of [[{code:403},'retry'],[{code:500},'retry'],[{code:200},'retry'],
        [{code:301},'expired'],[{code:401},'expired'],[{code:200,account:null,profile:null},'expired'],
        [{code:200,account:{id:202}},'mismatch']]) {
        f.state.account=reply;assert.equal(await f.status(),status);
        assert.deepEqual(await f.source(),{status});
    }
    f.auth.cliFailure=true;assert.equal(await f.status(),'retry');f.auth.cliFailure=false;
    f.state.account=good;await f.start();assert.equal(await f.status(),'ready');
    assert.equal((await f.call('logout','POST','')).code,200);
    f.auth.uid=101;f.auth.revision='new';await f.start();assert.equal(await f.status(),'missing');
});

test('failed logout retains the session and successful logout revokes only the confirmed current owner',async t => {
    const f=await fixture(t);
    await f.grant();
    f.auth.logoutFailure=true;
    assert.equal((await f.call('logout','POST','')).code,503);
    await f.start();assert.equal(await f.status(),'ready');
    f.auth.logoutFailure=false;
    f.auth.uid=202;f.auth.revision='second';
    f.state.account={code:200,account:{id:202}};
    assert.equal(await f.grant(),'ready');
    assert.equal((await f.call('logout','POST','')).code,200);
    assert.equal(await f.status(),'missing');
    await f.start();f.auth.uid=202;f.auth.revision='second-again';
    assert.equal(await f.status(),'missing');
    f.auth.uid=101;f.auth.revision='first-again';
    f.state.account={code:200,account:{id:101}};
    assert.equal(await f.status(),'ready');
    f.auth.cliFailure=true;
    assert.equal((await f.call('logout','POST','')).code,200);
    f.auth.cliFailure=false;
    assert.equal(await f.status(),'missing');
    f.auth.uid=101;f.auth.revision='first-restored';
    assert.equal(await f.status(),'ready');
});

test('validates permissions, exact quality, trial and trusted URLs for playback only',async t => {
    const f=await fixture(t);await f.grant();
    assert.deepEqual(await f.source(),{status:'ready',url:'https://m1.music.126.net/fixture/audio.mp3',
        br:128000,format:'mp3',trial:false,trialStartMs:0});
    const item={...f.state.song}, rights={...f.state.grant};
    f.state.rightsReply={code:200,privileges:[rights],songs:[{id:42,dt:254987}]};
    assert.equal((await f.source()).durationMs,254987);
    f.state.rightsReply.songs[0].id=99;
    assert.equal((await f.source()).durationMs,undefined);
    delete f.state.rightsReply;
    f.state.grant.pl=128000;assert.deepEqual(await f.source('higher'),{status:'ready',error:'unavailable'});
    f.state.grant={...rights,pl:0};assert.deepEqual(await f.source(),{status:'ready',error:'unavailable'});
    f.state.grant.freeTrialPrivilege={resConsumable:true,userConsumable:true};
    assert.deepEqual(await f.source(),{status:'retry'});
    f.state.song.freeTrialInfo={start:12.25,end:25.25};assert.equal((await f.source()).trialStartMs,12250);
    assert.equal((await f.source()).trial,true);
    assert.equal((await f.source()).durationMs,13000);
    delete f.state.song.freeTrialInfo.end;
    assert.equal((await f.source()).durationMs,undefined);
    f.state.grant=rights;
    f.state.rightsReply={code:403};assert.deepEqual(await f.source(),{status:'retry'});delete f.state.rightsReply;
    f.state.rightsReply={code:301};assert.deepEqual(await f.source(),{status:'expired'});delete f.state.rightsReply;
    f.state.grant={...rights,st:-200};assert.deepEqual(await f.source(),{status:'ready',error:'unavailable'});
    f.state.grant=rights;
    f.state.song={...item,level:'higher'};assert.deepEqual(await f.source(),{status:'ready',error:'unavailable'});
    f.state.song={...item,type:'flac',br:867000,level:undefined};assert.equal((await f.source('lossless')).format,'flac');
    for (const url of ['https://m1.music.126.net.evil.invalid/a','https://u@m1.music.126.net/a','https://m1.music.126.net:443/a','https://m1.music.126.net/a#frag']) {
        f.state.song={...item,url};assert.deepEqual(await f.source(),{status:'retry'});
    }
    f.state.song={...item,code:-110};assert.deepEqual(await f.source(),{status:'ready',error:'unavailable'});
    f.state.sourceReply={code:403};assert.deepEqual(await f.source(),{status:'retry'});
    f.state.sourceReply={code:401};assert.deepEqual(await f.source(),{status:'expired'});
    assert.equal((await f.call('web/source?id=42&quality=standard&use=download')).code,400);
});

test('forget wins over in-flight imports and source resolution, and owner changes block delivery',async t => {
    const f=await fixture(t);await f.grant();
    const blockOnce=route => {
        const started=deferred(),release=deferred();let seen=false;
        f.state.hook=async where => {if (!seen && where===route) {seen=true;started.resolve();await release.promise;}};
        return {started:started.promise,release:release.resolve};
    };
    let gate=blockOnce('w/nuser/account/get');
    const pendingImport=f.grant();await gate.started;
    assert.equal(await f.forget(101),'missing');gate.release();
    assert.equal(await pendingImport,'retry');assert.equal(await f.status(),'missing');
    await f.grant();gate=blockOnce('song/enhance/player/url');
    const pendingSource=f.source();await gate.started;await f.forget(101);gate.release();
    assert.deepEqual(await pendingSource,{status:'retry'});
    await f.grant();gate=blockOnce('song/enhance/player/url');
    const changing=f.source();await gate.started;f.auth.uid=202;gate.release();
    assert.deepEqual(await changing,{status:'mismatch'});
    f.auth.uid=101;gate=blockOnce('w/nuser/account/get');
    const old=f.grant();await gate.started;await f.call('logout','POST','');gate.release();
    assert.equal(await old,'retry');
    f.auth.uid=101;f.auth.revision='relogin';await f.start();assert.equal(await f.status(),'missing');
});

test('HTTP input accepts only one bounded, percent-encoded cookie value and explicit owner for forget',async t => {
    const f=await fixture(t);
    for (const form of ['session=MUSIC_U%3Dwrong','session=a%0d%0ax','session=a%3Bb','session=foo&session=bar',
        'foo=bar','session=%ZZ','session='+('Z'.repeat(3960))]) {
        assert.equal((await f.call('web/authorize','POST',form)).code,400);
    }
    assert.equal((await f.call('web/authorize','POST','session=foo',{headers:{'Content-Type':'application/json'}})).code,400);
    assert.equal((await f.call('web/forget','POST','')).code,400);
    assert.equal((await f.call('web/forget?owner=101','POST','nonempty')).code,400);
    assert.equal((await f.call('web/status','POST','')).code,405);
});

test('production HTTP transport sends the cookie only to the web account origin and preserves it on failure',async t => {
    const f = await fixture(t,true), original = globalThis.fetch;
    let httpStatus=200, calls=0;
    t.mock.method(globalThis,'fetch',(input,options) => {
        const url = new URL(input);
        if (url.hostname === '127.0.0.1') return original(input,options);
        assert.equal(url.origin,'https://music.163.com');
        assert.equal(url.pathname,'/api/w/nuser/account/get');
        assert.equal(options.headers.Cookie,'MUSIC_U='+fakeValue);
        assert.equal(options.headers.Authorization,undefined);
        assert.equal(options.redirect,'error');
        assert.ok(!url.href.includes(fakeValue));calls++;
        return Promise.resolve(Response.json({code:200,account:{id:101}},{status:httpStatus}));
    });
    assert.equal(await f.grant(),'ready');
    httpStatus=403;assert.equal(await f.status(),'retry');
    httpStatus=503;assert.equal(await f.status(),'retry');
    httpStatus=401;assert.equal(await f.status(),'expired');
    httpStatus=200;await f.start();assert.equal(await f.status(),'ready');
    assert.equal(calls,5);
});
