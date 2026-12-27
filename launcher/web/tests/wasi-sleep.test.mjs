import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';
import { Worker, parentPort, workerData } from 'node:worker_threads';
import { runWasi, Tree } from '../wasi-host.js';

const tc = process.env.RELIFT_TC;
if (!tc && process.env.RELIFT_CI) throw new Error('missing input: RELIFT_TC');

function copyTree(tree, from, to) {
  for (const e of fs.readdirSync(from, { withFileTypes: true })) {
    if (e.isDirectory()) copyTree(tree, path.join(from, e.name), `${to}/${e.name}`);
    else tree.write(`${to}/${e.name}`, fs.readFileSync(path.join(from, e.name)));
  }
}

async function compileSleep(jspi = false) {
  const runtime = fileURLToPath(new URL('../../../runtime/', import.meta.url));
  const tree = new Tree();
  for (const dir of ['sysroot', 'resource']) copyTree(tree, `${tc}/${dir}`, `/tc/${dir}`);
  for (const dir of ['core', 'host']) copyTree(tree, path.join(runtime, dir), `/rt/${dir}`);
  tree.write('/w/sleep.c', fs.readFileSync(new URL('wasi-sleep.c', import.meta.url)));
  const preopens = { '/tc': '/tc', '/rt': '/rt', '/w': '/w', '.': '/w' };
  const clang = await WebAssembly.compile(fs.readFileSync(`${tc}/bin/clang.wasm`));
  const lld = await WebAssembly.compile(fs.readFileSync(`${tc}/bin/wasm-ld.wasm`));
  for (const [src, dst] of [['/rt/core/thread.c', '/w/thread.o'], ['/w/sleep.c', '/w/sleep.o']]) {
    const r = await runWasi({ module: clang, tree, preopens, args: ['clang', '--target=wasm32-wasip1', '--sysroot=/tc/sysroot', '-resource-dir', '/tc/resource', '-std=gnu11', '-O2', '-ffunction-sections', '-fdata-sections', '-I/rt/core/include', ...(jspi ? ['-DSLEEP_JSPI'] : []), '-c', src, '-o', dst] });
    assert.equal(r.code, 0, r.stderr);
  }
  const r = await runWasi({ module: lld, tree, preopens, args: ['wasm-ld', '-o', '/w/sleep.wasm', '/tc/sysroot/lib/wasm32-wasip1/crt1-command.o', '/w/thread.o', '/w/sleep.o', '-L/tc/sysroot/lib/wasm32-wasip1', '-lc', '/tc/resource/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a', '--gc-sections', ...(jspi ? ['--export=__stack_pointer'] : [])] });
  assert.equal(r.code, 0, r.stderr);
  const module = await WebAssembly.compile(tree.read('/w/sleep.wasm'));
  assert.ok(WebAssembly.Module.imports(module).some(({ name }) => name === 'poll_oneoff'));
  return module;
}

if (parentPort) {
  const { module, blocked } = workerData;
  if (blocked) globalThis.document = {};
  parentPort.postMessage(await runWasi({ module, args: blocked ? ['sleep', 'blocked'] : ['sleep'], tree: new Tree(), preopens: {} }));
} else {
  async function runWorker(t, module, blocked = false) {
    const worker = new Worker(new URL(import.meta.url), { workerData: { module, blocked } });
    t.after(() => worker.terminate());
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error('WASI sleep worker did not finish')), 3000);
      worker.once('message', value => { clearTimeout(timer); resolve(value); });
      worker.once('error', error => { clearTimeout(timer); reject(error); });
    });
  }

  test('WASI libc nanosleep and the real runtime sleep wait in a worker', { skip: !tc, timeout: 60000 }, async (t) => {
    const result = await runWorker(t, await compileSleep());
    assert.equal(result.code, 0, `WASI sleep exited ${result.code}: ${result.stderr}`);
    assert.match(result.stdout, /^sleep ns: \d+ \d+\n$/);
  });

  test('runtime sleep stops rather than spinning when synchronous waiting is unavailable', { skip: !tc, timeout: 60000 }, async (t) => {
    const result = await runWorker(t, await compileSleep(), true);
    assert.equal(result.code, 14);
  });

  test('WASI libc fdopen append preserves bytes already in the file', { skip: !tc, timeout: 60000 }, async () => {
    const module = await compileSleep();
    const tree = new Tree();
    tree.write('/w/file', new TextEncoder().encode('base'));
    const result = await runWasi({ module, args: ['sleep', 'append'], tree, preopens: { '/w': '/w' } });
    assert.equal(result.code, 0, result.stderr);
    assert.equal(new TextDecoder().decode(tree.read('/w/file')), 'baseX');
  });

  test('real WASI clocks suspend a JSPI activation without blocking the event loop', { skip: !tc, timeout: 60000 }, async (t) => {
    const module = await compileSleep(true);
    assert.equal(typeof WebAssembly.Suspending, 'function');
    t.mock.method(Atomics, 'wait', () => { throw new Error('JSPI must not block'); });
    let turns = 0;
    const timer = setInterval(() => { turns++; }, 1);
    try {
      const result = await runWasi({ module, args: ['sleep'], tree: new Tree(), preopens: {} });
      assert.equal(result.code, 0, `JSPI sleep exited ${result.code}: ${result.stderr}`);
      assert.match(result.stdout, /^sleep ns: \d+ \d+\n$/);
      assert.ok(turns > 0);
    } finally {
      clearInterval(timer);
    }
  });
}
