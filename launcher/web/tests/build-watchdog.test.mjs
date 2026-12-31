import assert from 'node:assert/strict';
import { test } from 'node:test';
import { Tree } from '../wasi-host.js';

const IDLE = 120_000;
async function page(t) {
  const instances = [];
  let peak = 0;
  globalThis.window = globalThis;
  globalThis.document = { baseURI: new URL('../', import.meta.url).href };
  globalThis.location = new URL(document.baseURI);
  globalThis.addEventListener = () => {};
  globalThis.Worker = class {
    constructor() {
      instances.push(this);
      peak = Math.max(peak, instances.filter(w => !w.terminated).length);
    }
    postMessage(msg) { this.lastMessage = msg; this.id = msg.id; }
    terminate() { this.terminated = true; }
    report(data) { this.onmessage({ data: { id: this.id, ...data } }); }
  };
  globalThis.RELIFT_PACKS = {};
  t.mock.timers.enable({ apis: ['setTimeout'] });
  const bridge = await import(`../bridge.js?${encodeURIComponent(t.name)}`);
  const replies = [];
  const build = () => bridge.relift_build('pad.gb', Uint8Array.of(1), reply => replies.push(reply));
  return { ...bridge, instances, replies, build, peakLive: () => peak, tick: (ms) => t.mock.timers.tick(ms) };
}

test('compilerIdentity sees the live worker digest without sending work or delaying retirement', async t => {
  const p = await page(t);
  const cold = p.compilerIdentity();
  assert.ok(cold instanceof Promise);
  assert.equal(await cold, '');
  const stamped = 'de'.repeat(32);
  for (const invalid of [null, {}, 1, stamped.toUpperCase(), stamped + '\n', 'f'.repeat(63), 'g'.repeat(64)]) {
    window.RELIFT_PACKS.compilerSha256 = invalid;
    assert.equal(await p.compilerIdentity(), '');
  }
  window.RELIFT_PACKS.compilerSha256 = stamped;
  assert.equal(await p.compilerIdentity(), stamped);
  assert.equal(p.instances.length, 0);
  p.build();
  const worker = p.instances[0];
  const build = worker.lastMessage;
  assert.equal(await p.compilerIdentity(), stamped);
  const compilerSha256 = 'ab'.repeat(32);
  worker.report({ id: undefined, compilerSha256: 'invalid' });
  assert.equal(await p.compilerIdentity(), stamped);
  worker.report({ id: undefined, compilerSha256 });
  assert.equal(await p.compilerIdentity(), compilerSha256);
  assert.equal(worker.lastMessage, build);
  worker.report({ done: { program: Uint8Array.of(1), compilerSha256 } });
  assert.equal(worker.terminated, true);
  assert.equal(await p.compilerIdentity(), stamped);
  p.build();
  worker.report({ id: undefined, compilerSha256 });
  assert.equal(await p.compilerIdentity(), stamped, 'ignore the retired worker');
  p.instances[1].report({ done: { program: Uint8Array.of(2) } });
  assert.equal(p.instances.length, 2);
});

test('successful builds forward the worker compiler digest to the launcher', async t => {
  const p = await page(t);
  p.build();
  const compilerSha256 = 'ab'.repeat(32);
  p.instances[0].report({ done: { program: Uint8Array.of(1), compilerSha256 } });
  assert.deepEqual(p.replies, [{ done: Uint8Array.of(1), compilerSha256 }]);
});

test('build with no progress fails once and a retry uses a fresh worker', async (t) => {
  const p = await page(t);
  p.build();
  const old = p.instances[0];
  p.tick(IDLE - 1);
  assert.deepEqual(p.replies, []);
  p.tick(1);
  assert.deepEqual(p.replies, [{ error: 'The browser build stopped making progress.' }]);
  assert.equal(old.terminated, true);
  old.report({ done: { program: Uint8Array.of(1) } });
  assert.equal(p.replies.length, 1);
  p.build();
  assert.equal(p.instances.length, 2);
  p.instances[1].report({ done: { program: Uint8Array.of(2) } });
  p.tick(IDLE);
  assert.deepEqual(p.replies.at(-1), { done: Uint8Array.of(2) });
  assert.equal(p.replies.length, 2);
  assert.equal(p.instances[1].terminated, true, 'completed retry releases its worker');
});

