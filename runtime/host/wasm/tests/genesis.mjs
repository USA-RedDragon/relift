import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../../../launcher/web/build.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
assert.ok(WebAssembly.Module.imports(module).some((i) => i.module === 'relift_fiber'));
assert.ok(WebAssembly.Module.exports(module).some((e) => /^relift_save_v1_genesis_[0-9a-f]{64}$/.test(e.name)));
let frames = 0, samples = 0;
const result = await runStream({
  module,
  nextKeys: () => frames < 3 ? 0 : null,
  onFrame(rgb, width, height) {
    assert.equal(width, 320);
    assert.equal(height, 224);
    if (++frames === 3) assert.deepEqual(Buffer.from(rgb), Buffer.alloc(width * height * 3, Buffer.from([255, 0, 0])));
  },
  onAudio(packet) {
    assert.equal(packet.rate, 48000);
    assert.equal(packet.channels, 2);
    samples += packet.samples.length / 2;
  },
});
assert.equal(result.code, 0, result.stderr);
assert.equal(frames, 3);
assert.ok(samples > 0);
console.log(`Genesis JSPI: ${frames} frames, ${samples} stereo samples`);