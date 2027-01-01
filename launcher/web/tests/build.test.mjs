// End to end under Node with the page's host: lift, compile, link and run the synthetic cartridge,
// then require every frame to equal the natively built reference program's.
import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import fs from 'node:fs';
import { Tree } from '../wasi-host.js';
import { buildProgram, runFrames, runStream } from '../build.js';

const env = process.env;
// Missing inputs skip locally and fail under RELIFT_CI, like the other e2e tests.
const missing = ['RELIFT_TC', 'RELIFT_WASM', 'RELIFT_RUNTIME', 'RELIFT_ROM', 'RELIFT_REFERENCE'].filter((n) => !process.env[n]);
if (missing.length && process.env.RELIFT_CI) throw new Error('missing inputs: ' + missing.join(', '));
const skip = missing.length ? 'missing ' + missing.join(', ') : false;

function load(dir, into, prefix) {
  for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
    const p = prefix + '/' + e.name;
    if (e.isDirectory()) load(dir + '/' + e.name, into, p); else into.write(p, new Uint8Array(fs.readFileSync(dir + '/' + e.name)));
  }
}

async function liftCommands(t, tree, rom, stopAfter, files, pack = {}, jobs = 1) {
  // Substitute just the WASI command executable so this also runs without the large fixture packs.
  const calls = [];
  const stop = new Error('stop after reading the WASI argument vector');
  t.mock.method(WebAssembly, 'instantiate', async (_module, { wasi_snapshot_preview1: wasi }) => {
    const memory = new WebAssembly.Memory({ initial: 1 });
    return { exports: { memory, _start() {
      const view = new DataView(memory.buffer);
      wasi.args_sizes_get(0, 4);
      wasi.args_get(8, 256);
      const n = view.getUint32(0, true);
      const bytes = new Uint8Array(memory.buffer);
      calls.push(Array.from({ length: n }, (_, i) => {
        const start = view.getUint32(8 + i * 4, true);
        return new TextDecoder().decode(bytes.subarray(start, bytes.indexOf(0, start)));
      }));
      if (calls.length === stopAfter) throw stop;
    } } };
  });
  tree.write('/runtime/manifest.json', new TextEncoder().encode(JSON.stringify(pack)));
  await assert.rejects(files ? runStream({ module: {}, files }) : buildProgram({ modules: {}, tree, rom, jobs }), stop);
  return calls;
}

test('bundled options from the launcher reach WASI settings argv', async (t) => {
  const files = [['.relift-mods/options.json', new TextEncoder().encode('{"mod.s":true}')]];
  assert.deepEqual(await liftCommands(t, new Tree(), null, 1, files), [
    ['program', '--relift-settings', '/work/.relift-mods/options.json'],
  ]);
});

test('one-job recovery sets the real WASI argv worker limit for import and lift', async (t) => {
  const calls = await liftCommands(t, new Tree(), 'pad.gb', 2);
  assert.deepEqual(calls, [
    ['relift', '--cache-dir', '/cache', '--jobs', '1', 'import', 'pad.gb'],
    ['relift', '--cache-dir', '/cache', '--jobs', '1', 'build', '--target', 'wasm32-wasip1'],
  ]);
});

for (const [guest, ext] of [['nds', 'nds'], ['genesis', 'md']]) test(`${guest} uses one CLI job, links the runtime without devices and exports the JSPI stack`, async (t) => {
  const tree = new Tree();
  tree.write('/cache/projects/demo/build/wasm32-wasip1/c/data.c', Uint8Array.of(0));
  const pack = { guest, runtime: 'lib/librelift_runtime.a', defines: ['-DRL_WASM_JSPI'],
    include_dirs: [`guests/${guest}`], link_libs: ['wasi-emulated-getpid'] };
  const [load, lift, cc, ld] = await liftCommands(t, tree, `demo.${ext}`, 4, null, pack, 8);
  for (const args of [load, lift]) assert.deepEqual(args.slice(3, 5), ['--jobs', '1']);
  assert.ok(cc.includes('-DRL_WASM_JSPI'));
  assert.deepEqual(ld.filter(arg => arg.startsWith('/runtime/')), ['/runtime/lib/librelift_runtime.a']);
  assert.deepEqual(ld.slice(ld.indexOf('-lc') - 1, ld.indexOf('-lc') + 1), ['-lwasi-emulated-getpid', '-lc']);
  assert.ok(ld.includes('--export=__stack_pointer'));
});

