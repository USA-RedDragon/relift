import assert from 'node:assert/strict';
import { test } from 'node:test';

Object.assign(globalThis, {
  window: globalThis,
  document: { baseURI: new URL('../', import.meta.url).href },
  location: new URL('../', import.meta.url),
  addEventListener() {},
});
const { relift_store_put } = await import('../bridge.js');

test('library hydration waits for pending output commits from the bindgen bridge copy', async (t) => {
  let committed = false;
  const file = {
    async createWritable() {
      return { async write() {}, async close() { committed = true; } };
    },
    async getFile() { return new Blob([Uint8Array.of(42)]); },
  };
  const dir = {
    async getDirectoryHandle() { return dir; },
    async getFileHandle() { return file; },
    async *entries() { if (committed) yield ['cart.wasm', file]; },
  };
  Object.defineProperty(navigator, 'storage', { configurable: true, value: { async getDirectory() { return dir; } } });
  t.after(() => { delete navigator.storage; });
  const page = await import('../bridge.js?page');
  relift_store_put('library/cart/build/cart.wasm', Uint8Array.of(42));
  assert.equal(await page.relift_store_load(), 1);
  assert.deepEqual(window.RELIFT_STORED, [['cart.wasm', Uint8Array.of(42)]]);
});

function useStorage(t, file) {
  const dir = { async getDirectoryHandle() { return dir; }, async getFileHandle() { return file; } };
  Object.defineProperty(navigator, 'storage', { configurable: true, value: { async getDirectory() { return dir; } } });
  t.after(() => { delete navigator.storage; });
}

test('library commit waits for close and skips the receipt on failure', { timeout: 1000 }, async (t) => {
  const { relift_store_commit } = await import('../bridge.js');
  const batch = [['library/x/build/x.wasm', Uint8Array.of(1)], ['library/x/build/browser.json', Uint8Array.of(2)]];
  const writes = [];
  const started = Promise.withResolvers();
  const gate = Promise.withResolvers();
  useStorage(t, { async createWritable() { return {
    async write(bytes) { writes.push(...bytes); },
    async close() { if (writes.length === 1) { started.resolve(); await gate.promise; } },
    async abort() {},
  }; } });
  let settled = false;
  const save = relift_store_commit(batch).finally(() => { settled = true; });
  await started.promise;
  assert.equal(settled, false);
  const fault = new DOMException('No room', 'QuotaExceededError');
  gate.reject(fault);
  await assert.rejects(save, fault);
  assert.deepEqual(writes, [1]);
  await relift_store_commit(batch);
  assert.deepEqual(writes, [1, 1, 2]);
});

test('a rejected project write releases its writable so the same file can be reopened', { timeout: 1000 }, async (t) => {
  const fault = new DOMException('Injected write failure', 'QuotaExceededError');
  let locked = false;
  const file = { async createWritable() {
    if (locked) throw new DOMException('Already open', 'NoModificationAllowedError');
    locked = true;
    return {
      async write() { throw fault; },
      async close() { assert.fail('a failed write must not commit'); },
      async abort() { locked = false; },
    };
  } };
  useStorage(t, file);
  const logged = new Promise((resolve) => t.mock.method(console, 'error', (...args) => resolve(args)));
  relift_store_put('project/relift.toml', Uint8Array.of(1));
  assert.deepEqual(await logged, ['storage', fault]);
  await (await file.createWritable()).abort();
});

test('a mid-write settings failure releases the writable so the file can be reopened', async (t) => {
  const { saveData } = await import('../data.js');
  const fault = new DOMException('Injected write failure', 'QuotaExceededError');
  let locked = false;
  const file = { async createWritable() {
    if (locked) throw new DOMException('Already open', 'NoModificationAllowedError');
    locked = true;
    return {
      async write() { throw fault; },
      async close() { assert.fail('a failed write must not commit'); },
      async abort() { locked = false; },
    };
  } };
  useStorage(t, file);
  const logged = t.mock.method(console, 'error', () => {});
  await saveData('/data/settings.json', Uint8Array.of(1));
  assert.deepEqual(logged.mock.calls.map(({ arguments: args }) => args), [['settings', fault]]);
  await (await file.createWritable()).abort();
});

