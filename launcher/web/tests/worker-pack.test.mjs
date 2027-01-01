import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { runInNewContext } from 'node:vm';
import { test } from 'node:test';
import { setTimeout as delay } from 'node:timers/promises';

async function startBuild(t, fetch, storage, id = 1, input = {}) {
  t.mock.method(globalThis, 'fetch', fetch);
  Object.defineProperty(navigator, 'storage', { configurable: true, value: { estimate: async () => ({ quota: 1024 ** 3, usage: 0 }), ...storage } });
  if (!('onmessage' in globalThis)) globalThis.onmessage = undefined;
  const replies = [];
  globalThis.postMessage = (reply) => replies.push(reply);
  t.after(() => { delete navigator.storage; delete globalThis.postMessage; });
  await import(`../worker.js?${encodeURIComponent(t.name)}`);
  const build = onmessage({ data: { op: 'build', id, sab: new SharedArrayBuffer(16), packs: { toolchain: '/tc', runtime: '/runtime', relift: '/relift' }, ...input } });
  return { build, replies };
}

for (const [name, guest] of [['demo.gba', 'gba'], ['demo.Z64', 'n64'], ['demo.v64', 'n64'], ['demo.n64', 'n64'], ['demo.SV', 'supervision']]) {
  test(`published worker loads the ${guest} runtime for ${name}`, async (t) => {
    const page = readFileSync(new URL('../index.html', import.meta.url), 'utf8');
    const window = {};
    runInNewContext(page.match(/<script>([\s\S]*?)<\/script>/)[1], { window });
    const requests = [];
    const { build, replies } = await startBuild(t, async (url) => {
      requests.push(url);
      if (url === './packs/toolchain/manifest.json') return Response.json({ files: [] });
      if (url === `./packs/runtime-${guest}/manifest.json`) {
        return Response.json({ guest, target: 'wasm32-wasip1', version: '1', files: [] });
      }
      return new Response(null, { status: 503 });
    }, {}, 1, { packs: window.RELIFT_PACKS, rom: { name } });
    await build;
    assert.deepEqual(requests, ['./packs/toolchain/manifest.json', `./packs/runtime-${guest}/manifest.json`,
      './packs/relift.wasm'], replies.at(-1).error);
  });
}

const digest = async (bytes) => Buffer.from(await crypto.subtle.digest('SHA-256', bytes)).toString('hex');
const settle = () => new Promise(setImmediate);

for (const enabled of [true, false, undefined]) {
  test(`N64 Transfer Pak request ${enabled} selects only its runtime and cache`, async (t) => {
    const bytes = Uint8Array.of(enabled === true ? 1 : 2);
    const devices = 'lib/librelift_gb_devices.a';
    const archive = { path: devices, size: 1, sha256: await digest(bytes) };
    const packs = { toolchain: '/tc', runtimes: { n64: '/n64' }, n64TransferPak: '/tpak', relift: '/relift' };
    const base = enabled === true ? '/tpak' : '/n64';
    const requests = [];
    const directories = [];
    const dir = {
      getDirectoryHandle: async (name) => { directories.push(name); return dir; },
      getFileHandle: async () => { throw new DOMException('Not cached', 'NotFoundError'); },
    };
    const { build, replies } = await startBuild(t, async (url) => {
      requests.push(url);
      if (url === '/tc/manifest.json') return Response.json({ files: [] });
      if (url === `${base}/manifest.json`) return Response.json({ guest: 'n64', target: 'wasm32-wasip1',
        version: '1.0.0', defines: enabled === true ? ['-DRL_N64_GB_CART'] : [],
        ...(enabled === true ? { devices } : {}), files: [enabled === true ? archive : { ...archive, path: 'lib/runtime.a' }] });
      if (url.startsWith(`${base}/lib/`)) return new Response(bytes);
      return new Response(null, { status: 503 });
    }, { getDirectory: async () => dir }, 1, { packs, rom: { name: 'demo.Z64' }, n64TransferPak: enabled });
    await build;
    assert.deepEqual(requests, ['/tc/manifest.json', `${base}/manifest.json`,
      `${base}/${enabled === true ? devices : 'lib/runtime.a'}`, '/relift'], replies.at(-1).error);
    assert.ok(directories.includes(`${enabled === true ? 'transfer-pak-n64' : 'n64'}-1.0.0`), directories);
    assert.ok(!directories.includes(`${enabled === true ? 'n64' : 'transfer-pak-n64'}-1.0.0`), directories);
  });
}

