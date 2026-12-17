// Exercise native calls on two Node threads without a page, server or GPU.
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { Worker, isMainThread, parentPort, workerData } from 'node:worker_threads';
import { once } from 'node:events';

const { entry } = createRequire(import.meta.url)(process.argv[2]);
const memory = workerData?.memory ?? new WebAssembly.Memory({ initial: 32, maximum: 32, shared: true });
const bytes = new Uint8Array(memory.buffer);
const box = new Uint8Array(new SharedArrayBuffer(256));
const slots = new BigUint64Array(box.buffer);
function call(op, a = 0, b = 0) {
    slots[31] = BigInt(op);
    slots[0] = BigInt(a);
    slots[1] = BigInt(b);
    assert.equal(entry(bytes, box, {}), 0, `native call ${op}`);
    return Number(slots[0]);
}
slots[30] = workerData?.token ?? 0n;
call(-1);
const token = slots[30];
assert.notEqual(token, 0n);
if (isMainThread) {
    const values = [11, 5, 19, 7];
    const offset = 24 * 65536;
    new Uint32Array(memory.buffer, offset, values.length).set(values);
    const worker = new Worker(new URL(import.meta.url), {
        argv: process.argv.slice(2), workerData: { memory, token, offset, count: values.length },
    });
    const message = once(worker, 'message');
    const [code] = await once(worker, 'exit');
    assert.equal(code, 0);
    const [sum] = await message;
    assert.equal(sum, values.reduce((a, b) => a + b, 0));
    console.log(`Rust worker sum: ${sum}`);
} else {
    assert.equal(token, workerData.token);
    // The freestanding fixture defines only worker_sum, with no function imports.
    parentPort.postMessage(call(0, workerData.offset, workerData.count));
}
