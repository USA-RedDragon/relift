'use strict';
// The page side of the shared menu (core/menu_wire.h): input as 'E' events, the 'M' overlay assembled into one
// premultiplied RGBA picture, and the settings folder (/data of the program) kept in the browser's storage (OPFS).
// Plain functions with no DOM beyond what each one takes as an argument, so Node tests them.
const ReliftMenu = (() => {
    // enum rl_wire_kind
    const KIND = {view: 1, nav: 2, pointer: 3, wheel: 4, key: 5, pad: 6, axes: 7};
    // enum rl_wire_key: DOM KeyboardEvent.code -> index
    const KEYS = ['', 'F1', 'Escape', 'Insert', 'Enter', 'Backspace', 'ArrowUp', 'ArrowDown', 'ArrowLeft', 'ArrowRight',
                  'KeyQ', 'KeyE', 'Space', 'Tab', 'PageUp', 'PageDown', 'F12'];
    const keyIndex = code => Math.max(0, KEYS.indexOf(code === 'NumpadEnter' ? 'Enter' : code));
    /** One 'E' message: header (kind, three zeros, length 16) and four little-endian i32. */
    function encode(kind, a = 0, b = 0, c = 0) {
        const m = new Uint8Array(24), v = new DataView(m.buffer);
        m[0] = 69; v.setUint32(4, 16, true);
        [kind, a, b, c].forEach((x, i) => v.setInt32(8 + i * 4, Math.round(x), true));
        return m;
    }
    const view = (w, h, scale) => encode(KIND.view, w, h, Math.round(scale * 1000));
    const key = (code, down, shift) => encode(KIND.key, keyIndex(code), down ? 1 : 0, shift ? 1 : 0);
    const pointer = (phase, x, y) => encode(KIND.pointer, phase, x, y);
    const wheel = dy => encode(KIND.wheel, Math.round(dy * 100));
    /** Differences between two samples of a standard-layout gamepad as events (buttons, then the left stick and right-stick Y). */
    function padEvents(prev, now) {
        const out = [];
        for (let b = 0; b <= 16; b++) {
            const was = !!(prev.buttons[b]), is = !!(now.buttons[b]);
            if (was !== is) out.push(encode(KIND.pad, b, is ? 1 : 0));
        }
        const q = v => Math.round(Math.max(-1, Math.min(1, v)) * 32767);
        const x = q(now.axes[0] || 0), y = q(now.axes[1] || 0), ry = q(now.axes[3] || 0);
        if (x !== prev.x || y !== prev.y || ry !== q(prev.axes?.[3] || 0)) out.push(encode(KIND.axes, x, y, ry));
        return out;
    }
    const sample = pad => ({buttons: Array.from(pad.buttons, b => typeof b === 'object' ? b.pressed : !!b),
                            x: Math.round(Math.max(-1, Math.min(1, pad.axes[0] || 0)) * 32767),
                            y: Math.round(Math.max(-1, Math.min(1, pad.axes[1] || 0)) * 32767), axes: pad.axes});
    /** Premultiplied RGBA8 to the straight alpha a 2D canvas ImageData wants (the canvas premultiplies it again). */
    function straight(px, x, y, w, h, stride) {
        const out = new Uint8ClampedArray(w * h * 4);
        for (let j = 0; j < h; j++) for (let i = 0; i < w; i++) {
            const s = ((y + j) * stride + x + i) * 4, d = (j * w + i) * 4, a = px[s + 3];
            out[d + 3] = a;
            if (a === 255) { out[d] = px[s]; out[d + 1] = px[s + 1]; out[d + 2] = px[s + 2]; }
            else if (a) for (let c = 0; c < 3; c++) out[d + c] = Math.min(255, Math.floor((px[s + c] * 255 + a / 2) / a));
        }
        return out;
    }
    const idle = () => ({buttons: [], x: 0, y: 0, axes: []});

    /** Keeps the menu's picture from 'M' payloads: six u16 (window w, h, rect x, y, w, h) and the rect's pixels. */
    class Overlay {
        constructor() { this.w = 0; this.h = 0; this.px = null; }
        /** Applies a payload; returns the changed rectangle {x,y,w,h} or null when the menu closed. */
        apply(payload) {
            const v = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
            const [w, h, x, y, rw, rh] = [0, 2, 4, 6, 8, 10].map(o => v.getUint16(o, true));
            if (!w || !h) { this.w = this.h = 0; this.px = null; return null; }
            if (this.w !== w || this.h !== h || !this.px) { this.w = w; this.h = h; this.px = new Uint8ClampedArray(w * h * 4); }
            for (let j = 0; j < rh; j++)
                this.px.set(payload.subarray(12 + j * rw * 4, 12 + (j + 1) * rw * 4), ((y + j) * w + x) * 4);
            return {x, y, w: rw, h: rh};
        }
        get open() { return this.px !== null; }
    }

    // Settings in OPFS: the program's /data folder is a directory tree of small files.
    const ROOT = 'relift-data';
    async function dir(root, parts, create) {
        let d = root;
        for (const p of parts) d = await d.getDirectoryHandle(p, {create});
        return d;
    }
    /** Every file under `root`/relift-data as Map(path -> bytes), paths like '/data/relift/settings.json'. */
    async function load(root) {
        const out = new Map();
        const walk = async (d, prefix) => {
            for await (const [name, h] of d.entries()) {
                if (h.kind === 'directory') await walk(h, prefix + name + '/');
                else out.set(prefix + name, new Uint8Array(await (await h.getFile()).arrayBuffer()));
            }
        };
        await walk(await dir(root, [ROOT], true), '/data/');
        return out;
    }
    /** Writes one file (a path under /data/) atomically: the writable swaps in on close. */
    async function save(root, path, bytes) {
        const parts = path.split('/').filter(Boolean);
        if (parts[0] !== 'data') throw Error('not under /data: ' + path);
        const d = await dir(root, [ROOT, ...parts.slice(1, -1)], true);
        const f = await d.getFileHandle(parts[parts.length - 1], {create: true});
        const w = await f.createWritable();
        await w.write(bytes);
        await w.close();
    }
    async function remove(root, path) {
        const parts = path.split('/').filter(Boolean);
        const d = await dir(root, [ROOT, ...parts.slice(1, -1)], false);
        await d.removeEntry(parts[parts.length - 1]).catch(() => {});
    }
    return {KIND, KEYS, keyIndex, encode, view, key, pointer, wheel, padEvents, sample, idle, straight, Overlay, load, save, remove};
})();
if (typeof module !== 'undefined') module.exports = ReliftMenu;