for (const [name, guest, base, expected, requests] of [
  ['missing pack', 'n64', undefined, /No browser.*Transfer Pak/, []],
  ['non-N64 project', 'gba', '/tpak', /requires an N64 game/, []],
  ['stock manifest in optional slot', 'n64', '/tpak', /Expected an N64 Transfer Pak runtime/, ['/tc/manifest.json', '/tpak/manifest.json']],
  ['stock URL in optional slot', 'n64', '/n64', /distinct.*runtime pack/, []],
]) test(`Transfer Pak build rejects ${name} without falling back`, async (t) => {
  const seen = [];
  const packs = { toolchain: '/tc', runtimes: { n64: '/n64', gba: '/gba' }, n64TransferPak: base, relift: '/relift' };
  const { build, replies } = await startBuild(t, async (url) => {
    seen.push(url);
    return Response.json({ guest, target: 'wasm32-wasip1', version: '1.0.0', defines: [], files: [] });
  }, {}, 1, { packs, projectFiles: [{ path: 'relift.toml', bytes: Uint8Array.of(1) }],
    projectGuest: guest, n64TransferPak: true });
  await build;
  assert.match(replies.at(-1).error, expected);
  assert.deepEqual(seen, requests);
});

for (const asset of ['relift.wasm', 'pack file']) test(`${asset} reports arriving bytes before EOF and throttles fast chunks`, async (t) => {
  const bytes = Uint8Array.of(1, 2, 3, 4);
  const header = { path: 'resource/header.h', size: bytes.length, sha256: await digest(bytes) };
  t.mock.timers.enable({ apis: ['Date', 'setTimeout'], now: 0 });
  t.mock.method(performance, 'now', () => Date.now());
  const stream = new ReadableStream({ start(controller) {
    for (const [i, ms] of [30_000, 30_001, 60_000, 90_000].entries()) {
      setTimeout(() => controller.enqueue(bytes.subarray(i, i + 1)), ms);
    }
    setTimeout(() => controller.close(), 120_000);
  }});
  const { build, replies } = await startBuild(t, async (url) => {
    if (url === '/tc/manifest.json') return Response.json({ version: 'tc', files: asset === 'pack file' ? [header] : [] });
    if (url === '/tc/' + header.path || url === '/relift') return new Response(stream);
    if (url === '/runtime/manifest.json' && asset === 'relift.wasm') return Response.json({ files: [] });
    return new Response(null, { status: 503 });
  }, { getDirectory: async () => { throw new DOMException('No storage', 'NotSupportedError'); } }, 5);
  const byteReports = () => replies.filter((reply) => reply.progress && 'bytes' in reply);
  let manifestReports = 0;
  const reports = () => byteReports().slice(manifestReports);
  try {
    await settle();
    manifestReports = byteReports().length;
    assert.equal(manifestReports, 1, 'only manifest bytes have arrived so far');
    t.mock.timers.tick(30_000);
    await settle();
    assert.deepEqual(reports(), [{ id: 5, progress: true, bytes: 1 }]);
    t.mock.timers.tick(1);
    await settle();
    assert.equal(reports().length, 1, 'one millisecond is inside the throttle interval');
    t.mock.timers.tick(29_999);
    await settle();
    assert.deepEqual(reports().map(({ bytes }) => bytes), [1, 3]);
    t.mock.timers.tick(30_000);
    await settle();
    assert.deepEqual(reports().map(({ bytes }) => bytes), [1, 3, 4]);
  } finally {
    t.mock.timers.tick(120_000);
    await build;
  }
});

test('consecutive slow OPFS writes do not delay proceeding to the runtime pack', async (t) => {
  const bytes = Uint8Array.of(42);
  const sha256 = await digest(bytes);
  // More files than the six pack lanes, so awaiting writes holds up later fetches too.
  const files = Array.from({ length: 12 }, (_, i) => ({ path: `resource/header${i}.h`, size: 1, sha256 }));
  let closed = 0;
  let closedAtRuntimeRequest;
  let finish;
  const allClosed = new Promise((resolve) => { finish = resolve; });
  const dir = {
    getDirectoryHandle: async () => dir,
    getFileHandle: async (_name, options) => {
      if (!options?.create) throw new DOMException('Not cached', 'NotFoundError');
      return { createWritable: async () => ({
        async write(data) { assert.deepEqual(data, bytes); await delay(250); },
        async close() { if (++closed === files.length) finish(); },
      }) };
    },
  };
  const { build } = await startBuild(t, async (url) => {
    if (url === '/tc/manifest.json') return Response.json({ version: 'tc', files });
    if (url.startsWith('/tc/resource/')) return new Response(bytes);
    if (url === '/runtime/manifest.json') closedAtRuntimeRequest = closed;
    return new Response(null, { status: 503 });
  }, { getDirectory: async () => dir });
  await build;
  assert.ok(closedAtRuntimeRequest < files.length, `runtime request waited for all ${closedAtRuntimeRequest} writes`);
  await allClosed;
});

