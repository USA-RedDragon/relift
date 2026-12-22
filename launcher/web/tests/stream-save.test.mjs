import assert from 'node:assert/strict';
import test from 'node:test';
import { programBytes } from './save-module.mjs';
import { runStream } from '../build.js';

// Substitute only the guest. Use the real WASI descriptors, channel and watched tree.
function guest(t, start) {
  t.mock.method(WebAssembly, 'instantiate', async (_, { wasi_snapshot_preview1: wasi }) => {
    const memory = new WebAssembly.Memory({ initial: 1 });
    const bytes = new Uint8Array(memory.buffer), view = new DataView(memory.buffer);
    function open(dir, name, flags) {
      bytes.set(new TextEncoder().encode(name), 32);
      assert.equal(wasi.path_open(dir, 0, 32, name.length, flags, 0n, 0n, 0, 0), 0);
      return view.getUint32(0, true);
    }
    function read() {
      const fd = open(3, 'in', 0);
      view.setUint32(4, 64, true);
      view.setUint32(8, 12, true);
      assert.equal(wasi.fd_read(fd, 4, 1, 12), 0);
      assert.equal(wasi.fd_close(fd), 0);
      return view.getUint32(12, true);
    }
    function save(value) {
      const fd = open(5, 'save', 1 | 8);
      bytes[64] = value;
      view.setUint32(4, 64, true);
      view.setUint32(8, 1, true);
      assert.equal(wasi.fd_write(fd, 4, 1, 12), 0);
      assert.equal(wasi.fd_close(fd), 0);
    }
    function rename() {
      const from = new TextEncoder().encode('save'), to = new TextEncoder().encode('final');
      bytes.set(from, 32);
      bytes.set(to, 48);
      assert.equal(wasi.path_rename(5, 32, from.length, 5, 48, to.length), 0);
    }
    return { exports: { memory, _start: () => start({ read, save, wasi, rename, bytes }) } };
  });
}

test('unsynchronized changes that fail final persistence report an error', async t => {
  guest(t, ({ save }) => save(7));
  await assert.rejects(runStream({ module: {}, nextKeys: () => null, durableData: true, onData: () => false }), /save/i);
});

test('a requested live save reaches the guest as an F packet before input', async t => {
  guest(t, ({ read, bytes }) => {
    assert.equal(read(), 8);
    assert.equal(bytes[64], 70);
    assert.equal(read(), 12);
    assert.equal(bytes[64], 75);
  });
  let request = true;
  await runStream({ module: {}, nextKeys: () => 0, flushRequested: () => { const r = request; request = false; return r; } });
});

for (const end of ['EOF', 'return', 'proc_exit', 'trap']) {
  test(`runStream delivers the last save exactly once on ${end}`, async (t) => {
    const changes = [];
    const trap = new WebAssembly.RuntimeError('guest trap');
    guest(t, ({ read, save, wasi }) => {
      save(1);
      assert.equal(read(), end === 'EOF' ? 0 : 12);
      assert.deepEqual(changes, [['/data/save', 1]]);
      save(2);
      if (end === 'proc_exit') wasi.proc_exit(7);
      if (end === 'trap') throw trap;
    });
    const result = runStream({ module: {}, nextKeys: () => end === 'EOF' ? null : 0,
      onData: (path, bytes) => changes.push([path, ...bytes]) });
    if (end === 'trap') await assert.rejects(result, trap);
    else assert.deepEqual(await result, { code: end === 'proc_exit' ? 7 : 0 });
    assert.deepEqual(changes, [['/data/save', 1], ['/data/save', 2]]);
  });
}

test('runStream does not replay a save already flushed at the final input', async (t) => {
  const changes = [];
  guest(t, ({ read, save }) => { save(3); assert.equal(read(), 0); });
  await runStream({ module: {}, nextKeys: () => null, onData: (_, bytes) => changes.push(...bytes) });
  assert.deepEqual(changes, [3]);
});

