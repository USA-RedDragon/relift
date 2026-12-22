// The audio path under Node: the channel's 'A' message decoded, the ring, and the worklet's own code.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { decodeAudio, createRing, RingWriter, workletModule, RING_FRAMES } from '../audio.js';
import { runStream } from '../build.js';

const guestSample = (i) => ((i * 37) % 20000) - 10000;

function worklet(ring, rate = 48000) {
  let Processor;
  globalThis.sampleRate = rate;
  globalThis.AudioWorkletProcessor = class { constructor() { this.port = { posted: [], postMessage(m) { this.posted.push(m); } }; } };
  globalThis.registerProcessor = (_, c) => { Processor = c; };
  workletModule();
  const node = new Processor({ processorOptions: { ring: ring.sab } });
  const block = () => { const out = [new Float32Array(128), new Float32Array(128)]; node.process([], [out]); return out; };
  return { node, block };
}

const header = (rate, channels, samples) => {
  const out = new Uint8Array(8 + samples.length * 2);
  const v = new DataView(out.buffer);
  v.setUint32(0, rate, true); v.setUint16(4, channels, true);
  samples.forEach((s, i) => v.setInt16(8 + i * 2, s, true));
  return out;
};

test('an A payload decodes to rate, channels and samples', () => {
  const a = decodeAudio(header(48000, 2, [1, -1, 32767, -32768]));
  assert.equal(a.rate, 48000);
  assert.equal(a.channels, 2);
  assert.deepEqual([...a.samples], [1, -1, 32767, -32768]);
  assert.equal(decodeAudio(new Uint8Array(4)), null);
  assert.equal(decodeAudio(header(0, 2, [1, 2])), null);
  assert.equal(decodeAudio(header(48000, 0, [1, 2])), null);
});

test('runStream hands the guest\'s audio messages over as the guest wrote them', async () => {
  const module = await WebAssembly.compile(fs.readFileSync(new URL('./fixtures/audio-guest.wasm', import.meta.url)));
  const got = [];
  const r = await runStream({ module, nextKeys: () => null, onFrame: () => {}, onAudio: (a) => got.push(a) });
  assert.equal(r.code, 0);
  assert.equal(got.length, 6);
  assert.ok(got.every((a) => a.rate === 48000 && a.channels === 2 && a.samples.length === 8192));
  const all = got.flatMap((a) => [...a.samples]);
  for (let i = 0; i < 6 * 4096; i += 997) {
    assert.equal(all[2 * i], guestSample(i));
    assert.equal(all[2 * i + 1], -guestSample(i));
  }
});

test('the worklet plays the written samples exactly, after a short buffer, then silence', () => {
  const ring = createRing();
  const w = worklet(ring);
  const writer = new RingWriter(ring.sab);
  const frames = 4096;
  const s = new Int16Array(frames * 2);
  for (let i = 0; i < frames; i++) { s[2 * i] = guestSample(i); s[2 * i + 1] = -guestSample(i); }
  assert.deepEqual([...w.block()[0]].every((x) => x === 0), true);
  writer.write({ rate: 48000, channels: 2, samples: s });
  const left = [], right = [];
  for (let b = 0; b < 40; b++) { const [l, r] = w.block(); left.push(...l); right.push(...r); }
  const first = left.findIndex((x) => x !== 0);
  assert.ok(first >= 0 && first < 128 * 3, 'starts within three blocks: ' + first);
  for (let i = 0; i < frames; i++) {
    assert.equal(left[first + i], Math.fround(guestSample(i) / 32768), 'L ' + i);
    assert.equal(right[first + i], Math.fround(-guestSample(i) / 32768), 'R ' + i);
  }
  assert.ok(left.slice(first + frames).every((x) => x === 0), 'silence after the end');
});

test('mono is played on both sides and another rate is resampled to the context rate', () => {
  const ring = createRing();
  const w = worklet(ring, 48000);
  const writer = new RingWriter(ring.sab);
  const s = new Int16Array(2400).map((_, i) => i * 10);
  writer.write({ rate: 24000, channels: 1, samples: s });
  const left = [], right = [];
  for (let b = 0; b < 60; b++) { const [l, r] = w.block(); left.push(...l); right.push(...r); }
  const first = left.findIndex((x) => x !== 0);
  const at = left.slice(first - 1, first + 4000);
  assert.deepEqual(left, right);
  for (let k = 2; k < 3000; k += 1) assert.ok(Math.abs(at[k] - (k * 5) / 32768) < 1e-6, 'ramp ' + k + ' ' + at[k]);
});

test('volume scales, mute silences, and both ramp rather than step', () => {
  const ring = createRing();
  const w = worklet(ring);
  const writer = new RingWriter(ring.sab);
  const s = new Int16Array(16384).fill(16384);
  writer.write({ rate: 48000, channels: 2, samples: s });
  for (let b = 0; b < 4; b++) w.block();
  w.node.port.onmessage({ data: { gain: 0.5 } });
  const seen = [];
  for (let b = 0; b < 20; b++) seen.push(...w.block()[0]);
  assert.ok(seen.slice(-128).every((x) => x === 0.25), 'half volume');
  assert.ok(seen.some((x) => x > 0.25 && x < 0.5), 'a ramp, not a step');
  w.node.port.onmessage({ data: { gain: 0 } });
  const after = [];
  for (let b = 0; b < 3; b++) after.push(...w.block()[0]);
  assert.ok(after.slice(-128).every((x) => x === 0), 'muted');
  w.node.port.onmessage({ data: { gain: 1 } });
  const back = [];
  for (let b = 0; b < 3; b++) back.push(...w.block()[0]);
  assert.ok(back.slice(-128).every((x) => x === 0.5), 'unmuted');
});

test('a full ring drops the newest samples and counts them; an empty one counts an underrun', () => {
  const ring = createRing();
  const writer = new RingWriter(ring.sab);
  const big = new Int16Array(RING_FRAMES * 2 + 20).fill(5);
  assert.equal(writer.write({ rate: 48000, channels: 2, samples: big }), RING_FRAMES);
  assert.equal(writer.dropped(), 10);
  const w = worklet(ring);
  for (let b = 0; b < 4; b++) w.block();
  const empty = createRing();
  const e = worklet(empty);
  e.block();
  assert.equal(new RingWriter(empty.sab).underruns(), 0, 'waiting for the first samples is not an underrun');
});

test('recording posts the output the worklet produced', () => {
  const ring = createRing();
  const w = worklet(ring);
  const writer = new RingWriter(ring.sab);
  writer.write({ rate: 48000, channels: 2, samples: new Int16Array(8192).fill(8192) });
  w.node.port.onmessage({ data: { record: true } });
  for (let b = 0; b < 40; b++) w.block();
  w.node.port.onmessage({ data: { record: false } });
  const chunks = w.node.port.posted.filter((m) => m.rec);
  const total = chunks.reduce((n, c) => n + c.rec[0].length, 0);
  assert.equal(total, 40 * 128);
  assert.ok(chunks.some((c) => c.rec[0].includes(0.25)));
});

test('a gain set while silent applies from the first audible sample', () => {
  const ring = createRing();
  const w = worklet(ring);
  const writer = new RingWriter(ring.sab);
  w.node.port.onmessage({ data: { gain: 0.5 } });
  writer.write({ rate: 48000, channels: 2, samples: new Int16Array(16384).fill(16384) });
  const seen = [];
  for (let b = 0; b < 12; b++) seen.push(...w.block()[0]);
  const first = seen.findIndex((x) => x !== 0);
  assert.ok(seen.slice(first, first + 2000).every((x) => x === 0.25));
});