test('a new build waits for a successful worker to drain and terminate', async (t) => {
  const p = await page(t);
  const build = p.build();
  const old = p.instances[0];
  const cli = [];
  p.relift_exec([], null, [], reply => cli.push(reply));
  old.report({ id: build.id, done: { program: Uint8Array.of(1) } });
  assert.equal(old.terminated, undefined, 'let the remaining CLI call drain');
  p.tick(IDLE - 1);
  p.build();
  assert.equal(p.instances.length, 1, 'no replacement while the previous worker drains');
  p.tick(1);
  assert.equal(old.terminated, true);
  assert.equal(cli[0]?.error, 'The browser build stopped making progress.');
  assert.equal(p.instances.length, 2);
  assert.equal(p.peakLive(), 1);
  p.instances[1].report({ done: { program: Uint8Array.of(2) } });
  assert.deepEqual(p.replies.at(-1), { done: Uint8Array.of(2) });
  assert.equal(p.instances[1].terminated, true);
});

test('a build error retires its worker before an immediate retry even with an outstanding CLI call', async (t) => {
  const p = await page(t);
  const build = p.build();
  const old = p.instances[0];
  const cli = [];
  p.relift_exec([], null, [], reply => cli.push(reply));
  old.report({ id: build.id, error: 'Build failed.' });
  p.build();
  assert.equal(old.terminated, true);
  assert.equal(p.instances.length, 2);
  assert.equal(p.peakLive(), 1, 'replacement must never overlap the old worker');
  assert.equal(cli.length, 1, 'the abandoned CLI call settles once');
  p.instances[1].report({ done: { program: Uint8Array.of(2) } });
  assert.deepEqual(p.replies, [{ error: 'Build failed.' }, { done: Uint8Array.of(2) }]);
});

test('an acknowledged pause outlives a concurrent CLI deadline', async (t) => {
  const p = await page(t);
  const ctl = p.build();
  const worker = p.instances[0];
  p.relift_build_control(ctl, 1, 0);
  Atomics.store(ctl.ctl, 0, 1);
  worker.report({ id: ctl.id, held: true });
  const cli = [];
  p.relift_exec([], null, [], reply => cli.push(reply));
  const cliId = worker.id;
  p.tick(IDLE);
  assert.equal(cli.length, 1);
  assert.match(cli[0].error, /stopped making progress/);
  assert.deepEqual(p.replies, []);
  assert.equal(worker.terminated, undefined);
  worker.report({ id: cliId, done: { code: 0 } });
  assert.equal(cli.length, 1, 'ignore late replies for timed-out requests');
  p.relift_build_control(ctl, 0, 0);
  Atomics.store(ctl.ctl, 0, 0);
  worker.report({ id: ctl.id, done: { program: Uint8Array.of(2) } });
  assert.deepEqual(p.replies, [{ done: Uint8Array.of(2) }]);
});

test('an active build with recent byte progress outlives a concurrent CLI deadline', async (t) => {
  const p = await page(t);
  const ctl = p.build();
  const worker = p.instances[0];
  const cli = [];
  p.relift_exec([], null, [], reply => cli.push(reply));
  p.tick(IDLE - 1);
  worker.report({ id: ctl.id, progress: true, bytes: 1024 });
  p.tick(1);
  assert.equal(cli.length, 1);
  assert.deepEqual(p.replies, []);
  assert.equal(worker.terminated, undefined);
  worker.report({ id: ctl.id, done: { program: Uint8Array.of(2) } });
  assert.deepEqual(p.replies, [{ done: Uint8Array.of(2) }]);
});

for (const op of ['build', 'cli']) test(`an advancing ${op} download outlives the idle timeout`, async (t) => {
  const p = await page(t);
  let now = 0;
  t.mock.method(performance, 'now', () => now);
  let stream;
  const body = new ReadableStream({ start(controller) { stream = controller; } });
  t.mock.method(globalThis, 'fetch', async (url) => url === '/relift'
    ? new Response(body)
    : Response.json({ files: [] }));
  window.RELIFT_PACKS = { toolchain: '/tc', runtime: '/runtime', relift: '/relift' };
  if (op === 'build') p.build();
  else p.relift_exec([], null, [], reply => p.replies.push(reply));
  const worker = p.instances[0];
  const consoleError = t.mock.method(console, 'error', () => {});
  globalThis.onmessage = undefined;
  globalThis.postMessage = (data) => { if (!worker.terminated) worker.report(data); };
  t.after(() => { delete globalThis.onmessage; delete globalThis.postMessage; });
  await import(`../worker.js?watchdog-${op}`);
  const work = onmessage({ data: worker.lastMessage });
  try {
    await new Promise(setImmediate);
    for (let i = 0; i < 5; i++) {
      now += 30_000;
      p.tick(30_000);
      stream.enqueue(new Uint8Array(1024));
      await new Promise(setImmediate);
      assert.equal(worker.terminated, undefined, `worker died at ${now} ms with an advancing response`);
      assert.ok(!p.replies.some(r => r.error));
    }
  } finally {
    // These deliberately invalid bytes give a terminal reply without invoking the compiler.
    stream.close();
    await work;
  }
  assert.match(p.replies.at(-1)?.error ?? '', /magic|WebAssembly|wasm/i);
  if (op === 'cli') assert.match(consoleError.mock.calls[0]?.arguments[1] ?? '', /CompileError/);
});