for (const [guest, ext] of [['gba', 'gba'], ['n64', 'z64'], ['sms', 'sms'], ['supervision', 'sv']]) test(`${guest} links only the runtime, without the JSPI stack`, async (t) => {
  const pack = { guest, runtime: 'lib/librelift_runtime.a', defines: [], include_dirs: [`guests/${guest}`] };
  const [load, lift, ld] = await liftCommands(t, new Tree(), `demo.${ext}`, 3, null, pack, 4);
  for (const args of [load, lift]) assert.deepEqual(args.slice(3, 5), ['--jobs', '1']);
  assert.equal(ld[0], 'wasm-ld');
  assert.deepEqual(ld.filter(arg => arg.startsWith('/runtime/')), ['/runtime/lib/librelift_runtime.a']);
  assert.ok(!ld.includes('--export=__stack_pointer'));
});

test('GB still links its devices archive after the runtime without the DS stack export', async (t) => {
  const pack = { guest: 'gb', runtime: 'lib/librelift_runtime.a', devices: 'lib/librelift_gb_devices.a',
    defines: [], include_dirs: ['guests/gb'] };
  // No generated sources: import and build go straight to the linker.
  const [, , ld] = await liftCommands(t, new Tree(), 'pad.gb', 3, null, pack);
  assert.equal(ld[0], 'wasm-ld');
  assert.deepEqual(ld.filter(arg => arg.startsWith('/runtime/')),
    ['/runtime/lib/librelift_runtime.a', '/runtime/lib/librelift_gb_devices.a']);
  assert.ok(!ld.includes('--export=__stack_pointer'));
});

for (const guest of ['gb', 'nds']) test(`${guest} compiles only generated units and preserves project c/ files`, async (t) => {
  const tree = new Tree();
  const root = '/cache/projects/demo/build/wasm32-wasip1/c';
  tree.write('/w/relift.toml', new Uint8Array());
  tree.write('/w/c/unused.c', Uint8Array.of(1));
  tree.write('/w/c/data.c', Uint8Array.of(2));
  tree.write('/w/c/data.h', Uint8Array.of(3));
  tree.write(root + '/data.c', Uint8Array.of(4));
  tree.write(root + '/data.h', Uint8Array.of(5));
  tree.write(root + '/mods/hook.c', Uint8Array.of(6));
  const pack = { guest, defines: [], include_dirs: [], devices: guest === 'gb' ? 'devices.a' : undefined };
  const [, data, hook, ld] = await liftCommands(t, tree, 'relift.toml', 4, null, pack);
  assert.equal(ld[0], 'wasm-ld');
  assert.deepEqual([data, hook].map(args => args[args.indexOf('-c') + 1]), [root + '/data.c', root + '/mods/hook.c']);
  assert.ok(data.includes('-I' + root));
  assert.deepEqual(tree.read('/w/c/unused.c'), Uint8Array.of(1));
  assert.deepEqual(tree.read('/w/c/data.c'), Uint8Array.of(2));
  assert.deepEqual(tree.read('/w/c/data.h'), Uint8Array.of(3));
});

test('a library links the generated API as a reactor, not a command or cartridge', async (t) => {
  const tree = new Tree();
  const put = (name, data) => tree.write(name, new TextEncoder().encode(data));
  put('/w/relift.toml', '[library]');
  const root = '/cache/projects/demo/build/wasm32-wasip1/c/';
  put(root + 'bridge.c', '');
  put(root + 'symbols', 'calc_open\ncalc_close\ncalc_thread_detach\ncalc_call_sum\n');
  const pack = { guest: 'library', defines: [], include_dirs: ['core/include'] };
  put('/w/c/unrelated.c', 'not generated by the lift');
  const [lift, cc, ld] = await liftCommands(t, tree, 'relift.toml', 3, null, pack, 8);
  assert.deepEqual(lift.slice(3, 5), ['--jobs', '1']);
  assert.ok(cc.includes('-I/runtime/include'));
  assert.ok(ld.includes('/tc/sysroot/lib/wasm32-wasip1/crt1-reactor.o'));
  assert.ok(ld.includes('--entry=_initialize'));
  assert.deepEqual(ld.filter(arg => arg.startsWith('--export=')).sort(),
    ['calc_open', 'calc_close', 'calc_thread_detach', 'calc_call_sum', 'malloc', 'free'].map(s => '--export=' + s).sort());
  assert.ok(!ld.some(arg => arg.includes('crt1-command') || arg.startsWith('/runtime/')));
});

