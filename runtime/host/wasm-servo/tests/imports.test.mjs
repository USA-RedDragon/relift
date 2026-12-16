import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';

const source = await readFile(new URL('../bridge.js', import.meta.url), 'utf8');
const types = 'export const exp={left:[2,[],["i32"]],right:[3,[],["i32"]]},imp=[["value",[],["i32"],"left"],["value",[],["i32"],"right"]];';
const url = 'data:text/javascript;base64,' + Buffer.from(types).toString('base64');
const { instantiate } = await import('data:text/javascript;base64,' + Buffer.from(source.replace("'./types.js'", JSON.stringify(url))).toString('base64'));

test('memory and functions can live in different import namespaces', () => {
    globalThis.crossOriginIsolated = true;
    globalThis.reliftNative = (_mem, box, callback) => {
        const slots = new BigUint64Array(box.buffer);
        const op = slots[31];
        if (op === 18446744073709551615n) slots[30] = 1n;
        else {
            slots[31] = op - 2n;
            callback.invoke();
        }
        return 0;
    };
    try {
        const memory = new WebAssembly.Memory({ initial: 1, maximum: 2, shared: true });
        const { exports } = instantiate({ env: { memory }, left: { value: () => 17 }, right: { value: () => 29 } });
        assert.equal(exports.left(), 17);
        assert.equal(exports.right(), 29);
    } finally {
        delete globalThis.reliftNative;
        delete globalThis.crossOriginIsolated;
    }
});
