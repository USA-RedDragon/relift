import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../../../launcher/web/build.js';

const [wasm, ...paths] = process.argv.slice(2);
const module = await WebAssembly.compile(await readFile(wasm));
const FRAMES = 900;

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

async function play(enabled) {
  for (const d of disks) d.source.log.reads = 0;
  let ticks = 0;
  const result = await runStream({
    module,
    files: enabled ? [] : [['.relift-mods/options.json', new TextEncoder().encode('{"mod.selectdisk":false}')]],
    data: disks.map(d => [d.path, d.source]),
    nextKeys: () => ++ticks > FRAMES ? null : 0,
    onFrame: () => {},
  });
  assert.equal(result.code, 0);
  assert.equal(ticks, FRAMES + 1);
  const reads = disks.map(d => d.source.log.reads);
  console.log(`WASM hook=${enabled}: reads ${reads}`);
  assert.ok(reads[0] > 0);
  assert.equal(reads[1] > 0, enabled);
}
await play(false);
await play(true);