function assertRuntimeNotices(module, expected) {
  const sections = WebAssembly.Module.customSections(module, 'runtime-NOTICES');
  assert.equal(sections.length, 1, 'one runtime-NOTICES section in the standalone program');
  assert.deepEqual(new Uint8Array(sections[0]), expected);
}

for (const guest of ['library', 'nds', 'gb']) test(`${guest} carries exact standalone notices after linking`, async (t) => {
  // Stand in for the WASI tools, leaving the final link output in the real build tree.
  t.mock.method(WebAssembly, 'instantiate', async () => ({ exports: {
    memory: new WebAssembly.Memory({ initial: 1 }), _start() {},
  } }));
  const tree = new Tree();
  const pack = { guest, defines: [], include_dirs: [], devices: guest === 'gb' ? 'devices.a' : undefined };
  tree.write('/runtime/manifest.json', new TextEncoder().encode(JSON.stringify(pack)));
  tree.write('/w/relift.toml', new Uint8Array());
  tree.write('/cache/projects/demo/build/wasm32-wasip1/c/symbols', new TextEncoder().encode('demo_open'));
  const notices = new Uint8Array(85000).fill(0xff);
  notices.set([13, 10, 0]);
  tree.write('/runtime/licenses/runtime-NOTICES', notices);
  const linked = new Uint8Array(fs.readFileSync(new URL('fixtures/audio-guest.wasm', import.meta.url)));
  tree.write('/w/program.wasm', linked);
  const program = await buildProgram({ modules: {}, tree });
  assertRuntimeNotices(await WebAssembly.compile(program), notices);
  assert.deepEqual(program.subarray(0, linked.length), linked);

  // Preserve an existing section even if another custom section follows it.
  const again = new Uint8Array([...program, 0, 2, 1, 65]);
  tree.write('/w/program.wasm', again);
  assert.equal((await buildProgram({ modules: {}, tree })).length, again.length);
  const duplicate = new Uint8Array([...again, ...program.subarray(linked.length)]);
  tree.write('/w/program.wasm', duplicate);
  await assert.rejects(buildProgram({ modules: {}, tree }), /duplicate runtime-NOTICES/i);
  tree.write('/w/program.wasm', again);
  tree.write('/runtime/licenses/runtime-NOTICES', Uint8Array.of(42));
  await assert.rejects(buildProgram({ modules: {}, tree }), /conflicting runtime-NOTICES/i);
  tree.write('/w/program.wasm', linked);
  tree.remove('/runtime/licenses/runtime-NOTICES');
  await assert.rejects(buildProgram({ modules: {}, tree }), /missing runtime-NOTICES/i);
});

test('browser LLVM links a bundled GB hook and the same program honors its setting', {
  skip: !env.RELIFT_TC || !env.RELIFT_WASM || !env.RELIFT_RUNTIME, timeout: 120000,
}, async () => {
  const tree = new Tree();
  for (const sub of ['sysroot', 'resource']) load(env.RELIFT_TC + '/' + sub, tree, '/tc/' + sub);
  load(env.RELIFT_RUNTIME, tree, '/runtime');
  const bytes = text => new TextEncoder().encode(text);
  const rom = new Uint8Array(32768);
  rom.set([0xc3, 0x50, 1], 0x101); // JP $150
  rom.set(bytes('GITDEMO'), 0x134);
  rom.set([0xde, 0x08, 0x4d], 0x14d); // header and global checksums
  rom.set([0xf3, 0x3e, 0xe4, 0xe0, 0x47, 0x18, 0xfe], 0x150); // DI; LD A,$e4; LDH (BGP),A; JR -2
  tree.write('/w/demo.gb', rom);
  tree.write('/w/relift.toml', bytes(`[game]
 guest = "gb"
 title = "GITDEMO"
 version = 0
 import_dir = "projects/gitdemo/import"
 rom = "demo.gb"
 rom_sha256 = "${createHash('sha256').update(rom).digest('hex')}"
 model = "dmg"
 [[mods.bundled]]
 name = "palette"
 source = "mods/palette.c"
 default = false
`));
  tree.write('/w/mods/palette.c', bytes(`#include <relift/mod.h>
RL_HOOK(rom, 0x153, RL_REG(a, uint8_t, a)) { a = 0x39; }
`));
  const mod = p => WebAssembly.compile(fs.readFileSync(p));
  const modules = { relift: await mod(env.RELIFT_WASM), clang: await mod(env.RELIFT_TC + '/bin/clang.wasm'),
    lld: await mod(env.RELIFT_TC + '/bin/wasm-ld.wasm') };
  const program = await buildProgram({ modules, tree, originals: { 'game.rom': 'demo.gb' }, jobs: 1 });
  const module = await WebAssembly.compile(program);
  async function frame(enabled) {
    const files = [['.relift-mods/options.json', bytes(JSON.stringify({ 'mod.palette': enabled }))]];
    let count = 0, last;
    const { code } = await runStream({ module, files, nextKeys: () => count++ < 12 ? 0 : null,
      onFrame: rgb => { last = rgb.slice(); } });
    assert.equal(code, 0);
    assert.equal(last.length, 160 * 144 * 3);
    return createHash('sha256').update(last).digest('hex');
  }
  const stock = await frame(false);
  assert.notEqual(await frame(true), stock);
  assert.equal(await frame(false), stock);
});

