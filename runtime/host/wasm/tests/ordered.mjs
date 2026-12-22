// From the repository root, with a WASI clang and a JSPI-capable Node:
// clang --target=wasm32-wasip1 -mtail-call -O2 -DRL_WASM_JSPI -Iruntime/core/include -Iruntime/core \
//   runtime/core/sched.c runtime/host/wasm/{fiber,tests/ordered}.c -Wl,--export=__stack_pointer -o ordered.wasm
// node runtime/host/wasm/tests/ordered.mjs ordered.wasm
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runWasi, Tree } from '../../../../launcher/web/wasi-host.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
const result = await runWasi({ module, args: ['ordered'], preopens: {}, tree: new Tree() });
assert.equal(result.code, 0, result.stderr);
assert.equal(result.stdout.trim(), 'ordered fibers passed');
// proc_exit on the second stack must settle runWasi, not strand _start.
const early = await runWasi({ module, args: ['ordered'], preopens: {}, tree: new Tree(), env: { TEST_CHILD_EXIT: '1' } });
assert.equal(early.code, 37, early.stderr);
console.log(result.stdout.trim());
