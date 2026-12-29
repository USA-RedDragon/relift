import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { readFile } from 'node:fs/promises';
import { runStream } from '../build.js';
import { dataScope, saveLocation } from '../data.js';

const [wasm, rom] = await Promise.all(process.argv.slice(2).map(path => readFile(path)));
const digest = createHash('sha256').update(rom).digest('hex');
const module = await WebAssembly.compile(wasm);
const scope = { ...await dataScope(module, wasm), flash: [digest], flashWriters: [digest] };
assert.equal(scope.root, `relift_save_v1_gb_${digest}`);
assert.ok(WebAssembly.Module.exports(module).some(({ name }) => name === `relift_mbc6_flash_${digest}`));
const flash = `/data/relift/cartridges/gb/${digest}/mbc6.flash`;
const battery = '/data/relift/save/cart.sav';
const token = `/work/.relift-flash-writers/${digest}`;
const sram = new Uint8Array(0x8000).fill(0x69);
const stored = new Map([[battery, sram]]);
const writes = [];
async function session(writable) {
  const data = [...stored];
  if (writable) data.push([token, new Uint8Array()]);
  let frames = 0;
  let pixel;
  const { code } = await runStream({ module, data, durableData: true,
    nextKeys: () => frames < 4 ? 0 : null,
    onFrame(rgb, w, h) {
      assert.equal(w, 160);
      assert.equal(h, 144);
      pixel = rgb.slice(0, 3);
      frames++;
    },
    onData(path, bytes) {
      const location = saveLocation(path, scope);
      if (!location) return false;
      if (location.transient) return true;
      writes.push(path);
      if (!bytes) stored.delete(path);
      else stored.set(path, bytes.slice());
      return true;
    },
  });
  assert.equal(code, 0);
  assert.equal(frames, 4);
  return pixel;
}
const unavailable = await session(false);
assert.equal(writes.length, 0);
const programmed = await session(true);
assert.deepEqual(programmed, unavailable);
assert.deepEqual(writes, [flash]);
const payload = stored.get(flash);
assert.equal(payload.length, 0x100101);
assert.equal(payload[0x2036], 0xff);
assert.equal(payload[0x2037], 0x6c);
assert.equal(payload[payload.length - 1], 0);
const restored = await session(true);
assert.notDeepEqual(restored, programmed);
assert.deepEqual(writes, [flash]);
assert.equal(Buffer.compare(stored.get(battery), sram), 0);
console.log(`MBC6 WASI: digest=${digest}; four-frame sessions; in-memory-only, atomic flash publish, reload, unchanged battery`);