const minimalWasi = Uint8Array.of(
  0, 97, 115, 109, 1, 0, 0, 0, // Wasm header
  1, 4, 1, 96, 0, 0, 3, 2, 1, 0,
  7, 10, 1, 6, 95, 115, 116, 97, 114, 116, 0, 0, // export _start
  10, 4, 1, 2, 0, 11, // empty function
);

async function toolResponse(url) {
  if (url === '/tc/manifest.json') {
    const sha256 = Buffer.from(await crypto.subtle.digest('SHA-256', minimalWasi)).toString('hex');
    const files = ['cc', 'ld'].map(path => ({ path, size: minimalWasi.length, sha256 }));
    return Response.json({ files, clang: 'cc', wasm_ld: 'ld' });
  }
  if (url === '/runtime/manifest.json') return Response.json({ files: [] });
  if (url === '/packs/runtime-library/manifest.json') return Response.json({ files: [], guest: 'library', target: 'wasm32-wasip1' });
  if (url === '/nds/manifest.json') return Response.json({ files: [], guest: 'nds', target: 'wasm32-wasip1' });
  return new Response(minimalWasi);
}

// Exercise both sides of the message boundary, including the actual WASI tree.
async function buildHarness(t) {
  const p = await page(t);
  window.RELIFT_PACKS = { toolchain: '/tc', runtime: '/runtime', relift: '/relift' };
  const writes = t.mock.method(Tree.prototype, 'write');
  const fetches = t.mock.method(globalThis, 'fetch', toolResponse);
  // Read argv at the first WASI command, then stop before running the toolchain.
  let argv;
  t.mock.method(WebAssembly, 'instantiate', async (_, { wasi_snapshot_preview1: wasi }) => {
    const memory = new WebAssembly.Memory({ initial: 1 });
    return { exports: { memory, _start() {
      const view = new DataView(memory.buffer);
      wasi.args_sizes_get(0, 4);
      const count = view.getUint32(0, true);
      const start = 8 + count * 4;
      wasi.args_get(8, start);
      argv = new TextDecoder().decode(new Uint8Array(memory.buffer, start, view.getUint32(4, true) - 1)).split('\0');
      wasi.proc_exit(1);
    } } };
  });
  globalThis.onmessage = undefined;
  let progress;
  globalThis.postMessage = data => {
    if (data.progress) progress++;
    p.instances.at(-1).report(data);
  };
  t.after(() => { delete globalThis.onmessage; delete globalThis.postMessage; });
  await import(`../worker.js?${encodeURIComponent(t.name)}`);
  return async (...files) => {
    argv = undefined;
    progress = 0;
    writes.mock.resetCalls();
    fetches.mock.resetCalls();
    p.replies.length = 0;
    p.relift_build('pad.gb', Uint8Array.of(9), m => p.replies.push(m), 1, ...files);
    const message = structuredClone(p.instances.at(-1).lastMessage);
    await onmessage({ data: message });
    const tree = writes.mock.calls.find(c => c.arguments[0].startsWith('/w/'))?.this;
    const staged = new Map([...(tree?.files ?? [])].filter(([path]) => path.startsWith('/w/')));
    return { tree, staged, message, argv, progress, replies: p.replies.slice(), requests: fetches.mock.callCount() };
  };
}

const file = (path, ...bytes) => ({ path, bytes: Uint8Array.of(...bytes) });
const manifest = file('relift.toml', 1, 2);

