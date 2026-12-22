import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import { setImmediate } from 'node:timers/promises';
import { runWasi, Tree } from '../wasi-host.js';

const fixture = readFileSync(new URL('./fixtures/fiber-exit.wasm', import.meta.url));
const hasJSPI = typeof WebAssembly.Suspending === 'function' && typeof WebAssembly.promising === 'function';

for (const [mode, name, code] of [[0, 'return', 0], [1, 'proc_exit', 7], [2, 'trap']]) {
  test(`runWasi settles parked JSPI activations on ${name}`, {
    skip: hasJSPI ? false : 'requires Node with WebAssembly JSPI', timeout: 2000,
  }, async (t) => {
    const activations = new Map();
    const promising = WebAssembly.promising;
    let exports;
    // Observe the actual JSPI promises; the guest and suspension/resume path still run in Wasm.
    t.mock.method(WebAssembly, 'promising', (fn) => {
      const wrapped = promising(fn);
      return (...args) => {
        const id = fn === exports._start ? 0 : args[0];
        const promise = wrapped(...args);
        activations.set(id, 'pending');
        promise.then(
          () => activations.set(id, 'returned'),
          (e) => activations.set(id, e instanceof WebAssembly.RuntimeError ? 'trapped' : 'rejected'),
        );
        return promise;
      };
    });
    const run = runWasi({
      module: await WebAssembly.compile(fixture), args: [], tree: new Tree(), preopens: {},
      onExports(instanceExports) { exports = instanceExports; exports.exit_mode.value = mode; },
    });
    if (name === 'trap') await assert.rejects(run, WebAssembly.RuntimeError);
    else assert.equal((await run).code, code);
    await setImmediate();
    assert.deepEqual([...activations], [
      [0, name === 'return' ? 'returned' : 'rejected'],
      [1, 'rejected'],
      [2, name === 'trap' ? 'trapped' : 'rejected'],
    ]);
  });
}
