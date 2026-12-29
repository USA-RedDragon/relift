import assert from 'node:assert/strict';
import { test } from 'node:test';
import { programBytes } from './save-module.mjs';
import { dataScope, exportData, loadData, placeDisk, saveData, saveLocation } from '../data.js';

const key = 'relift_save_v1_n64_' + 'c2'.repeat(32);
const sha = 'd3'.repeat(32);
const path = `/data/relift/disk/${sha}.n64dd`;

function storage(t) {
  function directory() {
    const children = new Map();
    return {
      kind: 'directory', entries: () => children.entries(),
      async getDirectoryHandle(name, { create } = {}) {
        if (create && !children.has(name)) children.set(name, directory());
        if (!children.has(name)) throw new DOMException('missing', 'NotFoundError');
        return children.get(name);
      },
      async getFileHandle(name, { create } = {}) {
        if (create && !children.has(name)) {
          let data = new Uint8Array();
          children.set(name, {
            kind: 'file', getFile: async () => new Blob([data]),
            async createWritable() {
              let staged;
              return { async write(bytes) { staged = bytes.slice(); }, async close() { data = staged; }, abort: async () => {} };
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
}

test('a picked 64DD disk is placed in the program data root, loaded for a run and kept out of exports', async (t) => {
  storage(t);
  const bytes = programBytes([key, 'relift_save_flush']);
  const scope = await dataScope(new WebAssembly.Module(bytes), bytes);
  const disk = Uint8Array.of(1, 2, 3, 4);
  assert.equal(await placeDisk(scope, sha, disk), true);
  assert.equal(await placeDisk(scope, sha, disk), false);
  assert.deepEqual(await loadData(scope), [[path, disk]]);
  assert.deepEqual(await exportData(bytes), []);
  assert.equal(await placeDisk(scope, 'not-a-hash', disk), false);
  assert.equal(await placeDisk({ root: null, legacy: false }, sha, disk), false);
});

test('GB programs with shared device settings keep their cartridge files separate', async (t) => {
  storage(t);
  async function scope(recipe, device) {
    const exports = ['relift_save_v1_gb_' + recipe.repeat(32)];
    if (device) exports.push('relift_device_settings');
    const bytes = programBytes(exports);
    return dataScope(new WebAssembly.Module(bytes), bytes);
  }
  const a = await scope('ab', true), b = await scope('cd', true), old = await scope('ef', false);
  const prefs = '/data/relift/settings.json', cart = '/data/relift/save/cart.sav';
  const off = new TextEncoder().encode('{"video.sgb_border":false}');
  const save = Uint8Array.of(1, 2, 3);
  assert.equal(await saveData(prefs, off, a), true);
  assert.equal(await saveData(cart, save, a), true);
  assert.deepEqual(new Map(await loadData(a)), new Map([[prefs, off], [cart, save]]));
  assert.deepEqual(await loadData(b), [[prefs, off]]);
  assert.deepEqual(await loadData(old), []);
});

test('MBC6 flash follows the cartridge across game scopes without sharing batteries', async (t) => {
  storage(t);
  const id = '6c'.repeat(32);
  const flash = `/data/relift/cartridges/gb/${id}/mbc6.flash`;
  const battery = '/data/relift/save/cart.sav';
  const gb = { root: `relift_save_v1_gb_${id}`, legacy: false, flash: [id], flashWriters: [id] };
  const n64 = { root: key, legacy: false, flash: [id], flashWriters: [] };
  const complete = new Uint8Array(0x100101).fill(255);
  complete[0x2037] = 0x6c;
  complete[complete.length - 1] = 0;
  const sram = new Uint8Array(0x8000).fill(0x69);
  assert.equal(await saveData(battery, sram, gb), true);
  assert.equal(await saveData(flash, complete, gb), true);
  for (const pid of ['-252884992', '123']) {
    const tmp = `${flash}.${pid}-0.tmp`;
    assert.deepEqual(saveLocation(tmp, gb), { transient: true });
    assert.equal(saveLocation(tmp, n64), null);
  }
  const shared = new Map(await loadData(n64)).get(flash);
  assert.ok(shared, 'N64 scope did not see the shared MBC6 flash file');
  assert.equal(shared.length, complete.length);
  assert.equal(Buffer.compare(shared, complete), 0);
  assert.equal(new Map(await loadData(n64)).has(battery), false);
  assert.equal(await saveData(flash, new Uint8Array(complete.length), n64), false);
  const restored = new Map(await loadData(gb));
  assert.equal(restored.size, 2);
  assert.equal(Buffer.compare(restored.get(battery), sram), 0);
  assert.equal(Buffer.compare(restored.get(flash), complete), 0);
  assert.equal(new Map(await loadData({ root: key, legacy: false })).has(flash), false);
});
