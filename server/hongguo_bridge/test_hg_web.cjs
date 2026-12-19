'use strict';
// Offline only. Set HG_WEB_TEST_ROOT to the pinned dependency directory to
// exercise the real Client parsers behind an in-memory fixture transport.
const assert = require('node:assert/strict');
const path = require('node:path');
const fs = require('node:fs');
const os = require('node:os');
const {spawnSync} = require('node:child_process');
const adapter = require('./hg_web.cjs');
const sid='7000000000000000001', a='7100000000000000001', b='7100000000000000006';
const input={op:'catalogue',series_id:sid};
const search={op:'search',query:'合成测试',offset:0,limit:7};
const detail=()=>({meta:{series_id:sid,title:'合成案例',episode_cnt:106},episodes:[
  {index:6,vid:b,duration:82,playable:true,secret:'not-for-output'},
  {index:1,vid:a,duration:0}
]});
const upstreamPage=()=>({code:0,data:{[sid]:{video_data:{
  series_title:'合成案例',series_id:sid,episode_cnt:106,
  video_list:detail().episodes.map(r=>({vid_index:r.index,vid:r.vid,duration:r.duration,series_id:sid}))
}}}});
const expected={status:'ready',series_id:sid,title:'合成案例',total:106,
  items:[{number:1,episode_id:a,duration_ms:0},{number:6,episode_id:b,duration_ms:82000}]};
const item=(id,title)=>({book_id:id,video_detail:{episode_cnt:17,series_title:title,series_intro:'剧情简介'},
  video_data:[{copyright:'制作方',cover:'https://p3-novel.byteimg.com/cover.jpg'}]});
const tab=(id,title,more)=>({code:0,search_tabs:[{data:[item(id,title)],has_more:more,next_offset:10}]});
const code=e=>adapter.errorReply(e).error;

async function fixture(root,kind) {
  // No HTTP socket, DNS lookup or remote fallback is allowed in these tests.
  const net=require('node:net');
  net.Socket.prototype.connect=()=>{throw Error('network disabled');};
  global.fetch=()=>{throw Error('network disabled');};
  const request = kind.startsWith('search') ? {...search,offset:1,limit:1} : input;
  adapter.verify(root);
  const http=require(path.join(root,'server/src/util/http.js'));
  let requests=0;
  http.send=async req=>{
    requests++;
    assert.equal(req.followRedirect,false);
    assert.equal(req.timeoutMs,9000);
    let body=upstreamPage(),status=200;
    if(kind==='bad-series')body.data[sid].video_data.video_list[0].series_id=b;
    if(kind==='unsafe-id')body.data[sid].video_data.video_list[1].vid=Number(a);
    if(kind==='empty')body={code:0,data:{}};
    if(kind==='blank')body=null;
    if(kind==='risk')body={code:110001,message:'device_id rejected'};
    if(kind==='login')body={code:401};
    if(kind==='unauthorized')status=403;
    if(kind==='redirect')status=302;
    if(kind==='limit')status=429;
    if(kind==='timeout')throw Error('private diagnostic not for caller');
    if(kind==='search'||kind==='search-denied'){
      const url=new URL(req.url);
      assert.equal(url.searchParams.get('query'),search.query);
      assert.equal(url.searchParams.get('offset'),requests===1?'0':'10');
      body=requests===1?tab(sid,'第一个',true):tab(b,'第二个',false);
      if(kind==='search-denied' && requests>1)status=403;
    }
    let text=body===null?'':JSON.stringify(body);
    if(kind==='number-series'||kind==='rounded-sibling')
      text=text.replace('"series_id":"'+sid+'"','"series_id":'+(kind==='number-series'?sid:'7000000000000000002'));
    return new http.Resp(status,Buffer.from(text),{});
  };
  const {Readable}=require('node:stream');
  const reply=await adapter.main([root],Readable.from([JSON.stringify(request)]));
  process.stdout.write(JSON.stringify({reply,requests}));
}

