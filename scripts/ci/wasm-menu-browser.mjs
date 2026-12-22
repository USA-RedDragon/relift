// The shared menu in a headless Chromium: F1 opens it over the running game, the keyboard navigates it, a changed
// setting reaches browser storage (OPFS) and is still there after a reload. Writes screenshots of the stage.
// Usage: wasm-menu-browser.mjs CHROMIUM PROGRAM.wasm FONT_DIR OUTDIR [NATIVE_PAUSE.raw]
// With a native render of the same pause sheet (an 'M' payload written by a native build of the menu), the menu canvas
// must match it pixel for pixel (opaque pixels exactly, translucent ones within one level).
import {spawn} from 'node:child_process';
import {mkdirSync, mkdtempSync, writeFileSync, readFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {resolve} from 'node:path';
import {createServer} from 'node:http';
import {once} from 'node:events';
import assert from 'node:assert/strict';

const [, , browser, program, assets, out, nativeRaw] = process.argv;
mkdirSync(out, {recursive: true});
const dir = new URL('../../runtime/host/wasm/', import.meta.url);
const types = {'.html': 'text/html', '.js': 'text/javascript', '.ttf': 'font/ttf'};
const server = createServer((req, res) => {
    const p = req.url.split('?')[0];
    let file;
    try { file = p === '/' ? readFileSync(new URL('index.html', dir)) : p.startsWith('/assets/') ? readFileSync(`${assets}${p.slice(7)}`) : readFileSync(new URL('.' + p, dir)); }
    catch { res.writeHead(404); res.end(); return; }
    res.writeHead(200, {'content-type': types[p.slice(p.lastIndexOf('.'))] ?? 'text/html', 'cross-origin-opener-policy': 'same-origin', 'cross-origin-embedder-policy': 'require-corp', 'cross-origin-resource-policy': 'same-origin'});
    res.end(file);
}).listen(0, '127.0.0.1');
await once(server, 'listening');
const profile = mkdtempSync(`${tmpdir()}/relift-menu-`);
const chrome = spawn(browser, ['--headless', '--remote-debugging-pipe', '--no-first-run', `--user-data-dir=${profile}`,
    '--disable-background-networking', '--hide-scrollbars', 'about:blank'], {stdio: ['ignore', 'ignore', 'inherit', 'pipe', 'pipe']});
const pending = new Map();
let seq = 0, buffer = '', sessionId;
setTimeout(() => { chrome.kill(); throw Error('browser timed out'); }, 120000).unref();
chrome.stdio[4].setEncoding('utf8').on('data', data => {
    const lines = (buffer + data).split('\0');
    buffer = lines.pop();
    for (const line of lines) { const msg = JSON.parse(line); if (msg.id) { pending.get(msg.id)(msg); pending.delete(msg.id); } }
});
async function send(method, params = {}) {
    const id = ++seq;
    const response = new Promise(r => pending.set(id, r));
    chrome.stdio[3].write(JSON.stringify({method, params, sessionId, id}) + '\0');
    const {error, result} = await response;
    if (error) throw Error(JSON.stringify(error));
    return result;
}
async function evaluate(expression) {
    const {result, exceptionDetails} = await send('Runtime.evaluate', {expression, awaitPromise: true, returnByValue: true});
    if (exceptionDetails) throw Error(exceptionDetails.exception?.description ?? exceptionDetails.text);
    return result.value;
}
const until = (cond, what) => evaluate(`new Promise((ok, no) => { const t0 = Date.now(); (function w() { if (${cond}) ok(true); else if (Date.now() - t0 > 20000) no(Error(${JSON.stringify('timeout: ' + what)})); else setTimeout(w, 20); })(); })`);
async function key(code, text) {
    const k = {key: text ?? code, code, windowsVirtualKeyCode: {F1: 112, Enter: 13, ArrowDown: 40, ArrowUp: 38, ArrowRight: 39, Escape: 27}[code]};
    await send('Input.dispatchKeyEvent', {type: 'rawKeyDown', ...k});
    await send('Input.dispatchKeyEvent', {type: 'keyUp', ...k});
}
async function shot(name) {
    const r = JSON.parse(await evaluate(`JSON.stringify(document.querySelector('#stage').getBoundingClientRect())`));
    const {data} = await send('Page.captureScreenshot', {format: 'png', clip: {x: r.x, y: r.y, width: r.width, height: r.height, scale: 1}});
    writeFileSync(`${out}/${name}.png`, Buffer.from(data, 'base64'));
}
async function load() {
    await send('Page.navigate', {url: `http://127.0.0.1:${server.address().port}/`});
    await evaluate(`new Promise(r => { if (document.readyState === 'complete') r(); else addEventListener('load', () => r()); })`);
    const {root} = await send('DOM.getDocument');
    const {nodeId} = await send('DOM.querySelector', {nodeId: root.nodeId, selector: 'input[type=file]'});
    await send('DOM.setFileInputFiles', {nodeId, files: [resolve(program)]});
    await until('window.relift && relift.frames > 3', 'game frames');
}
try {
    const {targetId} = await send('Target.createTarget', {url: 'about:blank'});
    ({sessionId} = await send('Target.attachToTarget', {targetId, flatten: true}));
    await send('Emulation.setDeviceMetricsOverride', {width: 1400, height: 1400, deviceScaleFactor: 1, mobile: false});
    await load();
    await evaluate(`new Promise(r => setTimeout(r, 300))`);
    assert.equal(await evaluate('menuOpen'), false);
    await key('F1');
    await until('menuOpen', 'the pause sheet');
    await evaluate(`new Promise(r => setTimeout(r, 200))`);
    await shot('chromium-pause');
    if (nativeRaw) {
        const native = readFileSync(nativeRaw).subarray(12);
        const px = Buffer.from(await evaluate(`(() => { const c = document.querySelector('#menu'); return (() => { const d = c.getContext('2d').getImageData(0, 0, c.width, c.height).data; let s = ''; for (let i = 0; i < d.length; i += 30000) s += String.fromCharCode.apply(null, d.subarray(i, i + 30000)); return btoa(s); })()})()`), 'base64');
        assert.equal(px.length, native.length, 'the menu canvas is the size of the native render');
        let off = 0, worst = 0;
        for (let i = 0; i < native.length; i += 4) {
            const a = native[i + 3];
            if (px[i + 3] !== a) { off++; continue; }
            for (let c = 0; c < 3; c++) {
                const want = a === 255 ? native[i + c] : a ? Math.min(255, Math.floor((native[i + c] * 255 + a / 2) / a)) : 0;
                const d = Math.abs(px[i + c] - want);
                worst = Math.max(worst, d);
                if (d > (a === 255 ? 0 : 1) && a) off++;
            }
        }
        assert.equal(off, 0, `browser menu pixels differ from the native render in ${off} places (worst ${worst})`);
        console.log(`Chromium: the menu canvas equals the native render (${native.length / 4} pixels)`);
    }
    const f0 = await evaluate('relift.frames');
    await evaluate(`new Promise(r => setTimeout(r, 400))`);
    assert.ok(await evaluate('relift.frames') <= f0 + 1, 'the game is paused behind the menu');
    await key('Enter');                       // Settings
    await evaluate(`new Promise(r => setTimeout(r, 300))`);
    await shot('chromium-settings');
    for (let i = 0; i < 6 && await evaluate('menuOpen'); i++) { await key('Escape'); await evaluate(`new Promise(r => setTimeout(r, 250))`); }
    await until('!menuOpen', 'the menu closing');
    await until(`relift.frames > ${f0} + 5`, 'the game running again');
    // a setting changed in the menu is saved to browser storage and read back after a reload
    await key('F1'); await until('menuOpen', 'the menu again');
    await key('Enter');                                    // Settings
    await key('ArrowDown'); await key('ArrowDown');        // Picture
    await evaluate(`new Promise(r => setTimeout(r, 300))`);
    await key('ArrowRight');                               // into its rows
    await evaluate(`new Promise(r => setTimeout(r, 300))`);
    await shot('chromium-rows');
    await key('Enter'); await evaluate(`new Promise(r => setTimeout(r, 300))`);   // open the row's choices
    await key('ArrowDown'); await key('Enter');            // choose the next one
    await evaluate(`new Promise(r => setTimeout(r, 400))`);
    await shot('chromium-chosen');
    await evaluate('relift.saved');
    const files = JSON.parse(await evaluate(`navigator.storage.getDirectory().then(async r => { const m = await ReliftMenu.load(r); return JSON.stringify([...m].map(([k, v]) => [k, new TextDecoder().decode(v)])); })`));
    console.log('stored:', JSON.stringify(files).slice(0, 300));
    assert.ok(files.some(([k, v]) => k.endsWith('settings.json') && v.length > 2), 'a settings.json was written to OPFS');
    await load();
    const again = JSON.parse(await evaluate(`navigator.storage.getDirectory().then(async r => JSON.stringify([...await ReliftMenu.load(r)].map(([k]) => k)))`));
    assert.deepEqual(again.sort(), files.map(([k]) => k).sort());
    console.log('Chromium: F1 opens the menu over the game, the game pauses, Escape returns');
} catch (e) {
    console.error('page status:', await evaluate(`document.querySelector('output').textContent + ' | ' + document.querySelector('pre').textContent`).catch(() => '?'));
    throw e;
} finally {
    chrome.kill(); server.close();
}
