import {createServer} from 'node:http';
import {readFileSync, mkdtempSync, rmSync} from 'node:fs';
import {spawn} from 'node:child_process';
import {once} from 'node:events';
import {join} from 'node:path';
import assert from 'node:assert/strict';

import { viewerHtml } from './viewer.mjs';
const html = viewerHtml();
const game = process.env.GBA_GAME === '1';
const failGame = process.env.GBA_FAIL === '1';
const fixture = readFileSync(process.env.GBA_RETRY_WASM);
const server = createServer((req, res) => {
    res.writeHead(200, {'Content-Type': req.url === '/fixture.wasm' ? 'application/wasm' : 'text/html', 'Cross-Origin-Opener-Policy': 'same-origin', 'Cross-Origin-Embedder-Policy': 'require-corp'});
    res.end(req.url === '/fixture.wasm' ? fixture : html);
});
await new Promise(r => server.listen(0, '127.0.0.1', r));
const url = `http://127.0.0.1:${server.address().port}/`;
const profile = mkdtempSync(join(process.env.TMPDIR, 'durability-'));
const firefox = process.env.BROWSER === 'firefox';
const browser = firefox
    ? spawn('firefox', ['--headless','--no-remote','--profile',profile,'--remote-debugging-port','0','about:blank'], {stdio:['ignore','ignore','pipe']})
    : spawn('chromium', ['--headless', '--no-sandbox', '--disable-gpu', '--remote-debugging-port=0', `--user-data-dir=${profile}`, url], {stdio:['ignore','ignore','pipe']});
