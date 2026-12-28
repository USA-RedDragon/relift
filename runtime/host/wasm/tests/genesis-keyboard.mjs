import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../../../launcher/web/build.js';
import { keyMessage } from '../../../../launcher/web/events.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
const options = new TextEncoder().encode(JSON.stringify({ 'genesis.p2.device': 'keyboard' }));
const colors = [];
const steps = new Map([
  [1, ['ShiftLeft', true]], [3, ['KeyA', true]], [5, ['KeyA', false]], [7, ['ShiftLeft', false]],
]);
const result = await runStream({
  module,
  files: [['.relift-mods/options.json', options]],
  nextKeys: () => colors.length < 10 ? 0 : null,
  nextEvents() {
    const step = steps.get(colors.length);
    if (!step) return null;
    const [code, down] = step;
    return keyMessage({ code, shiftKey: code === 'KeyA' || down }, down);
  },
  onFrame(rgb) {
    colors.push([...rgb.slice((100 * 320 + 100) * 3, (100 * 320 + 100) * 3 + 3)]);
  },
});
assert.equal(result.code, 0, result.stderr);
assert.equal(colors.length, 10);
assert.deepEqual([colors[2], colors[4], colors[6], colors[8]], [
  [255, 0, 0], [0, 255, 0], [0, 0, 255], [255, 255, 255],
], 'lifted guest colors for Shift make, A make, A break, and Shift break');