test('a manual raw system overrides the filename through the bridge, pack and WASI import', async t => {
  const build = await buildHarness(t);
  window.RELIFT_PACKS.runtimes = { nds: '/nds' };
  const manual = await build(undefined, 'nds', {}, 'game', true);
  assert.deepEqual(manual.argv.slice(5), ['import', 'pad.gb', '--guest', 'nds']);
  const automatic = await build(undefined, 'nds', {}, 'game', false);
  assert.deepEqual(automatic.argv.slice(5), ['import', 'pad.gb']);
});

test('project slot bindings reach WASI before build without replacing project files', async t => {
  const build = await buildHarness(t);
  window.RELIFT_PACKS.runtimes = { nds: '/nds' };
  const files = [manifest, file('mods.lock', 7), file('old/app', 8),
    file('.relift-originals/0/my app', 9), file('sys/lib/a.so', 10)];
  const originals = { program: '.relift-originals/0/my app', sysroot: 'sys' };
  const project = await build(files, 'nds', originals);
  assert.deepEqual(project.argv, ['relift', '--cache-dir', '/cache', '--jobs', '1',
    '--original', 'program', '/w/.relift-originals/0/my app', '--original', 'sysroot', '/w/sys',
    'build', '--target', 'wasm32-wasip1']);
  assert.deepEqual(project.staged, new Map(files.map(f => ['/w/' + f.path, f.bytes])));
  assert.equal(project.message.projectGuest, 'nds');
  assert.deepEqual(project.message.originals, originals);
  assert.equal(project.message.rom, undefined);
});

test('Linux library builds use the library pack and both originals without game tools', async t => {
  const build = await buildHarness(t);
  window.RELIFT_PACKS.runtimes = { gb: '/gb', nds: '/nds', library: '/packs/runtime-library' };
  const files = [manifest, file('demo.so', 7), file('demo.toml', 8)];
  const originals = { 'library.root': 'demo.so', 'library.abi': 'demo.toml' };
  const library = await build(files, 'linux', originals, 'library');
  assert.deepEqual(library.argv, ['relift', '--cache-dir', '/cache', '--jobs', '1',
    '--original', 'library.root', '/w/demo.so', '--original', 'library.abi', '/w/demo.toml',
    'build', '--target', 'wasm32-wasip1']);
  assert.equal(JSON.parse(new TextDecoder().decode(library.tree.read('/runtime/manifest.json'))).guest, 'library');
  assert.equal(library.message.projectKind, 'library');
  assert.equal(library.message.projectGuest, 'linux');
  assert.deepEqual(library.message.originals, originals);
  assert.deepEqual(library.staged, new Map(files.map(f => ['/w/' + f.path, f.bytes])));
  assert.ok(library.replies.every(r => !('done' in r)));
  const game = await build([manifest], 'linux', {}, 'game');
  assert.match(game.replies.at(-1).error, /No browser runtime pack configured for linux/);
});

test('only explicit Linux library projects may use the library runtime', async t => {
  const build = await buildHarness(t);
  window.RELIFT_PACKS.runtimes = { gb: '/gb', library: '/packs/runtime-library' };
  for (const [guest, kind] of [['gb', 'library'], ['library', 'game'], [undefined, 'library']]) {
    const result = await build([manifest], guest, {}, kind);
    assert.equal(result.requests, 0, `${guest} ${kind}`);
    assert.match(result.replies.at(-1).error, /library/i);
  }
});

test('project bindings must refer to staged files or directories before fetching tools', async t => {
  const build = await buildHarness(t);
  for (const originals of [{ rom: '../game' }, { rom: '/w/game' }, { rom: 'ga' },
    { rom: 'game/..' }, { 'bad\0slot': 'game' }, { '': 'game' }, { rom: 1 }, [], null]) {
    const result = await build([manifest, file('game')], 'gb', originals);
    assert.match(result.replies.at(-1).error, /invalid original/i);
    assert.equal(result.requests, 0);
    assert.equal(result.tree, undefined);
  }
});

test('raw cartridge imports never carry project bindings', async t => {
  const build = await buildHarness(t);
  const raw = await build(undefined, 'gb', { rom: 'stale' });
  assert.equal(raw.message.originals, undefined);
  assert.deepEqual(raw.argv, ['relift', '--cache-dir', '/cache', '--jobs', '1', 'import', 'pad.gb']);
});

