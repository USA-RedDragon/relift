import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runInNewContext } from 'node:vm';

const script = await readFile(new URL('../sw.js', import.meta.url), 'utf8');
const scope = 'https://localhost/launcher/';

test('registration failure distinguishes a controlled restart from first launch', async () => {
  const page = await readFile(new URL('../index.html', import.meta.url), 'utf8');
  const boot = page.match(/<script type="module">([\s\S]*?)<\/script>/)[1].replace(/^import .*$/gm, '');
  const error = new TypeError('Failed to fetch worker script');
  for (const controller of [{ scriptURL: scope + 'sw.js' }, null]) {
    const warnings = [];
    const serviceWorker = { controller, async register(url, options) {
      assert.equal(url, './sw.js');
      assert.equal(options.updateViaCache, 'none');
      throw error;
    } };
    await runInNewContext(`(async () => { ${boot} })()`, {
      navigator: { serviceWorker }, console: { warn: (...args) => warnings.push(args) },
      async relift_store_load() {}, async init() {},
    });
    assert.equal(warnings.length, 1);
    assert.equal(warnings[0][1], error);
    assert.equal(warnings[0][0], controller ? 'Offline launcher refresh failed' : 'Offline launcher unavailable');
  }
});

function worker(broken) {
  const handlers = {};
  const storage = new Map([['other', null], [`relift-shell:${scope}:old`, null], ['relift-shell:https://localhost/other/:1', null]]);
  let current;
  const requested = [];
  runInNewContext(script, {
    self: { registration: { scope }, addEventListener(type, fn) { handlers[type] = fn; } },
    URL,
    caches: {
      async open(name) {
        current = name;
        if (!storage.has(name)) storage.set(name, new Map());
        const files = storage.get(name);
        return { put(url, response) { files.set(url.href, response); }, match(url) { return files.get(url.href); } };
      },
      keys: () => [...storage.keys()], delete: name => storage.delete(name),
    },
    async fetch(input) {
      const url = new URL(input.url ?? input);
      requested.push(url.href);
      if (url.href.endsWith('.ttf')) return new Response(await readFile(new URL('../../../assets/fonts/NotoSans-Bold.ttf', import.meta.url)));
      if (url.href === scope + 'slice-worker.js') {
        return new Response(await readFile(new URL('../slice-worker.js', import.meta.url)), {
          headers: { 'Content-Type': 'text/javascript' },
        });
      }
      const headers = { 'Content-Type': url.href.endsWith('.wasm') ? 'application/wasm' : 'text/javascript' };
      if (url.href.endsWith('index.html')) {
        headers['Content-Type'] = 'text/html';
        headers['Cross-Origin-Opener-Policy'] = 'same-origin';
        if (!broken) headers['Cross-Origin-Embedder-Policy'] = 'require-corp';
        return new Response(await readFile(new URL('../index.html', import.meta.url)), { headers });
      }
      return new Response("import * as bridge from './snippets/generated/web/bridge.js'", { headers });
    },
  });
  function dispatch(type, request) {
    let result;
    const capture = promise => { result = promise; };
    handlers[type]({ request, waitUntil: capture, respondWith: capture });
    return result;
  }
  return { storage, requested, dispatch, current: () => current };
}

