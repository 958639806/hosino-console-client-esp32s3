// SPDX-License-Identifier: Apache-2.0
// The official CLI owns signing, polling, token refresh and credential storage.
const {execFile} = require('node:child_process');
const {promisify} = require('node:util');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const runFile = promisify(execFile);

class OfficialLogin {
    constructor(cliEntry) {
        this.cliEntry = cliEntry;
        this.pending = null;
        this.starting = null;
        this.checking = null;
    }
    credentialRevision() {
        // The deployed official CLI replaces or updates this encrypted file when the session changes.
        // Read only its metadata so that cached responses never need access to the token itself.
        const file = path.join(os.homedir(), '.config', 'ncm-cli', 'tokens.enc.json');
        const stat = fs.statSync(file, {bigint:true, throwIfNoEntry:false});
        return stat ? `${stat.ino}:${stat.ctimeNs}:${stat.size}` : null;
    }
    async command(args) {
        const {stdout} = await runFile(process.execPath, [this.cliEntry, ...args], {
            windowsHide: true, timeout: 20000, maxBuffer: 262144, encoding: 'utf8',
        });
        return JSON.parse(stdout.trim());
    }
    async status() {
        if (!this.checking) {
            this.checking = this.command(['login', '--check', '--output', 'json']).then(r => {
                if (typeof r.success !== 'boolean') throw Error('Unexpected login status');
                if (!r.success && !(typeof r.message === 'string' && /未登录|未授权|登录过期/.test(r.message))) {
                    throw Error('Account check unavailable');
                }
                if (r.success) this.pending = null;
                return {authenticated: r.success};
            }).finally(() => { this.checking = null; });
        }
        return this.checking;
    }
    async start() {
        if (!this.starting) {
            this.starting = this.startOnce().finally(() => { this.starting = null; });
        }
        return this.starting;
    }
    async startOnce() {
        const status = await this.status();
        if (status.authenticated) return status;
        if (this.pending && Date.now() < this.pending.until) return this.pending.result;
        const r = await this.command(['login', '--background', '--output', 'json']);
        if (!r.success || typeof r.qrCodeUrl !== 'string') throw Error('Authorization unavailable');
        const url = new URL(r.qrCodeUrl);
        if (url.protocol !== 'https:' || !['163cn.tv', 'music.163.com'].includes(url.hostname) ||
            url.username || url.password || url.port || url.href.length > 500) throw Error('Unknown authorization origin');
        const result = {authenticated:false, url:url.href};
        this.pending = {until:Date.now()+90000, result};
        return result;
    }
}
module.exports = {OfficialLogin};
