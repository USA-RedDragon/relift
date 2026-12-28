import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../../../launcher/web/build.js';
import { padRumble } from '../../../../launcher/web/pads.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
let frames = 0, final;
const transitions = [];
const result = await runStream({
  module,
  nextKeys: () => frames < 4 ? 0 : null,
  onFrame: (rgb, width, height) => {
    assert.deepEqual([width, height], [160, 144]);
    ++frames;
    final = rgb;
  },
  onRumble: (player, low, high) => transitions.push([player, low, high]),
});
assert.equal(result.code, 0, result.stderr);
assert.equal(frames, 4);
assert.ok(final[0] < final[15], 'the lifted SRAM bank checks must select the striped success frame');
assert.deepEqual(transitions, [[0, 255, 0], [0, 0, 0]], 'lifted rumble must send distinct on and off packets');

const effects = [];
const supported = { connected: true, index: 0, vibrationActuator: {
  playEffect: (effect, options) => { effects.push([effect, options.strongMagnitude, options.weakMagnitude]); },
} };
let pad = supported;
const motor = padRumble(() => pad);
for (const [player, low, high] of transitions) {
  assert.equal(player, 0);
  assert.equal(motor.set(low, high), 'accepted');
}
assert.deepEqual(effects, [['dual-rumble', 1, 0], ['dual-rumble', 0, 0]]);
pad = { connected: true, index: 1 };
assert.equal(motor.set(255, 0), 'no device');
pad = undefined;
assert.equal(motor.set(255, 0), 'no device');
assert.equal(effects.length, 2);
const view = await readFile(new URL('../index.html', import.meta.url), 'utf8');
assert.ok(view.includes(padRumble.toString()), 'standalone viewer must use the same motor helper');
console.log('GB WASI: bank isolation, rumble on/off, and no-device arms pass');
