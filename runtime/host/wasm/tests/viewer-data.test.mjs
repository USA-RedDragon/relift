import { viewerHtml } from './viewer.mjs';
import { createHash } from 'node:crypto';
import { test } from 'node:test';
import assert from 'node:assert/strict';
import vm from 'node:vm';

const html = viewerHtml();
const worker = html.match(/id="stream-worker">([\s\S]+?)<\/script>/)[1];
// Drive the actual worker imports with a one-page guest, without a WASI toolchain.
async function guest(saved, run, {request, outputs, failWrites = 0, failEveryWrite = false, assets} = {}) {
    const memory = new WebAssembly.Memory({initial: 1});
    const bytes = new Uint8Array(memory.buffer), view = new DataView(memory.buffer);
    const messages = [];
    const sab = new SharedArrayBuffer(20);
    let done;
    const end = new Promise(resolve => { done = resolve; });
    const context = {
        onmessage: null, TextEncoder, TextDecoder,
        postMessage(m) {
            messages.push(structuredClone(m));
            if (m.saved) Atomics.store(new Int32Array(sab), 4, failWrites && (failEveryWrite || ![...m.saved.keys()].some(p => p.endsWith('.tmp'))) ? (failWrites--, -1) : 1);
            if (m.want) {
                const ctl = new Int32Array(sab);
                Atomics.store(ctl, 3, request ?? 0);
                Atomics.add(ctl, 0, 1);
            }
            if ('exit' in m || m.error) done();
        },
        WebAssembly: {
            compile: async () => ({}), Module: {imports: () => []},
            instantiate: async (_, {wasi_snapshot_preview1: wasi}) => ({exports: {
                memory, relift_width: () => 1, relift_height: () => 1, relift_frame_ms: () => 16,
                _start() {
                    const path = (s, at = 256) => {
                        const data = new TextEncoder().encode(s);
                        bytes.set(data, at);
                        return [at, data.length];
                    };
                    function open(name, flags = 0) {
                        assert.equal(wasi.path_open(4, 0, ...path(name), flags, flags ? 64n : 2n, 0n, 0, 8), 0);
                        return view.getUint32(8, true);
                    }
                    view.setUint32(16, 128, true); view.setUint32(20, 4, true);
                    run(wasi, open, path, bytes, view);
                },
            }}),
        },
    };
    vm.runInNewContext(worker, context);
    context.onmessage({data: {args: ['program'], sab, saved, assets}});
    await end;
    assert.deepEqual(messages.at(-1), {exit: 0}, JSON.stringify(messages.at(-1)));
    if (outputs) outputs.push(...messages);
    return messages.filter(m => m.saved).map(m => m.saved);
}

test('the standalone menu carries the launcher font and its exact license', async () => {
    const {readFileSync} = await import('node:fs');
    const asset = name => readFileSync(new URL(`../../../../assets/fonts/${name}`, import.meta.url));
    for (const [id, name] of [['menu-font', 'NotoSans-Bold.ttf'], ['font-license', 'LICENSE-NotoSans.txt']]) {
        const encoded = html.split(`id="${id}">`)[1]?.split('</script>')[0];
        assert.ok(encoded, name);
        assert.deepEqual(Buffer.from(encoded, 'base64'), asset(name));
    }
});

test('the font and notices mount is read-only, seekable and never saved', async () => {
    const assets = new Map([['/assets/fonts/0.ttf', Uint8Array.of(8, 7, 6, 5)]]);
    const writes = await guest(undefined, (w, open, path, b, v) => {
        assert.equal(w.fd_prestat_get(5, 32), 0);
        assert.equal(w.path_open(5, 0, ...path('fonts/0.ttf'), 0, 2n, 0n, 0, 8), 0);
        const fd = v.getUint32(8, true);
        assert.equal(w.fd_seek(fd, -2n, 2, 32), 0);
        assert.equal(v.getBigUint64(32, true), 2n);
        assert.equal(w.fd_read(fd, 16, 1, 24), 0);
        assert.deepEqual([...b.slice(128, 130)], [6, 5]);
        assert.equal(w.fd_write(fd, 16, 1, 24), 8);
        assert.equal(w.path_open(5, 0, ...path('fonts/0.ttf'), 8, 64n, 0n, 0, 8), 76);
        assert.equal(w.fd_close(fd), 0);
    }, {assets});
    assert.deepEqual(writes, []);
});

