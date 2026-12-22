import test from 'node:test';
import assert from 'node:assert/strict';

Object.defineProperties(globalThis, {
  window: { value: globalThis, configurable: true },
  document: { value: { baseURI: new URL('../', import.meta.url).href }, configurable: true },
  location: { value: { search: '' }, configurable: true },
  addEventListener: { value: () => {}, configurable: true },
  Worker: { value: class { postMessage() {} terminate() {} }, configurable: true },
});
const { relift_run, relift_run_frame, relift_run_overlay, relift_run_start_error } = await import('../bridge.js');

test('a destination collision finishes the worker and exposes its reason to the launcher', () => {
  const run = relift_run(new Uint8Array(), []);
  run.worker.onmessage({ data: { playBlocked: 'Save in use' } });
  assert.equal(run.finished, true);
  assert.equal(relift_run_start_error(run), 'Save in use');
});

test('a browser paint consumes only the newest raster, not earlier frames or overlays', () => {
  const run = relift_run(new Uint8Array(), []);
  const deliver = (data) => run.worker.onmessage({ data });
  const video = (n) => ({ w: 1, h: 1, video: Uint8Array.of(n, 0, 255).buffer });
  deliver(video(1));
  const overlay1 = { rgba: Uint8Array.of(1, 2, 3, 4) };
  const overlay2 = { rgba: Uint8Array.of(5, 6, 7, 8) };
  deliver({ overlay: overlay1 });
  deliver(video(2));
  deliver({ overlay: overlay2 });
  const newest = video(3);
  deliver(newest);
  const frame = relift_run_frame(run);
  assert.deepEqual([frame.w, frame.h, ...frame.rgb], [1, 1, 3, 0, 255]);
  assert.equal(frame.rgb.buffer, newest.video);
  assert.equal(relift_run_frame(run), undefined);
  assert.equal(relift_run_overlay(run), overlay1);
  assert.equal(relift_run_overlay(run), overlay2);
  assert.equal(relift_run_overlay(run), undefined);
  deliver(video(4));
  assert.deepEqual([...relift_run_frame(run).rgb], [4, 0, 255]);
});