if (process.argv[2]==='--fixture') {
  fixture(process.argv[3],process.argv[4]).catch(()=>{process.exitCode=1;});
} else {
  const test=require('node:test');
  test('preserve unquoted 64-bit series ids and never rewrite a quoted title',()=>{
    const title=JSON.stringify({series_id: 7})+' "series_id":7000000000000000002';
    const raw='{"title":'+JSON.stringify(title)+',"series_id": '+sid+'}';
    assert.deepEqual(JSON.parse(adapter.losslessSeries(raw)),{title,series_id:sid});
  });
  test('pinned closure agrees with the release manifest when present',()=>{
    const lock=path.join(__dirname,'hg_web.lock.json');
    if(fs.existsSync(lock)) assert.deepEqual(adapter.FILES,JSON.parse(fs.readFileSync(lock,'utf8')));
    assert.equal(Object.keys(adapter.FILES).length,16);
  });
  test('only a numeric series ID or a bounded search is accepted',()=>{
    adapter.validate(input);adapter.validate(search);
    for (const req of [null,{}, {op:'play',series_id:sid},{...input,series_id:Number(sid)},
      {...input,series_id:'０'.repeat(19)}, {...input,series_id:'0'.repeat(19)},
      {...input,token:'ignored'}, {...search,query:' '}, {...search,query:'x'.repeat(49)},
      {...search,limit:41}, {...search,offset:-1}, {...search,limit:true}]){
      assert.throws(()=>adapter.validate(req), e=>code(e)==='bad_id');
    }
  });
  test('preserves sparse real indices, returns no playback claims',()=>{
    assert.deepEqual(adapter.catalogue(sid,detail()),expected);
    for (const duration of [-1,null,'100',false,1.5,2147484]) {
      const data=detail();data.episodes[0].duration=duration;
      assert.equal(adapter.catalogue(sid,data).items[1].duration_ms,0);
    }
  });
  test('wrong series, conflicting IDs/numbers and unusable metadata reject the batch',()=>{
    for (const mutate of [
      d=>d.meta.series_id=b, d=>d.episodes[0].series_id=b, d=>d.episodes[0].vid=a,
      d=>d.episodes[0].vid=Number(b),d=>d.episodes[0].index=1,d=>d.episodes[1].index=0,
      d=>d.episodes[0].index=107,d=>d.episodes[0].index=1.5,d=>d.episodes=[],
      d=>d.meta.episode_cnt=4097,d=>d.meta.title='https://invalid.example/media.mp4'
    ]) {
      const data=detail();mutate(data);
      assert.throws(()=>adapter.catalogue(sid,data),e=>code(e)==='unavailable');
    }
  });
  test('search metadata strips unsafe or unknown fields and deduplicates IDs',()=>{
    const row={series_id:sid,title:' 一部剧 ',copyright:' 演播室 ',abstract:'第 1 部',episode_cnt:60,
      cover:'https://p3-novel.byteimg.com/poster.jpg',vid:a};
    const result=adapter.search({items:[row,row,{series_id:a,title:'另一部'},null,{title:'没有编号'}]},7);
    assert.deepEqual(result.items,[{id:sid,title:'一部剧',author:'演播室',intro:'第 1 部',total:60,cover:row.cover},
      {id:a,title:'另一部',author:'',intro:'',total:0,cover:''}]);
    for (const cover of ['http://p3-novel.byteimg.com/p.png','https://p3-novel.byteimg.com/p.mp4',
      'https://v3.qznovelvod.com/p.mp4','https://p3-novel.byteimg.com/p?token=secret',
      'https://localhost/p.jpg','https://p3-novel.byteimg.com@evil.invalid/p.jpg']){
      const r=adapter.search({items:[{...row,cover,abstract:'https://invalid.example/p.mp4'}]},1);
      assert.equal(r.items[0].cover,''); assert.equal(r.items[0].intro,'');
    }
  });
  test('denial and account paths stop at the transport boundary',async()=>{
    const http={send(){throw Error('must not be reached');}};
    const device={},safety={checkResponse(){}};
    adapter.guard(input,http,device,safety);
    assert.throws(()=>device.rotateDeviceId(),e=>code(e)==='restricted');
    assert.throws(()=>safety.sleep(1),e=>code(e)==='retry');
    for(const url of ['https://localhost/','https://api5-normal-sinfonlinea.fqnovel.com/other']){
      const h={send(){throw Error('must not be reached');}};
      adapter.guard(input,h,{},safety);
      await assert.rejects(h.send({url,headers:{Authorization:'never'}}),e=>code(e)==='restricted');
    }
  });
  const root=process.env.HG_WEB_TEST_ROOT;
  test('original v1.4.1 high-level methods, read-only source, one private state, offline',
    {skip:!root,timeout:45000},()=>{
      const dir=fs.realpathSync(root), home=fs.mkdtempSync(path.join(os.tmpdir(),'hg-web-state-'));
      fs.chmodSync(home,0o700);
      const state=path.join(home,'server','config','apikeys.json');
      const run=(script,args,cwd=home,stdin='')=>{
        const protect=Number(process.versions.node.split('.')[0])>=23 ?
          ['--permission','--allow-fs-read=*','--allow-fs-write='+home]:[];
        const command=spawnSync(process.execPath,[...protect,'--no-addons','--no-global-search-paths',
          script,...args],{encoding:'utf8',input:stdin,timeout:8000,cwd,
          env:{HOME:cwd,SYSTEMROOT:process.env.SYSTEMROOT||'',HONGGUO_HOST:'invalid.example',
            HONGGUO_CONFIG:'invalid.json',HONGGUO_SESSION_API_KEY:'must-not-be-used'}});
        assert.equal(command.status,0);
        assert.equal(command.stderr,'');
        return JSON.parse(command.stdout);
      };
      try {
        const script=path.join(__dirname,'hg_web.cjs');
        assert.deepEqual(run(script,[dir,'--self-test']),{status:'ready',api:1,version:'1.4.1'});
        assert.deepEqual(fs.readdirSync(home),[]);
        assert.deepEqual(run(script,[dir],dir,JSON.stringify(input)),{status:'error',error:'unavailable'});
        assert.deepEqual(run(script,[dir],home,'not JSON'),{status:'error',error:'bad_id'});
        assert.deepEqual(run(script,[dir],home,'x'.repeat(4200)),{status:'error',error:'bad_id'});
        assert.deepEqual(fs.readdirSync(home),[]);
        const call=kind=>run(__filename,['--fixture',dir,kind]);
        assert.deepEqual(call('catalogue'),{reply:expected,requests:1});
        assert.deepEqual(call('number-series'),{reply:expected,requests:1});
        assert.deepEqual(call('rounded-sibling'),{reply:{status:'error',error:'unavailable'},requests:1});
        const digest=()=>require('node:crypto').createHash('sha256').update(fs.readFileSync(state)).digest('hex');
        const first=digest();
        assert.deepEqual(call('search'),{requests:2,reply:{status:'ready',items:[
          {id:b,title:'第二个',author:'制作方',intro:'剧情简介',total:17,cover:'https://p3-novel.byteimg.com/cover.jpg'}
        ]}});
        for(const [kind,error] of Object.entries({'bad-series':'unavailable','unsafe-id':'unavailable',
          empty:'retry',blank:'retry',risk:'restricted',login:'restricted',unauthorized:'restricted',
          redirect:'unavailable',limit:'restricted',timeout:'retry','search-denied':'restricted'})){
          const got=call(kind);
          assert.deepEqual(got,{requests:kind==='search-denied'?2:1,reply:{status:'error',error}},kind);
          assert.equal(first===digest(),true,'the anonymous state must not rotate');
        }
        fs.writeFileSync(state,'{}');
        assert.deepEqual(call('catalogue'),{requests:0,reply:{status:'error',error:'unavailable'}});
        assert.equal(fs.readFileSync(state,'utf8'),'{}');
        adapter.verify(dir);
      } finally { fs.rmSync(home,{recursive:true,force:true}); }
    });
}
