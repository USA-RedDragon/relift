import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../../../launcher/web/build.js';
import { encode } from '../../../../launcher/web/events.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
const font = await readFile(new URL('../../../assets/settings/0.ttf', import.meta.url));
const events = [encode(1, 960, 600, 0), encode(5, 1, 1, 0), encode(5, 1, 0, 0)];
let polls = 0, menu = false, pixel;
const result = await runStream({
  module,
  assets: [['/assets/fonts/0.ttf', font]],
  nextKeys: () => ++polls < 20 ? 0 : null,
  nextEvents: () => pixel?.[2] === 255 && events.length ? Buffer.concat(events.splice(0)) : null,
  onFrame(bytes) {
    pixel = [...bytes.subarray(0, 3)];
  },
  onOverlay(bytes) { menu ||= bytes.length > 12; },
});
assert.equal(result.code, 0);
assert.deepEqual(pixel, [0, 0, 255], 'the authored cartridge sees both default pads before menu input');
assert.ok(menu, 'the lifted Genesis browser guest opens the real settings overlay');
