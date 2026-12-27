// Runs the page's WASI host under Node against the real toolchain pack when
// RELIFT_TC names its unpacked folder; skipped otherwise.
import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';
import { runWasi, Tree } from '../wasi-host.js';

const tc = process.env.RELIFT_TC;
// Missing inputs skip locally and fail under RELIFT_CI, like the other e2e tests.
const missing = ['RELIFT_TC'].filter((n) => !process.env[n]);
if (missing.length && process.env.RELIFT_CI) throw new Error('missing inputs: ' + missing.join(', '));
const skip = missing.length ? 'missing ' + missing.join(', ') : false;

function loadTree(dir, into, prefix) {
  for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
    const p = prefix + '/' + e.name;
    if (e.isDirectory()) { into.mkdir(p); loadTree(dir + '/' + e.name, into, p); }
    else into.write(p, new Uint8Array(fs.readFileSync(dir + '/' + e.name)));
  }
}

test('a tree keeps files and folders by absolute path', () => {
  const t = new Tree();
  t.write('/w/a/b.txt', new Uint8Array([1, 2, 3]));
  assert.deepEqual([...t.read('/w/a/b.txt')], [1, 2, 3]);
  assert.equal(t.isDir('/w/a'), true);
  assert.deepEqual(t.list('/w'), ['a']);
  assert.equal(t.read('/w/zzz'), undefined);
  t.remove('/w/a');
  assert.equal(t.isDir('/w/a'), false);
});