test('project submission stages only the selected files and builds; retry can import raw bytes', async t => {
  const build = await buildHarness(t);
  const files = [manifest, file('mods/a/patch.bin', 0, 255), file('mods.lock'), text('c/stale.c', '#error not a build input')];
  const project = await build(files);
  assert.deepEqual(project.staged, new Map(files.map(f => ['/w/' + f.path, f.bytes])));
  assert.equal(project.message.jobs, 1);
  assert.ok(project.progress > 0);
  assert.equal(project.message.rom, undefined);
  assert.deepEqual(project.replies[0], { log: 'Preparing tools' });
  const raw = await build();
  assert.deepEqual(raw.staged, new Map([['/w/pad.gb', Uint8Array.of(9)]]));
  assert.notEqual(raw.tree, project.tree);
  assert.match(project.replies.at(-1).error, /^relift build --target wasm32-wasip1:/);
  assert.match(raw.replies.at(-1).error, /^relift import pad.gb:/);
});

// JS receives a resolved project, not a picker path. Check the snapshot at the
// first WASI command; neither verification nor guest output support is tested here.
const text = (path, s) => ({ path, bytes: new TextEncoder().encode(s) });
const digest = async bytes => Buffer.from(await crypto.subtle.digest('SHA-256', bytes)).toString('hex');

async function checkReplacement(t, files, path, original) {
  const build = await buildHarness(t);
  const expected = new Map(files.map(f => ['/w/' + f.path, f.bytes.slice()]));
  expected.set('/w/' + path, original);
  const project = await build([...files, { path, bytes: original.slice() }]);
  assert.match(project.replies.at(-1).error, /^relift build --target wasm32-wasip1:/);
  assert.equal(project.message.rom, undefined);
  assert.deepEqual(project.staged, expected);
}

test('project submission keeps a replacement program beside the imported Linux dependencies', async t => {
  const original = Uint8Array.of(127, 69, 76, 70, 0, 255);
  const asset = file('cache/modules/000-asset', 255, 0, 42);
  const recipe = text('relift.toml', `[game]
guest = 'linux'
title = 'Example'
program = 'src/myapp'
program_sha256 = '${await digest(original)}'
import_dir = 'cache'
`);
  const modules = text('cache/modules.toml', `[[module]]
role = 'data'
name = 'asset'
file = '000-asset'
sha256 = '${await digest(asset.bytes)}'
paths = ['/asset']
`);
  const files = [recipe, modules, asset, file('mods/other/program', 1)];
  await checkReplacement(t, files, 'cache/program', original);
});

test('project submission keeps relative Slot-1 sources alongside a replacement DS cartridge', async t => {
  const original = Uint8Array.of(42, 0, 255);
  const recipe = text('relift.toml', `[game]
guest = 'nds'
rom = 'originals/sub/game.nds'
rom_sha256 = '${await digest(original)}'
[nds.slot1]
sources = ['addon/init.c', 'addon/chip.c']
`);
  await checkReplacement(t, [
    recipe, text('addon/init.c', 'void init(void) {}'), text('addon/chip.c', 'int chip;'),
    file('backup/game.nds', 1),
  ], 'originals/sub/game.nds', original);
});

test('WASI build receives the bundled order but no other launcher mod state', async t => {
  const build = await buildHarness(t);
  const order = text('.relift-mods/bundled-order.json', '["second","first"]\n');
  const source = text('mods/first.c', 'int first;');
  const project = await build([manifest, order, source,
    text('.relift-mods/options.json', '{"mod.first":true}'),
    file('.relift-mods/local/romfs/data', 42),
    text('.relift-mods/local/bundled-order.json', '[]')]);
  assert.match(project.replies.at(-1).error, /^relift build --target wasm32-wasip1:/);
  assert.deepEqual(project.staged, new Map([manifest, order, source].map(f => ['/w/' + f.path, f.bytes])));
});

test('original bindings cannot name omitted launcher mod state', async t => {
  const build = await buildHarness(t);
  for (const name of ['.relift-mods/local', '.relift-mods/local/data']) {
    const project = await build([manifest, file('.relift-mods/local/data', 42)], 'gb', { rom: name });
    assert.match(project.replies.at(-1).error, /unstaged path/);
    assert.equal(project.requests, 0);
  }
});

test('project submission requires an explicit root manifest, never a raw fallback', async t => {
  const build = await buildHarness(t);
  for (const files of [[], [file('nested/relift.toml')], [file('pad.gb')]]) {
    const result = await build(files);
    assert.match(result.replies.at(-1).error, /root.*relift\.toml/i);
    assert.equal(result.requests, 0);
    assert.equal(result.tree, undefined);
  }
});

