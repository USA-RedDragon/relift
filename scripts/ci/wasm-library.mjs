// Link the same consumer against the original library and the lifted one; every call must agree.
import {readFileSync} from 'node:fs';
import {WASI} from 'node:wasi';
import assert from 'node:assert/strict';

const [, , original, lifted, consumer] = process.argv;
const bytes = file => readFileSync(file);

async function library(file, wasi) {
    const module = await WebAssembly.compile(bytes(file));
    const imports = wasi ? wasi.getImportObject() : {};
    const instance = await WebAssembly.instantiate(module, imports);
    if (wasi) wasi.initialize(instance);
    return instance.exports;
}
const a = await library(original);
const b = await library(lifted, new WASI({version: 'preview1'}));
const base = b.relift_memory_base();
assert.ok(base > 0 && b.relift_memory_size() >= 65536);

async function link(lib) {
    const {instance} = await WebAssembly.instantiate(bytes(consumer), {lib});
    return instance.exports.run;
}
const [runA, runB] = [await link(a), await link(b)];
for (let n = 0; n <= 40; n++) assert.equal(runB(n), runA(n), `run(${n})`);
console.log('consumer: run(0..40) equal against the original and the lifted library');

for (const [name, args] of [['add', [7, 0xFFFFFFFF]], ['fib', [30]], ['mulf', [1.5, -2.25]],
        ['scalef', [3.5, 1.25]], ['mix', [0x123456789ABCDEFn, 0xFEDCBA9876543210n]]])
    assert.equal(b[name](...args), a[name](...args), name);
console.log('scalar exports equal for i32, i64, f32 and f64');

const data = Uint8Array.from({length: 1000}, (_, i) => (i * 31 + 7) & 255);
const pa = a.lib_alloc(data.length), pb = b.lib_alloc(data.length);
new Uint8Array(a.memory.buffer, pa, data.length).set(data);
assert.equal(b.relift_memory_check(pb, data.length), base + pb);
new Uint8Array(b.memory.buffer, base + pb, data.length).set(data);
assert.equal(b.checksum(pb, data.length), a.checksum(pa, data.length));
assert.equal(b.relift_memory_check(pb, 0x7FFFFFFF), 0, 'a pair past the memory is refused');
assert.equal(b.relift_memory_check(0xFFFFFFFF, 2), 0, 'a wrapping pair is refused');
console.log('buffer marshalled through the exported allocator and relift_memory_check');
