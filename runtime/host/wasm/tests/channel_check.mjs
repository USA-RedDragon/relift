import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { pathToFileURL } from 'node:url';
import { resolve } from 'node:path';
const [root, before, after, reference] = process.argv.slice(2);
const {runWasi, Tree} = await import(pathToFileURL(resolve(root, 'wasi-host.js')));
const {runStream} = await import(pathToFileURL(resolve(root, 'build.js')));
const native = await readFile(reference);
const frames = 40, input = new Uint8Array(frames * 12), iv = new DataView(input.buffer);
for (let i = 0; i < frames; i++) {
  input[i * 12] = 75;
  iv.setUint32(i * 12 + 4, 4, true);
  iv.setUint32(i * 12 + 8, (i ^ 0x12345678) >>> 0, true);
}
const rgb = new Uint8Array(240 * 160 * 3), pcm = new Int16Array(1096);
for (let i = 0; i < rgb.length; i++) rgb[i] = i * 37 + 11;
for (let i = 0; i < pcm.length; i++) pcm[i] = i * 97;
for (const file of [before, after]) {
  const module = await WebAssembly.compile(await readFile(file));
  let at = 0;
  const chunks = [], tree = new Tree(); tree.mkdir('/relift');
  const result = await runWasi({module, args: ['fixture'], tree, preopens: {'/relift': '/relift'}, devices: {
    '/relift/in': {read(n) {const part = input.subarray(at, at + n); at += part.length; return part;}},
    '/relift/out': {write(b) {chunks.push(b);}},
  }});
  assert.equal(result.code, 0);
  assert.deepEqual(Buffer.concat(chunks), native, 'native/WASI channel bytes');
  let keys = 0, videos = 0, audios = 0;
  const streamed = await runStream({module, nextKeys: () => ((keys++) ^ 0x12345678) >>> 0,
    onFrame(b, w, h) {assert.equal(w, 240); assert.equal(h, 160); assert.deepEqual(b, rgb); videos++;},
    onAudio(a) {assert.equal(a.rate, 32768); assert.equal(a.channels, 2); assert.deepEqual(a.samples, pcm); audios++;},
  });
  assert.equal(streamed.code, 0);
  assert.deepEqual([keys, videos, audios], [frames, frames, frames]);
}
console.log(`Exact native/WASI bytes and production runStream: ${frames} video+audio frames each, both variants`);