test('streaming worker sends F instead of K while the page is paused', async () => {
    await guest(undefined, (w, open, path, b, v) => {
        assert.equal(w.fd_read(6, 16, 1, 24), 0);
        assert.deepEqual([...b.slice(128, 132)], [70, 0, 0, 0]);
        assert.equal(w.fd_read(6, 16, 1, 24), 0);
        assert.deepEqual([...b.slice(128, 132)], [0, 0, 0, 0]);
    }, {request: 1});
});

test('the worker forwards picture placement, overlay changes and the clear message', async () => {
    const outputs = [];
    await guest(undefined, (w, open, path, b, v) => {
        for (const [kind, body] of [[80, [2,0,3,0,4,0,5,0]],
            [77, [20,0,10,0,1,0,2,0,1,0,1,0,20,30,40,255]], [77, Array(12).fill(0)]]) {
            b.set([kind,0,0,0,body.length,0,0,0,...body], 128);
            v.setUint32(20, body.length + 8, true);
            assert.equal(w.fd_write(5, 16, 1, 24), 0);
        }
    }, {outputs});
    assert.deepEqual(outputs.filter(m => m.picture || m.overlay).map(m => [...(m.picture ?? m.overlay)]), [
        [2,0,3,0,4,0,5,0], [20,0,10,0,1,0,2,0,1,0,1,0,20,30,40,255], Array(12).fill(0),
    ]);
});

test('streaming worker reports a valid PAL cadence and ignores invalid timing frames', async () => {
    const outputs = [];
    await guest(undefined, (w, open, path, b, v) => {
        for (const hz of [0, 50, 1000]) {
            b.set([84, 0, 0, 0, 4, 0, 0, 0, hz & 255, hz >> 8, 0, 0], 128);
            v.setUint32(20, 12, true);
            assert.equal(w.fd_write(5, 16, 1, 24), 0);
        }
    }, {outputs});
    assert.deepEqual(outputs.filter(m => 'hz' in m), [{hz: 50}]);
});

test('sync reports failure and can be retried on the same descriptor', async () => {
    await guest(undefined, (w, open, path, b) => {
        const fd = open('cart', 13);
        b.set([1, 2, 3, 4], 128);
        assert.equal(w.fd_write(fd, 16, 1, 24), 0);
        assert.equal(w.fd_sync(fd), 29);
        assert.equal(w.fd_sync(fd), 0);
        assert.equal(w.fd_close(fd), 0);
    }, {failWrites: 1, failEveryWrite: true});
});

test('failed rename reports IO and retains staging data for retry', async () => {
    await guest(new Map([['/data/cart.sav', Uint8Array.of(1)]]), (w, open, path, b) => {
        const fd = open('cart.tmp', 13);
        b.set([9, 8, 7, 6], 128);
        assert.equal(w.fd_write(fd, 16, 1, 24), 0);
        assert.equal(w.fd_sync(fd), 0);
        assert.equal(w.fd_close(fd), 0);
        assert.equal(w.path_rename(4, ...path('cart.tmp'), 4, ...path('cart.sav', 384)), 29);
        assert.equal(w.path_rename(4, ...path('cart.tmp'), 4, ...path('cart.sav', 384)), 0);
    }, {failWrites: 1});
});

