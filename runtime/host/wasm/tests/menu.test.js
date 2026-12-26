'use strict';
const test = require('node:test');
const assert = require('node:assert/strict');
const M = require('../menu.js');
const Fs = require('../menu-fs.js');

const dv = m => new DataView(m.buffer, m.byteOffset, m.byteLength);

test('an event is the 8 byte header and four little-endian i32', () => {
    const m = M.key('F1', true, false);
    assert.equal(m.length, 24);
    assert.equal(m[0], 69);
    assert.equal(dv(m).getUint32(4, true), 16);
    assert.deepEqual([8, 12, 16, 20].map(o => dv(m).getInt32(o, true)), [M.KIND.key, 1, 1, 0]);
});

test('DOM key codes map to the wire list, others to none', () => {
    assert.equal(M.keyIndex('F1'), 1);
    assert.equal(M.keyIndex('ArrowDown'), 7);
    assert.equal(M.keyIndex('PageDown'), 15);
    assert.equal(M.keyIndex('F12'), 16);
    assert.equal(M.keyIndex('NumpadEnter'), M.keyIndex('Enter'));
    assert.equal(M.keyIndex('KeyZ'), 0);
});

test('a pad that presses A and pushes the stick sends a button then the axes; resting sends nothing', () => {
    const a = M.sample({buttons: Array(17).fill(0).map(() => ({pressed: false})), axes: [0, 0]});
    const b = M.sample({buttons: Array(17).fill(0).map((_, i) => ({pressed: i === 0})), axes: [0, 1]});
    const ev = M.padEvents(a, b);
    assert.equal(ev.length, 2);
    assert.deepEqual([8, 12, 16].map(o => dv(ev[0]).getInt32(o, true)), [M.KIND.pad, 0, 1]);
    assert.deepEqual([8, 12, 16].map(o => dv(ev[1]).getInt32(o, true)), [M.KIND.axes, 0, 32767]);
    assert.equal(M.padEvents(b, b).length, 0);
});

test('all standard buttons reach the runtime as individual edges, including Back and Start', () => {
    const held = M.sample({buttons: Array(17).fill(true), axes: []});
    const edges = (a, b) => M.padEvents(a, b).map(m => [8, 12, 16].map(o => dv(m).getInt32(o, true)));
    const expected = down => Array.from({length: 17}, (_, i) => [M.KIND.pad, i, down]);
    assert.deepEqual(edges(M.idle(), held), expected(1));
    assert.deepEqual(edges(held, M.idle()), expected(0));
});

test('the overlay keeps the picture across partial payloads and drops it on close', () => {
    const payload = (w, h, x, y, rw, rh, fill) => {
        const p = new Uint8Array(12 + rw * rh * 4), v = dv(p);
        [w, h, x, y, rw, rh].forEach((n, i) => v.setUint16(i * 2, n, true));
        p.fill(fill, 12); return p;
    };
    const o = new M.Overlay();
    assert.deepEqual(o.apply(payload(4, 3, 0, 0, 4, 3, 7)), {x: 0, y: 0, w: 4, h: 3});
    assert.deepEqual(o.apply(payload(4, 3, 1, 1, 2, 1, 9)), {x: 1, y: 1, w: 2, h: 1});
    assert.equal(o.px[(1 * 4 + 1) * 4], 9);
    assert.equal(o.px[0], 7);
    assert.equal(o.px[(1 * 4 + 3) * 4], 7);
    assert.equal(o.apply(payload(0, 0, 0, 0, 0, 0, 0)), null);
    assert.equal(o.open, false);
});

test('the program writes a settings file through a temp name and renames it; the page is told once per file', () => {
    const wrote = [], gone = [];
    const fs = new Fs({'/data': 'rw', '/assets': 'ro'}, (p, b) => wrote.push([p, Buffer.from(b).toString()]), p => gone.push(p));
    assert.equal(fs.mkdir('/data', 'relift'), 0);
    const [e, fd] = fs.open('/data', 'relift/settings.json.tmp', 1 | 8);
    assert.equal(e, 0);
    fs.write(fd, Buffer.from('{"a":'));
    fs.write(fd, Buffer.from('1}'));
    assert.equal(fs.close(fd), 0);
    assert.deepEqual(wrote, [['/data/relift/settings.json.tmp', '{"a":1}']]);
    assert.equal(fs.rename('/data', 'relift/settings.json.tmp', '/data', 'relift/settings.json'), 0);
    assert.deepEqual(gone, ['/data/relift/settings.json.tmp']);
    assert.equal(wrote.at(-1)[0], '/data/relift/settings.json');
    const [e2, fd2] = fs.open('/data', 'relift/settings.json', 0);
    assert.equal(e2, 0);
    assert.equal(Buffer.from(fs.read(fd2, 100)).toString(), '{"a":1}');
});

test('assets are read only and a missing file is NOENT', () => {
    const fs = new Fs({'/data': 'rw', '/assets': 'ro'});
    fs.put('/assets/fonts/0.ttf', new Uint8Array([1, 2]));
    assert.equal(fs.open('/assets', 'fonts/0.ttf', 0)[0], 0);
    assert.notEqual(fs.open('/assets', 'fonts/0.ttf', 1 | 8)[0], 0);
    assert.equal(fs.open('/data', 'nope', 0)[0], 44);
    assert.equal(fs.unlink('/data', 'nope'), 44);
});

test('premultiplied pixels become straight alpha: opaque unchanged, half transparent white stays white', () => {
    const px = new Uint8ClampedArray([10, 20, 30, 255, 128, 128, 128, 128, 0, 0, 0, 0, 0, 0, 0, 64]);
    const s = M.straight(px, 0, 0, 4, 1, 4);
    assert.deepEqual(Array.from(s.subarray(0, 4)), [10, 20, 30, 255]);
    assert.deepEqual(Array.from(s.subarray(4, 8)), [255, 255, 255, 128]);
    assert.deepEqual(Array.from(s.subarray(8, 12)), [0, 0, 0, 0]);
    assert.deepEqual(Array.from(s.subarray(12, 16)), [0, 0, 0, 64]);
});