// Supply the synthetic Linux AArch64 demo.so from wasm_library_emits_the_typed_bridge_and_lifted_units.
const libraryInputs = ['RELIFT_LIBRARY_SO', 'RELIFT_LIBRARY_RUNTIME', 'RELIFT_TC', 'RELIFT_WASM'];
test('browser LLVM builds a callable WASI reactor from a typed library project', {
  skip: libraryInputs.some(key => !env[key]), timeout: 120000,
}, async () => {
  const tree = new Tree();
  for (const sub of ['sysroot', 'resource']) load(env.RELIFT_TC + '/' + sub, tree, '/tc/' + sub);
  load(env.RELIFT_LIBRARY_RUNTIME, tree, '/runtime');
  const put = (file, text) => tree.write('/w/' + file, new TextEncoder().encode(text));
  put('relift.toml', '[library]\nguest="linux"\nnamespace="demo"\nroot="bin/demo.so"\nabi="api.toml"');
  put('picked.toml', 'namespace="demo"\n[exports]\nadd="u64(u64,u64)"');
  tree.write('/w/picked.so', new Uint8Array(fs.readFileSync(env.RELIFT_LIBRARY_SO)));
  const mod = p => WebAssembly.compile(fs.readFileSync(p));
  const modules = { relift: await mod(env.RELIFT_WASM), clang: await mod(env.RELIFT_TC + '/bin/clang.wasm'),
    lld: await mod(env.RELIFT_TC + '/bin/wasm-ld.wasm') };
  const originals = { 'library.root': 'picked.so', 'library.abi': 'picked.toml' };
  const bytes = await buildProgram({ modules, tree, originals });
  const { WASI } = await import('node:wasi');
  const wasi = new WASI({ version: 'preview1' });
  const { instance, module } = await WebAssembly.instantiate(bytes, wasi.getImportObject());
  assertRuntimeNotices(module, tree.read('/runtime/licenses/runtime-NOTICES'));
  wasi.initialize(instance);
  const e = instance.exports;
  const p = e.malloc(24);
  assert.notEqual(p, 0);
  const view = () => new DataView(e.memory.buffer);
  for (const [i, word] of [12, 1, 0].entries()) view().setUint32(p + i * 4, word, true);
  assert.equal(e.demo_open(p, p + 12), 0);
  const handle = view().getUint32(p + 12, true);
  for (const [x, y] of [[17n, 25n], [4294967296n, 8n], [-1n, 2n]]) {
    assert.equal(e.demo_call_add(handle, x, y, p + 16), 0);
    assert.equal(view().getBigUint64(p + 16, true), BigInt.asUintN(64, x + y));
  }
  assert.equal(e.demo_close(handle), 0);
  e.free(p);
});

test('a staged project with a missing original goes straight to build, never import', async (t) => {
  const tree = new Tree();
  const recipe = new TextEncoder().encode('[game]\nguest = "gb"\ntitle = "Distributed"\n');
  tree.write('/w/relift.toml', recipe.slice());
  tree.write('/w/mods.lock', Uint8Array.of(42));
  const calls = await liftCommands(t, tree, 'relift.toml', 1);
  assert.deepEqual(calls, [
    ['relift', '--cache-dir', '/cache', '--jobs', '1', 'build', '--target', 'wasm32-wasip1'],
  ]);
  assert.deepEqual(tree.read('/w/relift.toml'), recipe);
  assert.deepEqual(tree.read('/w/mods.lock'), Uint8Array.of(42));
});

