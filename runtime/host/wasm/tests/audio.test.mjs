// node --test runtime/host/wasm/tests/audio.test.mjs; optionally STOCK=.../nds.wasm from e2e_nds.rs
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { Worker } from 'node:worker_threads';
import { runInNewContext } from 'node:vm';
import { decodeAudio, RingWriter, createRing } from '../../../../launcher/web/audio.js';
import { viewerHtml } from './viewer.mjs';
const html = process.env.VIEWER ? readFileSync(process.env.VIEWER, 'utf8') : viewerHtml();
const worker = html.match(/id="stream-worker">([\s\S]+?)<\/script>/)[1];
const main = html.split('<script>').at(-1).split('</script>')[0];
function page(AudioContext = Audio, events = {}, clock = {}) {
    let w;
    const elements = new Map();
    const document = Object.assign(new EventTarget(), {querySelector(name) {
        if (!elements.has(name)) elements.set(name, {value:'', textContent:'', style:{}, addEventListener() {}, getContext: () => ({
            createImageData: (w,h) => ({data:new Uint8Array(w*h*4)}), putImageData() {},
        })});
        return elements.get(name);
    }});
    const host = { document, AudioContext, URL, Blob, clearInterval, setInterval, navigator:{}, location:new URL('file:///viewer'), performance,
        crossOriginIsolated:true, requestAnimationFrame() {}, cancelAnimationFrame() {}, addEventListener(type, callback) { (events[type] ??= []).push(callback); },
        resumeControls:{}, gameMenu:{}, noticePicker:{}, window:new EventTarget(), TextEncoder, console,
        Worker:class { constructor() { w=this; } postMessage(m) { this.sent=m; } terminate() {} },
    };
    Object.assign(host, clock);
    runInNewContext(main, host);
    // Saving is orthogonal to PCM delivery; do not require IndexedDB in Node.
    host.programData = async () => undefined;
    return async bytes => { await host.stream(bytes, 'program', []); w.run = host.run; return w; };
}
const played = [];
class Audio {
    currentTime = 1;
    state = 'running';
    destination = {};
    createBuffer(channels, frames, rate) {
        const data = Array.from({length: channels}, () => new Float32Array(frames));
        return {rate, data, duration: frames/rate, getChannelData(c) { return data[c]; }};
    }
    createBufferSource() {
        return {connect(target) { this.target = target; }, start(t) { this.t=t; played.push(this); }};
    }
}
function packet(rate=32728) {
    const body = new Uint8Array(16), d = new DataView(body.buffer);
    d.setUint32(0, rate, true); d.setUint16(4, 2, true);
    [-32768, 16384, 32767, -8192].forEach((x,i) => d.setInt16(8 + 2*i, x, true));
    return body.buffer;
}
test('fractional timing can request input between display refreshes', async () => {
    let tick;
    const w = await page(Audio, {}, {requestAnimationFrame(f) { tick = f; }})();
    const ctl = new Int32Array(w.sent.sab);
    w.onmessage({data:{want:true, paced:true}});
    assert.equal(Atomics.load(ctl, 0), 1);
    tick(performance.now() + 100);
    assert.equal(Atomics.load(ctl, 0), 1);
    w.onmessage({data:{want:true}});
    assert.equal(Atomics.load(ctl, 0), 1);
    tick(performance.now() + 200);
    assert.equal(Atomics.load(ctl, 0), 2);
});
test('page schedules signed stereo at guest rate with no gap', async () => {
    played.length = 0;
    const w = await page()();
    for (let i=0; i<2; i++) w.onmessage({data:{audio:packet()}});
    assert.equal(played.length, 2);
    assert.equal(played[0].buffer.rate, 32728);
    assert.deepEqual(played[0].buffer.data.map(c=>[...c]), [[-1,32767/32768],[0.5,-0.25]]);
    assert.ok(played[0].target && played[0].t >= 1);
    assert.equal(played[1].t, played[0].t + 2/32728);
});
test('standalone stereo matches the launcher ring including mono expansion', async () => {
    for (const channels of [1,2,4]) {
        const audio = packet(44100);
        new DataView(audio).setUint16(4, channels, true);
        const ring = new RingWriter(createRing().sab);
        const frames = ring.write(decodeAudio(new Uint8Array(audio)));
        played.length = 0;
        const w = await page()();
        w.onmessage({data:{audio}});
        const {rate, data:[l,r]} = played[0].buffer;
        assert.equal(rate,44100);
        assert.deepEqual(Array.from(l, (s,i)=>[s,r[i]]).flat(), [...ring.data.slice(0,2*frames)]);
    }
});
test('bad headers and incomplete PCM do not interrupt a subsequent good packet', async () => {
    played.length = 0;
    const w = await page()();
    const channels = packet(); new DataView(channels).setUint16(4, 0, true);
    for (const audio of [new ArrayBuffer(2), packet(0), channels, packet().slice(0,15), packet()])
        w.onmessage({data:{audio}});
    assert.equal(played.length, 1);
});
test('unavailable audio device fails silently and is not repeatedly reopened', async () => {
    let attempts = 0;
    const w = await page(class { constructor() { attempts++; throw Error('no device'); } })();
    for (let i=0; i<2; i++) w.onmessage({data:{audio:packet()}});
    assert.equal(attempts, 1);
});
test('autoplay suspension drops stale packets and unlocks on gesture', async () => {
    played.length = 0;
    const events = {};
    const w = await page(class extends Audio {
        state='suspended';
        async resume() { this.state='running'; }
    }, events)();
    w.onmessage({data:{audio:packet()}});
    assert.equal(played.length, 0);
    for (const cb of events.pointerdown) cb({});
    w.onmessage({data:{audio:packet()}});
    assert.equal(played.length, 1);
});
test('queue bounded under burst and resyncs after pause; replacement closes device', async () => {
    played.length = 0;
    let ctx, closed = false;
    const w = await page(class extends Audio {
        constructor() { super(); ctx=this; }
        async close() { closed=true; }
    })();
    const audio = new ArrayBuffer(8+4*1024); new Uint8Array(audio).set(new Uint8Array(packet()));
    for (let i=0; i<60; i++) w.onmessage({data:{audio}});
    assert.ok(played.length>1 && played.at(-1).t < 1.25);
    ctx.currentTime = 7;
    w.onmessage({data:{audio}});
    assert.ok(played.at(-1).t >= 7 && played.at(-1).t < 7.1);
    await assert.rejects(w.run({name:'bad', arrayBuffer:async()=>new ArrayBuffer(0)}), {name:'CompileError'});
    assert.ok(closed);
});
if (process.env.STOCK) test('stock DS WASI audio through worker and page', async () => {
    played.length = 0;
    const ui = await page()(readFileSync(process.env.STOCK));
    const ctl = new Int32Array(ui.sent.sab);
    const w = new Worker(`const {parentPort}=require('node:worker_threads'); global.onmessage=null;
        global.postMessage=(...args)=>parentPort.postMessage(...args); ${worker}
        parentPort.on('message', data=>onmessage({data}));`, {eval:true});
    let frames=0, logs='';
    try {
        await new Promise((resolve,reject)=>{
            w.on('error',reject);
            w.on('message', data=>{
                ui.onmessage({data});
                if (data.want) { Atomics.add(ctl,0,1); Atomics.notify(ctl,0); }
                if (data.video) frames++;
                if (data.log) logs+=data.log;
                if (data.error || data.exit) reject(Error(data.error || logs));
                if (data.exit===0) resolve();
            });
            w.postMessage(ui.sent);
        });
    } finally { await w.terminate(); }
    assert.match(logs,/turned the console off/);
    assert.equal(frames,1);
    assert.deepEqual(played.map(s=>[s.buffer.rate,...s.buffer.data.map(c=>c.length)]), [[32728,400,400]]);
});
