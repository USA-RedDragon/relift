import assert from 'node:assert/strict';
import test from 'node:test';
import { shared } from '../shared.js';
import { EventRing, KIND } from '../events.js';

const page = new EventTarget();
globalThis.window = globalThis;
globalThis.document = { baseURI: new URL('../', import.meta.url).href, hidden: false };
globalThis.location = new URL(document.baseURI);
globalThis.addEventListener = page.addEventListener.bind(page);
await import('../bridge.js');
const { relift_run_keys } = await import('../bridge.js?snippet');

test('DOM forwarding distinguishes both Enters through blur and preserves lock state', () => {
  const run = shared().run = { ctl: new Int32Array(new SharedArrayBuffer(20)), events: new EventRing(new SharedArrayBuffer(EventRing.bytes(8))) };
  const down = (code) => page.dispatchEvent(Object.assign(new Event('keydown'), {
    code, getModifierState: key => key === 'NumLock',
  }));
  down('Enter');
  down('NumpadEnter');
  page.dispatchEvent(new Event('blur'));
  const drained = run.events.drain();
  const data = new DataView(drained.buffer);
  const events = [];
  for (let at = 8; at < drained.length; at += 24) {
    events.push(Array.from({ length: 4 }, (_, i) => data.getInt32(at + 4 * i, true)));
  }
  page.dispatchEvent(new Event('focus'));
  assert.deepEqual(events, [
    [KIND.key, 4, 1, 0x20], [KIND.key, 4, 1, 0x5820],
    [KIND.key, 4, 0, 0x20], [KIND.key, 4, 0, 0x5820],
  ]);
});

test('relative mouse release survives a full ring after a captured drag', () => {
  const run = shared().run = {
    ctl: new Int32Array(new SharedArrayBuffer(24)), relativeMouse: true,
    events: new EventRing(new SharedArrayBuffer(EventRing.bytes(1))),
    area: { x: 0, y: 0, w: 60, h: 60 }, scale: 1,
  };
  let captured;
  page.setPointerCapture = id => { captured = id; };
  const pointer = (type, x, buttons, movementX = 0) => page.dispatchEvent(Object.assign(new Event(type), {
    pointerType: 'mouse', pointerId: 7, clientX: x, clientY: 20, buttons, button: 0, isPrimary: true, movementX, movementY: 0,
  }));
  const mouse = () => {
    const bytes = run.events.drain();
    const words = new DataView(bytes.buffer);
    return bytes.length ? [words.getInt32(8, true), words.getInt32(12, true), words.getInt32(16, true)] : [];
  };
  pointer('pointerdown', 20, 1);
  const down = mouse();
  pointer('pointermove', 150, 1, 9);
  pointer('pointerup', 150, 0);
  const drag = mouse();
  relift_run_keys(run, 0);
  assert.deepEqual([down, drag, mouse(), captured], [[12, 1, 0], [12, 1, 9], [12, 0, 0], 7]);
});

test('an open native overlay receives a relative mouse as an absolute menu click', () => {
  const run = shared().run = {
    ctl: new Int32Array(new SharedArrayBuffer(24)), relativeMouse: true,
    events: new EventRing(new SharedArrayBuffer(EventRing.bytes(8))),
    area: { x: 0, y: 0, w: 60, h: 60 }, scale: 1, seen: { last: { w: 60 } },
  };
  page.dispatchEvent(Object.assign(new Event('pointerdown'), {
    pointerType: 'mouse', pointerId: 8, clientX: 24, clientY: 20, buttons: 1,
    button: 0, isPrimary: true, movementX: 0, movementY: 0,
  }));
  const bytes = run.events.drain();
  const words = new DataView(bytes.buffer);
  assert.deepEqual([words.getInt32(8, true), words.getInt32(16, true), words.getInt32(20, true)], [KIND.pointer, 24, 20]);
});

test('hide and pagehide request a guest save without stopping play', () => {
  const run = shared().run = { ctl: new Int32Array(new SharedArrayBuffer(20)), events: new EventRing(new SharedArrayBuffer(EventRing.bytes(16))) };
  document.hidden = true;
  page.dispatchEvent(new Event('visibilitychange'));
  assert.equal(Atomics.exchange(run.ctl, 4, 0), 1);
  assert.equal(Atomics.load(run.ctl, 2), 0);
  page.dispatchEvent(new Event('pagehide'));
  assert.equal(Atomics.exchange(run.ctl, 4, 0), 1);
  document.hidden = false;
  page.dispatchEvent(new Event('visibilitychange'));
  assert.equal(Atomics.load(run.ctl, 4), 0);
});

for (const pointerType of ['pen', 'touch', 'mouse']) {
  for (const loss of ['blur', 'visibilitychange']) {
    test(`${pointerType}: ${loss} cancels without repaint and held motion cannot restore contact`, () => {
      const run = shared().run = {
        ctl: new Int32Array(new SharedArrayBuffer(16)),
        events: new EventRing(new SharedArrayBuffer(EventRing.bytes(16))),
        area: { x: 0, y: 0, w: 200, h: 200 }, scale: 1,
      };
      const pointer = (type, buttons = 1) => page.dispatchEvent(Object.assign(new Event(type), {
        pointerType, pointerId: 7, clientX: 15, clientY: 20, buttons, button: 0, isPrimary: true,
      }));
      const contact = 0x60801001;
      pointer('pointerdown');
      relift_run_keys(run, contact);
      assert.equal(run.ctl[1], contact);
      run.events.drain();
      const wake = run.ctl[0];
      document.hidden = loss === 'visibilitychange';
      page.dispatchEvent(new Event(loss));
      assert.equal(run.ctl[1], 1, 'release contact and coordinates, retain pad');
      assert.ok(run.ctl[0] > wake);
      const cancel = new DataView(run.events.drain().buffer);
      assert.equal(cancel.getInt32(8, true), pointerType === 'mouse' ? KIND.pointer : KIND.touch);
      assert.equal(cancel.getInt32(12, true), pointerType === 'mouse' ? 3 : (7 << 2) | 3);
      document.hidden = false;
      page.dispatchEvent(new Event('visibilitychange'));
      page.dispatchEvent(new Event('focus'));
      pointer('pointermove');
      relift_run_keys(run, contact | (4 << 16));
      assert.equal(run.ctl[1], 1);
      assert.equal(run.events.drain().length, 0);
      pointer('pointerup', 0);
      pointer('pointerdown');
      relift_run_keys(run, contact);
      assert.equal(run.ctl[1], contact);
      page.dispatchEvent(new Event('visibilitychange'));
      assert.equal(run.ctl[1], contact, 'visible is not a loss');
      pointer('pointerup', 0);
      relift_run_keys(run, 0);
      assert.equal(run.ctl[1], 0);
    });
  }
}
