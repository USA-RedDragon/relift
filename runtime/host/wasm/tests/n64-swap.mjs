// Run a lifted 64DD cartridge on the launcher's own run loop (runStream) and swap disks while it runs:
// node runtime/host/wasm/tests/n64-swap.mjs program.wasm disk1.n64dd disk2.n64dd
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../../../launcher/web/build.js';

const [wasm, ...paths] = process.argv.slice(2);
const module = await WebAssembly.compile(await readFile(wasm));
const FRAMES = 900, SWAP_AT = 400;

async function lazy(path) {
  const bytes = new Uint8Array(await readFile(path));
  const sha = createHash('sha256').update(bytes).digest('hex');
  const log = { reads: 0, covered: new Set(), closed: 0 };
  const source = {
    size: bytes.length, log,
    read(offset, length) {
      const n = Math.max(0, Math.min(length, bytes.length - offset));
      log.reads++;
      for (let at = offset; at < offset + n; at += 4096) log.covered.add(Math.floor(at / 4096));
      return bytes.subarray(offset, offset + n);
    },
    close() { log.closed++; },
  };
  return { sha, source, path: `/data/relift/disk/${sha}.n64dd` };
}

const disks = await Promise.all(paths.map(lazy));

async function play(swapTo) {
  let frames = 0, shown = 0, swap, atSwap = [];
  const errors = [];
  const code = await runStream({
    module,
    data: disks.map(d => [d.path, d.source]),
    onExports: (exports) => { swap = exports.relift_swap_disk; },
    nextKeys: () => {
      frames++;
      if (swapTo && frames === SWAP_AT) {
        assert.equal(typeof swap, 'function', 'the program exports relift_swap_disk');
        atSwap = disks.map(d => d.source.log.reads);
        swap(swapTo);
      }
      return frames > FRAMES ? null : 0;
    },
    onFrame: () => { shown++; },
  });
  return { code, frames, shown, atSwap, reads: disks.map(d => d.source.log.reads), errors };
}

const first = await play(0);
assert.equal(first.code.code ?? first.code, 0, 'a run with no swap exits cleanly: ' + JSON.stringify(first.code));
assert.ok(first.reads[0] > 0, 'disk 1 is read');
assert.equal(first.reads[1], 0, 'disk 2 is never read without a swap');
assert.ok(first.frames > SWAP_AT, `frames run: ${first.frames}`);

for (const d of disks) d.source.log.reads = 0;
const swapped = await play(2);
assert.equal(swapped.code.code ?? swapped.code, 0, 'a run with a swap exits cleanly: ' + JSON.stringify(swapped.code));
assert.equal(swapped.atSwap[1], 0, 'disk 2 is not read before the swap');
assert.ok(swapped.reads[1] > 0, 'disk 2 is read after the swap');
assert.ok(swapped.frames > SWAP_AT, `frames run: ${swapped.frames}`);
console.log(`no swap: ${first.frames} frames, ${first.shown} shown, reads ${first.reads}; swap to disk 2 at frame ${SWAP_AT}: ${swapped.frames} frames, ${swapped.shown} shown, reads ${swapped.reads}`);