// Stand in for the guest only, exercising the host's actual WASI imports and memory layout.
async function runGuest(t, tree, start, shared = false) {
  const memory = new WebAssembly.Memory({ initial: 1, maximum: 1, shared });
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

test('unsupported WASI imports return ENOSYS rather than success', async (t) => {
  const tree = new Tree();
  tree.write('/file', Uint8Array.of(7));
  await runGuest(t, tree, (wasi, path, bytes, view) => {
    const [dir, ptr, len] = path(64, 'file');
    assert.equal(wasi.path_open(dir, 0, ptr, len, 0, 0n, 0n, 0, 0), 0);
    const fd = view.getUint32(0, true);
    const enosys = 52;
    assert.equal(wasi.fd_fdstat_set_flags(fd, 2), enosys);
    assert.equal(wasi.fd_fdstat_set_rights(fd, 0n, 0n), enosys);
    assert.equal(wasi.fd_filestat_set_times(fd, 0n, 0n, 1), enosys);
    assert.equal(wasi.path_filestat_set_times(dir, 0, ptr, len, 0n, 0n, 1), enosys);
    assert.equal(wasi.fd_allocate(fd, 0n, 16n), enosys);
    assert.deepEqual(tree.read('/file'), Uint8Array.of(7));
  });
});

test('poll packs due clocks and descriptor errors without inventing readiness', async (t) => {
  await runGuest(t, new Tree(), (wasi, _path, bytes, v) => {
    const put = (i, data, type, clock, timeout, flags) => {
      const p = 128 + i * 48;
      v.setBigUint64(p, data, true);
      v.setUint8(p + 8, type);
      v.setUint32(p + 16, clock, true);
      v.setBigUint64(p + 24, timeout, true);
      v.setUint16(p + 40, flags, true);
    };
    wasi.clock_time_get(0, 0n, 16);
    const realtime = v.getBigUint64(16, true);
    put(0, 0x123456789abcdffen, 0, 0, realtime, 1);
    put(1, 5n, 0, 1, 60000000000n, 0);
    put(2, 7n, 1, 123, 0n, 0);
    put(3, 9n, 2, 1, 0n, 0);
    put(4, 11n, 0, 9, 0n, 0);
    bytes.fill(0xa5, 512, 672);
    assert.equal(wasi.poll_oneoff(128, 512, 5, 32), 0);
    assert.equal(v.getUint32(32, true), 4);
    const events = Array.from({ length: 4 }, (_, i) => {
      const p = 512 + i * 32;
      assert.deepEqual(bytes.slice(p + 11, p + 32), new Uint8Array(21));
      return [v.getBigUint64(p, true), v.getUint16(p + 8, true), v.getUint8(p + 10)];
    });
    assert.deepEqual(events, [[0x123456789abcdffen, 0, 0], [7n, 8, 1], [9n, 58, 2], [11n, 28, 0]]);
    assert.deepEqual(bytes.slice(640, 672), new Uint8Array(32).fill(0xa5));
    assert.equal(wasi.poll_oneoff(128, 512, 0, 32), 28);
    assert.equal(wasi.poll_oneoff(65530, 512, 1, 32), 21);
  });
});

test('a synchronous page cannot block for a future clock', async (t) => {
  Object.defineProperty(globalThis, 'document', { value: {}, configurable: true });
  t.after(() => { delete globalThis.document; });
  await runGuest(t, new Tree(), (wasi, _path, _bytes, v) => {
    v.setBigUint64(128, 19n, true);
    v.setUint32(144, 1, true);
    v.setBigUint64(152, 1000000000n, true);
    assert.equal(wasi.poll_oneoff(128, 512, 1, 32), 0);
    assert.equal(v.getUint32(32, true), 1);
    assert.equal(v.getBigUint64(512, true), 19n);
    assert.equal(v.getUint16(520, true), 58);
  });
});

test('durable sync and rename report persistence failure and permit retry', async (t) => {
  const tree = new Tree(), attempts = [];
  tree.write('/data/save', Uint8Array.of(1));
  tree.write('/data/tmp', Uint8Array.of(7));
  let fail = true;
  tree.watch('/data', (path, bytes) => {
    attempts.push([path, bytes && [...bytes]]);
    return !fail;
  }, { durable: true });
  await runGuest(t, tree, (wasi, path, bytes, view) => {
    const [dir, ptr, len] = path(64, 'data/tmp');
    assert.equal(wasi.path_open(dir, 0, ptr, len, 0, 0n, 0n, 0, 0), 0);
    const fd = view.getUint32(0, true);
    bytes[32] = 9;
    view.setUint32(8, 32, true); view.setUint32(12, 1, true);
    assert.equal(wasi.fd_write(fd, 8, 1, 16), 0);
    assert.equal(wasi.fd_sync(fd), 29);
    fail = false;
    assert.equal(wasi.fd_sync(fd), 0);
    fail = true;
    assert.equal(wasi.path_rename(dir, ptr, len, ...path(128, 'data/save')), 29);
    assert.deepEqual(tree.read('/data/save'), Uint8Array.of(1));
    assert.deepEqual(tree.read('/data/tmp'), Uint8Array.of(9));
    fail = false;
    assert.equal(wasi.path_rename(dir, ptr, len, ...path(128, 'data/save')), 0);
    assert.deepEqual(tree.read('/data/save'), Uint8Array.of(9));
    assert.equal(tree.read('/data/tmp'), undefined);
  });
  assert.deepEqual(attempts.slice(0, 4), [
    ['/data/tmp', [9]], ['/data/tmp', [9]], ['/data/save', [9]], ['/data/save', [9]],
  ]);
});

test('durable unlink retires a previously synchronized temporary save', async t => {
  const tree = new Tree(), writes = [];
  tree.write('/data/tmp', Uint8Array.of(7));
  tree.watch('/data', (path, bytes) => { writes.push([path, bytes && [...bytes]]); return true; }, { durable: true });
  await runGuest(t, tree, (wasi, path) => {
    assert.equal(wasi.path_unlink_file(...path(64, 'data/tmp')), 0);
    tree.flush();
  });
  assert.deepEqual(writes, [['/data/tmp', null]]);
});

test('WASI paths decode only the requested UTF-8 bytes from shared memory', async (t) => {
  const decode = TextDecoder.prototype.decode;
  t.mock.method(TextDecoder.prototype, 'decode', function (bytes) {
    assert.ok(bytes.buffer instanceof ArrayBuffer, 'decoder requires unshared memory');
    assert.ok(bytes.byteLength < 16);
    return decode.call(this, bytes);
  });
  const tree = new Tree();
  tree.write('/café', Uint8Array.of(42));
  await runGuest(t, tree, (wasi, path, bytes, view) => {
    bytes.fill(33, 15, 60);
    const [dir, p, n] = path(16, 'café');
    const [, dest, len] = path(32, 'dir/new');
    assert.equal(wasi.path_open(dir, 0, p, n, 0, 0n, 0n, 0, 0), 0);
    assert.equal(wasi.fd_close(view.getUint32(0, true)), 0);
    assert.equal(wasi.path_filestat_get(dir, 0, p, n, 64), 0);
    assert.equal(wasi.path_create_directory(dir, dest, 3), 0);
    assert.equal(wasi.path_rename(dir, p, n, dir, dest, len), 0);
    assert.deepEqual(tree.read('/dir/new'), Uint8Array.of(42));
    assert.equal(wasi.path_unlink_file(dir, dest, len), 0);
    assert.equal(wasi.path_remove_directory(dir, dest, 3), 0);
  }, true);
  assert.deepEqual(tree.list('/'), []);
});

test('an atomic save flushes only the replacement bytes at the final path', async (t) => {
  const tree = new Tree(), writes = [];
  const save = 'data/relift/save/demo.sav', tmp = save + '.1-0.tmp';
  tree.write('/' + save, Uint8Array.of(1, 2, 3, 4));
  tree.watch('/data', (name, data) => writes.push([name, data]));
  await runGuest(t, tree, (wasi, path, bytes, view) => {
    const [dir, ptr, len] = path(64, tmp);
    assert.equal(wasi.path_open(dir, 0, ptr, len, 1, 64n, 0n, 0, 0), 0);
    const fd = view.getUint32(0, true);
    bytes.set([9, 8], 32);
    view.setUint32(8, 32, true);
    view.setUint32(12, 2, true);
    assert.equal(wasi.fd_write(fd, 8, 1, 16), 0);
    assert.equal(wasi.fd_close(fd), 0);
    assert.equal(wasi.path_rename(dir, ptr, len, ...path(128, save)), 0);
  });
  assert.equal(tree.read(tmp), undefined);
  assert.deepEqual(tree.read(save), Uint8Array.of(9, 8));
  assert.deepEqual(writes, []);
  tree.flush();
  assert.deepEqual(writes, [['/' + save, Uint8Array.of(9, 8)]]);
  tree.flush();
  assert.equal(writes.length, 1);
});

test('missing, same-path and unwatched renames do not queue a save', async (t) => {
  const tree = new Tree(), writes = [];
  const save = 'data/relift/save/demo.sav';
  tree.write(save, Uint8Array.of(5));
  tree.write('database/a', Uint8Array.of(6));
  tree.watch('/data', (name, data) => writes.push([name, data]));
  await runGuest(t, tree, (wasi, path) => {
    const rename = (from, to) => wasi.path_rename(...path(64, from), ...path(128, to));
    assert.equal(rename('data/missing', save), 44); // ENOENT
    assert.equal(rename(save, './' + save), 0);
    assert.equal(rename('database/a', 'database/b'), 0);
  });
  tree.flush();
  assert.deepEqual(writes, []);
  assert.deepEqual(tree.read(save), Uint8Array.of(5));
  assert.deepEqual(tree.read('database/b'), Uint8Array.of(6));
});

// Flush between guest operations, as the launcher does on frame input.
async function saveGuest(t, start) {
  const tree = new Tree(), writes = [];
  tree.write('/data/save', Uint8Array.of(1, 2));
  tree.watch('/data', (name, data) => writes.push([name, data && [...data]]));
  await runGuest(t, tree, (wasi, path, bytes, view) => {
    const open = (name, flags = 0) => {
      const [dir, ptr, len] = path(64, name);
      assert.equal(wasi.path_open(dir, 0, ptr, len, flags, 64n, 0n, 0, 0), 0);
      return view.getUint32(0, true);
    };
    const write = (fd, value) => {
      bytes[32] = value;
      view.setUint32(8, 32, true);
      view.setUint32(12, 1, true);
      assert.equal(wasi.fd_write(fd, 8, 1, 16), 0);
    };
    start({ wasi, open, write, path, tree, writes });
  });
  tree.flush();
  return { tree, writes };
}

for (const close of [true, false]) {
  test(`${close ? 'close' : 'exit'} does not republish a flushed save`, async (t) => {
    const { writes } = await saveGuest(t, ({ wasi, open, write, tree, writes }) => {
      const fd = open('data/save');
      write(fd, 9);
      tree.flush();
      assert.deepEqual(writes, [['/data/save', [9, 2]]]);
      if (close) assert.equal(wasi.fd_close(fd), 0);
    });
    assert.deepEqual(writes, [['/data/save', [9, 2]]]);
  });
}

test('empty creation and truncation persist at the next flush, not again on close', async (t) => {
  const { writes } = await saveGuest(t, ({ wasi, open, tree, writes }) => {
    const old = open('data/save');
    const truncated = open('data/save', 8);
    open('data/empty', 1);
    tree.flush();
    assert.deepEqual(writes, [['/data/save', []], ['/data/empty', []]]);
    assert.equal(wasi.fd_close(truncated), 0);
    assert.equal(wasi.fd_close(old), 0);
  });
  assert.equal(writes.length, 2);
});

test('an open temporary file follows rename, including writes after publication', async (t) => {
  const { tree, writes } = await saveGuest(t, ({ wasi, open, write, path, tree }) => {
    const tmp = open('data/tmp', 1);
    write(tmp, 7);
    assert.equal(wasi.path_rename(...path(64, 'data/tmp'), ...path(128, 'data/save')), 0);
    tree.flush();
    write(tmp, 8);
    assert.equal(wasi.fd_close(tmp), 0);
  });
  assert.equal(tree.read('data/tmp'), undefined);
  assert.deepEqual(writes, [['/data/save', [7]], ['/data/save', [7, 8]]]);
});

test('rename publishes the replacement before retiring an already flushed source', async (t) => {
  const { writes } = await saveGuest(t, ({ wasi, open, write, path, tree }) => {
    const old = open('data/save');
    const tmp = open('data/tmp', 1);
    write(tmp, 7);
    tree.flush();
    assert.equal(wasi.path_rename(...path(64, 'data/tmp'), ...path(128, 'data/save')), 0);
    write(tmp, 8);
    write(old, 9);
    tree.flush();
  });
  assert.deepEqual(writes, [['/data/tmp', [7]], ['/data/save', [7, 8]], ['/data/tmp', null]]);
});

test('reusing the temp name before flush retires only its published version', async (t) => {
  const { writes } = await saveGuest(t, ({ wasi, open, write, path, tree }) => {
    const rename = (from, to) => assert.equal(wasi.path_rename(...path(64, from), ...path(128, to)), 0);
    write(open('data/tmp', 1), 7);
    tree.flush();
    rename('data/tmp', 'data/intermediate');
    rename('data/intermediate', 'data/save');
    write(open('data/tmp', 1), 8);
    rename('data/tmp', 'data/other');
  });
  assert.deepEqual(writes, [
    ['/data/tmp', [7]], ['/data/save', [7]], ['/data/tmp', null], ['/data/other', [8]],
  ]);
});

test('writes to an overwritten open destination cannot replace the new save', async (t) => {
  const { tree, writes } = await saveGuest(t, ({ wasi, open, write, path, tree }) => {
    const old = open('data/save');
    const tmp = open('data/tmp', 1);
    write(tmp, 7);
    assert.equal(wasi.path_rename(...path(64, 'data/tmp'), ...path(128, 'data/save')), 0);
    tree.flush();
    write(old, 9);
    assert.equal(wasi.fd_filestat_set_size(old, 0n), 0);
  });
  assert.deepEqual(tree.read('data/save'), Uint8Array.of(7));
  assert.deepEqual(writes, [['/data/save', [7]]]);
});

test('an open descriptor cannot recreate an unlinked save', async (t) => {
  const { tree, writes } = await saveGuest(t, ({ wasi, path, open, write }) => {
    const old = open('data/save');
    assert.equal(wasi.path_unlink_file(...path(64, 'data/save')), 0);
    write(old, 4);
  });
  assert.equal(tree.read('data/save'), undefined);
  assert.deepEqual(writes, []);
});

test('non-mutating file operations do not republish a save', async (t) => {
  const { writes } = await saveGuest(t, ({ wasi, open, tree }) => {
    const fd = open('data/save');
    assert.equal(wasi.fd_write(fd, 8, 0, 16), 0);
    assert.equal(wasi.fd_pwrite(fd, 8, 1, 8n, 16), 0); // zero-length iovec beyond EOF
    assert.equal(wasi.fd_filestat_set_size(fd, 2n), 0);
    tree.flush();
    assert.equal(wasi.fd_close(fd), 0);
    open('data/save');
  });
  assert.deepEqual(writes, []);
});

test('a second open handle cannot restore bytes discarded by a truncate', async (t) => {
  const { tree, writes } = await saveGuest(t, ({ open, write, tree }) => {
    const fd = open('data/save');
    open('data/save', 8);
    tree.flush();
    write(fd, 7);
  });
  assert.deepEqual(tree.read('data/save'), Uint8Array.of(7));
  assert.deepEqual(writes, [['/data/save', []], ['/data/save', [7]]]);
});

test('clang.wasm compiles C and wasm-ld.wasm links it in the host', { skip }, async () => {
  const tree = new Tree();
  tree.mkdir('/tc');
  for (const sub of ['sysroot', 'resource']) { tree.mkdir('/tc/' + sub); loadTree(tc + '/' + sub, tree, '/tc/' + sub); }
  tree.write('/w/main.c', new TextEncoder().encode('#include <stdio.h>\nint main(void){puts("hello from the page");return 0;}\n'));
  const preopens = { '/tc': '/tc', '/w': '/w', '.': '/w' };
  const clang = await WebAssembly.compile(fs.readFileSync(tc + '/bin/clang.wasm'));
  const cc = await runWasi({ module: clang, args: ['clang', '--target=wasm32-wasip1', '--sysroot=/tc/sysroot', '-resource-dir', '/tc/resource', '-mtail-call', '-std=gnu11', '-O2', '-c', '/w/main.c', '-o', '/w/main.o'], tree, preopens });
  assert.equal(cc.code, 0, cc.stderr);
  assert.ok(tree.read('/w/main.o').length > 100);
  const lld = await WebAssembly.compile(fs.readFileSync(tc + '/bin/wasm-ld.wasm'));
  const ld = await runWasi({ module: lld, args: ['wasm-ld', '-o', '/w/out.wasm', '/tc/sysroot/lib/wasm32-wasip1/crt1-command.o', '/w/main.o', '-L/tc/sysroot/lib/wasm32-wasip1', '-lc', '/tc/resource/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a', '--gc-sections', '-z', 'stack-size=1048576'], tree, preopens });
  assert.equal(ld.code, 0, ld.stderr);
  const prog = await WebAssembly.compile(tree.read('/w/out.wasm'));
  const run = await runWasi({ module: prog, args: ['out'], tree, preopens });
  assert.equal(run.code, 0);
  assert.equal(run.stdout, 'hello from the page\n');
});
