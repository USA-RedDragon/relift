// node --test runtime/host/wasm/tests/nds-input.test.mjs
import assert from 'node:assert/strict';
import { viewerHtml } from './viewer.mjs';
import test from 'node:test';
import vm from 'node:vm';
import { keyMessage, KIND, encode } from '../../../../launcher/web/events.js';
import { runFrames, runStream } from '../../../../launcher/web/build.js';

const html = viewerHtml();
const page = html.split('<script>').at(-1).split('</script>')[0];
const worker = html.split('id="stream-worker">')[1].split('</script>')[0];

// Drive the page's actual key, pointer, frame request and Atomics handlers.
async function viewer(w = 256, h = 384, menu = false) {
    const events = {}, buttons = [], axes = [], on = (name, fn, opts) => { if (!opts?.capture) events[name] = fn; };
    const canvas = {
        style: {}, addEventListener: on, setPointerCapture() {}, focus() {}, scrollIntoView() {}, classList: {toggle() {}},
        getBoundingClientRect: () => ({left: 10, top: 20, width: 512, height: 768}),
        getContext: () => ({createImageData() {}}),
    };
    const settingsButton = {}, licenses = {}, paints = [];
    const overlay = {getContext: () => ({
        createImageData: (w, h) => ({data: new Uint8ClampedArray(w * h * 4)}),
        putImageData: (image, x, y) => paints.push([x, y, ...image.data]),
    })};
    let tick, port, sab;
    const context = vm.createContext({
        window: new EventTarget(), settingsButton, menuAsset: () => new Uint8Array(), noticeBytes: null, fontNotice: new Uint8Array(), devicePixelRatio: 2, matchMedia: () => ({matches: true}),
        navigator: {maxTouchPoints: 5, getGamepads: () => [{connected: buttons.length !== 0, mapping: 'standard', buttons, axes}]},
        crossOriginIsolated: true, Blob, URL, performance, crypto, TextEncoder, TextDecoder, location: {href: 'file:///game/'},
        document: Object.assign(new EventTarget(), {querySelector: s => s === 'canvas' || s === '#stage' ? canvas : s === '#overlay' ? overlay : s === '#licenses' ? licenses : {}}),
        gameMenu: {open: false}, resumeControls: {firstElementChild: {}}, resumeGame: {}, noticePicker: {},
        addEventListener: on, requestAnimationFrame: fn => { tick = fn; },
        Worker: class { postMessage(data) { port = this; sab = data.sab; } },
    });
    vm.runInContext(page, context);
    const exports = [{name: 'relift_key_legend'}];
    if (menu) exports.push({name: 'relift_controls_scheme'});
    await context.stream(new Uint8Array(), 'game', [], exports);
    port.onmessage({data: {ready: true, w, h, ms: 16}});
    return {
        buttons, axes, sab, settingsButton, paints, overlay, canvas, resume: context.resumeControls.firstElementChild, shortcut: context.resumeGame,
        configure(data) { port.onmessage({data}); },
        key(code, type = 'keydown') { events[type]({type, code, preventDefault() {}}); },
        pen(type, x = 0, y = 0, pointerId = 1) {
            events[type]?.({type, pointerId, pointerType: 'touch', button: 0, clientX: x + 10, clientY: y + 20, preventDefault() {}});
        },
        packets() {
            this.sample();
            const words = new Int32Array(sab);
            const events = [];
            for (let i = 6; i < 6 + words[5] / 4; i += 6) events.push([...words.slice(i + 2, i + 6)]);
            return events;
        },
        sample() {
            port.onmessage({data: {want: true}});
            tick(Infinity);
            return Atomics.load(new Int32Array(sab), 1) >>> 0;
        },
    };
}

