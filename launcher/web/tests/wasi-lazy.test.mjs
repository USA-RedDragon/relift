import assert from 'node:assert/strict';
import { test } from 'node:test';
import { programBytes } from './save-module.mjs';
import { LAZY_DATA_BYTES, dataScope, loadData } from '../data.js';
import { runWasi, Tree } from '../wasi-host.js';

const SIZE = 68 * 1024 * 1024;

function source(size = SIZE) {
  const log = { reads: [], bytes: 0, closed: 0 };
  return {
    log, size,
    read(offset, length) {
      const n = Math.max(0, Math.min(length, size - offset));
      log.reads.push([offset, n]); log.bytes += n;
      return Uint8Array.from({ length: n }, (_, i) => (offset + i) & 255);
    },
    close() { log.closed++; },
  };
}

async function runGuest(t, tree, start) {
  const memory = new WebAssembly.Memory({ initial: 1, maximum: 1 });
  const bytes = new Uint8Array(memory.buffer), view = new DataView(memory.buffer);
  const path = (ptr, name) => {
    const encoded = new TextEncoder().encode(name);
    bytes.set(encoded, ptr);
    return [3, ptr, encoded.length];
  };
  t.mock.method(WebAssembly, 'instantiate', async (_, { wasi_snapshot_preview1: wasi }) => ({
    exports: { memory, _start: () => start(wasi, path, bytes, view) },
  }));
  await runWasi({ args: [], tree, preopens: { '/': '/' } });
}

function opener(wasi, path, view) {
  return (name, oflags = 0) => {
    const [dir, ptr, len] = path(64, name);
    assert.equal(wasi.path_open(dir, 0, ptr, len, oflags, 0n, 0n, 0, 0), 0);
    return view.getUint32(0, true);
  };
}

test('the lazy threshold is 4 MiB', () => {
  assert.equal(LAZY_DATA_BYTES, 4 * 1024 * 1024);
});

test('reading 4 KiB of a 68 MB lazy file reads 4 KiB; seek, pread and size are exact', async (t) => {
  const tree = new Tree(), entry = source();
  tree.writeLazy('/data/disk', entry);
  assert.equal(tree.isFile('/data/disk'), true);
  assert.deepEqual(tree.list('/data'), ['disk']);
  await runGuest(t, tree, (wasi, path, bytes, view) => {
    const fd = opener(wasi, path, view)('data/disk');
    wasi.fd_filestat_get(fd, 256);
    assert.equal(Number(view.getBigUint64(256 + 32, true)), SIZE);
    view.setUint32(8, 512, true); view.setUint32(12, 4096, true);
    assert.equal(wasi.fd_read(fd, 8, 1, 16), 0);
    assert.equal(view.getUint32(16, true), 4096);
    assert.equal(bytes[512 + 5], 5);
    assert.equal(wasi.fd_seek(fd, -16n, 2, 24), 0);
    assert.equal(Number(view.getBigUint64(24, true)), SIZE - 16);
    view.setUint32(12, 100, true);
    assert.equal(wasi.fd_read(fd, 8, 1, 16), 0);
    assert.equal(view.getUint32(16, true), 16);
    assert.equal(wasi.fd_pread(fd, 8, 1, 1000n, 16), 0);
    assert.equal(bytes[512], 1000 & 255);
    wasi.path_filestat_get(3, 0, ...path(64, 'data/disk').slice(1), 256);
    assert.equal(Number(view.getBigUint64(256 + 32, true)), SIZE);
    assert.ok(entry.log.bytes < 8192, String(entry.log.bytes));
  });
  assert.equal(tree.lazy.size, 1);
  tree.closeLazy();
  assert.equal(entry.log.closed, 1);
  assert.equal(tree.lazy.size, 0);
});