test('a failed cartridge save preserves the last committed image and allows retry', async (t) => {
  const { saveData } = await import('../data.js');
  const scope = { root: 'test-cartridge', legacy: false };
  const path = '/data/cart.sav';
  const fault = new DOMException('Injected write failure', 'QuotaExceededError');
  let image = Uint8Array.of(7, 8, 9);
  let fail = true;
  let locked = false;
  useStorage(t, {
    async createSyncAccessHandle() {
      return {
        truncate() { image = new Uint8Array(); },
        write(bytes) { if (fail) throw fault; image = bytes.slice(); return bytes.length; },
        flush() {}, close() {},
      };
    },
    async createWritable() {
      assert.equal(locked, false);
      locked = true;
      let staged;
      return {
        async write(bytes) { if (fail) throw fault; staged = bytes.slice(); },
        async close() { image = staged; locked = false; },
        async abort() { locked = false; },
      };
    },
  });
  const logged = t.mock.method(console, 'error', () => {});
  assert.equal(await saveData(path, Uint8Array.of(1), scope), false);
  assert.equal(locked, false);
  assert.deepEqual(image, Uint8Array.of(7, 8, 9));
  assert.equal(logged.mock.calls[0].arguments[1], fault);
  fail = false;
  assert.equal(await saveData(path, Uint8Array.of(1), scope), true);
  assert.deepEqual(image, Uint8Array.of(1));
});

test('saving several project files requests persistent storage once without waiting for permission', { timeout: 1000 }, async (t) => {
  const writes = [];
  let complete;
  const saved = new Promise((resolve) => { complete = resolve; });
  useStorage(t, { async createWritable() { return {
    async write(bytes) { writes.push(...bytes); },
    async close() { if (writes.length === 2) complete(); },
  }; } });
  let requests = 0;
  navigator.storage.persist = async () => { requests++; await new Promise(() => {}); };
  const secondCopy = await import('../bridge.js?second-copy');
  relift_store_put('library/project/input.gb', Uint8Array.of(1));
  secondCopy.relift_store_put('library/project/relift.toml', Uint8Array.of(2));
  await saved;
  assert.deepEqual(writes.sort(), [1, 2]);
  assert.equal(requests, 1);
});

test('restore follows the exact receipt bytes without opening orphan generations', async (t) => {
  const { createHash } = await import('node:crypto');
  const { relift_store_load } = await import('../bridge.js');
  const file = (data) => ({ kind: 'file', async getFile() { return new Blob([data]); } });
  const dir = (children) => ({ kind: 'directory', entries: () => Object.entries(children) });
  const record = new TextEncoder().encode('{ "versioned": true, "executable": "cart.wasm" }\n');
  const live = createHash('sha256').update(record).digest('hex');
  const stale = { kind: 'directory', entries() { assert.fail('opened stale generation'); } };
  const orphan = { ['0'.repeat(64)]: stale };
  const bytes = Uint8Array.of(42);
  const payload = dir({ 'cart.wasm': file(bytes) });
  const files = dir({ library: dir({
    current: dir({ build: dir({ ...orphan, [live]: payload, 'browser.json': file(record) }) }),
    legacy: dir({ build: dir({ ...orphan, 'browser.json': file('{}'), 'cart.wasm': file(bytes) }) }),
    interrupted: dir({ build: dir(orphan) }),
    broken: dir({ build: dir({ ...orphan, 'browser.json': file('{') }) }),
    project: dir({ inputs: dir({ [live]: payload }) }),
  }) });
  const root = { async getDirectoryHandle() { return files; } };
  Object.defineProperty(navigator, 'storage', { configurable: true, value: { async getDirectory() { return root; } } });
  t.after(() => { delete navigator.storage; });
  assert.equal(await relift_store_load(), 6);
  const rows = new Map(window.RELIFT_STORED);
  assert.deepEqual(rows.get('library/current/build/browser.json'), record);
  assert.deepEqual(rows.get(`library/current/build/${live}/cart.wasm`), bytes);
  assert.deepEqual(rows.get('library/legacy/build/cart.wasm'), bytes);
  assert.deepEqual(rows.get(`library/project/inputs/${live}/cart.wasm`), bytes);
});
