import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { createServer } from 'node:http';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';

const page = `<!doctype html><script type="module">
import {loadData, saveData, withCartridgeFlash} from '/data.js';
import {programBytes} from '/save-module.mjs';
const rom = new Uint8Array(0x8000); rom[0x147] = 0x20; rom[0x149] = 3;
const id = Array.from(new Uint8Array(await crypto.subtle.digest('SHA-256', rom)), b => b.toString(16).padStart(2, '0')).join('');
const marker = new WebAssembly.Module(programBytes(['relift_mbc6_flash_' + id]));
const empty = new WebAssembly.Module(programBytes([]));
const path = '/data/relift/cartridges/gb/' + id + '/mbc6.flash';
const battery = '/data/relift/save/cart.sav';
const image = value => { const bytes = new Uint8Array(0x100101).fill(255); bytes[0x2037] = value; bytes[bytes.length - 1] = 0; return bytes; };
const value = async scope => new Map(await loadData(scope)).get(path)?.[0x2037];
window.owner = new Promise(r => { window.readyOwner = r; });
const hold = new Promise(r => { window.releaseOwner = r; });
window.start = () => {
  window.done = withCartridgeFlash(marker, [], async flash => {
    const scope = { root: 'gb-scope', ...flash };
    let seeded = await saveData(path, image(0x6c), scope);
    let savedBattery = await saveData(battery, Uint8Array.of(0x69), scope);
    const create = FileSystemFileHandle.prototype.createWritable;
    FileSystemFileHandle.prototype.createWritable = async function (...args) {
      const stream = await create.apply(this, args);
      if (this.name === 'mbc6.flash') stream.close = async () => { throw Error('interrupted before publish'); };
      return stream;
    };
    const interrupted = await saveData(path, image(0x22), scope);
    FileSystemFileHandle.prototype.createWritable = create;
    window.readyOwner({id, seeded, savedBattery, interrupted, old: await value(scope), grants: flash.flashWriters.length});
    await hold;
    return new Map(await loadData(scope)).get(battery)?.[0];
  });
  return true;
};
window.contender = () => withCartridgeFlash(empty, [rom, rom], async flash => {
  const scope = { root: 'n64-scope', ...flash };
  const old = await value(scope);
  const wrote = await saveData(path, image(0x37), scope);
  return { ids: flash.flash, grants: flash.flashWriters.length, wrote, old, now: await value(scope), battery: new Map(await loadData(scope)).has(battery) };
});
window.ready = true;
</script>`;

