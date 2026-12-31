import { sharedAsset } from './shared-asset.mjs';
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdtempSync, mkdirSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { basename, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const [, , stock, optional, cartridge, out, missingColor, readColor, rom] = process.argv;
assert.ok(rom, 'usage: n64-transfer-picker-browser.mjs STOCK.wasm DEVICE.wasm CART.gbc OUT ABSENT_RGB READ_RGB SOURCE.z64');
const web = resolve(fileURLToPath(new URL('..', import.meta.url)));
const page = `<!doctype html><meta name="viewport" content="width=device-width, initial-scale=1"><canvas tabindex="0" style="position:fixed;inset:0;width:100%;height:100%"></canvas><script type="module">
import {relift_build,relift_run,relift_run_view,relift_run_overlay,relift_set_running,relift_run_frame,relift_run_stop} from './bridge.js';
window.start = async () => {
  const canvas = document.querySelector('canvas');
  canvas.focus();
  const paths = window.RELIFT_PACKS = {runtimes:{n64:'/stock.wasm'}, n64TransferPak:'/optional.wasm'};
  const get = async url => {
    const response = await fetch(url);
    if (!response.ok) throw Error('fixture asset unavailable: ' + url);
    return new Uint8Array(await response.arrayBuffer());
  };
    const original = Worker.prototype.postMessage;
    Worker.prototype.postMessage = function(message, ...args) {
      if (message.op !== 'build') return original.call(this, message, ...args);
      if (message.rom.name !== 'fixture.z64' || message.rom.bytes[0] !== 0x80) throw Error('Wrong authored N64 input');
      const variant = message.n64TransferPak === true;
      if (variant && window.failTransferPrepare) {
        queueMicrotask(() => this.dispatchEvent(new MessageEvent('message', {data:{id: message.id, error:'forced pack failure'}})));
        return;
      }
      void get(variant ? paths.n64TransferPak : paths.runtimes.n64).then(program => {
        if (!variant && window.transferProgramRevision) {
          const unmodified = program;
          program = new Uint8Array(unmodified.length + 4);
          program.set(unmodified);
          program.set([0, 2, 1, window.transferProgramRevision], unmodified.length);
        }
        this.dispatchEvent(new MessageEvent('message', {data:{id: message.id, done:{program, ...(variant ? {n64TransferPak:true} : {})}}}));
      }, error => this.dispatchEvent(new MessageEvent('message', {data:{id: message.id, error:error.message}})));
    };
  const first = new URL(location.href).searchParams.get('launch') === '1' || window.transferProgramRevision;
  const source = first ? await get('/fixture.z64') : null;
  const bytes = source ? await new Promise((resolve, reject) => relift_build('fixture.z64', source, m => {
    if (m.done) resolve(m.done); else if (m.error) reject(Error(m.error));
  }, 1, undefined, 'n64', {}, 'game')) : await get(paths.runtimes.n64);
  const run = window.run = relift_run(bytes, []);
  relift_run_view(run, 0, 0, innerWidth, innerHeight, 1);
  relift_set_running(true);
  const ctx = canvas.getContext('2d');
  const overlay = document.createElement('canvas');
  window.paintControls = true;
  requestAnimationFrame(function paint() {
    let p;
    while ((p = relift_run_overlay(run))) {
      overlay.width = p.width;
      overlay.height = p.height;
      if (p.w && p.h) overlay.getContext('2d').putImageData(new ImageData(new Uint8ClampedArray(p.rgba), p.w, p.h), p.x, p.y);
    }
    if (canvas.width !== innerWidth || canvas.height !== innerHeight) {
      canvas.width = innerWidth;
      canvas.height = innerHeight;
      relift_run_view(run, 0, 0, innerWidth, innerHeight, 1);
    }
    ctx.clearRect(0, 0, canvas.width, canvas.height);
    if (overlay.width && overlay.height) ctx.drawImage(overlay, 0, 0, canvas.width, canvas.height);
    requestAnimationFrame(paint);
  });
  window.color = () => {
    const frame = relift_run_frame(run);
    if (!frame) return '';
    const at = 3 * ((frame.h >> 1) * frame.w + (frame.w >> 1));
    return Array.from(frame.rgb.subarray(at, at + 3)).map(n => n.toString(16).padStart(2, '0')).join('');
  };
  window.stop = () => { relift_set_running(false); relift_run_stop(run); };
};
</script>`;
const requests = [];
let blockOptional = false;
const server = createServer((req, res) => {
  const name = new URL(req.url, 'http://localhost').pathname;
  requests.push([req.method, name]);
  if (name === '/optional.wasm' && blockOptional) {
    res.writeHead(503, {'Cross-Origin-Resource-Policy':'same-origin'}).end();
    return;
  }
  try {
    const headers = {'Cross-Origin-Opener-Policy':'same-origin', 'Cross-Origin-Embedder-Policy':'require-corp'};
    const asset = name === '/stock.wasm' ? stock : name === '/optional.wasm' ? optional : name === '/fixture.z64' ? rom : resolve(web, '.' + name);
    const type = name === '/' ? 'text/html' : name.endsWith('.wasm') ? 'application/wasm' :
      name.endsWith('.js') ? 'text/javascript' : name.endsWith('.css') ? 'text/css' : 'application/octet-stream';
    assert.ok(name === '/' || asset === stock || asset === optional || (!!rom && asset === rom) || asset.startsWith(web + '/'));
    const content = name === '/' ? page : readFileSync(sharedAsset(name) ?? asset);
    res.writeHead(200, {...headers, 'Content-Type':type, 'Cache-Control':'no-store'}).end(content);
  } catch { res.writeHead(404).end(); }
});
const profile = mkdtempSync(join(tmpdir(), 'tpak-'));
const bad = join(profile, 'invalid.gbc');
writeFileSync(bad, 'authored invalid cartridge');
mkdirSync(out, {recursive:true});
server.listen(0, '127.0.0.1');
await once(server, 'listening');
const url = `http://127.0.0.1:${server.address().port}/?runtest`;
const browser = spawn(process.env.CHROMIUM || 'chromium', ['--headless', '--disable-background-networking', '--remote-debugging-pipe', '--no-first-run', `--user-data-dir=${profile}`, 'about:blank'], {stdio:['ignore', 'ignore', 'inherit', 'pipe', 'pipe']});
const exited = once(browser, 'exit');
const watchdog = setTimeout(() => browser.kill('SIGKILL'), 90000);
const pending = new Map();
let seq = 0, remainder = '', sessionId;
browser.stdio[4].setEncoding('utf8').on('data', data => {
  const messages = (remainder + data).split('\0');
  remainder = messages.pop();
  for (const line of messages) {
    const reply = JSON.parse(line);
    if (pending.has(reply.id)) { pending.get(reply.id)(reply); pending.delete(reply.id); }
  }
});
async function cdp(method, params = {}) {
  const id = ++seq;
  const done = new Promise(reply => pending.set(id, reply));
  browser.stdio[3].write(JSON.stringify({id, method, params, sessionId}) + '\0');
  const r = await Promise.race([done, exited.then(() => { throw Error('Chromium exited during ' + method); })]);
  if (r.error) throw Error(JSON.stringify(r.error));
  return r.result;
}
async function evaluate(expression) {
  const r = await cdp('Runtime.evaluate', {expression, awaitPromise:true, returnByValue:true});
  if (r.exceptionDetails) throw Error(r.exceptionDetails.exception?.description || r.exceptionDetails.text);
  return r.result.value;
}
const until = (expression, label, ms = 8000) => evaluate(`new Promise((yes,no) => {
  const deadline = performance.now() + ${ms};
  (function wait() { if (${expression}) yes(true); else if (performance.now() > deadline) no(Error(${JSON.stringify(label)})); else setTimeout(wait, 20); })();
})`);
async function key(key, windowsVirtualKeyCode) {
  await cdp('Input.dispatchKeyEvent', {type:'rawKeyDown', key, code:key, windowsVirtualKeyCode});
  await cdp('Input.dispatchKeyEvent', {type:'keyUp', key, code:key, windowsVirtualKeyCode});
}
const visible = text => `[...document.querySelectorAll('button')].find(b => b.getClientRects().length && (b.textContent.trim() === ${JSON.stringify(text)} || b.firstElementChild?.textContent === ${JSON.stringify(text)} || b.getAttribute('aria-label') === ${JSON.stringify(text)}))`;
async function click(text) {
  await until(visible(text), `Missing visible ${text} button`);
  const [x, y] = await evaluate(`(() => { const r = (${visible(text)}).getBoundingClientRect(); return [r.x+r.width/2, r.y+r.height/2]; })()`);
  await cdp('Input.dispatchMouseEvent', {type:'mousePressed', button:'left', clickCount:1, x, y});
  await cdp('Input.dispatchMouseEvent', {type:'mouseReleased', button:'left', clickCount:1, x, y});
}
async function guestPage(page) {
  const before = await evaluate('run.seen?.count ?? 0');
  await evaluate(`import('/events.js').then(({encode}) => run.events.push(encode(15, ${page})))`);
  await until(`(run.seen?.count ?? 0) > ${before}`, 'Native Settings did not render');
}
async function openController() {
  await key('Enter', 13);
  await until(visible('Choose cartridge') + ' || ' + visible('Change cartridge'), 'Native Controls did not open its Controller 1 row');
}
async function openControls() {
  const before = await evaluate('run.seen?.count ?? 0');
  await key('F1', 112);
  await until(`(run.seen?.count ?? 0) > ${before}`, 'F1 did not open the actual running game menu');
  await key('Enter', 13);
  await guestPage(3);
  await openController();
}
async function tab(name, page) {
  if (await evaluate(`!!(${visible('Back to Controls')})`)) await click('Back to Controls');
  await guestPage(page);
  const expected = await evaluate(`new Promise(r => requestAnimationFrame(() => requestAnimationFrame(() => r(document.querySelector('canvas').toDataURL()))))`);
  await guestPage(3);
  await openController();
  await click(name);
  await until(`document.querySelector('canvas').toDataURL() === ${JSON.stringify(expected)}`, `${name} did not open the real native page`);
}
let navigation = 0;
async function launch(color, beforeStart) {
  if (navigation) {
    await evaluate('stop()');
    await until('run.finished', 'Previous running guest did not release browser storage');
  }
  const next = `${url}&launch=${++navigation}`;
  await cdp('Page.navigate', {url:next});
  await until(`location.href === ${JSON.stringify(next)} && typeof window.start === "function"`, 'Browser bridge did not load');
  if (beforeStart) await evaluate(beforeStart);
  await evaluate('start()');
  if (!color) return;
  await until(`color() === ${JSON.stringify(color)}`, `Authored N64 VI pixel was not ${color}`, 15000);
}
async function choose(path, label) {
  await cdp('Page.setInterceptFileChooserDialog', {enabled:true});
  await click(label);
  const {root} = await cdp('DOM.getDocument');
  const {nodeId} = await cdp('DOM.querySelector', {nodeId:root.nodeId, selector:'input[type=file][accept*=".gb"]'});
  assert.ok(nodeId, 'The production chooser must use a real Game Boy file input');
  await cdp('DOM.setFileInputFiles', {nodeId, files:[resolve(path)]});
}
async function shot(name) {
  const {data} = await cdp('Page.captureScreenshot', {format:'png'});
  writeFileSync(join(out, `${name}.png`), Buffer.from(data, 'base64'));
}
try {
  const {targetId} = await cdp('Target.createTarget', {url:'about:blank'});
  ({sessionId} = await cdp('Target.attachToTarget', {targetId, flatten:true}));
  await cdp('Emulation.setDeviceMetricsOverride', {width:1080,height:760,deviceScaleFactor:1,mobile:false});
  await launch(missingColor);
  assert.equal(requests.filter(([,p]) => p === '/optional.wasm').length, 0, 'Empty selection must never fetch the optional program');
  await openControls();
  for (const [name, page] of [['Graphics',0],['Sound',1],['About',2],['Controls',3]]) await tab(name, page);
  const savedBindings = async () => evaluate(`(async () => {
    const {dataScope, loadData} = await import('/data.js');
    const raw = await (await fetch('/stock.wasm')).arrayBuffer();
    const scope = await dataScope(await WebAssembly.compile(raw), raw);
    return [...await loadData(scope)].map(([name, data]) => [name, new TextDecoder().decode(data)]);
  })()`);
  await guestPage(3);
  for (let i = 0; i < 5; i++) {
    const count = await evaluate('run.seen.count');
    await key('ArrowDown', 40);
    await until(`run.seen.count > ${count}`, 'Binding row navigation did not redraw');
  }
  await key('Enter', 13);
  await key('KeyV', 86);
  let binding = '';
  for (let i = 0; i < 15 && !binding.includes('key:v'); i++) {
    binding = JSON.stringify(await savedBindings());
    if (!binding.includes('key:v')) await evaluate(`new Promise(r => requestAnimationFrame(r))`);
  }
  assert.match(binding, /bind\.p1\.a/);
  assert.match(binding, /key:v/);
  await guestPage(3);
  await openController();
  const problem = text => `[...document.querySelectorAll('[data-problem]')].filter(e => e.getClientRects().length).map(e => e.textContent.trim()).join('') === ${JSON.stringify(text)}`;
  await evaluate('window.failTransferPrepare = true');
  await choose(cartridge, 'Choose cartridge');
  await until(problem("Couldn't prepare the Transfer Pak. Your cartridge choice hasn't changed."), 'Missing pack preparation error');
  assert.equal(await evaluate(`!!(${visible('Choose cartridge')}) && !(${visible('Remove')})`), true);
  await evaluate(`(() => {
    window.failTransferPrepare = false;
    const put = IDBObjectStore.prototype.put;
    window.restoreTransferPut = () => { IDBObjectStore.prototype.put = put; };
    IDBObjectStore.prototype.put = function(...args) {
      if (this.name === 'cartridges') throw new DOMException('forced cartridge storage failure', 'QuotaExceededError');
      return put.apply(this, args);
    };
  })()`);
  await choose(cartridge, 'Choose cartridge');
  await until(problem("Couldn't save your Transfer Pak cartridge choice. Try again."), 'Missing cartridge save error');
  assert.equal(await evaluate(`!!(${visible('Choose cartridge')}) && !(${visible('Remove')})`), true);
  await evaluate('restoreTransferPut()');
  await choose(cartridge, 'Choose cartridge');
  await until(`document.body.innerText.includes(${JSON.stringify(basename(cartridge))})`, 'Selected cartridge filename did not appear');
  await until(problem(''), 'The successful retry left an error visible');
  const loadError = "Couldn't load your Transfer Pak cartridge. Try again.";
  blockOptional = true;
  const requested = requests.filter(([,p]) => p === '/optional.wasm').length;
  await launch(missingColor, 'window.transferProgramRevision = 120');
  assert.equal(requests.filter(([,p]) => p === '/optional.wasm').length, requested + 1, 'The new build must attempt the blocked optional pack');
  await openControls();
  await until(problem(loadError), 'The blocked pack did not identify the saved cartridge');
  assert.equal(await evaluate(`!!(${visible('Remove')})`), true);
  blockOptional = false;
  await launch(readColor, 'window.transferProgramRevision = 120');
  await launch(missingColor, `(() => {
    const read = Blob.prototype.arrayBuffer;
    Blob.prototype.arrayBuffer = function() {
      if (this.name === ${JSON.stringify(basename(cartridge))}) return Promise.reject(new DOMException('forced cartridge load failure', 'NotReadableError'));
      return read.call(this);
    };
  })()`);
  await openControls();
  await until(problem(loadError), 'The unreadable saved cartridge did not identify its controller');
  assert.equal(await evaluate(`!!(${visible('Remove')})`), true);
  await launch(readColor);
  await openControls();
  await until(`document.body.innerText.includes(${JSON.stringify(basename(cartridge))})`, 'The selected cartridge did not survive reload');
  await choose(bad, 'Change cartridge');
  const rejection = 'This file isn’t a usable Game Boy or Game Boy Color cartridge.';
  await until(`[...document.querySelectorAll('[role=alert]')].some(e => e.getClientRects().length && e.textContent.trim() === ${JSON.stringify(rejection)})`, 'The invalid cartridge did not produce the approved error text');
  assert.equal(await evaluate(`document.body.innerText.includes(${JSON.stringify(basename(cartridge))})`), true, 'An invalid file must not replace the valid cartridge');
  await until(`getComputedStyle(document.querySelector('.rl-n64-transfer')).getPropertyValue('--bg').length > 0`, 'The picker stylesheet did not load');
  for (const [size, width, height, mobile] of [['desktop',1080,760,false],['phone',390,760,true]]) {
    await cdp('Emulation.setDeviceMetricsOverride', {width,height,deviceScaleFactor:1,mobile});
    for (const theme of ['light', 'dark']) {
      await cdp('Emulation.setEmulatedMedia', {features:[{name:'prefers-color-scheme',value:theme}]});
      const color = theme === 'dark' ? '#14161a' : '#f4f5f7';
      await until(`getComputedStyle(document.querySelector('.rl-n64-transfer')).getPropertyValue('--bg').trim() === ${JSON.stringify(color)}`, 'Incorrect picker theme');
      await shot(`${size}-${theme}-detail`);
      await click('Back to Controls');
      await guestPage(3);
      await shot(`${size}-${theme}-list`);
      await openController();
    }
  }
  blockOptional = true;
  await launch(missingColor, 'window.transferProgramRevision = 121');
  await openControls();
  await until(problem(loadError), 'A second blocked pack must still let the game start');
  await click('Remove');
  await until(visible('Choose cartridge'), 'Remove did not clear this controller');
  await until(problem(''), 'Removing the cartridge left the load error visible');
  blockOptional = false;
  const before = requests.filter(([,p]) => p === '/optional.wasm').length;
  assert.ok(before > 0, 'The chosen cartridge must actually trigger optional program ingress');
  await launch(missingColor);
  assert.equal(requests.filter(([,p]) => p === '/optional.wasm').length, before, 'A cleared selection must return to the stock program');
  assert.ok(requests.every(([verb]) => verb === 'GET'), 'No cartridge upload');
  console.log('Chromium N64 Transfer Pak: stock/no cartridge, chosen cartridge survives reload and is read by the lifted guest, invalid replacement rejected, cleared run stock again');
} finally {
  browser.stdio[3].end(JSON.stringify({id:0, method:'Browser.close'}) + '\0');
  await exited.catch(() => {});
  clearTimeout(watchdog);
  server.close();
  rmSync(profile, {recursive:true, force:true});
}