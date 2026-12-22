import assert from 'node:assert/strict';
import test from 'node:test';

globalThis.window = globalThis;
globalThis.document = { baseURI: new URL('../', import.meta.url).href };
globalThis.location = new URL(document.baseURI);
globalThis.addEventListener = () => {};
const bridge = await import('../bridge.js');
const cap = 1024 * 1024;

test('a pick uses one BYOB reader and recycles its transferred buffer across short reads', async () => {
  const bytes = Uint8Array.from({ length: 2 * cap + 37 }, (_, i) => i * 17 + (i >> 16));
  const file = new File([bytes], 'test.bin');
  const stream = file.stream();
  let opens = 0, reads = 0, copied = 0, previous;
  file.stream = () => { opens++; return stream; };
  file.slice = () => assert.fail('unexpected slice');
  const getReader = stream.getReader.bind(stream);
  stream.getReader = options => {
    assert.equal(options.mode, 'byob');
    const reader = getReader(options);
    const read = reader.read.bind(reader);
    reader.read = async view => {
      assert.ok(view.byteLength <= cap && view.byteLength <= bytes.length - copied);
      if (previous) assert.equal(view.buffer, previous);
      const result = await read(view.subarray(0, 150001));
      previous = result.value.buffer;
      reads++;
      return result;
    };
    return reader;
  };
  assert.equal(typeof bridge.relift_pick_read, 'function');
  await bridge.relift_pick_read(file, chunk => {
    assert.deepEqual(chunk, bytes.subarray(copied, copied + chunk.length));
    copied += chunk.length;
    return true;
  });
  assert.equal(copied, bytes.length);
  assert.equal(opens, 1);
  assert.ok(reads > 3);
  assert.equal(stream.locked, false);
});

test('request a full bounded view, yield between chunks and cancel if the sink stops', async t => {
  const log = [];
  globalThis.scheduler = { yield: async () => log.push('yield') };
  t.after(() => { delete globalThis.scheduler; });
  const reader = {
    async read(view, { min }) {
      assert.equal(view.length, min);
      log.push(min);
      return { value: view, done: false };
    },
    cancel() { log.push('cancel'); },
    releaseLock() { log.push('unlock'); },
  };
  const file = { size: cap + 15, stream: () => ({ getReader: () => reader }) };
  await assert.rejects(bridge.relift_pick_read(file, chunk => chunk.length === cap));
  assert.deepEqual(log, [cap, 'yield', 15, 'cancel', 'unlock']);
});

test('unsupported byte streams fall back to exact bounded slices only at open', async () => {
  const blob = new Blob([new Uint8Array(cap), 'tail']);
  for (const stream of [undefined, () => new ReadableStream()]) {
    const reads = [];
    const file = { size: blob.size, stream, slice(start, end) {
      reads.push([start, end]);
      return blob.slice(start, end);
    } };
    const parts = [];
    await bridge.relift_pick_read(file, chunk => parts.push(chunk));
    assert.deepEqual(reads, [[0, cap], [cap, cap + 4]]);
    assert.deepEqual(parts[1], new TextEncoder().encode('tail'));
    file.slice = () => blob.slice(0, 1);
    await assert.rejects(bridge.relift_pick_read(file, () => true));
  }
});

for (const when of ['read', 'yield', 'slice']) {
  test(`a replacement during ${when} stops the pick before more reads or writes`, async t => {
    t.after(() => { delete globalThis.scheduler; });
    let current = true;
    const events = [];
    globalThis.scheduler = { yield: async () => { current = false; } };
    const reader = {
      async read(view) {
        events.push('read');
        if (when === 'read') current = false;
        return { value: view, done: false };
      },
      cancel() { events.push('cancel'); },
      releaseLock() { events.push('unlock'); },
    };
    const file = {
      size: cap + 1,
      stream: when === 'slice' ? undefined : () => ({ getReader: () => reader }),
      slice(start, end) {
        events.push('slice');
        current = false;
        return new Blob([new Uint8Array(end - start)]);
      },
    };
    await assert.rejects(bridge.relift_pick_read(file, () => events.push('write'), () => current));
    assert.deepEqual(events, when === 'slice' ? ['slice'] :
      when === 'yield' ? ['read', 'write', 'cancel', 'unlock'] : ['read', 'cancel', 'unlock']);
  });
}

test('empty picks need no reader', async () => {
  await bridge.relift_pick_read({ size: 0, stream: assert.fail }, assert.fail);
});

test('short EOF, zero progress, excess data and read errors never replay a prefix', async () => {
  for (const result of [
    { done: true, value: new Uint8Array() },
    { done: false, value: new Uint8Array() },
    { done: false, value: new Uint8Array(2) },
    new TypeError('read failed'),
  ]) {
    const events = [];
    const reader = {
      async read(view) {
        if (!events.length) return { value: view.subarray(0, 1), done: false };
        if (result instanceof Error) throw result;
        return result;
      },
      cancel() { events.push('cancel'); },
      releaseLock() { events.push('unlock'); },
    };
    const file = { size: 2, stream: () => ({ getReader: () => reader }),
      slice() { events.push('slice'); throw new Error(); } };
    await assert.rejects(bridge.relift_pick_read(file, chunk => events.push(chunk.length)));
    assert.deepEqual(events, [1, 'cancel', 'unlock']);
  }
});
