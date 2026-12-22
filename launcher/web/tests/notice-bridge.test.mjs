import assert from 'node:assert/strict';
import test from 'node:test';
import { registerHooks } from 'node:module';

globalThis.window = globalThis;
globalThis.document = { baseURI: new URL('../', import.meta.url).href };
globalThis.location = new URL(document.baseURI);
globalThis.addEventListener = () => {};
const { relift_build, relift_component_notices } = await import('../bridge.js');

test('notice replies do not start or retain a build worker', async (t) => {
  const workers = [];
  class WorkerTransport {
    messages = [];
    terminated = false;
    constructor() { workers.push(this); }
    postMessage(message) { this.messages.push(message); }
    terminate() { this.terminated = true; }
    reply(i, done) { this.onmessage({ data: { id: this.messages[i].id, done } }); }
  }
  const worker = Object.getOwnPropertyDescriptor(globalThis, 'Worker');
  Object.defineProperty(globalThis, 'Worker', { value: WorkerTransport, configurable: true });
  t.after(() => {
    if (worker) Object.defineProperty(globalThis, 'Worker', worker);
    else delete globalThis.Worker;
  });
  relift_build('test.gb', new Uint8Array(), () => {});
  const notice = new Promise(resolve => relift_component_notices('llvm', resolve));
  assert.equal(workers.length, 1);
  assert.deepEqual(workers[0].messages.map((m) => m.op), ['build']);
  workers[0].reply(0, { program: new Uint8Array() });
  assert.equal(workers[0].terminated, true);
  assert.deepEqual(JSON.parse(await notice), []);
  assert.equal(workers.length, 1);
});

test('only the current guest supplies bytes to the page notice reader', async t => {
  // Stand in for the initialized Wasm export, not the bridge or HTTP transport.
  const reader = `export async function read_notice_pack(component, read, guest) {
    const bytes = await read('manifest.json', 1);
    return JSON.stringify([component, guest, ...bytes]);
  }`;
  const hooks = registerHooks({
    resolve(specifier, context, next) {
      if (specifier !== './pkg/relift-launcher.js') return next(specifier, context);
      return { shortCircuit: true, url: 'data:text/javascript,' + encodeURIComponent(reader) };
    },
  });
  t.after(() => { hooks.deregister(); delete window.RELIFT_PACKS; });
  const requests = [];
  t.mock.method(globalThis, 'fetch', async url => {
    requests.push(url);
    return new Response(Uint8Array.of(255));
  });
  const notices = (component, guest) => new Promise(done => relift_component_notices(component, done, guest));
  window.RELIFT_PACKS = { runtime: '/legacy', runtimes: { gb: '/gb', nds: '/ds', library: '/lib' }, toolchain: '/tc' };
  assert.equal(await notices('runtime', 'nds'), '["runtime","nds",255]');
  assert.deepEqual(requests, ['/ds/manifest.json']);
  assert.equal(await notices('runtime', 'library'), '["runtime","library",255]');
  for (const guest of [undefined, '', 'linux', 'unavailable', 'constructor']) {
    assert.equal(await notices('runtime', guest), '[]');
  }
  assert.equal(await notices('runtime', 'gb'), '["runtime","gb",255]');
  assert.equal(await notices('llvm', 'nds'), '["llvm",null,255]');
  window.RELIFT_PACKS = { runtime: '/legacy' };
  assert.equal(await notices('runtime'), '["runtime",null,255]');
  assert.equal(await notices('runtime', 'nds'), '["runtime",null,255]');
  assert.deepEqual(requests, ['/ds/manifest.json', '/lib/manifest.json', '/gb/manifest.json', '/tc/manifest.json',
    '/legacy/manifest.json', '/legacy/manifest.json']);
});
