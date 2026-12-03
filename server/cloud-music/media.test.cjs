// SPDX-License-Identifier: Apache-2.0
const test = require('node:test');
const assert = require('node:assert/strict');
const {artistGrant, lyricLines, sourceResult, musicCdn, createMedia, rememberTracks} = require('./media.cjs');
const release = require('./artist-releases.json')[0];

test('artist grant binds original recording, artist, timed duration, exact quality and credit', () => {
    const row = {originalId:release.id,name:release.title,fullArtists:[{name:release.artist}],duration:release.duration};
    const [code,grant] = artistGrant(row,'exhigh');
    assert.equal(code,200);
    assert.equal(grant.license,'CC BY 4.0');
    assert.equal(grant.bytes,5005207);
    assert.equal(artistGrant(row,'standard')[0],409);
    assert.equal(artistGrant({...row,duration:123456},'exhigh'),null);
    assert.equal(artistGrant({...row,fullArtists:[]},'exhigh'),null);
});

test('web entitlement, operation, trial, exact quality, CDN and item ID are independent', () => {
    const row = {originalId:42,playFlag:true,downloadFlag:true,duration:210321};
    const item = {id:42,code:200,url:'http://m1.music.126.net/track.mp3',type:'mp3',size:100000,br:128000,level:'standard'};
    const response = (use, override, rights = row, quality = 'standard') =>
        sourceResult(rights,{code:200,data:[{...item,...override}]},quality,use);
    assert.equal(response('play',{} )[1].url,'https://m1.music.126.net/track.mp3');
    assert.equal(response('play',{})[1].durationMs,210321);
    assert.equal(response('play',{},row,'lossless')[0],409);
    assert.equal(response('play',{id:43})[0],403);
    assert.equal(response('play',{}, {...row,playFlag:false,freeTrailFlag:true})[0],403);
    const preview = response('play',{freeTrialInfo:{start:2,end:6}}, {...row,playFlag:false,freeTrailFlag:true})[1];
    assert.equal(preview.trial,true);
    assert.equal(preview.trialStartMs,2000);
    assert.equal(preview.trialEndMs,6000);
    assert.equal(preview.durationMs,undefined);
    assert.equal(response('play',{})[1].trialStartMs,undefined);
    assert.equal(response('download',{freeTrialInfo:{start:0,end:30}})[0],403);
    assert.equal(response('download',{fee:1})[0],403);
    assert.equal(response('download',{}, {...row,downloadFlag:false})[0],403);
    assert.equal(sourceResult(row,{code:301},'standard','download')[1].error,'web_download_login_required');
    assert.equal(sourceResult(row,{code:503},'standard','download')[1].error,'download_lookup_failed');
    assert.equal(musicCdn('https://m1.music.126.net.example.com/'),null);
    assert.equal(musicCdn('https://user@foo.music.126.net/a'),null);
});

test('bound LRC supports repeated marks, sorted times, offsets, fractional timestamps and missing lyrics', () => {
    assert.deepEqual(lyricLines('[ar:Example]\n[offset:+200]\n[00:12.50][00:01.1]A\n[00:04.005]B\n[01:60]Invalid'),[
        {ms:900,text:'A'},{ms:3805,text:'B'},{ms:12300,text:'A'}]);
    assert.deepEqual(lyricLines(null),[]);
});

test('play and download issue separate requests with the requested bitrate',async () => {
    const session = {cache:new Map()};
    rememberTracks(session,[{id:'enc',originalId:42,playFlag:true,downloadFlag:true,artists:[]}]);
    const routes = [];
    const media = createMedia({cached:(_,k,t,load)=>load(),data:()=>{},lookup:async (url,params) => {
        routes.push([url,params]); return {code:301};
    }});
    for (const use of ['play','download']) await media(session,new URL('https://example.test/v1/source?id=42&quality=higher&use='+use));
    assert.deepEqual(routes,[['song/enhance/player/url',{ids:'[42]',br:192000}],['song/enhance/download/url',{id:42,br:192000}]]);
});

test('three-track clients get only time-matched lyrics while older clients keep their original text',async () => {
    const session = {cache:new Map()};
    rememberTracks(session,[{id:'enc',originalId:42}]);
    const first = '[00:01.00]', second = '[00:02.00]', third = '[00:03.00]';
    const source = {lyric:first+'朝\n'+second+'昼\n'+third+'夜',
        romalrc:'[offset:+100]\n[00:01.10]asa\n[00:02.10]hiru\n[00:03.20]unmatched',
        transLyric:first+'早晨\n'+third+'夜晚'};
    const media = createMedia({cached:(_,k,t,load)=>load(),data:()=>source});
    const get = async query => (await media(session,new URL('https://example.test/v1/song?id=42'+query)))[1].lyrics;
    assert.deepEqual(await get('&lyricTracks=3'),[
        {ms:1000,text:'朝\nasa\n早晨'},{ms:2000,text:'昼\nhiru'},{ms:3000,text:'夜\n夜晚'}]);
    assert.deepEqual(await get(''),[{ms:1000,text:'朝'},{ms:2000,text:'昼'},{ms:3000,text:'夜'}]);
    delete source.transLyric;
    delete source.romalrc;
    assert.deepEqual(await get('&lyricTracks=3'),await get(''));
});