test('battery temp file replaces the old save, surviving a fresh worker', async () => {
    const previous = new Map([['/data/relift/cart.sav', Uint8Array.of(1)]]);
    const writes = await guest(previous, (w, open, path, b, v) => {
        assert.equal(w.fd_prestat_get(4, 0), 0, 'missing /data preopen');
        assert.equal(w.fd_prestat_dir_name(4, 32, v.getUint32(4, true)), 0);
        assert.equal(new TextDecoder().decode(b.slice(32, 37)), '/data');
        assert.equal(w.path_create_directory(4, ...path('relift')), 20);
        assert.equal(w.path_filestat_get(4, 0, ...path('relift'), 32), 0);
        assert.equal(b[48], 3);
        const fd = open('relift/cart.tmp', 13);
        b.set([255, 0, 2, 3], 128);
        assert.equal(w.fd_write(fd, 16, 1, 24), 0);
        b.fill(0, 128, 132);
        assert.equal(w.fd_sync(fd), 0);
        assert.equal(w.fd_close(fd), 0);
        assert.equal(w.path_rename(4, ...path('relift/cart.tmp'), 4, ...path('relift/cart.sav', 384)), 0);
    });
    assert.deepEqual(writes.at(-1), new Map([['/data/relift/cart.sav', Uint8Array.of(255, 0, 2, 3)]]));
    assert.deepEqual(await guest(writes.at(-1), (w, open, path, b, v) => {
        const fd = open('relift/cart.sav');
        assert.equal(w.fd_read(fd, 16, 1, 24), 0);
        assert.deepEqual([...b.slice(128, 132)], [255, 0, 2, 3]);
        assert.equal(w.fd_read(fd, 16, 1, 24), 0);
        assert.equal(v.getUint32(24, true), 0);
        assert.equal(w.fd_close(fd), 0);
    }), []);
});
test('WASI libc can write and reload a battery file using preopen rights', async () => {
    const dest = 'relift/save/cart.sav', stage = dest + '.1-0.tmp';
    function libcOpen(w, path, v, name, writing) {
        assert.equal(w.fd_fdstat_get(4, 32), 0);
        const inherited = v.getBigUint64(48, true);
        const access = inherited & (writing ? 64n : 2n);
        assert.equal(w.path_open(4, 0, ...path(name), writing ? 13 : 0, access, inherited, 0, 8), 0);
        return v.getUint32(8, true);
    }
    const writes = await guest(undefined, (w, _open, path, b, v) => {
        assert.equal(w.path_create_directory(4, ...path('relift')), 0);
        assert.equal(w.path_create_directory(4, ...path('relift/save')), 0);
        const fd = libcOpen(w, path, v, stage, true);
        b.set([90, 0, 2, 3], 128);
        assert.equal(w.fd_write(fd, 16, 1, 24), 0, 'wasi-libc open must grant FD_WRITE');
        assert.equal(w.fd_sync(fd), 0);
        assert.equal(w.fd_close(fd), 0);
        assert.equal(w.path_rename(4, ...path(stage), 4, ...path(dest, 384)), 0);
    });
    assert.deepEqual(writes.at(-1), new Map([['/data/' + dest, Uint8Array.of(90, 0, 2, 3)]]));
    await guest(writes.at(-1), (w, _open, path, b, v) => {
        const fd = libcOpen(w, path, v, dest, false);
        assert.equal(w.fd_read(fd, 16, 1, 24), 0, 'wasi-libc open must grant FD_READ');
        assert.deepEqual([...b.slice(128, 132)], [90, 0, 2, 3]);
        assert.equal(w.fd_close(fd), 0);
    });
});

test('save cleanup cannot mutate devices or escape /data', async () => {
    const writes = await guest(undefined, (w, open, path) => {
        assert.equal(w.path_create_directory(4, ...path('save')), 0);
        assert.equal(w.path_create_directory(4, ...path('../relift')), 76);
        assert.equal(w.path_unlink_file(3, ...path('out')), 76);
        assert.equal(w.path_link(), 52);
        const fd = open('save/cart', 9);
        assert.equal(w.fd_close(fd), 0);
        assert.equal(w.path_remove_directory(4, ...path('save')), 55);
        assert.equal(w.path_rename(4, ...path('save/cart'), 3, ...path('out', 384)), 76);
        assert.equal(w.path_unlink_file(4, ...path('save/cart')), 0);
        assert.equal(w.path_remove_directory(4, ...path('save')), 0);
        assert.equal(w.fd_close(4), 0);
        assert.equal(w.path_create_directory(4, ...path('save')), 8);
    });
    assert.deepEqual(writes, [new Map([['/data/save/cart', new Uint8Array()]]), new Map()]);
});

// Exercise the page/worker handshake. Minimal IndexedDB double: structured clone
// on put/get, asynchronous open and transaction completion, shared across runs.
function viewer(indexedDB) {
    const listeners = {};
    const document = {hidden: false, querySelector: () => ({textContent: '', value: ''}),
        addEventListener: (name, fn) => { listeners[name] = fn; }};
    const context = {
        indexedDB, crypto, clearInterval, setInterval, crossOriginIsolated: true, window: {addEventListener: (name, fn) => { listeners[name] = fn; }}, performance, Map,
        Worker: class {
            postMessage(message) { this.message = message; }
            terminate() {}
        },
        URL: {createObjectURL: () => 'blob:'}, Blob,
        document,
        TextEncoder, TextDecoder, cancelAnimationFrame() {}, resumeControls: {}, log: {}, statusLine: {},
        canvas: {style: {}, getContext: () => ({})}, requestAnimationFrame: () => 0,
        resetInput() {}, audio: undefined, audioNext: 0, ds: false,
        console: {warn() {}, error() {}},
    };
    const script = html.slice(html.indexOf('// A blocking program in a worker:'), html.indexOf('async function readNoticeFile('));
    const inputs = html.slice(html.indexOf('const KIND ='), html.indexOf('function stylus('));
    vm.runInNewContext('let worker, animation; ' + inputs + script + `
        this.launch = async file => { await run(file); return worker; };`, context);
    context.launch.hide = () => { document.hidden = true; listeners.visibilitychange?.(); };
    context.launch.status = context.statusLine;
    context.launch.canvas = context.canvas;
    return context.launch;
}

