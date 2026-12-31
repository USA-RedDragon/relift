import assert from 'node:assert/strict';
import { once } from 'node:events';
import test from 'node:test';
import { isMainThread, Worker, workerData, parentPort } from 'node:worker_threads';

const frames = 1000;
const gb = 1000 * 70224 / 4194304;
const ds = 1000 * 4260 * 263 / 67027964;

if (isMainThread) {
  for (const [name, period] of [['DS', ds], ['GB', gb], ['legacy', undefined], ['zero', 0], ['negative', -1], ['NaN', NaN], ['infinite', Infinity], ['unusable export', 'trap']]) {
    test(`live worker pacing: ${name}`, async () => {
      const worker = new Worker(new URL(import.meta.url), { workerData: { period } });
      const [{ result, now, waits }] = await once(worker, 'message');
      assert.deepEqual(result, { exit: 0 });
      assert.equal(waits, frames, 'one wait per split input request');
      const drift = now - frames * (name === 'DS' ? ds : gb);
      assert.ok(Math.abs(drift) < 1e-6, `${drift} ms drift over ${frames} frames`);
    });
  }
  test('live worker honors fractional clock ratios without rounding', async () => {
    const worker = new Worker(new URL(import.meta.url), { workerData: { ratio: true } });
    const [{ result, now, waits }] = await once(worker, 'message');
    assert.deepEqual(result, { exit: 0 });
    assert.equal(waits, frames);
    assert.ok(Math.abs(now - frames * 78720 / 4000) < 1e-6, `${now} ms`);
  });
  test('live worker honors PAL timing and sends one last F before EOF', async () => {
    const worker = new Worker(new URL(import.meta.url), { workerData: { period: 1000 / 60, pal: true } });
    const [{ result, now, waits }] = await once(worker, 'message');
    assert.deepEqual(result, { exit: 0 });
    assert.equal(waits, frames);
    assert.equal(now, frames * 20);
  });
} else {
  // Run the actual worker and WASI host with a deterministic clock and a tiny guest.
  let now = 0, waits = 0;
  performance.now = () => now;
  Atomics.wait = (_words, _index, _value, timeout) => {
    assert.ok(++waits <= frames, 'unexpected extra wait');
    now += timeout;
    return 'timed-out';
  };
  globalThis.self = { location: { href: import.meta.url } };
  globalThis.fetch = async () => ({ ok: false });
  const emptyDir = { async getDirectoryHandle() { return this; }, async *entries() {} };
  Object.defineProperty(navigator, 'storage', { configurable: true, value: { getDirectory: async () => emptyDir } });
  globalThis.onmessage = null;
  globalThis.postMessage = (result) => parentPort.postMessage({ result, now, waits });
  const sab = new SharedArrayBuffer(16), ctl = new Int32Array(sab);
  ctl[1] = 0x1234;
  WebAssembly.instantiate = async (_module, { wasi_snapshot_preview1: wasi }) => {
    const memory = new WebAssembly.Memory({ initial: 1 });
    const view = new DataView(memory.buffer);
    const exports = { memory, _start() {
      new Uint8Array(memory.buffer).set(new TextEncoder().encode('in'));
      assert.equal(wasi.path_open(3, 0, 0, 2, 0, 0n, 0n, 0, 4), 0);
      const fd = view.getUint32(4, true);
      view.setUint32(8, 32, true);
      if (workerData.pal || workerData.ratio) {
        const bytes = new Uint8Array(memory.buffer);
        bytes.set([111, 117, 116]);
        assert.equal(wasi.path_open(3, 0, 0, 3, 0, 0n, 0n, 0, 4), 0);
        bytes.set([84, 0, 0, 0, 4, 0, 0, 0, 50, 0, 0, 0], 32);
        if (workerData.ratio) {
          view.setUint32(36, 8, true);
          view.setUint32(40, 4000000, true);
          view.setUint32(44, 78720, true);
        }
        view.setUint32(12, workerData.ratio ? 16 : 12, true);
        assert.equal(wasi.fd_write(view.getUint32(4, true), 8, 1, 16), 0);
      }
      for (let i = 0; i < frames; i++) {
        for (const size of [8, 4]) {
          view.setUint32(12, size, true);
          assert.equal(wasi.fd_read(fd, 8, 1, 16), 0);
          assert.equal(view.getUint32(16, true), size);
          assert.equal(view.getUint32(32, true), size === 8 ? 75 : 0x1234);
        }
      }
      if (workerData.pal) {
        Atomics.store(ctl, 2, 1);
        view.setUint32(12, 8, true);
        assert.equal(wasi.fd_read(fd, 8, 1, 16), 0);
        assert.equal(view.getUint32(16, true), 8);
        assert.equal(view.getUint32(32, true), 70);
        assert.equal(view.getUint32(36, true), 0);
        assert.equal(wasi.fd_read(fd, 8, 1, 16), 0);
        assert.equal(view.getUint32(16, true), 0);
      }
    } };
    if (workerData.pal) exports.relift_save_flush = () => {};
    if (workerData.period !== undefined) exports.relift_frame_ms = () => {
      if (workerData.period === 'trap') throw new WebAssembly.RuntimeError('unreachable');
      return workerData.period;
    };
    return { exports };
  };
  await import('../run-worker.js');
  const bytes = Uint8Array.of(0, 97, 115, 109, 1, 0, 0, 0); // empty Wasm module
  await onmessage({ data: { bytes, sab } });
}
