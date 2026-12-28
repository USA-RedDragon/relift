import test from 'node:test';
import assert from 'node:assert/strict';
import { EventRing, encode, KIND } from '../events.js';

test('messages come out in the order they went in, whole, then nothing', () => {
  const ring = new EventRing(new SharedArrayBuffer(EventRing.bytes(8)));
  assert.equal(ring.drain().length, 0);
  ring.push(encode(KIND.view, 390, 844, 1000));
  ring.push(encode(KIND.touch, 5 << 2, 100, 200));
  const out = ring.drain();
  assert.equal(out.length, 48);
  const v = new DataView(out.buffer, out.byteOffset);
  assert.equal(out[0], 69);
  assert.equal(v.getUint32(4, true), 16);
  assert.deepEqual([8, 12, 16, 20].map((o) => v.getInt32(o, true)), [KIND.view, 390, 844, 1000]);
  assert.deepEqual([32, 36, 40, 44].map((o) => v.getInt32(o, true)), [KIND.touch, 20, 100, 200]);
  assert.equal(ring.drain().length, 0);
});

test('a full ring drops the newest whole message, never half of one', () => {
  const ring = new EventRing(new SharedArrayBuffer(EventRing.bytes(2)));
  assert.equal(ring.push(encode(KIND.nav, 1, 1)), true);
  assert.equal(ring.push(encode(KIND.nav, 2, 1)), true);
  assert.equal(ring.push(encode(KIND.nav, 3, 1)), false);
  assert.equal(ring.drain().length, 48);
  assert.equal(ring.push(encode(KIND.nav, 4, 1)), true);
});

test('wrapping around the end keeps messages whole', () => {
  const ring = new EventRing(new SharedArrayBuffer(EventRing.bytes(3)));
  for (let round = 0; round < 10; round++) {
    ring.push(encode(KIND.nav, round, 1));
    ring.push(encode(KIND.nav, round + 100, 1));
    const out = ring.drain();
    assert.equal(out.length, 48);
    assert.equal(new DataView(out.buffer, out.byteOffset).getInt32(12, true), round);
  }
});

test('touch and device messages carry what the guest wire expects', () => {
  assert.equal(KIND.touch, 8);
  assert.equal(KIND.device, 9);
  assert.equal(KIND.pointer, 3);
});

import { pointerMessage, deviceMessage, viewMessage, keyMessage, OverlayAssembler } from '../events.js';

const decode = (m) => { const v = new DataView(m.buffer, m.byteOffset); return [8, 12, 16, 20].map((o) => v.getInt32(o, true)); };

test('a touch inside the run area becomes a touch message in physical pixels with its id and phase', () => {
  const area = { x: 0, y: 100, w: 390, h: 600 };
  const m = pointerMessage({ pointerType: 'touch', pointerId: 7, type: 'pointerdown', clientX: 100, clientY: 150 }, area, 2.625);
  assert.deepEqual(decode(m), [KIND.touch, 7 << 2 | 0, Math.round(100 * 2.625), Math.round(50 * 2.625)]);
  assert.deepEqual(decode(pointerMessage({ pointerType: 'touch', pointerId: 7, type: 'pointermove', clientX: 101, clientY: 150 }, area, 1)).slice(0, 2), [KIND.touch, 7 << 2 | 1]);
  assert.deepEqual(decode(pointerMessage({ pointerType: 'touch', pointerId: 7, type: 'pointerup', clientX: 101, clientY: 150 }, area, 1)).slice(0, 2), [KIND.touch, 7 << 2 | 2]);
  assert.deepEqual(decode(pointerMessage({ pointerType: 'touch', pointerId: 7, type: 'pointercancel', clientX: 101, clientY: 150 }, area, 1)).slice(0, 2), [KIND.touch, 7 << 2 | 3]);
});

test('a pen contact keeps its touch id through moves, release or cancellation outside the view', () => {
  const area = { x: 10, y: 20, w: 100, h: 100 };
  const pen = (type, clientX, buttons) => pointerMessage({
    pointerType: 'pen', pointerId: 11, type, clientX, clientY: 45, buttons,
  }, area, 2);
  assert.deepEqual(decode(pen('pointerdown', 15, 1)), [KIND.touch, 11 << 2, 10, 50]);
  assert.deepEqual(decode(pen('pointermove', 21, 1)), [KIND.touch, 11 << 2 | 1, 22, 50]);
  assert.deepEqual(decode(pen('pointerup', 130, 0)), [KIND.touch, 11 << 2 | 2, 240, 50]);
  assert.deepEqual(decode(pen('pointercancel', 0, 0)), [KIND.touch, 11 << 2 | 3, -20, 50]);
  assert.equal(pen('pointerdown', 0, 1), null);
  assert.equal(pen('pointermove', 30, 0), null); // Hover is not a contact.
});

test('a touch outside the run area, or with no area, is not sent', () => {
  const area = { x: 0, y: 100, w: 390, h: 600 };
  assert.equal(pointerMessage({ pointerType: 'touch', pointerId: 1, type: 'pointerdown', clientX: 100, clientY: 50 }, area, 1), null);
  assert.equal(pointerMessage({ pointerType: 'touch', pointerId: 1, type: 'pointerdown', clientX: 100, clientY: 150 }, null, 1), null);
});

