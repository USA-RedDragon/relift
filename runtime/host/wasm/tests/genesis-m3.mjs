import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../../../launcher/web/build.js';
import { encode, KIND, keyMessage } from '../../../../launcher/web/events.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
const transport = process.argv[3];
assert.ok(['keyboard', 'events'].includes(transport));
const colors = [];
const result = await runStream({
  module,
  nextKeys() {
    if (colors.length >= 7) return null;
    return 0;
  },
  nextEvents() {
    if (![2, 4].includes(colors.length)) return null;
    const down = Number(colors.length === 2);
    const b = transport === 'keyboard' ? keyMessage({code: 'KeyX'}, down) : encode(KIND.pad, 0, down);
    const a = transport === 'keyboard' ? keyMessage({code: 'KeyZ'}, down) : encode(KIND.pad, 2, down);
    const p2 = encode(KIND.secondaryPad, down ? (1 << 17) | (1 << 1) | (1 << 9) : 0);
    return new Uint8Array([...b, ...a, ...p2]);
  },
  onFrame(rgb) {
    assert.equal(rgb.length, 256 * 192 * 3);
    const offset = (100 * 256 + 100) * 3;
    colors.push([...rgb.slice(offset, offset + 3)]);
  },
});
assert.equal(result.code, 0, result.stderr);
const red = colors.findIndex(color => color.join() === '255,0,0');
assert.ok(red > 0, `${transport}: no independent two-pad match in ${JSON.stringify(colors)}`);
assert.deepEqual(colors[red - 1], [0, 0, 0]);
assert.ok(colors.slice(red + 1).some(color => color.join() === '0,0,0'), `${transport}: no two-pad release in ${JSON.stringify(colors)}`);
