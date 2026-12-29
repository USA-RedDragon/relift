import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import test from 'node:test';
import { runStream } from '../build.js';
import { encode, EventRing, KIND } from '../events.js';
import { shared } from '../shared.js';

const program = process.env.RELIFT_PAD_PROGRAM;
const listeners = [];
const scheme = { matches: false, addEventListener(type, cb) { if (type === 'change') listeners.push(cb); } };
globalThis.window = globalThis;
globalThis.document = { baseURI: new URL('../', import.meta.url).href, querySelector: () => null };
globalThis.location = new URL(document.baseURI);
globalThis.addEventListener = () => {};
globalThis.matchMedia = () => scheme;
const { relift_run_view } = await import('../bridge.js');

function colors(payload) {
  const results = { light: 0, dark: 0 };
  for (let i = 12; i < payload.length; i += 4) {
    const [r, g, b, a] = payload.subarray(i, i + 4);
    if (a !== 255) continue;
    if (r === 230 && g === 232 && b === 236) ++results.light;
    if (r === 43 && g === 46 && b === 53) ++results.dark;
  }
  return results;
}

async function pause(useBridge) {
  const run = { controlsScheme: useBridge, events: new EventRing(new SharedArrayBuffer(EventRing.bytes(32))) };
  shared().run = run;
  scheme.matches = true;
  if (useBridge) relift_run_view(run, 0, 0, 640, 480, 1);
  else run.events.push(encode(KIND.view, 640, 480, 1000));
  run.events.push(encode(KIND.key, 1, 1));
  run.events.push(encode(KIND.key, 1, 0));
  const painted = [];
  let poll = 0, afterFirstPaint = 0, gameFrames = 0;
  try {
    const result = await runStream({
      module: await WebAssembly.compile(await readFile(program)),
      nextKeys() {
        ++poll;
        if (painted.length && ++afterFirstPaint === 1) {
          scheme.matches = false;
          for (const notify of listeners) notify(scheme);
        }
        return poll <= 12 && afterFirstPaint <= 4 ? 0 : null;
      },
      nextEvents: () => run.events.drain(),
      onOverlay(bytes) { if (bytes.length > 12) painted.push(colors(bytes)); },
      onFrame() { ++gameFrames; },
    });
    assert.equal(result.code, 0);
    assert.equal(gameFrames, 0, 'the program remained paused across the preference change');
  } finally {
    shared().run = null;
  }
  assert.ok(painted.length, 'the real WASI menu painted a pause sheet');
  return painted;
}

test('old browser pages keep a dark menu without a scheme event', {skip: !program}, async () => {
  for (const frame of await pause(false)) {
    assert.ok(frame.dark > 1000, JSON.stringify(frame));
    assert.equal(frame.light, 0);
  }
});

test('the pause sheet follows a live browser palette change', {skip: !program}, async () => {
  const [first, ...rest] = await pause(true);
  assert.ok(first.dark > 1000, JSON.stringify(first));
  assert.equal(first.light, 0);
  const last = rest.at(-1);
  assert.ok(last?.light > 1000, JSON.stringify(rest));
  assert.equal(last.dark, 0);
});
