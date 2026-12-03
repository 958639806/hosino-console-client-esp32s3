// SPDX-License-Identifier: Apache-2.0
// First-party requests stay bound to the paired owner and an allowlisted route.
// Browser authentication stays in its normal, private Chrome profile.
const http = require('node:http');
const fs = require('node:fs');
const {identity,resolveSource} = require('./web-session.cjs');
const {resolveDownload} = require('./web-download.cjs');

const qualities = ['standard','higher','exhigh','lossless'];
const allowed = new Set(['w/nuser/account/get','v3/song/detail','song/enhance/player/url','song/enhance/download/url']);
const origin = 'https://music.163.com';
const isId = text => /^[1-9][0-9]*$/.test(text) && Number.isSafeInteger(Number(text));

function reader(socketPath) {
    return (owner,source) => new Promise((resolve,reject) => {
        const params = new URLSearchParams({owner:String(owner)});
        if (source) {
            params.set('id',String(source.id));
            params.set('quality',source.quality);
        }
        const route = !source ? '/status' : source.download ? '/download' : '/source';
        const req = http.request({socketPath,path:route+'?'+params,method:route==='/download'?'POST':'GET',
            signal:AbortSignal.timeout(12500)},res => {
            let body = '';
            res.setEncoding('utf8');
            res.on('error',reject);
            res.on('data',part => {
                body += part;
                if (body.length > 4096) res.destroy(Error('Oversized browser result'));
            });
            res.on('end',() => {
                try {
                    if (res.statusCode !== 200) throw Error('Browser unavailable');
                    resolve(JSON.parse(body));
                } catch (err) { reject(err); }
            });
        });
        req.on('error',reject);
        req.end();
    });
}

function createBrowserServer(request) {
    let active = 0;
    return http.createServer(async (req,res) => {
        const reply = (code,payload) => {
            res.writeHead(code,{'Content-Type':'application/json','Cache-Control':'no-store'});
            res.end(JSON.stringify(payload));
        };
        let url;
        try { url = new URL(req.url,'http://localhost'); }
        catch { return reply(400,{status:'retry'}); }
        const params = url.searchParams, download = url.pathname === '/download';
        const source = download || url.pathname === '/source';
        const owner = params.get('owner'), id = params.get('id'), quality = params.get('quality');
        if (req.method !== (download?'POST':'GET') || (!source && url.pathname !== '/status') ||
            (req.headers['content-length'] || '0') !== '0' || req.headers['transfer-encoding'] ||
            [...params.keys()].sort().join(',') !== (source?'id,owner,quality':'owner') ||
            !isId(owner) || (source && (!isId(id) || !qualities.includes(quality)))) {
            return reply(400,{status:'retry'});
        }
        if (active >= 4) return reply(429,{status:'retry'});
        active++;
        try {
            const check = async () => identity(await request('w/nuser/account/get',{t:String(Date.now())}),Number(owner));
            let status = await check();
            let result = {status};
            if (status === 'ready' && source) {
                result = await (download?resolveDownload:resolveSource)(request,null,Number(id),quality);
                status = await check();
                if (status !== 'ready') result = {status};
            }
            reply(200,result);
        } catch { reply(503,{status:'retry'}); }
        finally { active--; }
    });
}

async function run() {
    const {chromium} = require('playwright-core');
    const context = await chromium.launchPersistentContext(process.env.NCM_BROWSER_PROFILE,{
        executablePath:'/usr/bin/google-chrome-stable',chromiumSandbox:true,headless:false,
        viewport:null,timeout:30000,
        args:['--lang=zh-CN','--no-default-browser-check','--window-position=0,0','--window-size=1180,800','--restore-last-session']
    });
    // Use a plain first-party document for same-origin fetch. Leave the login
    // tab in the foreground. The reader never needs the DOM of a login page.
    const readerUrl = origin+'/robots.txt';
    const home = context.pages().find(p=>p.url().startsWith(origin+'/') && p.url() !== readerUrl) ||
        context.pages().find(p=>p.url()==='about:blank') || await context.newPage();
    if (!home.url().startsWith(origin+'/')) await home.goto(origin,{waitUntil:'domcontentloaded',timeout:10000}).catch(()=>{});
    let pendingPage;
    async function openPage() {
        const page = context.pages().find(p=>p!==home && p.url()===readerUrl) || await context.newPage();
        try {
            await page.goto(readerUrl,{waitUntil:'domcontentloaded',timeout:10000});
            if (page.url() !== readerUrl) throw Error('Unexpected reader origin');
            if (!home.isClosed()) await home.bringToFront();
            return page;
        } catch (err) { await page.close(); throw err; }
    }
    async function request(route,params) {
        if (!allowed.has(route)) throw Error('Unknown read');
        pendingPage ??= openPage().catch(err=>{pendingPage=undefined;throw err;});
        const page = await pendingPage;
        if (page.isClosed() || page.url() !== readerUrl) {
            pendingPage=undefined;
            throw Error('Browser reader changed');
        }
        const path = '/api/'+route+'?'+new URLSearchParams(params);
        return page.evaluate(async ({origin,path}) => {
            if (location.origin !== origin || location.pathname !== '/robots.txt') throw Error('Reader moved');
            const res = await fetch(path,{credentials:'same-origin',redirect:'error',cache:'no-store',
                signal:AbortSignal.timeout(5000)});
            if (res.status === 401) return {code:401};
            if (res.status !== 200) throw Error('Read unavailable');
            const reader = res.body.getReader(), decoder = new TextDecoder();
            let size = 0, text = '';
            for (;;) {
                const {done,value} = await reader.read();
                if (done) break;
                size += value.length;
                if (size>65536) { await reader.cancel(); throw Error('Response too large'); }
                text += decoder.decode(value,{stream:true});
            }
            return JSON.parse(text+decoder.decode());
        },{origin,path});
    }
    const sock = process.env.NCM_BROWSER_SOCKET;
    if (fs.existsSync(sock)) {
        if (!fs.lstatSync(sock).isSocket()) throw Error('Unexpected socket path');
        fs.unlinkSync(sock);
    }
    const server = createBrowserServer(request);
    server.listen(sock,()=>fs.chmodSync(sock,0o660));
    context.once('close',()=>{server.close();});
    const stop = async () => {server.close();await context.close();};
    process.once('SIGTERM',stop);
    process.once('SIGINT',stop);
}

if (require.main === module) run().catch(()=>{console.error('Music browser could not start');process.exitCode=1;});
module.exports = {reader,createBrowserServer};
