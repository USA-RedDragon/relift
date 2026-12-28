import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../../../launcher/web/build.js';
import { keyMessage } from '../../../../launcher/web/events.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
const options = new TextEncoder().encode(JSON.stringify({ 'genesis.p2.device': 'keyboard' }));
const colors = [];
const caps = ['CapsLock'];
const other = ['NumLock', 'ScrollLock'];
const steps = new Map([
  [1, ['ControlLeft', true, caps]], [3, ['ControlLeft', false, caps]],
  [5, ['AltLeft', true, other]], [7, ['AltLeft', false, other]],
  [9, ['F11', true, [...caps, ...other]]], [11, ['F11', false, []]],
]);
const result = await runStream({
  module,
  files: [['.relift-mods/options.json', options]],
  nextKeys: () => colors.length < 17 ? 0 : null,
  nextEvents() {
    if (colors.length === 14) {
      const ctrl = { code: 'ControlLeft', getModifierState: key => caps.includes(key) };
      return new Uint8Array([...keyMessage(ctrl, true), ...keyMessage(ctrl, false)]);
    }
    const step = steps.get(colors.length);
    if (!step) return null;
    const [code, down, locks] = step;
    return keyMessage({ code, getModifierState: key => locks.includes(key) }, down);
  },
  onFrame(rgb) {
    colors.push([...rgb.slice((100 * 320 + 100) * 3, (100 * 320 + 100) * 3 + 3)]);
  },
});
assert.equal(result.code, 0, result.stderr);
assert.equal(colors.length, 17);
assert.deepEqual([2, 4, 6, 8, 10, 12].map(i => colors[i]), [
  [255, 0, 0], [0, 255, 0], [0, 0, 255], [255, 255, 255], [255, 255, 0], [255, 0, 255],
], 'Saturn keyboard report verifies each scan code, make/break and lock nibble');
assert.deepEqual(colors[16], [0, 255, 0], 'same-drain Ctrl make reaches the guest before its break');
