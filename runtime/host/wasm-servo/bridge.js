import {exp, imp} from './types.js';

export function instantiate(all, module) {
    const imports = Object.values(all).find(ns => ns.memory instanceof WebAssembly.Memory),
          memory = imports.memory;
    if (!globalThis.crossOriginIsolated)
        throw new WebAssembly.LinkError('shared memory requires cross-origin isolation');
    let mem = new Uint8Array(memory.buffer);
    const box = new Uint8Array(new SharedArrayBuffer(256)), u = new BigUint64Array(box.buffer),
          d = new DataView(box.buffer), refs = [ null ];
    function write(i, t, x) {
        switch (t) {
        case 'i32':
            u[i] = BigInt(x >>> 0);
            break;
        case 'i64':
            u[i] = BigInt(x);
            break;
        case 'f32':
            d.setFloat32(i * 8, x, true);
            break;
        case 'f64':
            d.setFloat64(i * 8, x, true);
            break;
        case 'externref':
            u[i] = x === null ? 0n : BigInt(refs.push(x) - 1);
            break;
        default:
            throw Error(t)
        }
    }
    function read(i, t) {
        switch (t) {
        case 'i32':
            return d.getInt32(i * 8, true);
        case 'i64':
            return BigInt.asIntN(64, u[i]);
        case 'f32':
            return d.getFloat32(i * 8, true);
        case 'f64':
            return d.getFloat64(i * 8, true);
        case 'externref':
            return refs[Number(u[i])];
        default:
            throw Error(t)
        }
    }
    const cb = {
        invoke() {
            if (u[31] === 4294967293n) {
                const wide = u[3] === 8n,
                      view = wide ? new BigInt64Array(memory.buffer) : new Int32Array(memory.buffer);
                const expected = wide ? BigInt.asIntN(64, u[1]) : Number(BigInt.asIntN(32, u[1]));
                const nanos = BigInt.asIntN(64, u[2]);
                const result = Atomics.wait(view, Number(u[0] / u[3]), expected,
                                            nanos < 0n ? Infinity : Number(nanos) / 1e6);
                u[0] = result === 'ok' ? 0n : result === 'not-equal' ? 1n : 2n;
                return;
            }
            if (u[31] === 4294967294n) {
                u[0] = BigInt(Atomics.notify(new Int32Array(memory.buffer), Number(u[0]) / 4, Number(u[1])));
                if (u[0])
                    console.log("Atomics woke " + u[0]);
                return
            }
            if (u[31] === 4294967295n) {
                try {
                    u[0] = BigInt(memory.grow(Number(u[0])));
                    mem = new Uint8Array(memory.buffer)
                } catch {
                    u[0] = 4294967295n
                }
                return
            }
            const [name, a, b, namespace] = imp[Number(u[31])];
            try {
                let args = a.map((t, i) => read(i, t));
                if (/^__wbg_(writeBuffer|writeTexture|bufferData|bufferSubData|texImage|texSubImage|uniform)/
                        .test(name))
                    args = args.map(x => ArrayBuffer.isView(x) && x.buffer instanceof SharedArrayBuffer
                                             ? x.slice()
                                         : x instanceof SharedArrayBuffer ? new Uint8Array(x).slice().buffer
                                                                          : x);
                const r = (namespace === undefined ? imports : all[namespace])[name](...args);
                b.forEach((t, i) => write(i, t, b.length === 1 ? r : r[i]));
            } catch (e) {
                console.error('import ' + name + ' ' + e + ' ' + e.stack);
                throw e
            }
        }
    };
    function call(n) {
        if (mem.buffer !== memory.buffer)
            mem = new Uint8Array(memory.buffer);
        u[31] = BigInt(n);
        const rc = globalThis.reliftNative(mem, box, cb);
        if (rc)
            throw Error('native ' + n + ' trap ' + rc)
    }
    const exports = {
        memory,
        __wbindgen_externrefs : {
            get(idx) {
                u[0] = BigInt(idx);
                call(-2);
                return read(0, 'externref')
            },
            set(idx, x) {
                u[0] = BigInt(idx);
                write(1, 'externref', x);
                call(-3)
            }
        },
        __tls_base : {
            get value() {
                call(-4);
                return Number(u[0])
            }
        }
    };
    for (const [name, [ n, a, b ]] of Object.entries(exp))
        exports[name] = (...args) => {
            a.forEach((t, i) => write(i, t, args[i]));
            call(n);
            return b.length === 1 ? read(0, b[0]) : b.length ? b.map((t, i) => read(i, t)) : undefined
        };
    if (typeof module === 'string' && /^native:\d+$/.test(module))
        u[30] = BigInt(module.slice(7));
    call(-1);
    return {exports, module : 'native:' + u[30]};
}