test('hidden flush waits for the next input request when guest is busy', async () => {
    const launch = viewer(database());
    const worker = await launch(program(1, [['relift_save_flush']]));
    launch.hide();
    const ctl = new Int32Array(worker.message.sab);
    assert.equal(ctl[0], 0);
    worker.onmessage({data: {want: true}});
    assert.equal(ctl[3], 1);
    assert.equal(ctl[0], 1);
});

test('hiding a paused input request asks a flush-capable guest to save immediately', async () => {
    const launch = viewer(database());
    const worker = await launch(program(1, [['relift_save_flush']]));
    worker.onmessage({data: {want: true}});
    launch.hide();
    const ctl = new Int32Array(worker.message.sab);
    assert.equal(ctl[3], 1);
    assert.equal(ctl[0], 1);
});

// A real Wasm module: relift_width and optional markers alias a no-op function
// or a memory. Vary the custom section to simulate a new build of one image.
function program(build, markers = [], filename = 'program.wasm', host = [['relift_width'], ['relift_key_legend']]) {
    const section = (id, body) => [id, ...(body.length < 128 ? [body.length] : [body.length % 128 + 128, body.length >> 7]), ...body];
    const exports = [...host, ...markers].flatMap(([name, kind = 0]) =>
        [name.length, ...new TextEncoder().encode(name), kind, 0]);
    return new File([Uint8Array.of(0, 97, 115, 109, 1, 0, 0, 0,
        ...section(0, [0, build]), ...section(1, [1, 96, 0, 0]), ...section(3, [1, 0]),
        ...section(5, [1, 0, 1]), ...section(7, [host.length + markers.length, ...exports]),
        ...section(10, [1, 2, 0, 11]))], filename);
}

test('legacy programs without port events get a visible rebuild instruction instead of a dead canvas', async () => {
    for (const name of ['relift_frame', 'relift_width']) {
        const launch = viewer(database());
        assert.equal(await launch(program(1, [], 'old.wasm', [[name]])), undefined);
        assert.equal(launch.status.textContent, 'Rebuild this program to use the browser viewer.');
        assert.equal(launch.canvas.hidden, true);
    }
});

function database(records = new Map()) {
    const db = {
        createObjectStore() {}, close() {},
        transaction() {
            const tx = {objectStore: () => ({
                get: key => ({result: structuredClone(records.get(key))}),
                put: (value, key) => { records.set(key, structuredClone(value)); return {}; },
            })};
            queueMicrotask(() => tx.oncomplete());
            return tx;
        },
    };
    return {open() {
        const req = {result: db};
        queueMicrotask(() => { req.onupgradeneeded?.(); req.onsuccess(); });
        return req;
    }};
}

test('switching games waits for an in-flight save to settle', async () => {
    const storage = database();
    let finish;
    const originalOpen = storage.open;
    storage.open = () => { const req = originalOpen(); queueMicrotask(() => {
        const db = req.result, transaction = db.transaction;
        db.transaction = (...args) => {
            const tx = transaction(...args);
            if (args[1] === 'readwrite') {
                Object.defineProperty(tx, 'oncomplete', {set(fn) { finish = fn; }, get() { return () => {}; }});
            }
            return tx;
        };
    }); return req; };
    const marker = 'relift_save_v1_gba_' + 'a'.repeat(64);
    const gated = viewer(storage), a = await gated(program(2, [[marker]]));
    const saving = a.onmessage({data: {saved: new Map([['/data/x', Uint8Array.of(1)]])}});
    await Promise.resolve();
    let switched = false;
    const switching = gated(program(3, [[marker]])).then(() => { switched = true; });
    await new Promise(resolve => setImmediate(resolve));
    assert.equal(switched, false);
    finish();
    await saving; await switching;
});

