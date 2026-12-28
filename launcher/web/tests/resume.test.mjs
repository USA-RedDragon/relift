import assert from 'node:assert/strict';
import { mkdtemp, readdir, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';
import { Worker } from 'node:worker_threads';

async function storage(t) {
  const root = await mkdtemp(join(tmpdir(), 'relift-resume-'));
  t.after(() => rm(root, { recursive: true, force: true }));
  return root;
}

async function build(root, options = {}) {
  const worker = new Worker(new URL('./resume-worker.mjs', import.meta.url), {
    workerData: { root, input: 1, compiler: 1, clang: 1, ...options },
  });
  const calls = [], logs = [];
  try {
    return await new Promise((resolve, reject) => {
      worker.on('error', reject);
      worker.on('exit', code => reject(new Error(`early exit ${code}`)));
      worker.on('message', ({ clang, log, done, error, stack }) => {
        if (error) reject(new Error(stack || error));
        if (clang) calls.push(clang);
        if (log) logs.push(log);
        if (done || (options.interrupt && logs.filter(s => s.startsWith('compiled ')).length === options.interrupt)) {
          resolve({ calls, logs, program: done?.program, n64TransferPak: done?.n64TransferPak });
        }
      });
    });
  } finally {
    await worker.terminate();
  }
}

const partials = async root => (await readdir(root, { recursive: true })).filter(name => name.endsWith('.o'));

test('a new worker reuses closed objects, counts them and links identical Wasm after termination', async t => {
  const root = await storage(t);
  const control = await build(await storage(t));
  assert.equal(control.calls.length, 3);
  assert.ok(WebAssembly.validate(control.program));
  const stopped = await build(root, { interrupt: 2 });
  assert.equal(stopped.program, undefined);
  assert.deepEqual(stopped.calls, control.calls.slice(0, 2));
  const resumed = await build(root);
  assert.deepEqual(resumed.calls, control.calls.slice(2));
  assert.equal(resumed.logs.filter(s => s.startsWith('reused ')).length, 2);
  assert.deepEqual(resumed.logs.filter(s => s.startsWith('progress: ')), control.logs.filter(s => s.startsWith('progress: ')));
  assert.ok(resumed.logs.includes('resume: saved'));
  assert.deepEqual(resumed.program, control.program);
  assert.deepEqual(await partials(root), []);
});

test('Transfer Pak success is marked and preserves the stock build checkpoint', async t => {
  const root = await storage(t);
  await build(root, { n64: true, interrupt: 2 });
  const stockObjects = await partials(root);
  assert.equal(stockObjects.length, 2);
  const optional = await build(root, { n64: true, n64TransferPak: true });
  assert.equal(optional.n64TransferPak, true);
  assert.equal(optional.calls.length, 3);
  assert.ok(WebAssembly.validate(optional.program));
  assert.deepEqual(await partials(root), stockObjects);
  const stock = await build(root, { n64: true, n64TransferPak: false });
  assert.equal(stock.n64TransferPak, undefined);
  assert.equal(stock.calls.length, 1);
  assert.deepEqual(await partials(root), []);
});

for (const change of ['input', 'compiler', 'clang']) test(`a changed ${change} invalidates the incomplete build`, async t => {
  const root = await storage(t);
  await build(root, { interrupt: 2 });
  assert.equal((await partials(root)).length, 2);
  assert.deepEqual(await readdir(root), ['packs'], 'Clear cache must also remove partial objects');
  const changed = await build(root, { [change]: 2 });
  assert.equal(changed.calls.length, 3);
  assert.deepEqual(changed.program, (await build(await storage(t), { [change]: 2 })).program);
  assert.deepEqual(await partials(root), []);
});

test('a quota failure does not advertise resume or prevent linking', async t => {
  const root = await storage(t);
  const result = await build(root, { failWrite: true });
  assert.ok(!result.logs.includes('resume: saved'));
  assert.ok(result.logs.includes('resume: unavailable'));
  assert.deepEqual(result.program, (await build(await storage(t))).program);
});

test('a damaged object is recompiled without losing valid siblings', async t => {
  const root = await storage(t);
  await build(root, { interrupt: 2 });
  const files = await partials(root);
  assert.equal(files.length, 2);
  await writeFile(join(root, files[0]), Uint8Array.of(77));
  const resumed = await build(root);
  assert.equal(resumed.calls.length, 2);
  assert.deepEqual(resumed.program, (await build(await storage(t))).program);
});
