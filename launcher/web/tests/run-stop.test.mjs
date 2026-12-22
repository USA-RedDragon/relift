import assert from 'node:assert/strict';
import test from 'node:test';

globalThis.window = globalThis;
globalThis.document = { baseURI: new URL('../', import.meta.url).href, getElementById: () => null };
globalThis.location = new URL(document.baseURI);
globalThis.addEventListener = () => {};
globalThis.Worker = class {
  terminations = 0;
  postMessage(message) { this.message = message; }
  terminate() { this.terminations++; }
  report(data) { this.onmessage({ data }); }
};
const { relift_run, relift_run_stop } = await import('../bridge.js');
const start = () => relift_run(Uint8Array.of(1), []);

test('a restart cannot load stale saves; stopping a queued run does not bypass the drain', async (t) => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const other = await import('../bridge.js?snippet');
  const old = start();
  assert.ok(old.worker.message);
  relift_run_stop(old);
  Atomics.store(old.ctl, 3, 1);
  const skipped = start();
  assert.equal(skipped.worker.message, undefined);
  relift_run_stop(skipped);
  const next = other.relift_run(Uint8Array.of(2), []);
  t.mock.timers.tick(2000);
  assert.equal(next.worker.message, undefined);
  old.worker.report({ exit: 0 });
  assert.equal(skipped.worker.message, undefined);
  assert.equal(skipped.worker.terminations, 1);
  assert.deepEqual(next.worker.message.bytes, Uint8Array.of(2));
  assert.equal(RELIFT_BRIDGE.run, next);
  relift_run_stop(next);
  t.mock.timers.tick(1000);
  assert.equal(next.worker.terminations, 1, 'a hung guest is still forcibly stopped');
});

test('a terminal error after saving cancels the fallback and starts the replacement', (t) => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const error = t.mock.method(console, 'error', () => {});
  const old = start();
  Atomics.store(old.ctl, 3, 1);
  relift_run_stop(old);
  const replacement = start();
  old.worker.report({ error: 'guest trap' });
  assert.ok(replacement.worker.message);
  assert.equal(error.mock.callCount(), 1);
  t.mock.timers.runAll();
  assert.equal(old.worker.terminations, 1);
  assert.equal(replacement.worker.terminations, 0);
  replacement.worker.report({ exit: 0 });
  relift_run_stop(replacement);
});

test('storage that never settles has a bounded fallback with a data-loss warning', (t) => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const warn = t.mock.method(console, 'warn', () => {});
  const run = start();
  relift_run_stop(run);
  Atomics.store(run.ctl, 3, 1);
  t.mock.timers.tick(1000);
  assert.equal(run.worker.terminations, 0);
  t.mock.timers.tick(30_000);
  assert.equal(run.worker.terminations, 1);
  assert.match(warn.mock.calls[0].arguments[0], /may be lost/);
});

test('a worker crash during a drain releases the waiting restart immediately', (t) => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const old = start();
  relift_run_stop(old);
  Atomics.store(old.ctl, 3, 1);
  const next = start();
  old.worker.onerror?.({ message: 'worker crashed' });
  assert.equal(old.worker.terminations, 1);
  assert.ok(next.worker.message);
  old.worker.report({ exit: 0 });
  t.mock.timers.runAll();
  assert.equal(old.worker.terminations, 1);
  assert.equal(next.worker.terminations, 0);
  next.worker.report({ exit: 0 });
  relift_run_stop(next);
});

test('stop detaches immediately but waits for the save queue and accepts exit code zero', (t) => {
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const run = start();
  relift_run_stop(run);
  assert.equal(RELIFT_BRIDGE.run, null);
  assert.equal(Atomics.load(run.ctl, 2), 1);
  Atomics.store(run.ctl, 3, 1); // Worker has left the guest and is draining OPFS writes.
  t.mock.timers.tick(5000);
  assert.equal(run.worker.terminations, 0);
  run.worker.report({ exit: 0 });
  assert.equal(run.worker.terminations, 1);
  relift_run_stop(run);
  t.mock.timers.runAll();
  assert.equal(run.worker.terminations, 1);
});
