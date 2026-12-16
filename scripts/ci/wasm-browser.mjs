// Exercise the file picker, keyboard and actual canvas in a clean browser profile.
import {spawn} from 'node:child_process';
import {mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {resolve} from 'node:path';
import {createServer} from 'node:http';
import {once} from 'node:events';
import assert from 'node:assert/strict';

const [, , browser, command, pad, linux, ...streams] = process.argv;
const page = readFileSync(new URL('../../runtime/host/wasm/index.html', import.meta.url));
const server = createServer((req, res) => {
    res.writeHead(200, {'content-type': 'text/html', 'cross-origin-opener-policy': 'same-origin', 'cross-origin-embedder-policy': 'require-corp'});
    res.end(page);
}).listen(0, '127.0.0.1');
await once(server, 'listening');
const profile = mkdtempSync(`${tmpdir()}/relift-browser-`);
const chrome = spawn(browser, ['--headless', '--remote-debugging-pipe', '--no-first-run',
    `--user-data-dir=${profile}`, '--disable-background-networking', 'about:blank'],
    {stdio: ['ignore', 'ignore', 'inherit', 'pipe', 'pipe']});
const pending = new Map();
let seq = 0, buffer = '', sessionId;
const timeout = setTimeout(() => {chrome.kill(); throw Error('browser timed out');}, 60000);
chrome.stdio[4].setEncoding('utf8').on('data', data => {
    const lines = (buffer + data).split('\0');
    buffer = lines.pop();
    for (const line of lines) {
        const msg = JSON.parse(line);
        if (msg.id) {
            pending.get(msg.id)(msg);
            pending.delete(msg.id);
        }
    }
});
async function send(method, params = {}) {
    const id = ++seq;
    const response = new Promise(resolve => pending.set(id, resolve));
    chrome.stdio[3].write(JSON.stringify({method, params, sessionId, id}) + '\0');
    const {error, result} = await response;
    if (error) throw Error(JSON.stringify(error));
    return result;
}
async function evaluate(expression) {
    const {result, exceptionDetails} = await send('Runtime.evaluate', {expression, awaitPromise:true, returnByValue:true});
    if (exceptionDetails) throw Error(exceptionDetails.exception?.description ?? exceptionDetails.text);
    return result.value;
}
async function pick(file) {
    const {root} = await send('DOM.getDocument');
    const {nodeId} = await send('DOM.querySelector', {nodeId:root.nodeId, selector:'input[type=file]'});
    await send('DOM.setFileInputFiles', {nodeId, files:[resolve(file)]});
    await evaluate('loaded');
}
try {
    const {targetId} = await send('Target.createTarget', {url:'about:blank'});
    ({sessionId} = await send('Target.attachToTarget', {targetId, flatten:true}));
    await send('Page.navigate', {url:`http://127.0.0.1:${server.address().port}/`});
    await evaluate(`new Promise(resolve => { if(document.readyState==='complete') resolve(); else addEventListener('load',()=>resolve()); })`);
    await evaluate(`document.querySelector('#args').value='a b'`);
    await pick(command);
    assert.equal(await evaluate('document.querySelector("pre").textContent'), readFileSync(resolve(command, '../expected'), 'utf8'));
    assert.equal(await evaluate('document.querySelector("output").textContent'), 'Exit 3');
    console.log('Chromium: command stdout and exit match');
    if (linux) {
        await evaluate(`document.querySelector('#args').value=''`);
        await pick(linux);
        assert.equal(await evaluate('document.querySelector("pre").textContent'), readFileSync(resolve(linux, '../expected'), 'utf8'));
        assert.equal(await evaluate('document.querySelector("output").textContent'), 'Exit 0');
        console.log('Chromium: Linux x86-64 stdout and exit match');
    }
    if (pad) {
        await pick(`${pad}/program.wasm`);
        for (const [label,type] of [['idle',null],['pressed','keyDown'],['released','keyUp']]) {
            if (type) await send('Input.dispatchKeyEvent',{type,code:'KeyZ',key:'z'});
            await evaluate('new Promise(done=>{let n=0;function tick(){if(++n>12)done();else requestAnimationFrame(tick)}tick()})');
            const pixels = await evaluate(`Array.from(document.querySelector('canvas').getContext('2d').getImageData(0,0,160,144).data.filter((_,i)=>i%4!==3))`);
            assert.deepEqual(Buffer.from(pixels),readFileSync(`${pad}/${label}.rgb`));
            const png = await evaluate(`document.querySelector('canvas').toDataURL().split(',')[1]`);
            writeFileSync(`${pad}/browser-${label}.png`,Buffer.from(png,'base64'));
            console.log(`Chromium: ${label} matches Wasmtime`);
        }
    }
    for (const spec of streams) {
        const [label, gba, width, height] = spec.split(':');
        await pick(`${gba}/program.wasm`);
        assert.equal(await evaluate('crossOriginIsolated'), true);
        const same = (a, b, what) => assert.ok(a.equals(b), `${what}: first difference at byte ${a.findIndex((v, i) => v !== b[i])}: ${a.subarray(0, 8).toString('hex')} vs ${b.subarray(0, 8).toString('hex')}, ${a.length} vs ${b.length}`);
        const rgb = n => readFileSync(`${gba}/wasm-${String(n).padStart(2,'0')}.rgb`);
        const shown = async frames => {
            await evaluate(`new Promise(done=>{const from=relift.frames;(function wait(){if(relift.frames>=from+${frames})done();else setTimeout(wait,10)})()})`);
            const {n, px} = JSON.parse(await evaluate(`JSON.stringify({n:relift.frames,px:Array.from(document.querySelector('canvas').getContext('2d').getImageData(0,0,${width},${height}).data.filter((_,i)=>i%4!==3))})`));
            return {n, px: Buffer.from(px)};
        };
        const matches = async (reference, what) => {
            const {px} = await shown(20);
            same(px, rgb(reference), what);
        };
        await matches(40, 'idle');
        await send('Input.dispatchKeyEvent',{type:'keyDown',code:'KeyZ',key:'z'});
        await matches(24, 'pressed');
        await send('Input.dispatchKeyEvent',{type:'keyUp',code:'KeyZ',key:'z'});
        await matches(40, 'released');
        console.log(`Chromium: ${label} frames match Wasmtime (idle, pressed, released)`);
    }
} finally {
    server.close();
    clearTimeout(timeout);
    const closed = once(chrome,'exit');
    chrome.kill();
    await closed;
    rmSync(profile,{recursive:true,force:true});
}