test('the cartridge builds in the host and its frames equal the native build', { skip, timeout: 900000 }, async () => {
  const tree = new Tree();
  for (const sub of ['sysroot', 'resource']) load(env.RELIFT_TC + '/' + sub, tree, '/tc/' + sub);
  load(env.RELIFT_RUNTIME, tree, '/runtime');
  tree.write('/w/pad.gb', new Uint8Array(fs.readFileSync(env.RELIFT_ROM)));
  const mod = async (p) => WebAssembly.compile(fs.readFileSync(p));
  const modules = { relift: await mod(env.RELIFT_WASM), clang: await mod(env.RELIFT_TC + '/bin/clang.wasm'), lld: await mod(env.RELIFT_TC + '/bin/wasm-ld.wasm') };
  const gates = [];
  let held = 0;
  const built = await buildProgram({
    modules, tree, rom: 'pad.gb', log: (m) => console.log(m),
    gate: async (label, done, total) => {
      gates.push([label, done, total]);
      if (gates.length === 3) { held++; await new Promise((r) => setTimeout(r, 30)); }
    },
  });
  assert.ok(gates.length >= 5, 'a gate before every step: ' + gates.length);
  assert.equal(gates[0][1], 0);
  const counted = gates.filter(([, , t]) => t > 0);
  assert.ok(counted.every(([, d, t]) => t === counted[0][2] && d < t), 'steps counted against a fixed total');
  assert.equal(held, 1);
  const { keyMessage } = await import('../events.js');
  const keys = Array(40).fill(0), events = [];
  events[9] = keyMessage({ code: 'KeyX' }, true);
  events[24] = keyMessage({ code: 'KeyX' }, false);
  const module = await WebAssembly.compile(built);
  assertRuntimeNotices(module, tree.read('/runtime/licenses/runtime-NOTICES'));
  const ours = await runFrames({ module, keys, events });
  const ref = await runFrames({ module: await mod(env.RELIFT_REFERENCE), keys, events });
  const streamed = [];
  let n = 0;
  const live = await runStream({
    module: await WebAssembly.compile(built),
    nextKeys: () => (n < 40 ? keys[n++] : null),
    nextEvents: () => events[n - 1],
    onFrame: (f) => streamed.push(f.slice()),
  });
  assert.equal(live.code, 0);
  assert.equal(streamed.length, 40, 'streamed frames');
  for (let i = 0; i < 40; i++) assert.deepEqual(streamed[i], ours.frames[i], 'stream frame ' + (i + 1));
  assert.equal(ours.code, 0);
  assert.ok(ours.frames.length >= 40, 'frames: ' + ours.frames.length);
  for (let i = 0; i < 40; i++) assert.deepEqual(ours.frames[i], ref.frames[i], 'frame ' + (i + 1));
  assert.notDeepEqual(ours.frames[8], ours.frames[23], 'the key changed nothing');
});

const dsInputs = ['RELIFT_TC', 'RELIFT_WASM', 'RELIFT_NDS_RUNTIME'].filter(n => !env[n]);
test('DS reads bundled hook settings before the first ARM9 instructions', {
  skip: dsInputs.length ? 'missing ' + dsInputs.join(', ') : false, timeout: 900000,
}, async () => {
  const tree = new Tree();
  for (const sub of ['sysroot', 'resource']) load(env.RELIFT_TC + '/' + sub, tree, '/tc/' + sub);
  load(env.RELIFT_NDS_RUNTIME, tree, '/runtime');
  const rom = Buffer.alloc(0x600);
  rom.write('PALETTE');
  rom.write('PXDS00', 12);
  const words = (at, values) => values.forEach((value, i) => rom.writeUInt32LE(value, at + 4 * i));
  // Power both displays, set the main backdrop red, enable graphics and wait. ARM7 idles.
  const arm9 = [0xe3a00fc1, 0xe3800301, 0xe3a01003, 0xe3811c82, 0xe1c010b0,
    0xe3a00405, 0xe3a0201f, 0xe1c020b0, 0xe3a00301, 0xe3a02801, 0xe5802000, 0xeafffffe];
  words(0x20, [0x200, 0x02000000, 0x02000000, 4 * arm9.length, 0x400, 0x03800000, 0x03800000, 8]);
  words(0x80, [rom.length, 0x200]);
  words(0x200, arm9);
  words(0x400, [0xe1a00000, 0xeafffffe]);
  tree.write('/w/cart.nds', new Uint8Array(rom));
  const bytes = text => new TextEncoder().encode(text);
  tree.write('/w/relift.toml', bytes(`[game]
guest='nds'
title='PALETTE'
game_code='PXDS'
version=0
rom='cart.nds'
rom_sha256='${createHash('sha256').update(rom).digest('hex')}'
[nds]
max_ticks=0
peek=[]
[package]
appimage='never'
[[mods.bundled]]
name='green'
source='green.c'
default=true`));
  tree.write('/w/green.c', bytes(`#include <relift/mod.h>
RL_HOOK(arm9, 0x1c, RL_REG(r2, uint32_t, color)) { color = 0x03e0; }`));
  const mod = p => WebAssembly.compile(fs.readFileSync(p));
  const modules = { relift: await mod(env.RELIFT_WASM), clang: await mod(env.RELIFT_TC + '/bin/clang.wasm'),
    lld: await mod(env.RELIFT_TC + '/bin/wasm-ld.wasm') };
  const module = await WebAssembly.compile(await buildProgram({ modules, tree, rom: 'cart.nds', originals: { 'game.rom': 'cart.nds' }, jobs: 1 }));
  for (const on of [true, false, true]) {
    const files = [['.relift-mods/options.json', bytes(JSON.stringify({ 'mod.green': on }))]];
    let reads = 0, pixel;
    const { code } = await runStream({ module, files, nextKeys: () => reads++ < 3 ? 0 : null,
      onFrame: rgb => { pixel = [...rgb.slice(0, 3)]; } });
    assert.equal(code, 0);
    assert.deepEqual(pixel, on ? [0, 251, 0] : [251, 0, 0]);
  }
});

