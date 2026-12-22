import test from 'node:test';
import assert from 'node:assert/strict';
import { read_pad } from '../pads.js';

const pad = (buttons, axes = [0, 0, 0, 0], extra = {}) => ({
  connected: true,
  index: 0,
  buttons: buttons.map((p) => ({ pressed: p, value: p ? 1 : 0 })),
  axes,
  ...extra,
});
const down = (...which) => Array.from({ length: 17 }, (_, i) => which.includes(i));

test('no pad reads as nothing held', () => {
  assert.deepEqual(read_pad([null, undefined]), { buttons: 0, axes: [0, 0, 0, 0] });
  assert.deepEqual(read_pad([]), { buttons: 0, axes: [0, 0, 0, 0] });
});

test('pressed buttons become bits of their W3C index', () => {
  const state = read_pad([pad(down(0, 9, 16), [0.5, -0.25, 0, 1])]);
  assert.equal(state.buttons, (1 << 0) | (1 << 9) | (1 << 16));
  assert.deepEqual(state.axes, [0.5, -0.25, 0, 1]);
});

test('the first connected pad is the player', () => {
  const state = read_pad([null, pad(down(1), [0, 0, 0, 0], { connected: false }), pad(down(2)), pad(down(3))]);
  assert.equal(state.buttons, 1 << 2);
});

test('an analog trigger counts as down past half', () => {
  const p = pad(down());
  p.buttons[6] = { pressed: false, value: 0.8 };
  assert.equal(read_pad([p]).buttons, 1 << 6);
});