const marker = 'relift_save_v1_nds_' + 'c'.repeat(64);
async function runWorker(t, dir, order, sab, id) {
  Object.defineProperty(navigator, 'storage', { configurable: true, value: { getDirectory: async () => dir } });
  Object.assign(globalThis, {
    self: { location: new URL('../', import.meta.url) },
    onmessage: null,
    postMessage: (message) => order.push(...Object.keys(message)),
  });
  t.after(() => {
    delete navigator.storage;
    delete globalThis.self;
    delete globalThis.onmessage;
    delete globalThis.postMessage;
  });
  t.mock.method(globalThis, 'fetch', async () => ({ ok: false }));
  const bytes = programBytes([marker]);
  await import(`../run-worker.js?${id}`);
  Atomics.store(new Int32Array(sab), 2, 1);
  await globalThis.onmessage({ data: { sab, bytes } });
}

for (const mode of ['replace', 'legacy', 'close failure', 'write failure']) {
  test(`run worker rename survives reload: ${mode}`, async (t) => {
    const { loadData } = await import('../data.js');
    const files = new Map([['final', Uint8Array.of(1)]]), order = [];
    if (mode === 'legacy') files.set('save', Uint8Array.of(7));
    const dir = {
      async getDirectoryHandle(name) { assert.equal(name, marker); return dir; },
      async *entries() {
        for (const [name, bytes] of files) yield [name, { getFile: async () => new Blob([bytes]) }];
      },
      async removeEntry(name) { order.push('remove ' + name); files.delete(name); },
      async getFileHandle(name) {
        return { async createWritable() {
          let staged;
          return {
            async write(bytes) {
              if (name === 'final' && mode === 'write failure') throw new Error('disk full');
              staged = bytes.slice();
            },
            async close() {
              if (name === 'final' && mode === 'close failure') throw new Error('disk full');
              files.set(name, staged);
              order.push('close ' + name);
            },
            async abort() { order.push('abort ' + name); },
          };
        } };
      },
    };
    const logged = t.mock.method(console, 'error', () => {});
    guest(t, ({ save, read, rename }) => {
      if (mode !== 'legacy') { save(7); read(); }
      rename();
    });
    await runWorker(t, dir, order, new SharedArrayBuffer(16), mode);
    const restored = new Map(await loadData({ root: marker, legacy: false }));
    if (mode.endsWith('failure')) {
      assert.deepEqual(restored.get('/data/final'), Uint8Array.of(1));
      assert.deepEqual(restored.get('/data/save'), Uint8Array.of(7));
      assert.equal(logged.mock.callCount(), 1);
      assert.deepEqual(order, ['close save', 'abort final', 'exit']);
    } else {
      assert.deepEqual([...restored], [['/data/final', Uint8Array.of(7)]]);
      assert.deepEqual(order, [...(mode === 'legacy' ? [] : ['close save']), 'close final', 'remove save', 'exit']);
    }
  });
}

for (const end of ['exit', 'error']) {
  test(`run worker drains queued writes before posting ${end}`, async (t) => {
    const order = [], draining = [], roots = [];
    const dir = {
      async *entries() {},
      async getDirectoryHandle(name) { roots.push(name); return dir; },
      async getFileHandle() { return dir; },
      async createWritable() {
        let value;
        return {
          async write(bytes) { value = bytes[0]; },
          async close() { draining.push(Atomics.load(new Int32Array(sab), 3)); order.push(value); },
        };
      },
    };
    guest(t, ({ read, save }) => {
      save(4);
      assert.equal(read(), 0);
      save(5);
      if (end === 'error') throw new WebAssembly.RuntimeError('guest trap');
    });
    const sab = new SharedArrayBuffer(16);
    await runWorker(t, dir, order, sab, end);
    assert.deepEqual(order, [4, 5, end]);
    assert.deepEqual(roots, [marker, marker, marker]);
    assert.equal(draining.at(-1), 1);
  });
}
