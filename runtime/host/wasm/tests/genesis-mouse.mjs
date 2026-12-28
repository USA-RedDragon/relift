import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../../../launcher/web/build.js';
import { encode } from '../../../../launcher/web/events.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
const topology = process.argv[3];
const options = { 'genesis.p1.device': 'mouse' };
if (topology === 'tap') {
  Object.assign(options, { 'genesis.p1.device': 'sega-tap', 'genesis.p1.slot1': 'pad3',
    'genesis.p1.slot2': 'none', 'genesis.p1.slot3': 'mouse2', 'genesis.p1.slot4': 'none' });
}
const motion = new Map([
  [1, [[0, 5, -7], [0, 18, -4]]], [3, [[1, 0, 0]]], [4, [[0, 0, 0]]],
  [5, [[0, -35, 17]]], [6, [[1, 0, 0]]], [7, [[0, 0, 0]]], [8, [[0, 6, 9]]],
  [9, [[2, 0, 0]]], [10, [[0, 0, 0]]], [11, [[2, 0, 0]]], [12, [[0, 0, 0]]],
  [13, [[4, 0, 0]]], [14, [[0, 0, 0]]],
  [15, [[1, 0, 0], [0, 0, 0]]],
  [20, [[0, -130, -120]]], [22, [[0, 180, 175]]],
  [24, [[0, 180, 175]]], [26, [[0, -3, -4]]],
  [60, [[1, 0, 0]]], [61, [[0, 0, 0]]],
  [64, [[1, 0, 0]]], [65, [[0, 0, 0]]],
]);
let frame = 0;
let memory;
const result = await runStream({
  module,
  files: [['.relift-mods/options.json', new TextEncoder().encode(JSON.stringify(options))]],
  onExports(exports) { memory = exports.memory; },
  nextKeys: () => frame < 70 ? 0 : null,
  nextEvents: () => Buffer.concat((motion.get(frame) ?? []).map(args => encode(12, ...args))),
  onFrame() { ++frame; },
});
assert.equal(result.code, 0);
assert.equal(frame, 70);
const wasm = Buffer.from(memory.buffer);
const tag = Buffer.from('726c6d738ba719c6d0f32e456b9144c0', 'hex');
const locations = [];
for (let at = wasm.indexOf(tag); at !== -1; at = wasm.indexOf(tag, at + tag.length)) {
  if (at >= 0x180 && wasm.readUInt16BE(at - 0x180) === 0x4d53) locations.push(at - 0x180);
}
assert.ok(locations.length, 'lifted guest RAM tag and initialization marker are missing');
const at = locations.reduce((best, current) => wasm.readUInt16BE(current + 2) > wasm.readUInt16BE(best + 2) ? current : best);
assert.ok(wasm.readUInt16BE(at + 2) >= 68, 'the guest did not poll through enough frames');
const words = (offset, count) => Array.from({ length: count }, (_, i) => wasm.readUInt16BE(at + offset + i * 2));
assert.equal(words(4, 1)[0], 0, 'the guest saw malformed mouse packets');
assert.deepEqual(words(0x40, 6), [143, 77, 108, 94, 114, 103], 'unclipped motion');
assert.deepEqual(words(0x4c, 8), [0, 0, 180, 175, 319, 223, 316, 219], 'guest cursor clips both bounds and moves away');
assert.deepEqual(words(6, 5), [316, 219, topology === 'tap' ? 3 : 7, 0, 7],
  'cursor, seen and held buttons, and number of motion packets');
assert.deepEqual(words(0x92, 6), [316, 219, 1, 316, 219, 2], 'expired click is single; next quick click doubles');
assert.deepEqual(words(0x10, 4), [5, 2, 5, 2], 'a press and release queued in one drain both reach the cartridge');
assert.deepEqual(words(0x1a, 4), [2, 5, 2, 1]);
assert.deepEqual(words(0x80, 9), [143, 77, 1, 108, 94, 2, 114, 103, 1]);
assert.deepEqual(words(0xc0, 6), [114, 103, 1, 114, 103, 2]);
console.log(`Genesis WASI mouse ${topology}: all guest motion and click records match`);