test('writing to a lazy file loads it whole once, then saves as an ordinary file', async (t) => {
  const tree = new Tree(), entry = source(5 * 1024 * 1024), writes = [];
  tree.writeLazy('/data/big', entry);
  tree.watch('/data', (path, bytes) => { writes.push([path, bytes.length, bytes[0], bytes[7]]); return true; });
  await runGuest(t, tree, (wasi, path, bytes, view) => {
    const fd = opener(wasi, path, view)('data/big');
    assert.equal(wasi.fd_seek(fd, 7n, 0, 24), 0);
    bytes[32] = 99;
    view.setUint32(8, 32, true); view.setUint32(12, 1, true);
    assert.equal(wasi.fd_write(fd, 8, 1, 16), 0);
    assert.equal(tree.lazy.size, 0);
    assert.equal(entry.log.closed, 1);
    tree.flush();
  });
  assert.deepEqual(writes, [['/data/big', 5 * 1024 * 1024, 0, 99]]);
  assert.equal(entry.log.bytes, 5 * 1024 * 1024);
});

test('truncating or unlinking a lazy file never reads it', async (t) => {
  const tree = new Tree(), a = source(), b = source();
  tree.writeLazy('/data/a', a);
  tree.writeLazy('/data/b', b);
  const writes = [];
  tree.watch('/data', (path, bytes) => { writes.push([path, bytes && bytes.length]); return true; });
  await runGuest(t, tree, (wasi, path, bytes, view) => {
    opener(wasi, path, view)('data/a', 8);
    assert.equal(wasi.path_unlink_file(...path(64, 'data/b')), 0);
    tree.flush();
  });
  assert.equal(a.log.bytes + b.log.bytes, 0);
  assert.equal(a.log.closed + b.log.closed, 2);
  assert.deepEqual(writes, [['/data/a', 0]]);
});

test('renaming a lazy file keeps its bytes at the new name', async (t) => {
  const tree = new Tree(), entry = source(6 * 1024 * 1024);
  tree.writeLazy('/data/a', entry);
  await runGuest(t, tree, (wasi, path) => {
    assert.equal(wasi.path_rename(...path(64, 'data/a'), ...path(128, 'data/b')), 0);
  });
  assert.equal(tree.read('/data/b').length, 6 * 1024 * 1024);
  assert.equal(tree.read('/data/b')[300], 300 & 255);
  assert.equal(tree.read('/data/a'), undefined);
});

test('files under the threshold stay ordinary bytes in loadData', async (t) => {
  const key = 'relift_save_v1_n64_' + 'c2'.repeat(32);
  const bytes = programBytes([key, 'relift_save_flush']);
  const scope = await dataScope(new WebAssembly.Module(bytes), bytes);
  const files = new Map();
  const file = (data, sync) => ({
    kind: 'file', getFile: async () => new Blob([data]),
    ...(sync ? { createSyncAccessHandle: async () => sync(data) } : {}),
  });
  const directory = (children) => ({
    kind: 'directory', entries: () => children.entries(),
    async getDirectoryHandle(name) { return children.get(name) ?? (children.set(name, directory(new Map())), children.get(name)); },
  });
  const root = directory(files);
  Object.defineProperty(navigator, 'storage', { configurable: true, value: { getDirectory: () => root } });
  t.after(() => { delete navigator.storage; });
  const big = new Uint8Array(LAZY_DATA_BYTES);
  big[9] = 7;
  let closed = 0;
  const sync = (data) => ({
    read(into, { at }) { const n = Math.min(into.length, data.length - at); into.set(data.subarray(at, at + n)); return n; },
    close() { closed++; },
  });
  const inner = new Map([['small', file(Uint8Array.of(1, 2))], ['large', file(big, sync)]]);
  files.set(scope.root, directory(inner));
  const plain = await loadData(scope);
  assert.deepEqual(plain.map(([p, b]) => [p, b.length]), [['/data/small', 2], ['/data/large', LAZY_DATA_BYTES]]);
  const lazy = await loadData(scope, { lazy: true });
  assert.deepEqual(lazy[0], ['/data/small', Uint8Array.of(1, 2)]);
  assert.equal(lazy[1][1].size, LAZY_DATA_BYTES);
  assert.equal(lazy[1][1].read(8, 3)[1], 7);
  lazy[1][1].close(); lazy[1][1].close();
  assert.equal(closed, 1);
  inner.set('large', file(big));
  await assert.rejects(loadData(scope, { lazy: true }), /cannot read large game files on demand/);
  assert.deepEqual((await loadData(scope)).length, 2);
});
