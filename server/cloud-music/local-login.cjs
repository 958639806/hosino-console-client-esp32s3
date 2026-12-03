// SPDX-License-Identifier: Apache-2.0
// Local interactive sign-in for the official CLI. Only loopback clients can use it.
const http = require('node:http');
const fs = require('node:fs');
const path = require('node:path');
const {OfficialLogin} = require('./official.cjs');
const entry = process.env.NCM_CLI_ENTRY || require.resolve('@music163/ncm-cli/dist/index.js');
const QR = require(require.resolve('qrcode-terminal/vendor/QRCode', {paths:[path.dirname(entry)]}));
const auth = new OfficialLogin(entry);
const port = Number(process.env.NCM_LOCAL_PORT || 18794);
const host = '127.0.0.1:' + port;
const page = fs.readFileSync(path.join(__dirname,'local-login.html'));

function svg(url) {
    const qr = new QR(-1,0);
    qr.addData(url);
    qr.make();
    const size=qr.getModuleCount();
    let pixels='';
    for(let y=0;y<size;y++) for(let x=0;x<size;x++){
        if(qr.isDark(y,x)) pixels+='M'+x+' '+y+'h1v1h-1z';
    }
    return '<svg xmlns="http://www.w3.org/2000/svg" viewBox="-4 -4 '+(size+8)+' '+(size+8)+
        '" shape-rendering="crispEdges"><rect x="-4" y="-4" width="100%" height="100%" fill="white"/><path d="'+pixels+'"/></svg>';
}

http.createServer(async (req,res)=>{
    function send(code,type,body) {
        res.writeHead(code,{'Content-Type':type,'Cache-Control':'no-store','X-Content-Type-Options':'nosniff',
            'Referrer-Policy':'no-referrer','Content-Security-Policy':"default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; img-src 'self'; frame-ancestors 'none'; base-uri 'none'"});
        res.end(body);
    }
    if(req.headers.host!==host || (req.headers.origin && req.headers.origin!=='http://'+host)){
        return send(403,'text/plain','Forbidden');
    }
    try{
        if(req.url==='/' && req.method==='GET')return send(200,'text/html; charset=utf-8',page);
        if(req.url==='/status' && req.method==='GET')return send(200,'application/json',JSON.stringify(await auth.status()));
        if(req.url==='/start' && req.method==='POST' && req.headers.origin==='http://'+host){
            const result=await auth.start();
            return send(200,'application/json',JSON.stringify({authenticated:result.authenticated}));
        }
        if(req.url==='/qr.svg' && req.method==='GET' && auth.pending && Date.now()<auth.pending.until){
            return send(200,'image/svg+xml',svg(auth.pending.result.url));
        }
        return send(404,'text/plain','Not found');
    }catch{return send(503,'application/json','{"error":"official_cli_unavailable"}');}
}).listen(port,'127.0.0.1',()=>console.log('NetEase local login ready'));
