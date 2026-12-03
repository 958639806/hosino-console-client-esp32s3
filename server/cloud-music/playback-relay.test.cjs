// SPDX-License-Identifier: Apache-2.0
const test = require('node:test');
const assert = require('node:assert/strict');
const http = require('node:http'), {EventEmitter,once} = require('node:events'), {Readable} = require('node:stream');
const {createPlaybackRelay} = require('./playback-relay.cjs');

test('relay accepts issued exact playback scope, validates ranges and origin headers, expires and revokes',async t => {
    let session={owner:1,revision:'one'}, now=Date.now(), malformed=false;
    t.mock.method(Date,'now',()=>now);
    let seen;
    function upstream(url,options,callback) {
        seen=options;
        const client = new EventEmitter();
        client.setTimeout=()=>{};
        client.end=()=> {
            const body=Buffer.from('0123456789');
            const data=options.headers.Range ? body.subarray(2,5) : body;
            const upstreamStream=Readable.from(options.method==='HEAD' ? [] : [data]);
            upstreamStream.statusCode=malformed ? 302 : options.headers.Range ? 206 : 200;
            upstreamStream.headers={'content-length':String(data.length),'content-type':'audio/mpeg'};
            if(options.headers.Range)upstreamStream.headers['content-range']='bytes 2-4/10';
            callback(upstreamStream);
        };
        return client;
    }
    const relay=createPlaybackRelay(()=>session,upstream),source={provider:'netease',format:'mp3',bytes:10,url:'https://m1.music.126.net/a'};
    const base=http.createServer((req,res)=>relay.serve(req,res)).listen(0,'127.0.0.1'); await once(base,'listening');
    t.after(()=>new Promise(done=>base.close(done)));
    const src=relay.issue(source,session);
    const url='http://127.0.0.1:'+base.address().port+new URL(src).pathname.slice(4);
    assert.equal(relay.issue({...source,provider:'artist'},session),undefined);
    assert.equal((await fetch(url+'?url=example')).status,404);
    const a=await fetch(url); assert.equal(a.status,200); assert.equal(await a.text(),'0123456789');
    const b=await fetch(url,{headers:{Range:'bytes=2-4','Authorization':'Bearer private'}});assert.equal(b.status,206);
    assert.equal(b.headers.get('content-range'),'bytes 2-4/10');assert.equal(await b.text(),'234');
    assert.equal(seen.headers.Authorization,undefined);
    assert.deepEqual(seen.headers,{'Accept-Encoding':'identity',Range:'bytes=2-4'});
    assert.equal((await fetch(url,{method:'HEAD'})).status,200);
    assert.equal((await fetch(url,{headers:{Range:'bytes=11-'}})).status,416);
    malformed=true; assert.equal((await fetch(url)).status,502);malformed=false;
    session={...session};assert.equal((await fetch(url)).status,404);
    const url2=url.replace(/\/([a-f0-9]{32})\//,'/'+relay.issue(source,session).split('/').at(-2)+'/');
    now+=180001;assert.equal((await fetch(url2)).status,404);
    const url3=url.replace(/\/([a-f0-9]{32})\//,'/'+relay.issue(source,session).split('/').at(-2)+'/');
    relay.revoke();assert.equal((await fetch(url3)).status,404);
});
