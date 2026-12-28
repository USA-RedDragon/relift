import test from 'node:test';
import assert from 'node:assert/strict';
import { EventRing } from '../events.js';


const page = new EventTarget();
globalThis.window = globalThis;
globalThis.document = { baseURI: new URL('../', import.meta.url).href, getElementById: () => null };
globalThis.location = { search: '' };
globalThis.addEventListener = page.addEventListener.bind(page);
globalThis.Worker = class {
  postMessage({ events }) { this.reader = new EventRing(events); }
  terminate() {}
};
let pads = [];
Object.defineProperty(globalThis, 'navigator', { value: { getGamepads: () => pads } });
const { relift_run, relift_run_stop, relift_run_keys } = await import('../bridge.js');
const { relift_pad } = await import('../bridge.js?snippet');
const pad = (down, axes, mapping = 'standard', index = 0) => ({
  connected: true, index, mapping, axes,
  buttons: Array.from({ length: 17 }, (_, i) => ({ pressed: down.includes(i) })),
});
function messages(run) {
  const bytes = run.worker.reader.drain();
  const out = [];
  for (let i = 0; i < bytes.length; i += 24) {
    const v = new DataView(bytes.buffer, i, 24);
    assert.deepEqual([v.getUint32(0, true), v.getUint32(4, true)], [69, 16]);
    out.push([8, 12, 16, 20].map(o => v.getInt32(o, true)));
  }
  return out.filter(([kind]) => kind !== 10);
}

test('standard pad edges reach the menu once; the guest snapshot and mask stay independent', () => {
  const run = relift_run([], []);
  messages(run);
  relift_run_keys(run, 0x42);
  pads = [null, pad([13, 16], [-1, 0.75, 0.25, -0.5])];
  assert.deepEqual([...relift_pad()], [(1 << 13) | (1 << 16), -1, 0.75, 0.25, -0.5]);
  assert.deepEqual(messages(run), [[6, 13, 1, 0], [6, 16, 1, 0], [7, -32767, 24575, -16383]]);
  pads[1].axes[2] = 1;
  for (let i = 0; i < 60; i++) relift_pad();
  assert.deepEqual(messages(run), [], 'the runtime ticks held directions');
  pads = [pad([13], [0, 1])];
  relift_pad();
  assert.deepEqual(messages(run), [[6, 16, 0, 0], [7, 0, 32767, 0]]);
  pads = [];
  relift_pad();
  assert.deepEqual(messages(run), [[6, 13, 0, 0], [7, 0, 0, 0]]);
  pads = [pad([16], [1, 0], '')];
  assert.equal(relift_pad()[0], 1 << 16);
  assert.deepEqual(messages(run), [], 'unknown layouts are not menu shortcuts');
  assert.equal(run.ctl[1], 0x42);
  relift_run_stop(run);
  run.worker.onmessage({ data: { exit: 0 } });
});

test('a full queue retries neutral and a new run has its own pad edges', () => {
  pads = [pad([0], [1, 0])];
  const run = relift_run([], []);
  messages(run);
  relift_pad();
  const pressed = [[6, 0, 1, 0], [7, 32767, 0, 0]];
  assert.deepEqual(messages(run), pressed);
  for (let i = 0; i < 256; i++) assert.ok(run.events.push(new Uint8Array(24)));
  pads = [];
  relift_pad();
  run.worker.reader.drain();
  relift_pad();
  assert.deepEqual(messages(run), [[6, 0, 0, 0], [7, 0, 0, 0]]);
  pads = [pad([0], [1, 0])];
  relift_pad();
  assert.deepEqual(messages(run), pressed);
  relift_run_stop(run);
  run.worker.onmessage({ data: { exit: 0 } });
  relift_pad();
  assert.deepEqual(messages(run), []);
  const next = relift_run([], []);
  messages(next);
  relift_pad();
  assert.deepEqual(messages(next), pressed);
  relift_run_stop(next);
  next.worker.onmessage({ data: { exit: 0 } });
});

test('blur releases held navigation and disconnect neutralizes before the next frame', () => {
  pads = [pad([12], [0, -1])];
  const run = relift_run([], []);
  messages(run);
  relift_pad();
  const down = Object.assign(new Event('keydown'), { code: 'ArrowDown' });
  page.dispatchEvent(down);
  assert.deepEqual(messages(run), [[6, 12, 1, 0], [7, 0, -32767, 0], [5, 7, 1, 0]]);
  page.dispatchEvent(new Event('blur'));
  assert.deepEqual(messages(run), [[6, 12, 0, 0], [7, 0, 0, 0], [5, 7, 0, 0]]);
  assert.equal(relift_pad()[0], 1 << 12);
  assert.deepEqual(messages(run), []);
  page.dispatchEvent(new Event('focus'));
  relift_pad();
  assert.deepEqual(messages(run), [[6, 12, 1, 0], [7, 0, -32767, 0]]);
  const gamepad = pads[0];
  pads = [];
  page.dispatchEvent(Object.assign(new Event('gamepaddisconnected'), { gamepad }));
  assert.deepEqual(messages(run), [[6, 12, 0, 0], [7, 0, 0, 0], [9, 0, 0, 0]]);
  relift_pad();
  assert.deepEqual(messages(run), []);
  relift_run_stop(run);
  run.worker.onmessage({ data: { exit: 0 } });
});

test('a second standard pad publishes a guest-only snapshot and retries its release', () => {
  const primary = pad([0], [0, 0]);
  const second = pad([4, 13, 16], [1, -1, -1, 1], 'standard', 3);
  const unrelated = pad([1], [0, 0], '', 2);
  pads = [primary, null, unrelated, second];
  const run = relift_run([], []);
  try {
    messages(run);
    assert.deepEqual([...relift_pad()], [1, 0, 0, 0, 0]);
    assert.deepEqual(messages(run), [
      [6, 0, 1, 0],
      [13, 0x32010, 0x80017fff | 0, 0x7fff8001],
    ]);
    pads[2] = null;
    page.dispatchEvent(Object.assign(new Event('gamepaddisconnected'), { gamepad: unrelated }));
    relift_pad();
    assert.deepEqual(messages(run), [[9, 0, 2, 0]], 'unrelated disconnect keeps both routes');
    for (let i = 0; i < 256; i++) assert.ok(run.events.push(new Uint8Array(24)));
    pads[3] = null;
    page.dispatchEvent(Object.assign(new Event('gamepaddisconnected'), { gamepad: second }));
    relift_pad();
    run.worker.reader.drain();
    relift_pad();
    assert.deepEqual(messages(run), [[13, 0, 0, 0]], 'the failed disconnect write is retried once');
    relift_pad();
    assert.deepEqual(messages(run), []);
    pads[3] = second;
    relift_pad();
    assert.deepEqual(messages(run), [[13, 0x32010, 0x80017fff | 0, 0x7fff8001]]);
    pads[3] = null;
    page.dispatchEvent(Object.assign(new Event('gamepaddisconnected'), { gamepad: second }));
    assert.deepEqual(messages(run), [[13, 0, 0, 0], [9, 0, 1, 0]]);
  } finally {
    relift_run_stop(run);
    run.worker.onmessage({ data: { exit: 0 } });
  }
});