test('two identically named programs keep separate snapshots across reloads', async () => {
    const storage = database();
    const launch = viewer(storage);
    const a = await launch(program(1));
    const saved = new Map([['/data/cart.sav', Uint8Array.of(255, 0, 3)]]);
    await a.onmessage({data: {saved}});
    const b = await launch(program(2));
    assert.deepEqual(b.message.saved, new Map());
    const reload = await viewer(storage)(program(1));
    assert.deepEqual(reload.message.saved, saved);
});

const image = 'relift_save_v1_nds_' + 'a0123456789bcdef'.repeat(4);
const other = image.slice(0, -1) + '0';
test('a rebuilt NDS image keeps its save, but an identically named different image does not', async () => {
    const storage = database();
    const a = await viewer(storage)(program(1, [[image]]));
    const saved = new Map([['/data/relift/save/cart.sav', Uint8Array.of(42)]]);
    await a.onmessage({data: {saved}});
    const rebuilt = await viewer(storage)(program(2, [[image]], 'renamed.wasm'));
    assert.deepEqual(rebuilt.message.saved, saved);
    const different = await viewer(storage)(program(1, [[other]]));
    assert.deepEqual(different.message.saved, new Map());
});

test('a GB battery follows its image across rebuilds but not across systems', async () => {
    const storage = database();
    const gb = image.replace('nds', 'gb');
    const a = await viewer(storage)(program(1, [[gb]]));
    const saved = new Map([['/data/relift/save/cart.sav', Uint8Array.of(42)]]);
    await a.onmessage({data: {saved}});
    const rebuilt = await viewer(storage)(program(2, [[gb]], 'renamed.wasm'));
    assert.deepEqual(rebuilt.message.saved, saved);
    assert.deepEqual((await viewer(storage)(program(1, [[image]]))).message.saved, new Map());
});

test('flush-capable browser guests preserve image-scoped saves across rebuilds', async () => {
    for (const system of ['gb', 'gba', 'nds', 'n64', 'genesis']) {
        const storage = database();
        const marker = image.replace('nds', system);
        const exports = [[marker], ['relift_save_flush']];
        const first = await viewer(storage)(program(1, exports));
        const saved = new Map([['/data/relift/save/cart.sav', Uint8Array.of(21)]]);
        await first.onmessage({data: {saved}});
        assert.deepEqual((await viewer(storage)(program(2, exports))).message.saved, saved, system);
    }
});

test('absent, malformed, non-function or ambiguous markers keep the exact legacy Wasm key', async () => {
    for (const markers of [[], [[image, 2]], [[image], [other]], [[image], [other.slice(0, -1)]], [[image.slice(0, -1)]],
        [[image + '0']], [[image + '\n']], [[image.slice(0, -1) + 'F']], [[image.replace('nds', 'other')]]]) {
        const file = program(1, markers);
        const key = createHash('sha256').update(new Uint8Array(await file.arrayBuffer())).digest('hex');
        const records = new Map();
        const worker = await viewer(database(records))(file);
        await worker.onmessage({data: {saved: new Map()}});
        assert.deepEqual([...records.keys()], [key], JSON.stringify(markers));
    }
});

test('save staging: parent stat, exclusive create and comparison before fclose', async () => {
    const writes = await guest(undefined, (w, open, path, b, v) => {
        for (const dir of ['.', 'relift', 'relift/save']) {
            assert.equal(w.path_create_directory(4, ...path(dir)), dir === '.' ? 20 : 0);
            assert.equal(w.path_filestat_get(4, 0, ...path(dir), 32), 0);
            assert.equal(b[48], 3);
        }
        const name = 'relift/save/cart.sav.0-1.tmp';
        const fd = open(name, 13);
        assert.equal(w.path_open(4, 0, ...path(name), 13, 64n, 0n, 0, 8), 20);
        b.set([3, 2, 1, 0], 128);
        assert.equal(w.fd_write(fd, 16, 1, 24), 0);
        const compare = open(name);
        b.fill(0, 128, 132);
        assert.equal(w.fd_read(compare, 16, 1, 24), 0);
        assert.deepEqual([...b.slice(128, 132)], [3, 2, 1, 0]);
        assert.equal(w.fd_close(compare), 0);
        assert.equal(w.fd_close(fd), 0);
        assert.equal(w.path_unlink_file(4, ...path(name)), 0);
    });
    assert.deepEqual(writes.at(-1), new Map());
});
