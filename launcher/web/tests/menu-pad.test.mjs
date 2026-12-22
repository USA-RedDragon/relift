// Headless launcher poll -> real shared event ring -> authored pad.gb -> menu and video channels.
// RELIFT_PAD_PROGRAM is the authored Select+Start palette-test pad.gb linked with this runtime.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { runStream } from '../build.js';
import { EventRing } from '../events.js';
import { shared } from '../shared.js';

const program = process.env.RELIFT_PAD_PROGRAM;
const pad = { connected: true, mapping: 'standard', buttons: [], axes: [] };
globalThis.window = globalThis;
globalThis.document = { baseURI: new URL('../', import.meta.url).href, querySelector: () => null };
globalThis.location = new URL(document.baseURI);
globalThis.addEventListener = () => {};
Object.defineProperty(globalThis, 'navigator', { value: { getGamepads: () => [null, pad] } });
const { relift_pad, relift_run_view, relift_run_keys } = await import('../bridge.js');

function poll(buttons, y = 0) {
  pad.buttons = Array.from({ length: 17 }, (_, b) => ({ pressed: buttons.includes(b) }));
  pad.axes = [0, y, 0, 0];
  return relift_pad()[0];
}

test('the run gets one edge per press, including separate Back and Start edges and neutral on disconnect', () => {
  const events = new EventRing(new SharedArrayBuffer(EventRing.bytes(16)));
  shared().run = { events };
  poll([8, 9]);
  poll([8, 9]);
  poll([9]);
  poll([]);
  poll([13], -1);
  pad.connected = false;
  poll([]);
  pad.connected = true;
  const bytes = events.drain();
  const view = new DataView(bytes.buffer);
  const messages = [];
  for (let i = 0; i < bytes.length; i += 24) {
    const message = [8, 12, 16].map((offset) => view.getInt32(i + offset, true));
    if (message[0] !== 10) messages.push(message);
  }
  assert.deepEqual(messages, [[6, 8, 1], [6, 9, 1], [6, 8, 0], [6, 9, 0], [6, 13, 1], [7, 0, -32767], [6, 13, 0], [7, 0, 0]]);
});

test('the bridge sends both raw sticks only when changed and clears them on disconnect', () => {
  const events = new EventRing(new SharedArrayBuffer(EventRing.bytes(16)));
  shared().run = { events };
  try {
    pad.buttons = [];
    pad.axes = [0.0625, -0.03125, 0.125, -0.25];
    assert.deepEqual([...relift_pad()], [0, ...pad.axes]);
    relift_pad();
    pad.axes[2] = -0.125;
    relift_pad();
    pad.connected = false;
    relift_pad();
    relift_pad();
    const view = new DataView(events.drain().buffer);
    const raw = [];
    for (let i = 0; i < view.byteLength; i += 24) {
      const values = [8, 12, 16, 20].map(o => view.getInt32(i + o, true));
      if (values[0] === 10) raw.push(values);
    }
    assert.deepEqual(raw, [
      [10, 1, 2048 | (-1024 << 16), 4096 | (-8192 << 16)],
      [10, 1, 2048 | (-1024 << 16), ((-4096) & 65535) | (-8192 << 16)],
      [10, 0, 0, 0],
    ]);
  } finally {
    pad.connected = true;
    shared().run = null;
  }
});

async function play(t, inputs, data = []) {
  let now = 0, frame = -1;
  t.mock.method(performance, 'now', () => now);
  const run = shared().run = { events: new EventRing(new SharedArrayBuffer(EventRing.bytes(32))), ctl: new Int32Array(new SharedArrayBuffer(16)) };
  relift_run_view(run, 0, 0, 640, 480, 1);
  const video = [], pixels = [], drawn = [], closed = [];
  const result = await runStream({
    module: await WebAssembly.compile(fs.readFileSync(program)),
    data,
    nextKeys() {
      if (++frame === inputs.length) return null;
      const [time, buttons, y] = inputs[frame];
      now = time;
      const bits = poll(buttons, y);
      // As in the run view: host Back/Start -> GB Select/Start (2/3), East -> GB A (0).
      relift_run_keys(run, ((bits >> 6) & 12) | ((bits >> 1) & 1));
      return Atomics.load(run.ctl, 1);
    },
    nextEvents: () => run.events.drain(),
    onFrame: (rgb) => {
      video.push([now, Atomics.load(run.ctl, 1)]);
      pixels.push(Buffer.from(rgb));
    },
    onOverlay: (m) => (m.length === 12 ? closed : drawn).push(now),
  });
  assert.equal(result.code, 0);
  return { video, pixels, drawn, closed };
}

const chord = [8, 9];
const options = { skip: !program && 'set RELIFT_PAD_PROGRAM' };

test('a sub-second Minus+Plus hold reaches the game without opening Pause', options, async (t) => {
  const { video, pixels, drawn } = await play(t, [[0, []], [10, chord], [400, chord], [1009, chord], [1009, [9]], [1030, []], [1500, []]]);
  assert.deepEqual(drawn, [], 'short chord opened the menu');
  assert.deepEqual(video, [[0, 0], [10, 12], [400, 12], [1009, 12], [1009, 8], [1030, 0], [1500, 0]]);
  assert.ok(!pixels[3].equals(pixels.at(-1)), 'guest palette only changes when both Select and Start reach JOYP');
});

const longHold = [[0, []], [20, chord], [1019, chord], [1020, chord], [2020, chord], [2060, [9]], [2100, []]];

test('Minus+Plus remains gameplay past one second by default', options, async (t) => {
  const { video, drawn } = await play(t, longHold);
  assert.deepEqual(drawn, []);
  assert.deepEqual(video, [[0, 0], [20, 12], [1019, 12], [1020, 12], [2020, 12], [2060, 8], [2100, 0]]);
});

test('configured Minus+Plus opens Pause at one second and only once per hold', options, async (t) => {
  const settings = new TextEncoder().encode(JSON.stringify({ 'input.menu': 'gamepad:back&gamepad:start@1s' }));
  const { video, drawn, closed } = await play(t, longHold, [['/data/relift/settings.json', settings]]);
  assert.deepEqual(drawn, [1020], 'hold must open at 1000 ms');
  assert.deepEqual(closed, [], 'split release must not close the menu');
  assert.deepEqual(video, [[0, 0], [20, 12], [1019, 12]], 'guest stops stepping when Pause opens');
});

test('Home immediately pauses the guest and lets the pad navigate', options, async (t) => {
  const script = [[], [1], [], [16], [16], [], [13], [], 'up', [], 'up', [], [0], [], [1], []];
  const { video, drawn, closed } = await play(t, script.map((input, i) => [i, input === 'up' ? [] : input, input === 'up' ? -1 : 0]));
  assert.ok(drawn.includes(3), `Home did not draw Pause: ${drawn}`);
  assert.ok(drawn.includes(6), 'D-pad down selects Leave game');
  assert.ok(drawn.includes(8), 'stick up returns to Settings');
  assert.ok(drawn.includes(10), 'second stick up selects Resume');
  assert.deepEqual(closed, [12], 'South activates Resume');
  assert.deepEqual(video.map(([i]) => i), [0, 1, 2, 12, 13, 14, 15], 'no guest steps from opener through navigation');
});