/** A 32 KiB cartridge that switches the sound unit on and holds a square tone on channel 1. */
function toneRom() {
  const rom = new Uint8Array(32768);
  rom.set([0x00, 0xc3, 0x50, 0x01], 0x100);
  rom.set(new TextEncoder().encode('RELIFTTONE'), 0x134);
  const code = [0x3e, 0x80, 0xe0, 0x26, 0x3e, 0x77, 0xe0, 0x24, 0x3e, 0xff, 0xe0, 0x25, 0x3e, 0x80, 0xe0, 0x11,
    0x3e, 0xf0, 0xe0, 0x12, 0x3e, 0x00, 0xe0, 0x13, 0x3e, 0x87, 0xe0, 0x14, 0x18, 0xfe];
  rom.set(code, 0x150);
  let sum = 0;
  for (let i = 0x134; i <= 0x14c; i++) sum = (sum - rom[i] - 1) & 255;
  rom[0x14d] = sum;
  return rom;
}

test('GB battery is keyed by the original cartridge and saved on EOF and at checkpoints', { skip, timeout: 900000 }, async () => {
  const tree = new Tree();
  for (const sub of ['sysroot', 'resource']) load(env.RELIFT_TC + '/' + sub, tree, '/tc/' + sub);
  load(env.RELIFT_RUNTIME, tree, '/runtime');
  // MBC1 + 8 KiB battery RAM: enable RAM and increment byte zero before the tone loop.
  const rom = toneRom();
  rom[0x147] = 3;
  rom[0x149] = 2;
  rom.set([0xc3, 0x90, 1], 0x100);
  rom.set([0x3e, 10, 0xea, 0, 0, 0x21, 0, 0xa0, 0x34, 0xc3, 0x50, 1], 0x190);
  rom[0x14d] = 0;
  for (let i = 0x134; i <= 0x14c; i++) rom[0x14d] -= rom[i] + 1;
  const id = createHash('sha256').update(rom).digest('hex');
  tree.write('/w/cart.gb', rom);
  const mod = async (p) => WebAssembly.compile(fs.readFileSync(p));
  const modules = { relift: await mod(env.RELIFT_WASM), clang: await mod(env.RELIFT_TC + '/bin/clang.wasm'), lld: await mod(env.RELIFT_TC + '/bin/wasm-ld.wasm') };
  const module = await WebAssembly.compile(await buildProgram({ modules, tree, rom: 'cart.gb', jobs: 1 }));
  const saveExports = WebAssembly.Module.exports(module).filter(e => e.name.startsWith('relift_save_'));
  assert.deepEqual(saveExports.filter(e => e.name !== 'relift_save_flush'),
    [{ name: 'relift_save_v1_gb_' + id, kind: 'function' }]);
  assert.deepEqual(saveExports.filter(e => e.name === 'relift_save_flush'),
    [{ name: 'relift_save_flush', kind: 'function' }]);
  const path = '/data/relift/save/cart.sav';
  const data = new Map();
  for (const [frames, expected, when] of [[5, 0, 6], [150, 1, 120]]) {
    let reads = 0;
    const writes = [];
    const { code } = await runStream({
      module, data, nextKeys: () => reads++ < frames ? 0 : null, onFrame() {},
      onData: (p, bytes) => {
        if (p !== path) return;
        data.set(p, bytes.slice());
        writes.push([reads, bytes.length, bytes[0]]);
      },
    });
    assert.equal(code, 0);
    assert.deepEqual(writes, [[when, 8192, expected]]);
  }
});