test('slow OPFS read misses cannot spend a fresh timeout on each pack', { timeout: 10000 }, async (t) => {
  const bytes = Uint8Array.of(42);
  const sha256 = await digest(bytes);
  const entry = (path) => ({ path, size: 1, sha256 });
  const started = performance.now();
  const readAttempts = [];
  const dir = {
    getDirectoryHandle: async () => dir,
    getFileHandle: async (name, options) => {
      if (options?.create) return { createWritable: async () => ({ write: async () => {}, close: async () => {} }) };
      readAttempts.push(name);
      await delay(2400);
      throw new DOMException('Not cached', 'NotFoundError');
    },
  };
  let reachedRelift;
  const { build, replies } = await startBuild(t, async (url) => {
    if (url === '/tc/manifest.json') return Response.json({ version: 'tc', files: [entry('resource/header.h')] });
    if (url === '/runtime/manifest.json') return Response.json({ version: 'rt', files: [entry('runtime.a')] });
    if (url === '/relift') {
      reachedRelift = Math.round(performance.now() - started);
      return new Response(null, { status: 503 });
    }
    return new Response(bytes);
  }, { getDirectory: async () => dir });
  await build;
  assert.equal(replies.at(-1).error, 'Could not download relift (HTTP 503).');
  assert.ok(reachedRelift < 2400, `waiting on OPFS reads (${readAttempts.join(', ')}) delayed relift to ${reachedRelift} ms`);
  assert.deepEqual(readAttempts, ['header.h'], 'a spent cache-read budget bypasses OPFS for subsequent packs');
});

test('a pack over the remaining quota streams from the network without opening cache writers', async (t) => {
  const bytes = Uint8Array.of(42);
  const header = { path: 'resource/header.h', size: 1, sha256: await digest(bytes) };
  // The compiler is fetched later but is part of the toolchain's admission size.
  const clang = { path: 'bin/clang.wasm', size: 100 * 1024 ** 2 };
  const writes = [];
  const dir = {
    getDirectoryHandle: async () => dir,
    getFileHandle: async (name, options) => {
      if (!options?.create) throw new DOMException('Not cached', 'NotFoundError');
      writes.push(name);
      return { createWritable: async () => ({ async write() {}, async close() {} }) };
    },
  };
  const requests = [];
  const { build, replies } = await startBuild(t, async (url) => {
    requests.push(url);
    if (url === '/tc/manifest.json') return Response.json({ version: 'tc', clang: clang.path, files: [header, clang] });
    if (url === '/tc/' + header.path) return new Response(bytes);
    return new Response(null, { status: 503 });
  }, { getDirectory: async () => dir, estimate: async () => ({ quota: 128 * 1024 ** 2, usage: 48 * 1024 ** 2 }) });
  await build;
  await settle();
  assert.deepEqual(requests, ['/tc/manifest.json', '/tc/' + header.path, '/runtime/manifest.json']);
  assert.equal(replies.at(-1).error, 'Could not download manifest.json (HTTP 503).');
  assert.deepEqual(writes, [], 'an oversized pack must not write even its small files');
});

// Inject browser I/O at the Worker boundary, not a fake implementation of the pack loader.
test('a cold header whose OPFS write never settles cannot block the runtime pack request', { timeout: 1500 }, async (t) => {
  const bytes = Uint8Array.of(42);
  const sha256 = await digest(bytes);
  const header = { path: 'resource/include/serializeintrin.h', size: 1, sha256 };
  const requests = [];
  let opened;
  const attemptedWrite = new Promise((resolve) => { opened = resolve; });
  const hang = () => { opened(); return new Promise(() => {}); };
  const dir = {
    getDirectoryHandle: async () => dir,
    getFileHandle: async (_name, options) => {
      if (!options?.create) throw new DOMException('Not cached', 'NotFoundError');
      return { createSyncAccessHandle: hang, createWritable: hang };
    },
  };
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const { build, replies } = await startBuild(t, async (url) => {
    requests.push(url);
    if (url === '/tc/manifest.json') return Response.json({ version: 'tc', files: [header] });
    if (url === '/tc/' + header.path) return new Response(bytes);
    // A sentinel ends the real build immediately after the runtime request.
    return new Response(null, { status: 503 });
  }, { getDirectory: async () => dir });
  await attemptedWrite;
  try {
    await settle();
    assert.ok(requests.includes('/runtime/manifest.json'), `runtime not requested while OPFS stalled: ${JSON.stringify({ requests, replies })}`);
  } finally {
    t.mock.timers.tick(10_000);
    await build;
  }
});

for (const [message, plain, kind] of [
  ['Build stopped.', 'Build stopped.'],
  ['WebAssembly.instantiate(): Out of memory: wasm memory', 'The browser ran out of memory while compiling.', 'out-of-memory'],
]) test(`worker failure reports plain text separately from its stack: ${plain}`, async (t) => {
  const failure = new Error(message);
  const { build, replies } = await startBuild(t, async () => { throw failure; }, {}, 17);
  await build;
  const reply = replies.at(-1);
  assert.equal(reply.id, 17);
  assert.equal(reply.error, plain);
  assert.equal(reply.errorKind, kind);
  assert.equal(reply.stack, failure.stack);
  assert.match(reply.stack, /\n\s+at /);
});