test('project submission rejects invalid records and non-canonical relative paths before staging', async t => {
  const build = await buildHarness(t);
  const paths = ['', '/w/name', 'C:/name', 'C:\\name', '\\\\share\\name', 'mods\\patch', '..', '../tc/x',
    'a/../b', 'a/.', './b', 'a//b', 'a/', 'a\0b', 42];
  const malformed = [null, {}, [manifest, null], [manifest, { path: 'x', bytes: [1] }]];
  for (const files of [...paths.map(path => [manifest, file(path)]), ...malformed]) {
    const result = await build(files);
    assert.match(result.replies.at(-1).error, /invalid project/i, JSON.stringify(files));
    assert.equal(result.requests, 0);
    assert.equal(result.tree, undefined);
  }
});

test('project submission rejects duplicate files, file/directory conflicts and build output collisions', async t => {
  const build = await buildHarness(t);
  for (const paths of [['relift.toml'], ['x', 'x'], ['x', 'x/y/z'], ['x/y/z', 'x'], ['relift.toml/x'],
    ['obj'], ['obj/000.o'], ['program.wasm'], ['program.wasm/file']]) {
    const result = await build([manifest, ...paths.map(path => file(path))]);
    assert.match(result.replies.at(-1).error, /duplicate|conflict/i, paths.join(', '));
    assert.equal(result.requests, 0);
    assert.equal(result.tree, undefined);
  }
});

test('only real progress extends the deadline', async (t) => {
  const p = await page(t);
  p.build();
  p.tick(IDLE - 1);
  p.instances[0].report({ progress: true });
  p.tick(IDLE - 1);
  p.instances[0].report({ log: 'Not progress' });
  assert.deepEqual(p.replies, [{ log: 'Not progress' }]);
  p.tick(1);
  assert.equal(p.replies.at(-1).error, 'The browser build stopped making progress.');
});

test('a confirmed hold can outlast the timeout but resume rearms it', async (t) => {
  const p = await page(t);
  const ctl = p.build();
  p.relift_build_control(ctl, 1, 0);
  assert.equal(p.relift_build_held(ctl), false);
  Atomics.store(ctl.ctl, 0, 1);
  assert.equal(p.relift_build_held(ctl), true);
  p.tick(IDLE * 3);
  assert.deepEqual(p.replies, []);
  p.relift_build_control(ctl, 0, 0);
  assert.equal(p.relift_build_held(ctl), false, 'ignore a stale acknowledgement after resume');
  p.tick(IDLE);
  assert.equal(p.replies.at(-1)?.error, 'The browser build stopped making progress.');
});

test('stopping a build queued behind a draining worker never dispatches it', async (t) => {
  const p = await page(t);
  const first = p.build();
  const old = p.instances[0];
  p.relift_exec([], null, [], () => {});
  old.report({ id: first.id, done: { program: Uint8Array.of(1) } });
  const queued = p.build();
  p.relift_build_control(queued, 0, 1);
  old.report({ done: { code: 0 } });
  assert.equal(old.terminated, true);
  assert.equal(p.instances.length, 1, 'no worker for the cancelled build');
});

