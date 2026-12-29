// Run the synthetic two-CPU cartridge from relift/tests/e2e_nds.rs on JSPI Node:
// node runtime/host/wasm/tests/nds.mjs program.wasm
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runWasi, Tree } from '../../../../launcher/web/wasi-host.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
const refused = await runWasi({
  module, args: ['nds', '--wifi-local', '45001:45002'], tree: new Tree(), env: {},
  preopens: { '/relift': '/relift' },
});
assert.equal(refused.code, 2, refused.stderr);
assert.match(refused.stderr, /--wifi-local is supported only by the Linux desktop runner\./);
console.log('WIFI WASI OPTION REFUSAL OK');
async function run(env, size) {
  const tree = new Tree();
  const key = [75, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0];
  tree.write('/relift/in', Uint8Array.from([...key, ...key, ...key]));
  const result = await runWasi({
    module, args: ['nds', '--save', '/relift/backup.sav'], tree, env, preopens: { '/relift': '/relift' },
  });
  assert.equal(result.code, 0, result.stderr);
  assert.match(result.stderr, /turned the console off at tick [1-9]\d*/);
  const backup = tree.read('/relift/backup.sav');
  assert.equal(backup.length, size);
  return { tree, result, backup };
}
await run({ RELIFT_SAVE_TYPE: 'auto' }, 131072);
const { tree, result, backup } = await run({}, 8192);
assert.deepEqual([...backup.slice(0x1234, 0x1236)], [0xA5, 0x5A]);
const out = Buffer.from(tree.read('/relift/out'));
let frames = 0, samples = 0;
for (let i = 0; i < out.length;) {
  const length = out.readUInt32LE(i + 4);
  assert.ok(i + 8 + length <= out.length);
  if (out[i] === 86) {
    assert.equal(out.readUInt16LE(i + 8), 256);
    assert.equal(out.readUInt16LE(i + 10), 384);
    assert.equal(length, 4 + 256 * 384 * 3);
    frames++;
  } else {
    assert.equal(out[i], 65); // A: stereo PCM, signed 16-bit.
    assert.equal(out.readUInt32LE(i + 8), 32728);
    assert.equal(out.readUInt16LE(i + 12), 2);
    assert.ok(length > 8 && (length - 8) % 4 === 0);
    samples += (length - 8) / 4;
  }
  i += 8 + length;
}
assert.equal(frames, 1);
// The fixture requests these peeks in relift.toml: IPC answer, running timer, done mark.
assert.match(result.stdout, /peek 0x02100000 = 0x000001ab/);
assert.match(result.stdout, /peek 0x02100004 = 0x00000001/);
assert.match(result.stdout, /peek 0x02100008 = 0x0000c0de/);
assert.ok(samples > 0);
console.log(result.stdout.trim());
console.log(`${frames} frame, ${samples} stereo samples; ${result.stderr.trim()}`);
