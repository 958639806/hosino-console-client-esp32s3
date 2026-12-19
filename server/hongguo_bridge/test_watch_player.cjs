'use strict';
const test=require('node:test');
const assert=require('node:assert/strict');
const fs=require('node:fs'),path=require('node:path'),os=require('node:os');
const {validate,confirm,guard,verify,lossless,watchQuality,guestState,mediaEdge,mediaGet}=require('./watch_player.cjs');
const sid='7100000000000000001', eid='7100000000000000006';
const q={series_id:sid,episode_id:eid,number:6};
const detail={series_id:sid,pay_info:{pay_type:0},age_gate:0,
  video_list:[{vid_index:6,series_id:sid,vid:eid,duration:70,disable_play:false}]};
const listing=d=>JSON.stringify({code:0,data:{[sid]:{video_data:d}}});
test('reject arbitrary media references, missing selectors and ambiguous indices',()=>{
  validate(q);
  for(const x of [{number:0},{number:1.1},{number:'6'},{number:4097},{series_id:4},
    {url:'file:///fake'},{episode_id:null},{access:'guest'}])
    assert.throws(()=>validate({...q,...x}),/bad_id/);
});
test('retain the exact 64-bit identifier and do not rewrite quoted text',()=>{
  const raw='{"series_id":'+sid+',"label":"\\"series_id\\":'+sid+'"}';
  assert.deepEqual(JSON.parse(lossless(raw)),{series_id:sid,label:'"series_id":'+sid});
  assert.equal(confirm(q,listing(detail).replace('"series_id":"'+sid+'"','"series_id":'+sid)),70);
});
test('the watch preference changes only resolution and cannot select a different episode',()=>{
  const opts=Object.freeze({fixture:true});
  const api={fetch:(...args)=>args};
  watchQuality(api,eid);
  assert.deepEqual(api.fetch(eid,'best',opts),[eid,'360p',opts]);
  assert.deepEqual(api.fetch(eid,'480p',opts),[eid,'480p',opts]);
  assert.throws(()=>api.fetch(sid,'best',opts),/unavailable/);
});
test('only an explicit free, playable record can be staged',()=>{
  assert.equal(confirm(q,listing(detail)),70);
  for(const change of [{pay_info:undefined},{pay_info:{pay_type:1}},{pay_type:2},{pay_info:{pay_type:'0'}},
    {vip_only:true},{age_gate:1},{disable_play:true},{need_login:true}]){
    assert.throws(()=>confirm(q,listing({...detail,...change})),/restricted/);
  }
  for(const change of [{disable_play:null},{disable_play:undefined},{disable_play:0},{disable_play:true},
    {pay_type:1},{is_locked:true},{need_pay:true},{pay_required:true},{age_gate:1}]){
    const video_list=[{...detail.video_list[0],...change}];
    assert.throws(()=>confirm(q,listing({...detail,video_list})),/restricted/);
  }
});
test('reject a different series, episode ID, episode number or sample',()=>{
  const row=detail.video_list[0];
  for (const video_list of [[row,row],[{...row,vid_index:7}],[{...row,vid:sid}],[{...row,series_id:eid}],
    [{...row,duration:0}],[{...row,duration:601}],[{...row,vid_index:'6x'}]]) {
    assert.throws(()=>confirm(q,listing({...detail,video_list})),/unavailable/);
  }
});
const req={method:'POST',url:'https://api5-normal-sinfonlinea.fqnovel.com/novel/player/multi_video_detail/v1',
  body:Buffer.from(JSON.stringify({series_id:sid}))};
