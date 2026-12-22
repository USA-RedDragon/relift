// node --test runtime/host/wasm/tests/nds-input.test.mjs
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import vm from 'node:vm';
import { runFrames, runStream } from '../../../../launcher/web/build.js';

const html = readFileSync(new URL('../index.html', import.meta.url), 'utf8');
const page = html.split('<script>').at(-1).split('</script>')[0];
const worker = html.split('id="stream-worker">')[1].split('</script>')[0];

// Drive the page's actual key, pointer, frame request and Atomics handlers.
async function viewer(w = 256, h = 384) {
    const events = {}, buttons = [], axes = [], on = (name, fn, opts) => { if (!opts?.capture) events[name] = fn; };
    const canvas = {
        style: {}, addEventListener: on, setPointerCapture() {},
        getBoundingClientRect: () => ({left: 10, top: 20, width: 512, height: 768}),
        getContext: () => ({createImageData() {}}),
    };
    let tick, port, sab;
    const context = vm.createContext({
        window: new EventTarget(), navigator: {getGamepads: () => [{connected: true, mapping: 'standard', buttons, axes}]},
        crossOriginIsolated: true, Blob, URL, performance, crypto, TextEncoder, TextDecoder, location: {href: 'file:///game/'},
        document: Object.assign(new EventTarget(), {querySelector: s => s === 'canvas' ? canvas : {}}),
        gameMenu: {open: false}, resumeControls: {}, noticePicker: {},
        addEventListener: on, requestAnimationFrame: fn => { tick = fn; },
        Worker: class { postMessage(data) { port = this; sab = data.sab; } },
    });
    vm.runInContext(page, context);
    await vm.runInContext("stream(new Uint8Array(), 'game', [])", context);
    port.onmessage({data: {ready: true, w, h, ms: 16}});
    return {
        buttons, axes, sab,
        key(code, type = 'keydown') { events[type]({type, code, preventDefault() {}}); },
        pen(type, x = 0, y = 0, pointerId = 1) {
            events[type]?.({type, pointerId, button: 0, clientX: x + 10, clientY: y + 20, preventDefault() {}});
        },
        sample() {
            port.onmessage({data: {want: true}});
            tick(Infinity);
            return Atomics.load(new Int32Array(sab), 1) >>> 0;
        },
    };
}

test('DS keyboard and standard pad match native ports in KEYINPUT, X, Y order', async () => {
    const v = await viewer();
    const codes = ['KeyX','KeyZ','Backspace','Enter','ArrowRight','ArrowLeft','ArrowUp','ArrowDown','KeyW','KeyQ','KeyS','KeyA'];
    const buttons = [1,0,8,9,15,14,12,13,5,4,3,2];
    for (const [i, code] of codes.entries()) {
        v.key(code);
        assert.equal(v.sample(), 1 << i, code);
        v.key(code, 'keyup');
        assert.equal(v.sample(), 0);
        v.buttons[buttons[i]] = {pressed: true};
        assert.equal(v.sample(), 1 << i, `button ${buttons[i]}`);
        v.buttons[buttons[i]] = null;
    }
    v.axes.push(-1, 1);
    assert.equal(v.sample(), 32 | 128);
    v.axes.splice(0, 2, 1, -1);
    assert.equal(v.sample(), 16 | 64);
});

test('GB keeps existing bindings, no stylus', async () => {
    const v = await viewer(160, 144);
    v.key('KeyZ'); v.key('ShiftRight'); v.key('KeyQ'); v.pen('pointerdown', 20, 500);
    assert.equal(v.sample(), 5);
});

test('lower display only, scaled edges, captured drag, cancel, release and blur', async () => {
    const v = await viewer();
    v.key('Enter');
    v.pen('pointerdown', 50, 383);
    assert.equal(v.sample(), 8);
    v.pen('pointerup');
    v.pen('pointerdown', 0, 384);
    assert.equal(v.sample(), 0x1008);
    v.pen('pointermove', 511, 767);
    assert.equal(v.sample(), 0xbfff1008);
    v.pen('pointerup', 0, 0, 2);
    assert.equal(v.sample(), 0xbfff1008);
    for (const [x, y] of [[512,400],[-1,384],[100,768],[1,383]]) {
        v.pen('pointermove', x, y);
        assert.equal(v.sample(), 8);
        v.pen('pointermove', 256, 576);
        assert.equal(v.sample(), 0x60801008);
    }
    for (const event of ['pointerup','pointercancel','lostpointercapture','blur']) {
        v.pen(event);
        assert.equal(v.sample(), event === 'blur' ? 0 : 8);
        v.pen('pointerdown', 0, 384);
    }
});

// Substitute only the guest: read /relift/in in the same two pieces as channel.c.
function guest(packets) {
    return async (_, {wasi_snapshot_preview1: wasi}) => {
        const memory = new WebAssembly.Memory({initial: 1});
        const bytes = new Uint8Array(memory.buffer), dv = new DataView(memory.buffer);
        function _start() {
            bytes.set([105, 110]); // in
            assert.equal(wasi.path_open(3, 0, 0, 2, 0, 0n, 0n, 0, 4), 0);
            for (const [offset, size] of [[32, 8], [40, 4]]) {
                dv.setUint32(8, offset, true); dv.setUint32(12, size, true);
                assert.equal(wasi.fd_read(dv.getUint32(4, true), 8, 1, 16), 0);
                assert.equal(dv.getUint32(16, true), size);
            }
            packets.push([...bytes.slice(32, 44)]);
        }
        return {exports: {memory, _start, relift_width: () => 256, relift_height: () => 384, relift_frame_ms: () => 16}};
    };
}

test('viewer worker, live and recorded channels agree on all four K bytes', async t => {
    const packets = [], v = await viewer();
    for (const i of [0,1,2,3,4,5,8,9,12,13,14,15]) v.buttons[i] = {pressed: true};
    v.pen('pointerdown', 511, 767);
    assert.equal(v.sample(), 0xbfff1fff);
    const mask = Atomics.load(new Int32Array(v.sab), 1);
    const expected = [75,0,0,0,4,0,0,0,255,31,255,191];

    await new Promise((resolve, reject) => {
        const scope = {onmessage: null, TextEncoder, TextDecoder,
            WebAssembly: {compile: async () => ({}), Module: {imports: () => []}, instantiate: guest(packets)},
            postMessage(data) { if (data.error) reject(Error(data.error)); if ('exit' in data) resolve(); }};
        vm.runInNewContext(worker, scope);
        scope.onmessage({data: {args: [], sab: v.sab, saved: new Map()}});
    });
    t.mock.method(WebAssembly, 'instantiate', guest(packets));
    await runStream({module: {}, nextKeys: () => mask});
    await runFrames({module: {}, keys: [mask]});
    assert.deepEqual(packets, [expected, expected, expected]);
});
