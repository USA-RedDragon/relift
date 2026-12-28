import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../../../launcher/web/build.js';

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