const media='https://source.qznovelvod.com/a/clip.mp4?x=a%20b&t=2';
const handoff=media.replace('source.qznovelvod.com','7'.repeat(32)+'.v.smtcdns.com');
const start=async receive=>{
  const body=Buffer.from(listing(detail));
  const net={send:async r=>{
    assert.equal(r.followRedirect,false);
    return {status:200,body,text:()=>body.toString()};
  }};
  const g=guard(q,net,receive);
  await net.send(req);
  await net.send({url:'https://log5-applog-lf.fqnovel.com/service/2/device_register/',method:'POST'});
  await net.send({url:'https://reading.snssdk.com/novel/player/video_model/v1/',method:'POST',
    body:Buffer.from(JSON.stringify({video_id:eid}))});
  return {g,fetch:()=>net.send({url:media,method:'GET'})};
};
test('one signed asset can move to a trusted edge before the empty 302 body is inspected',async()=>{
  for(const target of [handoff,media.replace('source.','second.')]){
    const visited=[];
    const {g,fetch}=await start(async u=>{
      visited.push(u.href);
      return visited.length===1?{status:302,headers:{location:target},body:Buffer.alloc(0)}:
        {status:200,body:Buffer.from('sample')};
    });
    assert.equal((await fetch()).body.toString(),'sample');
    assert.deepEqual(visited,[media,target]);
    assert.equal(g.complete(),true);
  }
});
test('asset handoff cannot change credentials, object, scheme, destination class or query',()=>{
  for (const bad of [undefined,media,handoff.replace('https:','http:'),handoff.replace('https://','https://user@'),
    handoff.replace('.com/','.com:444/'),handoff.replace('.com/','.com.invalid/'),handoff.replace('.com/','.com/../'),
    handoff.replace('/a/','/b/'),handoff.replace('t=2','t=3'),handoff.replace('7.','.'),handoff+'#',
    handoff.replace('%20','+'),handoff+'\n','https://localhost/a/clip.mp4?x=a%20b&t=2',
    'https://127.0.0.1/a/clip.mp4?x=a%20b&t=2','//edge.example/']) {
    assert.throws(()=>mediaEdge(new URL(media),bad));
  }
});
test('dispatch must wrap the original host, asset and every signed parameter exactly once',()=>{
  const origin=new URL('https://v1-example-video.qznovelvod.com/data/ep6/?a=1&b=2&b=3&c=foo%20bar');
  const target='https://'+'x'.repeat(43)+'.bdcgslb.com/'+origin.hostname+
    '/data/ep6/?bdcdn_rkey=opaque&b=3&b=2&c=foo+bar&jump_ttl=60&a=1';
  assert.equal(mediaEdge(origin,target).href,target);
  for (const bad of [target.replace('.com/','.com.example/'),target.replace('/v1-','/v8-'),
    target.replace('/ep6/','/ep7/'),target.replace('&b=2',''),target.replace('b=3','b=2'),
    target.replace('a=1','a=7'),target+'&a=1',target+'&new=1',target+'&jump_ttl=2',
    target.replace('jump_ttl=60','jump_ttl=abc'),target.replace('bdcdn_rkey=opaque&',''),
    target.replace('=opaque','=opaque%0a'),target.replace('https://','http://'),
    target.replace('https://','https://x@'),target.replace('v1-','../v1-')]) {
    assert.throws(()=>mediaEdge(origin,bad));
  }
  assert.throws(()=>mediaEdge(origin,target,307));
  const encoded=Buffer.from(origin.hostname).toString('base64');
  const routed=target.replace('bdcgslb.com','vegslb.com').replace('jump_ttl=60','real_host='+encoded)
                     .replace('xxx','XxX');
  assert.equal(mediaEdge(origin,routed).href,new URL(routed).href);
  for(const bad of [routed.replace(encoded,Buffer.from('other.example').toString('base64')),
                    routed.replace('/data/','/DATA/'),routed.replace('vegslb.com','bdcgslb.com'),
                    routed.replace('real_host=','jump_ttl='),routed.replace('vegslb.com','vegslb.com:443')])
    assert.throws(()=>mediaEdge(origin,bad));
});
test('stop at the second redirect, 403 or 429 with no alternate address',async()=>{
  for (const [code,reason] of [[302,/unavailable/],[403,/restricted/],[429,/retry/],[503,/retry/]]){
    let calls=0;
    const {g,fetch}=await start(async()=>({status:++calls===1?302:code,headers:{location:handoff}}));
    await assert.rejects(fetch,reason);
    await assert.rejects(fetch,reason);
    assert.equal(calls,2);
    assert.equal(g.complete(),false);
  }
});
test('discard oversize and incomplete bodies, never forward catalogue headers',async t=>{
  const {EventEmitter}=require('node:events');
  const https=require('node:https');
  let response;
  t.mock.method(https,'get',(u,opts,cb)=>{
    assert.deepEqual(opts.headers,{'user-agent':'Mozilla/5.0'});
    const req=new EventEmitter();
    queueMicrotask(()=>{
      const res=Object.assign(new EventEmitter(),{destroy:()=>{},statusCode:200,complete:true,headers:{}},response);
      cb(res);
      res.emit('data',Buffer.from('123'));
      res.emit('end');
    });
    return req;
  });
  response={headers:{'content-length':'3'}};
  assert.equal((await mediaGet(new URL(media),1500)).body.length,3);
  for (response of [{headers:{'content-length':'4'}},{complete:false},{headers:{'content-length':'25165825'}}])
    await assert.rejects(()=>mediaGet(new URL(media),1500),/unavailable/);
});
test('stop on upstream rejection or empty reply without a second attempt',async()=>{
  for(const status of [401,403,429,503,200]){
    let calls=0;
    const net={send:async()=>{calls++;return {status,body:Buffer.alloc(0)}}};
    const g=guard(q,net);
    for(let n=0;n<2;n++)await assert.rejects(()=>net.send(req),status===401||status===403?/restricted/:/retry/);
    assert.equal(calls,1);
    assert.equal(g.complete(),false);
  }
});
test('unexpected origins, identity headers and injected operations never reach transport',async()=>{
  for(const change of [{url:'https://api5-normal-sinfonlinea.fqnovel.com.attacker.example/'},
    {url:'http://127.0.0.1/'},{headers:{Cookie:'fixture'}},{headers:{AUTHORIZATION:'fixture'}},
    {url:req.url+'#fragment'},{body:Buffer.from(JSON.stringify({series_id:eid}))},{method:'GET'}]) {
    let calls=0; const net={send:async()=>{calls++;}};guard(q,net);
    await assert.rejects(()=>net.send({...req,...change}));
    assert.equal(calls,0);
  }
});
test('do not load unpinned modules, profiles or an incomplete installation',()=>{
  const folder=fs.mkdtempSync(path.join(os.tmpdir(),'watch-player-test-'));
  try {assert.throws(()=>verify(folder));}
  finally {fs.rmdirSync(folder);}
});
test('reuse the anonymous catalogue identity, never a personal account or API key',()=>{
  const parent=fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(),'watch-public-test-')));
  try {
    const work=path.join(parent,'select-example');
    const guest=guestState(work);
    const file=path.join(guest,'server','config','apikeys.json');
    fs.mkdirSync(path.dirname(file),{recursive:true,mode:0o700});
    const profile={keys:[],device_id:'1000000000000000'};
    fs.writeFileSync(file,JSON.stringify(profile),{mode:0o600});
    assert.equal(guestState(work),guest);
    for (const invalid of [{keys:['fixture']},{admin_token:'fixture'},{device_id:'bad'}]) {
      fs.writeFileSync(file,JSON.stringify({...profile,...invalid}));
      assert.throws(()=>guestState(work),/restricted/);
    }
  } finally {fs.rmSync(parent,{recursive:true,force:true});}
});
test('offline validation of pinned original checkout',{skip:!process.env.HG_PLAYER_TEST_ROOT},()=>{
  const root=fs.realpathSync(process.env.HG_PLAYER_TEST_ROOT);
  assert.equal(verify(root),root);
  const tmp=fs.mkdtempSync(path.join(os.tmpdir(),'watch-player-test-'));
  try {
    fs.cpSync(root,tmp,{recursive:true});
    fs.writeFileSync(path.join(tmp,'unexpected.txt'),'test');
    assert.throws(()=>verify(tmp));
    fs.unlinkSync(path.join(tmp,'unexpected.txt'));
    fs.appendFileSync(path.join(tmp,'server/src/server.js'),'// changed');
    assert.throws(()=>verify(tmp));
  } finally {fs.rmSync(tmp,{force:true,recursive:true});}
});
