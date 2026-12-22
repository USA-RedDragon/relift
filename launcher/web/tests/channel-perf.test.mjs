// Compile runtime/host/wasm/tests/channel_fixture.c with -DCHANNEL_FRAMES=2000.
// RELIFT_CHANNEL_WASM=<fixture.wasm> node --test tests/channel-perf.test.mjs
// RELIFT_CHANNEL_BASE_WEB=<unchanged web dir> enables alternating Worker timings.
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { Worker, isMainThread, parentPort, workerData } from 'node:worker_threads';
import { pathToFileURL } from 'node:url';
import { resolve } from 'node:path';
import { runWasi, Tree } from '../wasi-host.js';
import { runStream } from '../build.js';
const fixture = process.env.RELIFT_CHANNEL_WASM;
const baseline = process.env.RELIFT_CHANNEL_BASE_WEB;
const frames = 2000;
const rgb = new Uint8Array(240 * 160 * 3), pcm = new Int16Array(1096);
for (let i = 0; i < rgb.length; i++) rgb[i] = i * 37 + 11;
for (let i = 0; i < pcm.length; i++) pcm[i] = i * 97;

async function stream(module, host, exact) {
  let keys = 0, videos = 0, audios = 0;
  const start = performance.now(), cpu = process.cpuUsage();
  const result = await host({module, nextKeys: () => ((keys++) ^ 0x12345678) >>> 0,
    onFrame(b, w, h) {
      if (exact) {assert.equal(w, 240); assert.equal(h, 160); assert.deepEqual(b, rgb);}
      videos++;
    },
    onAudio(a) {
      if (exact) {assert.equal(a.rate, 32768); assert.equal(a.channels, 2); assert.deepEqual(a.samples, pcm);}
      audios++;
    },
  });
  const ms = performance.now() - start, c = process.cpuUsage(cpu);
  assert.equal(result.code, 0);
  assert.deepEqual([keys, videos, audios], [frames, frames, frames]);
  return {ms, cpu_ms: (c.user + c.system) / 1000};
}

if (isMainThread) {
  test('writev opt-in is synchronous, exact and takes precedence over legacy write', {skip: !fixture && 'set RELIFT_CHANNEL_WASM'}, async () => {
    const module = await WebAssembly.compile(await readFile(fixture));
    const tree = new Tree(); tree.mkdir('/relift');
    const input = new Uint8Array(frames * 12), v = new DataView(input.buffer);
    for (let i = 0; i < frames; i++) {
      input[i * 12] = 75; v.setUint32(i * 12 + 4, 4, true);
      v.setUint32(i * 12 + 8, (i ^ 0x12345678) >>> 0, true);
    }
    let at = 0, calls = 0, bytes = 0;
    const r = await runWasi({module, args: ['fixture'], tree, preopens: {'/relift': '/relift'}, devices: {
      '/relift/in': {read(n) {const b = input.subarray(at, at + n); at += b.length; return b;}},
      '/relift/out': {
        write() {assert.fail('writev should take precedence');},
        writev(views) {calls++; for (const b of views) {assert.ok(b instanceof Uint8Array); bytes += b.length;}},
      },
    }});
    assert.equal(r.code, 0); assert.equal(calls, frames * 2); assert.equal(bytes, frames * 117420);
    await stream(module, runStream, true);
  });

  test('production two-vector video is copied only into the delivered buffer', {skip: !fixture && 'set RELIFT_CHANNEL_WASM'}, async () => {
    const module = await WebAssembly.compile(await readFile(fixture));
    let keys = 0, delivered = 0, stagingBytes = 0, retained;
    const set = Uint8Array.prototype.set;
    // The real C producer supplies an RGB-only second vector. Count full-frame
    // copies to staging arrays, separately from its final owned callback buffer.
    Uint8Array.prototype.set = function (bytes, ...args) {
      if (bytes.length === rgb.length && this.length > rgb.length) stagingBytes += bytes.length;
      return set.call(this, bytes, ...args);
    };
    try {
      const r = await runStream({module, nextKeys: () => ((keys++) ^ 0x12345678) >>> 0,
        onFrame(bytes, w, h) {
          assert.equal(bytes.byteOffset, 0);
          assert.equal(bytes.buffer.byteLength, rgb.length);
          assert.deepEqual([w, h], [240, 160]);
          if (delivered++ === 0) retained = bytes;
          else if (delivered === 2 || delivered === frames) {
            const transfer = structuredClone(bytes, {transfer: [bytes.buffer]});
            assert.equal(bytes.byteLength, 0);
            assert.deepEqual(transfer, rgb);
          }
        },
      });
      assert.equal(r.code, 0);
    } finally {
      Uint8Array.prototype.set = set;
    }
    assert.equal(delivered, frames);
    assert.deepEqual(retained, rgb); // First frame survives guest memory.grow halfway through.
    assert.equal(stagingBytes, 0, 'complete video must not be copied through a joined staging packet');
  });

  test('2000-frame alternating production stream in an isolated Node Worker', {skip: !(fixture && baseline) && 'set RELIFT_CHANNEL_WASM and RELIFT_CHANNEL_BASE_WEB'}, async (t) => {
    const rows = await new Promise((resolveResult, reject) => {
      const worker = new Worker(new URL(import.meta.url), {workerData: {fixture, baseline}});
      worker.once('message', resolveResult); worker.once('error', reject);
      worker.once('exit', code => {if (code) reject(new Error('worker exit ' + code));});
    });
    const median = a => {a.sort((x, y) => x - y); return a[Math.floor(a.length / 2)];};
    const result = [0, 1].map(index => Object.fromEntries(['ms', 'cpu_ms'].map(k => [k, median(rows.filter(r => r.index === index && r.rep >= 3).map(r => r[k]))])));
    t.diagnostic(JSON.stringify({baseline: result[0], proposed: result[1], rows}));
    // Timings are reported, not a flaky host-load-dependent CI assertion.
  });
} else {
  const old = await import(pathToFileURL(resolve(workerData.baseline, 'build.js')));
  const module = await WebAssembly.compile(await readFile(workerData.fixture));
  const hosts = [old.runStream, runStream], rows = [];
  for (let rep = 0; rep < 24; rep++) {
    for (const index of (rep % 2 ? [1, 0] : [0, 1])) rows.push({rep, index, ...await stream(module, hosts[index], rep === 0)});
  }
  parentPort.postMessage(rows);
}