test('runtime controls use the shared viewport, theme, physical contacts and settings wire', async () => {
    const v = await viewer(160, 160, true);
    assert.deepEqual(v.packets(), [[1, 1024, 1536, 2000], [9, 1, 0, 0], [17, 1, 0, 0]]);
    v.pen('pointerdown', 25, 120, 7);
    v.pen('pointerdown', 360, 120, 8);
    v.pen('pointermove', -3, 65, 7);
    assert.deepEqual(v.packets(), [[8, 28, 50, 240], [8, 32, 720, 240], [8, 29, -6, 130]]);
    v.pen('lostpointercapture', 0, 0, 7);
    v.pen('blur');
    assert.deepEqual(v.packets(), [[8, 31, 0, 0], [8, 35, 0, 0]]);
    v.pen('focus');
    v.key('F1');
    v.key('F1', 'keyup');
    assert.deepEqual(v.packets(), [[5, 1, 1, 0], [5, 1, 0, 0]]);
    v.settingsButton.onclick();
    assert.deepEqual(v.packets(), [[18, 0, 0, 0]]);
    v.configure({menu: true});
    assert.equal(v.settingsButton.textContent, 'Back to game');
    v.settingsButton.onclick();
    assert.deepEqual(v.packets(), [[18, 1, 0, 0]]);
    v.configure({menu: false});
    assert.equal(v.settingsButton.textContent, 'Settings');
});

test('the stage paints premultiplied dirty rectangles and uses the runtime picture placement', async () => {
    const v = await viewer(160, 160, true);
    v.sample();
    v.configure({picture: Uint8Array.of(0,1,0,0,0,2,0,3)});
    assert.equal(v.canvas.style.left, '25%');
    assert.equal(v.canvas.style.width, '50%');
    assert.equal(v.canvas.style.height, '50%');
    v.configure({overlay: Uint8Array.of(0,4,0,6,10,0,20,0,1,0,1,0,60,30,0,85)});
    assert.deepEqual(v.paints, [[10,20,180,90,0,85]]);
    v.configure({overlay: new Uint8Array(12)});
    assert.equal(v.overlay.width, 0);
    v.configure({picture: new Uint8Array(8)});
    assert.equal(v.canvas.style.width, '');
});

test('standard keys go to the event channel, not the frame word', async () => {
    const v = await viewer(160, 144);
    v.key('KeyZ');
    assert.equal(v.sample(), 0);
    const words = new Int32Array(v.sab);
    assert.equal(words[5], 24);
    assert.deepEqual([...new Uint8Array(v.sab, 24, 24)], [...keyMessage({code: 'KeyZ'}, true)]);
    v.pen('blur');
    assert.equal(v.sample(), 0);
    assert.deepEqual([...new Uint8Array(v.sab, 24, 24)], [...keyMessage({code: 'KeyZ'}, false)]);
});

test('a full keyboard guest receives F1 instead of opening the page menu', async () => {
    const v = await viewer(256, 192);
    v.configure({legend: 'F1: F1', menuKey: 'F12'});
    assert.equal(v.resume.textContent, 'F12');
    assert.equal(v.shortcut.ariaKeyShortcuts, 'F12');
    v.key('F1');
    v.sample();
    assert.deepEqual([...new Uint8Array(v.sab, 24, 24)], [...keyMessage({code: 'F1'}, true)]);
});

test('lower display only, scaled edges, captured drag, cancel, release and blur', async () => {
    const v = await viewer();
    v.key('Enter');
    v.pen('pointerdown', 50, 383);
    assert.equal(v.sample(), 0);
    v.pen('pointerup');
    v.pen('pointerdown', 0, 384);
    assert.equal(v.sample(), 0x1000);
    v.pen('pointermove', 511, 767);
    assert.equal(v.sample(), 0xbfff1000);
    v.pen('pointerup', 0, 0, 2);
    assert.equal(v.sample(), 0xbfff1000);
    for (const [x, y] of [[512,400],[-1,384],[100,768],[1,383]]) {
        v.pen('pointermove', x, y);
        assert.equal(v.sample(), 0);
        v.pen('pointermove', 256, 576);
        assert.equal(v.sample(), 0x60801000);
    }
    for (const event of ['pointerup','pointercancel','lostpointercapture','blur']) {
        v.pen(event);
        assert.equal(v.sample(), 0);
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
    assert.equal(v.sample(), 0xbfff1000);
    assert.deepEqual([...new Uint8Array(v.sab, 24, 24)], [...encode(KIND.rawPad, 1)]);
    assert.deepEqual([...new Uint8Array(v.sab, 48, 24)], [...encode(KIND.pad, 0, 1)]);
    v.sample();
    assert.equal(new Int32Array(v.sab)[5], 0);
    const mask = Atomics.load(new Int32Array(v.sab), 1);
    const expected = [75,0,0,0,4,0,0,0,0,16,255,191];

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
