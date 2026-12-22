import assert from 'node:assert/strict';
import test from 'node:test';
import { registerHooks } from 'node:module';
import { createHash } from 'node:crypto';

const hash = bytes => createHash('sha256').update(bytes).digest('hex');

test('build identifies the exact WASI module, including a warm worker', async t => {
  const hooks = registerHooks({
    resolve(specifier, context, next) {
      if (specifier !== './build.js') return next(specifier, context);
      const source = `export function runFrames() {}
        export function buildProgram({ modules }) {
          return new Uint8Array(WebAssembly.Module.customSections(modules.relift, 'id')[0]);
        }`;
      return { shortCircuit: true, url: 'data:text/javascript,' + encodeURIComponent(source) };
    },
  });
  t.after(() => hooks.deregister());
  const tool = Uint8Array.of(0, 97, 115, 109, 1, 0, 0, 0);
  const cli = id => Uint8Array.of(...tool, 0, 4, 2, 105, 100, id);
  let current = 1;
  t.mock.method(globalThis, 'fetch', async url => {
    if (url === '/cli') return new Response(cli(current));
    if (url === '/tc/manifest.json') return Response.json({ clang: 'tool', wasm_ld: 'tool', files: [{ path: 'tool', size: tool.length, sha256: hash(tool) }] });
    if (url === '/tc/tool') return new Response(tool);
    if (url === '/rt/manifest.json') return Response.json({ files: [] });
    throw new Error(url);
  });
  globalThis.onmessage = undefined;
  let result;
  const identities = [];
  globalThis.postMessage = reply => {
    if (reply.compilerSha256) identities.push(reply.compilerSha256);
    result = reply;
  };
  t.after(() => { delete globalThis.onmessage; delete globalThis.postMessage; });
  for (const expected of [1, 1, 2]) {
    await import(`../worker.js?generation=${expected}`);
    await onmessage({ data: { id: 1, op: 'build', sab: new SharedArrayBuffer(16), rom: { name: 'x.gb', bytes: tool }, packs: { toolchain: '/tc', runtime: '/rt', relift: '/cli' } } });
    assert.equal(result.error, undefined);
    assert.deepEqual(result.done.program, Uint8Array.of(expected));
    assert.equal(result.done.compilerSha256, hash(cli(expected)));
    current = 2;
  }
  assert.deepEqual(identities, [hash(cli(1)), hash(cli(2))]);
});