let ws, seq = 0; const pending = new Map();
function failPending(reason) {
    for (const [, reject] of pending.values()) reject(reason);
    pending.clear();
}
const exited = new Promise(resolve => browser.once('exit', (code, signal) => {
    failPending(Error(`browser exited (${code ?? signal}) while debugger command was pending`));
    resolve();
}));
const timeoutMs = Number(process.env.HARNESS_TIMEOUT_MS || 30000);
const watchdog = setTimeout(() => {
    failPending(Error('browser test timed out'));
    browser.kill('SIGKILL');
    ws?.close();
}, timeoutMs);
try {
    let output = '';
    const endpoint = await new Promise((resolve, reject) => {
        browser.stderr.on('data', b => { output += b; const m = output.match(firefox ? /WebDriver BiDi listening on (ws:\/\/\S+)/ : /DevTools listening on (ws:\/\/\S+)/); if (m) resolve(m[1]); });
        browser.on('exit', c => reject(Error(`browser exit ${c}: ${output}`)));
    });
    let originalTarget;
    if (firefox) ws = new WebSocket(endpoint + '/session');
    else {
        const targets = await (await fetch(endpoint.replace('ws:', 'http:').replace(/\/devtools\/browser\/.*/, '/json/list'), {signal: AbortSignal.timeout(timeoutMs)})).json();
        const page = targets.find(t => t.type === 'page');
        originalTarget = page.id;
        ws = new WebSocket(page.webSocketDebuggerUrl);
    }
    const connect = async socket => {
        socket.onclose = () => { if (ws === socket) failPending(Error('debugger websocket closed')); };
        await Promise.race([once(socket, 'open'), exited.then(() => { throw Error('browser exited before debugger connected'); })]);
    };
    await connect(ws);
    const receive = ({data}) => { const m = JSON.parse(data); if (pending.has(m.id)) { const [ok, no] = pending.get(m.id); pending.delete(m.id); m.error ? no(Error(JSON.stringify(m))) : ok(m.result); } };
    ws.onmessage = receive;
    const send = (method, params={}) => new Promise((ok,no) => { const id = ++seq; pending.set(id,[ok,no]); ws.send(JSON.stringify({id,method,params})); });
    let context;
    if (firefox) { await send('session.new', {capabilities:{}}); context = (await send('browsingContext.getTree')).contexts[0].context; }
    async function evaluate(expression) {
        if (firefox) {
            const r = await send('script.evaluate', {expression:`Promise.resolve(${expression}).then(v => JSON.stringify(v))`, target:{context}, awaitPromise:true});
            if (r.type === 'exception') throw Error(JSON.stringify(r.exceptionDetails));
            return r.result.type === 'undefined' ? undefined : JSON.parse(r.result.value);
        }
        const r = await send('Runtime.evaluate', {expression, awaitPromise:true, returnByValue:true}); if (r.exceptionDetails) throw Error(JSON.stringify(r.exceptionDetails)); return r.result.value;
    }
    async function navigate() {
        if (firefox) await send('browsingContext.navigate', {context,url,wait:'complete'});
        else { await send('Page.navigate', {url}); await evaluate(`new Promise(resolve => document.querySelector('#stream-worker') ? resolve() : addEventListener('load', resolve, {once:true}))`); }
    }
    await navigate();
    if (game) {
        const started = await evaluate(`(async()=>{
            const bytes=await(await fetch('/fixture.wasm')).arrayBuffer();
            const mod=await WebAssembly.compile(bytes), exports=WebAssembly.Module.exports(mod);
            const old=IDBObjectStore.prototype.put;
            window.committed=false; window.failed=false;
            IDBObjectStore.prototype.put=function(v,k) {
                const r=old.call(this,v,k);
                if (v instanceof Map && [...v].some(([p,b])=>p.endsWith('/cart.sav') && b[0]===90)) {
                    if (${failGame} && !window.failed) {
                        this.transaction.addEventListener('abort',()=>{window.failed=true});
                        this.transaction.abort();
                    } else this.transaction.addEventListener('complete',()=>{window.committed=true});
                }
                return r;
            };
            await stream(bytes,'cart.wasm',[],exports);
            while (canvas.hidden) await new Promise(requestAnimationFrame);
            dispatchEvent(new KeyboardEvent('keydown', {code:'KeyX'}));
            while (!window.relift.frames) await new Promise(requestAnimationFrame);
            return {frames:window.relift.frames, committed:window.committed};
        })()`);
        assert.equal(started.committed,false); assert.ok(started.frames < 60);
        let second;
        if (firefox) {
            second = (await send('browsingContext.create',{type:'tab'})).context;
            await send('browsingContext.activate',{context:second});
        } else {
            second = (await send('Target.createTarget',{url:'about:blank'})).targetId;
            await send('Target.activateTarget',{targetId:second});
        }
        const hidden = await evaluate(`(async()=>{const end=performance.now()+5000;while(!document.hidden && performance.now()<end) await new Promise(r=>setTimeout(r,10));return document.hidden})()`);
        assert.equal(hidden,true,'browser did not hide the game tab');
        if (failGame) {
            const failed = await evaluate(`(async()=>{const end=performance.now()+8000;while(!window.failed && performance.now()<end) await new Promise(r=>setTimeout(r,10));return window.failed})()`);
            assert.equal(failed,true,'injected save abort did not occur');
            assert.equal(await evaluate('window.committed'), false);
            const afterAbort = await evaluate(`(async()=>{const b=await(await fetch('/fixture.wasm')).arrayBuffer();const m=await WebAssembly.compile(b);const d=await programData(b,WebAssembly.Module.exports(m));const found=[...d.saved.keys()].some(p=>p.endsWith('/cart.sav'));d.close();return {found, log:log.textContent}})()`);
            assert.equal(afterAbort.found,false,'failed commit must not publish final save');
            assert.match(afterAbort.log,/could not write \/data\/relift\/save\/cart\.sav/i);
            if (firefox) await send('browsingContext.activate',{context});
            else await send('Target.activateTarget',{targetId:originalTarget});
            assert.equal(await evaluate(`(async()=>{const end=performance.now()+5000;while(document.hidden && performance.now()<end) await new Promise(r=>setTimeout(r,10));return document.hidden})()`),false);
            if (firefox) await send('browsingContext.activate',{context:second});
            else await send('Target.activateTarget',{targetId:second});
        }
        const committed = await evaluate(`(async()=>{const end=performance.now()+8000;while(!window.committed && performance.now()<end) await new Promise(r=>setTimeout(r,10));return {committed:window.committed,frames:window.relift.frames}})()`);
        assert.equal(committed.committed,true,'hidden save transaction did not commit');
        assert.ok(committed.frames < 60, `periodic save could have fired at frame ${committed.frames}`);
        if (firefox) {
            await send('browsingContext.close',{context});
            context = second;
        } else {
            const targets = await (await fetch(endpoint.replace('ws:', 'http:').replace(/\/devtools\/browser\/.*/, '/json/list'), {signal: AbortSignal.timeout(timeoutMs)})).json();
            const old = ws;
            ws = new WebSocket(targets.find(t=>t.id===second).webSocketDebuggerUrl);
            await connect(ws); ws.onmessage = receive;
            await send('Target.closeTarget',{targetId:originalTarget}); old.close();
        }
        await navigate();
        const saved = await evaluate(`(async()=>{const b=await(await fetch('/fixture.wasm')).arrayBuffer();const m=await WebAssembly.compile(b);const d=await programData(b,WebAssembly.Module.exports(m));const s=[...d.saved].filter(([p])=>p.endsWith('/cart.sav')).map(([p,b])=>[p,b.length,b[0]]);d.close();return s})()`);
        assert.deepEqual(saved,[['/data/relift/save/cart.sav',32768,90]]);
        console.log(`${firefox?'Firefox':'Chromium'}: game hidden at frame ${started.frames}, save acknowledged at ${committed.frames}, reload restored SRAM`);
    } else {
    const result = await evaluate(`(async () => {
        const bytes = await (await fetch('/fixture.wasm')).arrayBuffer();
        const initial = await programData(bytes, []);
        await initial.write(new Map([['/data/cart.sav', Uint8Array.of(1)]])); initial.close();
        const oldPut = IDBObjectStore.prototype.put;
        let aborted = false, abortCheck;
        IDBObjectStore.prototype.put = function(value, key) {
            const request = oldPut.call(this,value,key);
            if (!aborted && value instanceof Map && value.has('/data/cart.sav') && ![...value.keys()].some(p=>p.endsWith('.tmp')) && value.get('/data/cart.sav').length === 32768) {
                aborted = true;
                const db = this.transaction.db;
                this.transaction.addEventListener('abort', () => {
                    abortCheck = new Promise((resolve, reject) => {
                        const tx = db.transaction('data', 'readonly'), request = tx.objectStore('data').get(key);
                        tx.oncomplete = () => resolve([...request.result.get('/data/cart.sav')]);
                        tx.onabort = () => reject(tx.error);
                    });
                });
                this.transaction.abort();
            }
            return request;
        };
        await stream(bytes, 'fixture', [], []);
        await new Promise((resolve,reject) => {
            const old=worker.onmessage;
            worker.onmessage=e=>{old(e); if ('exit' in e.data) e.data.exit === 0 ? resolve() : reject(Error('exit '+e.data.exit)); if(e.data.error) reject(Error(e.data.error));};
            worker.onerror=e=>reject(Error(e.message));
        });
        const data = await programData(bytes, []);
        const saved = [...data.saved].map(([p,v])=>[p,v.length,v[0]]); data.close();
        return {aborted,previous:await abortCheck,saved};
    })()`);
    assert.deepEqual(result, {aborted:true,previous:[1],saved:[['/data/cart.sav',32768,90]]});
    await navigate();
    const reloaded = await evaluate(`(async()=>{const b=await (await fetch('/fixture.wasm')).arrayBuffer();const d=await programData(b,[]);const v=[...d.saved].map(([p,b])=>[p,b.length,b[0]]);d.close();return v})()`);
    assert.deepEqual(reloaded, [['/data/cart.sav',32768,90]]);
    console.log(`${firefox ? 'Firefox' : 'Chromium'}: IndexedDB abort returned EIO; retry committed; page reload restored bytes`);
    }
    if (!firefox) ws.send(JSON.stringify({id:++seq, method:'Browser.close'}));
} finally {
    clearTimeout(watchdog); ws?.close();
    if (browser.exitCode === null && browser.signalCode === null) browser.kill();
    await exited;
    server.closeAllConnections();
    await new Promise(r=>server.close(r)); rmSync(profile,{recursive:true,force:true});
}