test('a mouse is the menu pointer, only while its button is down or on its release', () => {
  const area = { x: 0, y: 0, w: 400, h: 400 };
  assert.deepEqual(decode(pointerMessage({ pointerType: 'mouse', type: 'pointerdown', clientX: 10, clientY: 20 }, area, 1)), [KIND.pointer, 0, 10, 20]);
  assert.deepEqual(decode(pointerMessage({ pointerType: 'mouse', type: 'pointerup', clientX: 10, clientY: 20 }, area, 1)), [KIND.pointer, 2, 10, 20]);
  assert.deepEqual(decode(pointerMessage({ pointerType: 'mouse', type: 'pointermove', clientX: 11, clientY: 20 }, area, 1)), [KIND.pointer, 1, 11, 20]);
});

test('the view and device messages say the area, the scale and what can touch or play', () => {
  assert.deepEqual(decode(viewMessage({ x: 0, y: 0, w: 390, h: 600 }, 2.625)), [KIND.view, 1024, 1575, 2625]);
  assert.deepEqual(decode(deviceMessage(true, 0)), [KIND.device, 1, 0, 0]);
  assert.deepEqual(decode(deviceMessage(false, 2)), [KIND.device, 0, 2, 0]);
});

test('overlay messages assemble into one picture, a close message drops it, a picture message gives the place', () => {
  const asm = new OverlayAssembler();
  const msg = (w, h, x, y, rw, rh, fill) => {
    const m = new Uint8Array(12 + rw * rh * 4), v = new DataView(m.buffer);
    [w, h, x, y, rw, rh].forEach((n, i) => v.setUint16(i * 2, n, true));
    m.fill(fill, 12);
    return m;
  };
  const first = asm.apply(msg(8, 4, 0, 0, 8, 4, 10));
  assert.deepEqual([first.width, first.height, first.x, first.y, first.w, first.h], [8, 4, 0, 0, 8, 4]);
  assert.equal(first.rgba.length, 8 * 4 * 4);
  const part = asm.apply(msg(8, 4, 2, 1, 3, 2, 99));
  assert.deepEqual([part.x, part.y, part.w, part.h], [2, 1, 3, 2]);
  assert.ok(part.rgba.every((b) => b === 99));
  const closed = asm.apply(msg(0, 0, 0, 0, 0, 0, 0));
  assert.equal(closed.width, 0);
});

test('relative mouse messages preserve signed motion and the current button levels', () => {
  const area = { x: 30, y: 40, w: 100, h: 100 };
  const mouse = { pointerType: 'mouse', type: 'pointermove', clientX: 50, clientY: 55, movementX: -7, movementY: 3, buttons: 5 };
  assert.deepEqual(decode(pointerMessage(mouse, area, 2, true)), [12, 5, -7, 3]);
  assert.deepEqual(decode(pointerMessage({ ...mouse, type: 'pointerup', buttons: 1 }, area, 2, true)), [12, 1, 0, 0]);
  assert.deepEqual(decode(pointerMessage({ ...mouse, type: 'pointercancel' }, area, 2, true)), [12, 0, 0, 0]);
  assert.equal(pointerMessage({ ...mouse, clientX: 200 }, area, 2, true), null);
});

test('menu keys retain indexes of the wire list', () => {
  assert.deepEqual(decode(keyMessage({ code: 'F1' }, true)), [KIND.key, 1, 1, 0]);
  assert.deepEqual(decode(keyMessage({ code: 'Escape', shiftKey: true }, false)), [KIND.key, 2, 0, 1]);
  assert.deepEqual(decode(keyMessage({ code: 'F12' }, true)), [KIND.key, 16, 1, 0]);
});

test('physical keypad Enter preserves its HID usage and the menu action', () => {
  for (const down of [true, false]) {
    assert.deepEqual(decode(keyMessage({ code: 'Enter' }, down)), [5, 4, Number(down), 0]);
    assert.deepEqual(decode(keyMessage({ code: 'NumpadEnter' }, down)), [5, 4, Number(down), 88 << 8]);
  }
});

test('accessories receive F11 and a real DOM lock snapshot on both routes', () => {
  const getModifierState = key => key === 'CapsLock' || key === 'ScrollLock';
  assert.deepEqual(decode(keyMessage({ code: 'F11', getModifierState }, true)), [11, 68, 1, 0x50]);
  assert.deepEqual(decode(keyMessage({ code: 'Enter', shiftKey: true, getModifierState }, false)), [5, 4, 0, 0x51]);
  assert.deepEqual(decode(keyMessage({ code: 'NumLock', getModifierState: key => key === 'NumLock' }, false)), [11, 83, 0, 0x20]);
});

test('accessory keys use USB HID without aliasing left and right modifiers', () => {
  for (const [code, usage] of [['KeyA', 4], ['KeyZ', 29], ['Digit1', 30], ['Numpad2', 90],
    ['ShiftLeft', 225], ['ShiftRight', 229], ['ControlLeft', 224], ['AltRight', 230],
    ['IntlRo', 135], ['KanaMode', 136], ['IntlYen', 137], ['Convert', 138], ['NonConvert', 139]]) {
    const make = keyMessage({ code }, true), release = keyMessage({ code }, false);
    assert.ok(make, `no make packet for ${code}`);
    assert.ok(release, `no break packet for ${code}`);
    assert.deepEqual(decode(make), [11, usage, 1, 0]);
    assert.deepEqual(decode(release), [11, usage, 0, 0]);
  }
});
