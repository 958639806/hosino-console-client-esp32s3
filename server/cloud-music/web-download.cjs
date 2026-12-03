// SPDX-License-Identifier: Apache-2.0
// dl is the account's download entitlement. pl and free-trial privileges refer
// to playback and cannot establish permission to save a local file.
const rates = new Map([['standard',128000],['higher',192000],['exhigh',320000],['lossless',999000]]);
const error = name => ({status:'ready',error:name});
const expired = code => code === 301 || code === 401;
const retry = () => ({status:'retry'});

async function resolveDownload(request,value,id,quality) {
    const rate = rates.get(quality);
    if (!rate) return error('quality_unavailable');
    const rights = await request('v3/song/detail',{c:JSON.stringify([{id}])},value);
    if (expired(rights?.code)) return {status:'expired'};
    const grant = rights?.privileges?.find(row=>row.id===id);
    if (rights?.code !== 200 || !Number.isSafeInteger(grant?.dl) || !Number.isSafeInteger(grant.st)) return retry();
    if (grant.st < 0 || grant.dl <= 0) return error('web_download_denied');
    if (grant.dl < rate) return error('quality_unavailable');

    const result = await request('song/enhance/download/url',{id:String(id),br:String(rate)},value);
    if (expired(result?.code)) return {status:'expired'};
    if (result?.code === 403) return error('web_download_refused');
    if (result?.code !== 200) return retry();
    const item = Array.isArray(result.data) ? result.data[0] : result.data;
    if (!item || item.id !== id) return retry();
    if (expired(item.code)) return {status:'expired'};
    if ([-110,403,404].includes(item.code)) return error('web_download_refused');
    if (item.code !== 200) return retry();
    if (item.freeTrialInfo || item.freeTrail || item.freeTrial || !item.url) return error('web_download_refused');
    const format = String(item.type || '').toLowerCase();
    if (!['mp3','flac'].includes(format) || item.drm || item.drmInfo || item.encrypted ||
        (item.encodeType && String(item.encodeType).toLowerCase() !== format)) return error('unsupported_download_format');
    if (!Number.isSafeInteger(item.size) || item.size <= 0 || item.size>0xffffffff ||
        !Number.isSafeInteger(item.br) || item.br <= 0 || item.br>20000000) return retry();
    if ((item.level && item.level !== quality) || (quality === 'lossless' ? format !== 'flac' :
        format !== 'mp3' || (!item.level && Math.abs(item.br-rate)>=1500))) return error('quality_unavailable');
    if (typeof item.url !== 'string') return retry();
    const url = item.url.replace(/^http:\/\//,'https://');
    if (Buffer.byteLength(url)>=512 || !/^https:\/\/m\d+\.music\.126\.net\//.test(url) ||
        /[\s\\#\x00-\x1f\x7f]/.test(url)) return retry();
    if (/\.(?:ncm|ncmcache|uc)(?:$|\?)/i.test(url)) return error('unsupported_download_format');
    return {status:'ready',url,format,br:item.br,bytes:item.size,trial:false,provider:'netease'};
}
module.exports = {resolveDownload};
