import assert from 'node:assert/strict';
import { test } from 'node:test';
import { programBytes } from './save-module.mjs';
import { dataScope, exportData, loadData, saveData } from '../data.js';

const A = 'relift_save_v1_nds_' + 'a0'.repeat(32);
const B = 'relift_save_v1_nds_' + 'b1'.repeat(32);
const save = '/data/backup.sav';

function program(...args) {
  const bytes = programBytes(...args);
  return dataScope(new WebAssembly.Module(bytes), bytes);
}

function storage(t) {
  const reads = [];
  function directory() {
    const children = new Map();
    return {
      kind: 'directory', entries: () => children.entries(),
      async getDirectoryHandle(name, { create }) {
        if (create && !children.has(name)) children.set(name, directory());
        if (!children.has(name)) throw new DOMException('missing', 'NotFoundError');
        return children.get(name);
      },
      async getFileHandle(name, { create }) {
        if (create && !children.has(name)) {
          let data;
          children.set(name, {
            kind: 'file', getFile() { reads.push(name); return new Blob([data]); },
            createSyncAccessHandle: () => ({ write(bytes) { data = bytes.slice(); } }),
            async createWritable() {
              let staged;
              return { async write(bytes) { staged = bytes.slice(); }, async close() { data = staged; } };
            },
          });
        }
        if (!children.has(name)) throw new DOMException('missing', 'NotFoundError');
        return children.get(name);
      },
      async removeEntry(name) { children.delete(name); },
    };
  }
  const root = directory();
  Object.defineProperty(navigator, 'storage', { configurable: true, value: { getDirectory: () => root } });
  t.after(() => { delete navigator.storage; });
  return reads;
}

test('flush-capable GBA and N64 use only their image-scoped save after rebuilding', async (t) => {
  storage(t);
  for (const guest of ['gba', 'n64']) {
    const key = A.replace('nds', guest);
    const exports = [key, 'relift_save_flush'];
    const bytes = Uint8Array.of(22);
    await saveData(save, bytes, await program(exports));
    assert.deepEqual(await loadData(await program(exports, 1)), [[save, bytes]]);
    assert.deepEqual(await loadData(await program([B.replace('nds', guest), 'relift_save_flush'])), []);
  }
});

test('DS reopens its own OPFS data after rebuild without reading or deleting a different cartridge', async (t) => {
  const reads = storage(t);
  const bytes = Uint8Array.of(1, 2);
  await saveData(save, bytes, await program([A]));
  assert.deepEqual(await loadData(await program([B])), []);
  assert.deepEqual(reads, []);
  await saveData(save, Uint8Array.of(3), await program([B]));
  await saveData(save, null, await program([B]));
  assert.deepEqual(await loadData(await program([A], 1)), [[save, bytes]]);
  assert.deepEqual(await loadData(await program([B])), []);
});

test('unmarked GB keeps legacy settings but neither GB nor DS opens or replaces unknown legacy saves', async (t) => {
  const reads = storage(t);
  const legacy = await navigator.storage.getDirectory().getDirectoryHandle('relift-data', { create: true });
  const old = await legacy.getFileHandle('backup.sav', { create: true });
  old.createSyncAccessHandle().write(Uint8Array.of(42));
  const path = '/data/relift/settings.json';
  const settings = Uint8Array.of(1);
  const gb = await program([]);
  const ds = await program(['_start', A]);
  await saveData(path, settings, gb);
  assert.deepEqual(await loadData(await program([], 2)), [[path, settings]]);
  assert.deepEqual(await loadData(ds), []);
  assert.deepEqual(await loadData(await program([A, B])), []);
  await saveData(save, Uint8Array.of(2), gb);
  await saveData(save, null, ds);
  assert.deepEqual(await loadData(await program([])), [[save, Uint8Array.of(2)], [path, settings]]);
  assert.deepEqual(reads, ['settings.json', 'backup.sav', 'settings.json']);
  assert.equal(await legacy.getFileHandle('backup.sav', { create: false }), old);
  assert.deepEqual(new Uint8Array(await old.getFile().arrayBuffer()), Uint8Array.of(42));
});

test('only one well-formed function marker can select or modify a DS save', async (t) => {
  storage(t);
  const bytes = Uint8Array.of(7);
  await saveData(save, bytes, await program([A]));
  for (const bad of await Promise.all([program([A, B]), program([A], 0, 2), program([A, B.slice(0, -1)]),
    program([A.slice(0, -1)]), program([A + '0']), program([A.replace('a0', 'A0')]), program([])])) {
    assert.deepEqual(await loadData(bad), []);
    await saveData(save, Uint8Array.of(8), bad);
    assert.deepEqual(await loadData(bad), [[save, Uint8Array.of(8)]]);
    assert.deepEqual(await loadData(await program([], 9)), []);
    await saveData(save, null, bad);
  }
  assert.deepEqual(await loadData(await program([A])), [[save, bytes]]);
});

test('GB keeps battery data across rebuilds without sharing with DS or another ROM', async (t) => {
  storage(t);
  const gb = A.replace('nds', 'gb');
  const bytes = Uint8Array.of(42);
  await saveData(save, bytes, await program([gb]));
  assert.deepEqual(await loadData(await program([gb], 1)), [[save, bytes]]);
  for (const names of [[A], [B.replace('nds', 'gb')], [gb, A]]) {
    assert.deepEqual(await loadData(await program(names)), []);
  }
});

test('backup exports the verified cartridge root and preserves nested binary save bytes', async (t) => {
  const reads = storage(t);
  const bytes = Uint8Array.of(255, 0, 42);
  const path = '/data/relift/save/cart.sav';
  await saveData(path, bytes, await program([A]));
  await saveData(path, Uint8Array.of(93), await program([B]));
  const legacy = await navigator.storage.getDirectory().getDirectoryHandle('relift-data', { create: true });
  const orphan = await legacy.getFileHandle('orphan.sav', { create: true });
  orphan.createSyncAccessHandle().write(Uint8Array.of(94));
  assert.deepEqual(await exportData(programBytes([A], 1)), [[A + '/relift/save/cart.sav', bytes]]);
  assert.deepEqual(reads, ['cart.sav']);
});

test('backup reads only the fallback scope for the exact unmarked executable', async (t) => {
  const reads = storage(t);
  const scope = await program([]);
  const bytes = Uint8Array.of(38);
  await saveData(save, bytes, scope);
  await saveData('/data/settings.json', Uint8Array.of(99), scope);
  assert.deepEqual(await exportData(programBytes([])), [[scope.root + '/backup.sav', bytes]]);
  const other = await program([], 1);
  assert.deepEqual(await exportData(programBytes([], 1)), []);
  await assert.rejects(navigator.storage.getDirectory().getDirectoryHandle(other.root, { create: false }),
    { name: 'NotFoundError' });
  assert.deepEqual(reads, ['backup.sav']);
});