test('the wasm Game Boy program sends its sound unit over the channel', { skip, timeout: 900000 }, async () => {
  const tree = new Tree();
  for (const sub of ['sysroot', 'resource']) load(env.RELIFT_TC + '/' + sub, tree, '/tc/' + sub);
  load(env.RELIFT_RUNTIME, tree, '/runtime');
  tree.write('/w/tone.gb', toneRom());
  const mod = async (p) => WebAssembly.compile(fs.readFileSync(p));
  const modules = { relift: await mod(env.RELIFT_WASM), clang: await mod(env.RELIFT_TC + '/bin/clang.wasm'), lld: await mod(env.RELIFT_TC + '/bin/wasm-ld.wasm') };
  const built = await buildProgram({ modules, tree, rom: 'tone.gb' });
  const chunks = [];
  let n = 0;
  const live = await runStream({
    module: await WebAssembly.compile(built),
    nextKeys: () => (n++ < 30 ? 0 : null),
    onFrame: () => {},
    onAudio: (a) => chunks.push(a),
  });
  assert.equal(live.code, 0);
  assert.ok(chunks.length >= 20, 'audio messages: ' + chunks.length);
  assert.ok(chunks.every((a) => a.rate === 44100 && a.channels === 2), 'rate and channels');
  const frames = chunks.reduce((t, a) => t + a.samples.length / 2, 0);
  assert.ok(Math.abs(frames - 30 * 735) < 2 * 735, 'about one frame of sound per video frame: ' + frames);
  let peak = 0;
  for (const a of chunks) for (const s of a.samples) peak = Math.max(peak, Math.abs(s));
  assert.ok(peak > 2000, 'audible: peak ' + peak);
});

const enc = (kind, a = 0, b = 0, c = 0) => {
  const m = new Uint8Array(24), v = new DataView(m.buffer);
  m[0] = 69; v.setUint32(4, 16, true);
  [kind, a, b, c].forEach((x, i) => v.setInt32(8 + i * 4, x, true));
  return m;
};