const routes = new Map([['/data.js', '../data.js'], ['/save-module.mjs', './save-module.mjs']]);
const viewerDir = process.env.MBC6_VIEWER_DIR;
const server = createServer((req, res) => {
  res.setHeader('Cross-Origin-Opener-Policy', 'same-origin');
  res.setHeader('Cross-Origin-Embedder-Policy', 'require-corp');
  const path = new URL(req.url, 'http://127.0.0.1').pathname;
  if (viewerDir && ['/viewer/index.html', '/viewer/program.wasm', '/viewer/licenses/runtime-NOTICES'].includes(path)) {
    res.writeHead(200, { 'Content-Type': path.endsWith('.wasm') ? 'application/wasm' : path.endsWith('.html') ? 'text/html' : 'text/plain' });
    return res.end(readFileSync(join(viewerDir, path.slice('/viewer/'.length))));
  }
  if (req.url === '/') {
    res.writeHead(200, { 'Content-Type': 'text/html' });
    return res.end(page);
  }
  const source = routes.get(req.url);
  if (!source) { res.writeHead(404); return res.end(); }
  res.writeHead(200, { 'Content-Type': 'text/javascript' });
  res.end(readFileSync(fileURLToPath(new URL(source, import.meta.url))));
});
await new Promise(r => server.listen(0, '127.0.0.1', r));
const url = `http://127.0.0.1:${server.address().port}/`;
const profile = mkdtempSync(join(process.env.TMPDIR || '/tmp', 'm6b.'));
const browser = spawn(process.env.CHROME || 'chromium', ['--headless', '--no-sandbox', '--disable-gpu', '--remote-debugging-port=0', `--user-data-dir=${profile}`, 'about:blank'], { stdio: ['ignore', 'ignore', 'pipe'] });
const watchdog = setTimeout(() => { browser.kill('SIGKILL'); process.exit(1); }, 45000);
const closed = once(browser, 'close');
const sockets = [];
let control;
async function connect(url) {
  const ws = new WebSocket(url);
  sockets.push(ws);
  await once(ws, 'open');
  let seq = 0;
  const pending = new Map();
  ws.onmessage = ({data}) => {
    const msg = JSON.parse(data);
    const callbacks = pending.get(msg.id);
    if (!callbacks) return;
    pending.delete(msg.id);
    if (msg.error) callbacks[1](Error(JSON.stringify(msg.error)));
    else callbacks[0](msg.result);
  };
  return (method, params = {}) => new Promise((resolve, reject) => {
    const id = ++seq;
    pending.set(id, [resolve, reject]);
    ws.send(JSON.stringify({id, method, params}));
  });
}
try {
  const endpoint = await new Promise((resolve, reject) => {
    let output = '';
    browser.stderr.on('data', part => {
      output += part;
      const match = /DevTools listening on (ws:\/\/\S+)/.exec(output);
      if (match) resolve(match[1]);
    });
    browser.on('error', reject);
    browser.on('exit', code => reject(Error(`Chromium exited ${code}: ${output}`)));
  });
  const ctl = await connect(endpoint);
  control = ctl;
  const http = new URL(endpoint); http.protocol = 'http:'; http.pathname = '/json/list';
  const tabs = await Promise.all([ctl('Target.createTarget', {url: 'about:blank'}), ctl('Target.createTarget', {url: 'about:blank'})]);
  const list = await (await fetch(http)).json();
  const channels = await Promise.all(tabs.map(tab => connect(list.find(entry => entry.id === tab.targetId).webSocketDebuggerUrl)));
  const evaluate = (call, expression) => call('Runtime.evaluate', {expression, awaitPromise: true, returnByValue: true}).then(r => {
    if (r.exceptionDetails) throw Error(JSON.stringify(r.exceptionDetails));
    return r.result.value;
  });
  await Promise.all(channels.map(async call => {
    await call('Page.navigate', {url});
    const stop = performance.now() + 10000;
    for (;;) {
      try {
        if (await evaluate(call, 'location.origin !== "null" && window.ready === true')) return;
      } catch (error) {
        if (!/context was destroyed|Cannot find context/.test(String(error))) throw error;
      }
      if (performance.now() > stop) throw Error('MBC6 page did not finish loading');
      await new Promise(resolve => setTimeout(resolve, 20));
    }
  }));
  const [a, b] = channels;
  await evaluate(a, 'window.start()');
  const published = await evaluate(a, 'window.owner');
  assert.deepEqual(published, {id: published.id, seeded: true, savedBattery: true, interrupted: false, old: 0x6c, grants: 1});
  assert.deepEqual(await evaluate(b, 'window.contender()'), {ids: [published.id], grants: 0, wrote: false, old: 0x6c, now: 0x6c, battery: false});
  await evaluate(a, 'window.releaseOwner()');
  assert.equal(await evaluate(a, 'window.done'), 0x69);
  assert.deepEqual(await evaluate(b, 'window.contender()'), {ids: [published.id], grants: 1, wrote: true, old: 0x6c, now: 0x37, battery: false});
  console.log('Chromium MBC6: separate tabs, same ROM digest, writer held through OPFS publication, interrupted close leaves old bytes, battery isolated');
  if (viewerDir) {
    const standalone = new URL('viewer/index.html?module=program.wasm', url).href;
    for (const [i, call] of channels.entries()) {
      await ctl('Target.activateTarget', tabs[i]);
      await call('Page.navigate', {url: standalone});
      const stop = performance.now() + 15000;
      for (;;) {
        try {
          const state = await evaluate(call, `({ address: location.href, frames: window.relift?.frames, log: document.querySelector('pre')?.textContent, status: document.querySelector('output')?.textContent, logVisible: !!document.querySelector('pre')?.getClientRects().length })`);
          if (state.address === standalone && state.frames >= 120 && state.logVisible && state.log?.includes('relift: could not write cartridge save')) break;
          if (performance.now() > stop) throw Error(`Standalone viewer did not surface the save error: ${JSON.stringify(state)}`);
        } catch (error) {
          if (!/context was destroyed|Cannot find context/.test(String(error))) throw error;
        }
        await new Promise(resolve => setTimeout(resolve, 20));
      }
    }
    console.log('Standalone CLI viewer: both tabs played the authored MBC6 program and visibly reported the existing cartridge save failure');
  }
} catch (error) {
  console.error(error);
  process.exitCode = 1;
} finally {
  if (control && browser.exitCode === null && browser.signalCode === null) {
    await Promise.race([control('Browser.close'), closed]).catch(() => {});
  }
  for (const socket of sockets) socket.close();
  if (browser.exitCode === null && browser.signalCode === null) browser.kill();
  await closed.catch(() => {});
  clearTimeout(watchdog);
  server.close();
  rmSync(profile, {recursive: true, force: true, maxRetries: 5, retryDelay: 100});
}