test('activation retires only previous versions of this scope', async () => {
  const sw = worker();
  await sw.dispatch('install');
  assert.ok(sw.storage.has(`relift-shell:${scope}:old`));
  await assert.rejects(sw.dispatch('install'), /revision already in use/);
  await sw.dispatch('activate');
  assert.deepEqual([...sw.storage.keys()], ['other', 'relift-shell:https://localhost/other/:1', sw.current()]);
  assert.ok(sw.requested.every(url => url.startsWith(scope) && !url.includes('/packs/')));
  for (const file of ['preflight.js', 'git.js', 'git-pack.js']) assert.ok(sw.requested.includes(scope + file));
  const before = sw.requested.length;
  const response = await sw.dispatch('fetch', { url: scope + '?launch', mode: 'navigate', method: 'GET', headers: new Headers() });
  assert.equal(response.headers.get('Cross-Origin-Embedder-Policy'), 'require-corp');
  assert.match(await response.text(), /<link rel="icon" href="data:image\/svg\+xml,/);
  assert.equal(sw.requested.length, before);
});

test('the slice worker is served from the new shell without a network read', async () => {
  const sw = worker();
  await sw.dispatch('install');
  const url = scope + 'slice-worker.js';
  assert.ok(sw.requested.includes(url), 'slice-worker.js missing from precache');
  await sw.dispatch('activate');
  const before = sw.requested.length;
  const response = await sw.dispatch('fetch', new Request(url));
  assert.equal(await response.text(), await readFile(new URL('../slice-worker.js', import.meta.url), 'utf8'));
  assert.equal(sw.requested.length, before);
  assert.equal(sw.dispatch('fetch', new Request(url + '?custom')), undefined);
});

test('an offline run mounts the shell font at /assets/fonts/0.ttf without network fallback', async t => {
  const sw = worker();
  await sw.dispatch('install');
  await sw.dispatch('activate');
  const before = sw.requested.length;
  assert.ok(sw.requested.includes(scope + 'assets/fonts/LICENSE-NotoSans.txt'));
  const messages = [];
  globalThis.self = { location: new URL('run-worker.js', scope) };
  globalThis.onmessage = null;
  globalThis.postMessage = message => messages.push(message);
  const emptyDir = { async getDirectoryHandle() { return this; }, async *entries() {} };
  Object.defineProperty(navigator, 'storage', { configurable: true, value: { getDirectory: async () => emptyDir } });
  t.after(() => {
    delete navigator.storage;
    delete globalThis.self;
    delete globalThis.onmessage;
    delete globalThis.postMessage;
  });
  t.mock.method(globalThis, 'fetch', async url => sw.dispatch('fetch', new Request(url)));
  // Use the real run worker and WASI host. The guest reads the TrueType signature.
  t.mock.method(WebAssembly, 'instantiate', async (_, { wasi_snapshot_preview1: wasi }) => {
    const memory = new WebAssembly.Memory({ initial: 1 });
    const view = new DataView(memory.buffer);
    return { exports: { memory, _start() {
      const name = new TextEncoder().encode('fonts/0.ttf');
      new Uint8Array(memory.buffer).set(name, 32);
      assert.equal(wasi.path_open(6, 0, 32, name.length, 0, 0n, 0n, 0, 0), 0);
      view.setUint32(4, 64, true);
      view.setUint32(8, 4, true);
      assert.equal(wasi.fd_read(view.getUint32(0, true), 4, 1, 12), 0);
      assert.equal(view.getUint32(64), 0x00010000);
    } } };
  });
  await import('../run-worker.js');
  const bytes = Uint8Array.of(0, 97, 115, 109, 1, 0, 0, 0);
  await onmessage({ data: { bytes, sab: new SharedArrayBuffer(16) } });
  assert.deepEqual(messages, [{ exit: 0 }]);
  assert.equal(sw.requested.length, before);
});

test('pack manifests, game files, ranges, other origins and writes bypass the shell', () => {
  const sw = worker();
  for (const file of ['packs/runtime/manifest.json', 'packs/toolchain/manifest.json', 'packs/relift.wasm', 'game.wasm', 'save.bin', 'bridge.js?custom', 'https://example.org/bridge.js']) {
    assert.equal(sw.dispatch('fetch', new Request(new URL(file, scope))), undefined);
  }
  for (const init of [{ method: 'POST' }, { headers: { Range: 'bytes=0-1' } }]) {
    assert.equal(sw.dispatch('fetch', new Request(scope + 'bridge.js', init)), undefined);
  }
});

test('a cold identity probe under the shell reads neither network nor another cache generation', async t => {
  const sw = worker();
  const oldCompiler = new Response(Uint8Array.of(0, 97, 115, 109, 1, 0, 0, 0));
  const compilerUrl = scope + 'packs/relift.wasm';
  sw.storage.set(`relift-shell:${scope}:old`, new Map([[compilerUrl, oldCompiler]]));
  const scriptUrl = scope + 'worker.js';
  await sw.dispatch('fetch', new Request(scriptUrl));
  assert.deepEqual(sw.requested, [scriptUrl], 'a real shell miss would try the network');
  const requests = [];
  globalThis.window = globalThis;
  globalThis.document = { baseURI: new URL('../', import.meta.url).href };
  globalThis.location = new URL(document.baseURI);
  globalThis.addEventListener = () => {};
  globalThis.RELIFT_PACKS = { relift: compilerUrl };
  globalThis.Worker = class {
    constructor() {
      requests.push(scriptUrl);
      void sw.dispatch('fetch', new Request(scriptUrl));
      throw new Error('unexpected worker start');
    }
  };
  globalThis.caches = { match() { requests.push('CacheStorage'); return Promise.resolve(oldCompiler.clone()); } };
  t.after(() => {
    for (const key of ['window', 'document', 'location', 'addEventListener', 'RELIFT_PACKS', 'Worker', 'caches']) delete globalThis[key];
  });
  t.mock.method(globalThis, 'fetch', async url => { requests.push(url); return new Response(null, { status: 504 }); });
  const { compilerIdentity } = await import('../bridge.js?controlled-compiler');
  assert.equal(await compilerIdentity(), '');
  window.RELIFT_PACKS.compilerSha256 = 'a9'.repeat(32);
  assert.equal(await compilerIdentity(), window.RELIFT_PACKS.compilerSha256);
  assert.deepEqual(requests, []);
  assert.deepEqual(sw.requested, [scriptUrl]);
});

test('failed installation removes its partial shell, not the working version', async () => {
  const sw = worker(true);
  await assert.rejects(sw.dispatch('install'), /Invalid launcher response/);
  assert.ok(sw.storage.has(`relift-shell:${scope}:old`));
  assert.ok(!sw.storage.has(sw.current()));
});
