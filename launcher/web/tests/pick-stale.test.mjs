import assert from 'node:assert/strict';
import test from 'node:test';

globalThis.window = globalThis;
globalThis.document = { baseURI: new URL('../', import.meta.url).href };
globalThis.location = new URL(document.baseURI);
globalThis.addEventListener = () => {};
const { relift_pick_read: read } = await import('../bridge.js');

test('a missing slice reply releases a displaced pick but not a slow sibling', async t => {
  t.mock.timers.enable({ apis: ['setInterval', 'setTimeout'] });
  const workers = [], writes = [];
  globalThis.Worker = class extends EventTarget {
    ids = [];
    terminated = 0;
    constructor() { super(); workers.push(this); }
    postMessage({ id }) { this.ids.push(id); }
    terminate() { this.terminated++; }
    reply(id) { this.onmessage({ data: { id, bytes: Uint8Array.of(id).buffer } }); }
  };
  t.after(() => { delete globalThis.Worker; });
  const file = new File(['x'], 'same.bin');
  file.stream = undefined;
  const pick = current => read(file, bytes => writes.push(...bytes), current)
    .then(() => 'ok', e => e.message);
  let valid = true, result, other;
  const first = pick(() => valid).then(r => result = r);
  const slow = pick(() => true).then(r => other = r);
  const [worker] = workers;
  assert.deepEqual(worker.ids, [1, 2]);
  valid = false;
  t.mock.timers.tick(1000);
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(result, 'Incomplete file read');
  await first;
  worker.reply(1);
  t.mock.timers.tick(600_000);
  await new Promise(resolve => setImmediate(resolve));
  assert.equal(worker.terminated, 0);
  assert.equal(other, undefined);
  assert.deepEqual(writes, []);
  worker.reply(2);
  assert.equal(await slow, 'ok');
  assert.deepEqual(writes, [2]);

  // Retry before timers can run; the previous worker may have silently died.
  valid = true;
  const lost = pick(() => valid);
  valid = false;
  const retry = pick(() => true);
  assert.equal(worker.terminated, 1);
  assert.equal(await lost, 'Incomplete file read');
  worker.reply(3);
  assert.deepEqual(writes, [2]);
  workers[1].reply(1);
  assert.equal(await retry, 'ok');
  assert.deepEqual(writes, [2, 1]);
});