test('the browser guest fits its memory budget and its on-screen A button works', { skip, timeout: 900000 }, async (t) => {
  const tree = new Tree();
  for (const sub of ['sysroot', 'resource']) load(env.RELIFT_TC + '/' + sub, tree, '/tc/' + sub);
  load(env.RELIFT_RUNTIME, tree, '/runtime');
  tree.write('/w/pad.gb', new Uint8Array(fs.readFileSync(env.RELIFT_ROM)));
  const mod = async (p) => WebAssembly.compile(fs.readFileSync(p));
  const modules = { relift: await mod(env.RELIFT_WASM), clang: await mod(env.RELIFT_TC + '/bin/clang.wasm'), lld: await mod(env.RELIFT_TC + '/bin/wasm-ld.wasm') };
  const program = await WebAssembly.compile(await buildProgram({ modules, tree, rom: 'pad.gb' }));
  const W = 390, H = 844;
  const setup = () => Uint8Array.from([...enc(1, W, H, 1000), ...enc(9, 1, 0)]);
  await t.test('initial and peak linear memory with touch, pause and resize', async (t) => {
    const instantiate = WebAssembly.instantiate;
    let memory, initial;
    t.mock.method(WebAssembly, 'instantiate', async (module, imports) => {
      const instance = await instantiate(module, imports);
      assert.equal(module, program);
      memory = instance.exports.memory;
      initial = memory.buffer.byteLength;
      return instance;
    });
    let frames = 0, reads = 0;
    const menu = new Set(), touch = new Set();
    const toggle = () => Uint8Array.from([...enc(5, 1, 1), ...enc(5, 1, 0)]); // F1
    const inputs = new Map([
      [0, setup()], [4, toggle()], [8, enc(1, 640, 480, 1000)],
      [12, enc(1, 1280, 720, 1000)], [16, enc(1, W, H, 1000)], [20, toggle()],
      [24, enc(1, 1280, 720, 1000)], [28, enc(1, W, H, 1000)],
    ]);
    const { code } = await runStream({
      module: program,
      nextKeys: () => reads < 32 ? 0 : null,
      nextEvents: () => inputs.get(reads++),
      onFrame: () => frames++,
      onOverlay: (bytes) => {
        const width = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength).getUint16(0, true);
        if (bytes.length > 12) (reads > 4 && reads <= 20 ? menu : touch).add(width);
      },
    });
    assert.equal(code, 0);
    assert.ok(frames >= 8, 'live cartridge frames');
    assert.deepEqual([...menu].sort((a, b) => a - b), [390, 640, 1280]);
    assert.deepEqual([...touch].sort((a, b) => a - b), [390, 1280]);
    // WebAssembly linear memory cannot shrink, so the size at exit is the peak.
    const peak = memory.buffer.byteLength;
    const MiB = 1024 ** 2;
    // The resize sweep includes both painters' canvases and allocator high-water,
    // not just the two wire buffers. The measured peak was ~24.3 MiB.
    assert.ok(initial < 8 * MiB && peak < 28 * MiB,
      `GB browser guest: initial ${initial / MiB} MiB (<8), peak ${peak / MiB} MiB (<28)`);
    t.diagnostic(`GB browser guest: initial ${initial / MiB} MiB, peak ${peak / MiB} MiB`);
  });
  const play = async (script) => {
    const frames = [], overlays = [], places = [];
    let n = 0, asked = 0;
    await runStream({
      module: program,
      nextKeys: () => {
        if (n >= script.frames) return null;
        Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, 12);
        return n++;
      },
      nextEvents: () => script.events(asked++) ?? null,
      onFrame: (f) => frames.push(f.slice()),
      onOverlay: (o) => overlays.push(o.slice()),
      onPicture: (r) => places.push(r),
      assets: [],
    });
    return { frames, overlays, places };
  };
  const idle = await play({ frames: 34, events: (n) => (n === 0 ? setup() : null) });
  assert.ok(idle.overlays.length > 0, 'the controller is drawn as an M message');
  const o = new DataView(idle.overlays[0].buffer, idle.overlays[0].byteOffset);
  assert.equal(o.getUint16(0, true), W);
  assert.equal(o.getUint16(2, true), H);
  assert.equal(idle.places.length > 0 && idle.places[idle.places.length - 1].w > 0, true, 'the picture has a place');
  const base = idle.frames[idle.frames.length - 1];
  const again = await play({ frames: 34, events: (n) => (n === 0 ? setup() : null) });
  assert.deepEqual(again.frames[again.frames.length - 1], base, 'an untouched controller leaves the picture alone');
  let hit = null;
  const hits = [];
  const px = new Uint8Array(W * H * 4);
  for (const m of idle.overlays) {
    const v = new DataView(m.buffer, m.byteOffset);
    const [x0, y0, rw, rh] = [4, 6, 8, 10].map((o) => v.getUint16(o, true));
    for (let j = 0; j < rh; j++) px.set(m.subarray(12 + j * rw * 4, 12 + (j + 1) * rw * 4), ((y0 + j) * W + x0) * 4);
  }
  const solid = (x, y) => px[(y * W + x) * 4 + 3] > 60;
  const candidates = [];
  for (let y = Math.floor(H * 0.5); y < H; y += 6) for (let x = Math.floor(W * 0.5); x < W; x += 6) if (solid(x, y)) candidates.push([x, y]);
  assert.ok(candidates.length > 20, 'the controller has solid pixels on the right: ' + candidates.length);
  for (const [x, y] of candidates.filter((_, i) => i % 3 === 0)) {
    const t = await play({
      frames: 34,
      events: (n) => (n === 0 ? setup() : n === 24 ? enc(8, 5 << 2 | 0, x, y) : null),
    });
    const last = t.frames[t.frames.length - 1];
    let diff = 0;
    for (let i = 0; i < last.length; i++) if (last[i] !== base[i]) diff++;
    if (process.env.PROBE) console.log('probe', x, y, diff);
    if (diff > 20) hits.push([x, y]);
    if (hits.length >= 3) break;
  }
  console.log('candidates', candidates.length, 'hits', JSON.stringify(hits));
  hit = hits.find(([x, y]) => x > W / 2 && y > H / 2) || null;
  assert.ok(hit, 'a touch on the controller changed what the game drew (the A button does)');
  assert.ok(hit[0] > W / 2 && hit[1] > H / 2, 'on the right-hand lower part of the screen: ' + hit);
  console.log('A button found at', hit);
});
