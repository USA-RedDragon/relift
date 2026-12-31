// Exercise the file picker, keyboard and actual canvas in a clean browser profile.
import {spawn} from 'node:child_process';
import {existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {resolve} from 'node:path';
import {createServer} from 'node:http';
import {once} from 'node:events';
import assert from 'node:assert/strict';

const [, , browser, command, pad, linux, ...streams] = process.argv;
import { viewerHtml } from '../../runtime/host/wasm/tests/viewer.mjs';
const page = viewerHtml();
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
    for (const spec of streams) {
        const [label, gba, width, height] = spec.split(':');
        await pick(`${gba}/program.wasm`);
        assert.equal(await evaluate('crossOriginIsolated'), true);
        const same = (a, b, what) => assert.ok(a.equals(b), `${what}: first difference at byte ${a.findIndex((v, i) => v !== b[i])}: ${a.subarray(0, 8).toString('hex')} vs ${b.subarray(0, 8).toString('hex')}, ${a.length} vs ${b.length}`);
        const rgb = (n, label) => readFileSync(existsSync(`${gba}/${label}.rgb`) ? `${gba}/${label}.rgb` : `${gba}/wasm-${String(n).padStart(2,'0')}.rgb`);
        const shown = async frames => {
            await evaluate(`new Promise(done=>{const from=relift.frames;(function wait(){if(relift.frames>=from+${frames})done();else setTimeout(wait,10)})()})`);
            const {n, px} = JSON.parse(await evaluate(`JSON.stringify({n:relift.frames,px:Array.from(document.querySelector('canvas').getContext('2d').getImageData(0,0,${width},${height}).data.filter((_,i)=>i%4!==3))})`));
            return {n, px: Buffer.from(px)};
        };
        const matches = async (reference, what) => {
            const {px} = await shown(20);
            same(px, rgb(reference, what), what);
        };
        if (label === 'gb') {
            const layout = await evaluate(`(() => {
                const menu = document.querySelector('#game-menu');
                document.querySelector('#game-settings').click();
                document.querySelector('#game-licenses').click();
                return JSON.stringify({ open: menu.open, title: document.querySelector('#notice-heading').textContent,
                    boxes: [...menu.querySelectorAll('[hidden]')].filter(el => el.getClientRects().length).map(el => el.id) });
            })()`);
            assert.deepEqual(JSON.parse(layout), {open: true, title: 'Licenses', boxes: []});
            assert.equal(await evaluate('document.querySelector("#notice-list").textContent'), 'The bundled license notices file is missing.');
            const fixture = ['Notes', '===== Browser fixture =====', 'Group: Screen shaders', 'License: MIT',
                'Link: Source | https://example.org/source', 'Link: Not allowed | file:///unrelated', '',
                'Browser notice text.', ''].join('\n');
            await evaluate(`(() => {
                const input = document.querySelector('#notices-file');
                const data = new DataTransfer();
                data.items.add(new File([${JSON.stringify(fixture)}], 'runtime-NOTICES'));
                input.files = data.files;
                input.dispatchEvent(new Event('change'));
            })()`);
            await evaluate(`new Promise(resolve => {
                const observer = new MutationObserver(ready);
                observer.observe(document.querySelector('#notice-list'), {childList: true});
                function ready() {
                    if (document.querySelector('#notice-list button')) { observer.disconnect(); resolve(); }
                }
                ready();
            })`);
            assert.equal(await evaluate('document.querySelector("#notice-list h3").textContent'), 'Screen shaders');
            await evaluate('document.querySelector("#notice-list button").click()');
            const reader = await evaluate(`({
                title: document.querySelector('#notice-heading').textContent,
                license: document.querySelector('#notice-sub').textContent,
                body: document.querySelector('#notice-text').textContent,
                links: [...document.querySelectorAll('#notice-links a')].map(a => a.href),
                visible: !!document.querySelector('#notice-reader').getClientRects().length,
            })`);
            assert.deepEqual(reader, {title: 'Browser fixture', license: 'MIT', body: 'Browser notice text.',
                links: ['https://example.org/source'], visible: true});
            await evaluate('document.querySelector("#notice-back").click()');
            assert.equal(await evaluate('document.activeElement === document.querySelector("#notice-list button")'), true);
            await evaluate('document.querySelector("#game-menu").close()');
            console.log('Chromium: Licenses shows the group, text and safe link; Back restores the row focus');
        }
        await matches(40, 'idle');
        await send('Input.dispatchKeyEvent',{type:'keyDown',code:'KeyX',key:'x'});
        await matches(24, 'pressed');
        await send('Input.dispatchKeyEvent',{type:'keyUp',code:'KeyX',key:'x'});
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