for (const cliff of ['reply', 'deadline']) test(`Stop preserves the in-flight CLI ${cliff} and defers a replacement submitted before acknowledgement`, async (t) => {
  const p = await page(t);
  const cli = [];
  const target = p.build();
  const old = p.instances[0];
  const buildMessage = old.lastMessage;
  p.relift_exec(['--version'], null, [], reply => cli.push(reply));
  const cliMessage = old.lastMessage;
  let finishCli;
  const blockedCli = new Promise(resolve => { finishCli = resolve; });
  let reliftDownloads = 0;
  t.mock.method(globalThis, 'fetch', async (url) => {
    if (url === '/relift' && reliftDownloads++ === 0) return blockedCli;
    return toolResponse(url);
  });
  const packs = { toolchain: '/tc', runtime: '/runtime', relift: '/relift' };
  globalThis.onmessage = undefined;
  const cancellation = [];
  globalThis.postMessage = (data) => {
    if (data.id === target.id && (data.cancelled || data.error)) cancellation.push(data);
    if (!old.terminated) old.report(data);
  };
  t.after(() => { delete globalThis.onmessage; delete globalThis.postMessage; });
  await import(`../worker.js?stop-${cliff}`);
  const command = onmessage({ data: { ...cliMessage, packs } });
  const compiling = onmessage({ data: { ...buildMessage, packs } });
  p.relift_build_control(target, 0, 1);
  const replacement = p.build();
  try {
    await compiling;
    assert.deepEqual(cli, [], 'Stop must not fail an unrelated CLI call');
    assert.equal(old.lastMessage.id, cliMessage.id, 'replacement must never be posted to the retiring worker');
    assert.equal(p.instances.length, 1, 'old worker still owns the CLI request');
    assert.deepEqual(cancellation, [{ id: target.id, cancelled: true }], 'the Worker reports cancellation, not a build error');
    assert.deepEqual(p.replies.filter(m => !m.log), [{ cancelled: true }]);
    if (cliff === 'deadline') {
      p.tick(IDLE - 1);
      assert.deepEqual(cli, []);
      p.tick(1);
      assert.match(cli[0]?.error, /stopped making progress/);
    }
    finishCli(new Response(minimalWasi));
    await command;
    assert.equal(cli.length, 1, 'CLI settles exactly once');
    if (cliff === 'reply') assert.equal(cli[0].code, 0);
    assert.equal(old.terminated, true);
    assert.equal(p.instances.length, 2);
    assert.equal(p.instances[1].lastMessage.id, replacement.id);
    assert.equal(p.peakLive(), 1, 'workers do not overlap');
    p.instances[1].report({ done: { program: Uint8Array.of(2) } });
    assert.deepEqual(p.replies.filter(m => !m.log), [{ cancelled: true }, { done: Uint8Array.of(2) }]);
    assert.equal(p.instances.filter(w => !w.terminated).length, 0, 'both workers were retired');
  } finally {
    finishCli(new Response(minimalWasi));
    await command;
  }
});

test('repausing does not reuse the previous hold acknowledgement', async (t) => {
  const p = await page(t);
  const ctl = p.build();
  p.relift_build_control(ctl, 1, 0);
  const previous = Atomics.load(ctl.ctl, 2);
  Atomics.store(ctl.ctl, 0, previous);
  assert.equal(p.relift_build_held(ctl), true);
  p.relift_build_control(ctl, 0, 0);
  p.relift_build_control(ctl, 1, 0);
  Atomics.store(ctl.ctl, 0, previous); // late acknowledgement of the first pause
  assert.equal(p.relift_build_held(ctl), false);
  Atomics.store(ctl.ctl, 0, Atomics.load(ctl.ctl, 2));
  assert.equal(p.relift_build_held(ctl), true);
});

test('a requested pause disarms immediately and ignores progress until resume', async (t) => {
  const p = await page(t);
  const ctl = p.build();
  p.tick(IDLE - 1);
  p.relift_build_control(ctl, 1, 0);
  p.tick(IDLE);
  p.instances[0].report({ progress: true, bytes: 1024 });
  p.tick(IDLE);
  assert.deepEqual(p.replies, []);
  p.relift_build_control(ctl, 0, 0);
  p.tick(IDLE - 1);
  assert.deepEqual(p.replies, []);
  p.tick(1);
  assert.equal(p.replies.at(-1)?.error, 'The browser build stopped making progress.');
});

test('an out-of-memory failure keeps its kind and can retry as a one-job request', async (t) => {
  const p = await page(t);
  p.build();
  p.instances[0].report({ error: 'Out of memory.', errorKind: 'out-of-memory' });
  assert.deepEqual(p.replies, [{ error: 'Out of memory.', errorKind: 'out-of-memory' }]);
  const retry = p.relift_build('pad.gb', Uint8Array.of(1), () => {}, 1);
  assert.equal(p.instances[1].lastMessage.id, retry.id);
  assert.equal(p.instances[1].lastMessage.jobs, 1);
  assert.equal(p.peakLive(), 1);
  p.instances[1].report({ done: { program: Uint8Array.of(2) } });
});

test('a build exception sends its stack to the log but only the plain reason to the failure screen', async (t) => {
  const p = await page(t);
  p.build();
  const stack = 'Error: No toolchain found.\n    at build (worker.js:53:12)';
  p.instances[0].report({ error: 'No toolchain found.', stack });
  assert.deepEqual(p.replies, [{ log: stack }, { error: 'No toolchain found.' }]);
});
