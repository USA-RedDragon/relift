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
    const host = { document, AudioContext, URL, Blob, clearInterval, setInterval, clearTimeout, setTimeout, navigator:{}, location:new URL('file:///viewer'), performance,
        crossOriginIsolated:true, requestAnimationFrame() {}, cancelAnimationFrame() {}, addEventListener(type, callback) { (events[type] ??= []).push(callback); },
        resumeControls:{}, gameMenu:{}, noticePicker:{}, window:new EventTarget(), TextEncoder, console,
        Worker:class { constructor() { w=this; } postMessage(m) { this.sent=m; } terminate() {} },
    };
    Object.assign(host, clock);
    runInNewContext(main, host);
    // Saving is orthogonal to PCM delivery; do not require IndexedDB in Node.
    host.programData = async () => undefined;
    return async bytes => { await host.stream(bytes, 'program', []); w.run = host.run; w.host = host; return w; };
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
        return {playbackRate: {value: 1}, stop(t) { this.stopped = true; this.until = t; }, connect(target) { this.target = target; }, start(t) { this.t=t; played.push(this); }};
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
function wave(rate, frames, channels, sample) {
    const bytes = new ArrayBuffer(8 + 2 * channels * frames), d = new DataView(bytes);
    d.setUint32(0, rate, true);
    d.setUint16(4, channels, true);
    for (let i = 0; i < frames * channels; i++) d.setInt16(8 + 2 * i, sample(Math.floor(i / channels), i % channels), true);
    return bytes;
}

async function toneError(rate, hz, tone, folded = false) {
    const w = await page(class extends Audio { sampleRate = hz; })();
    const angle = 2 * Math.PI * tone / rate;
    w.host.playAudio(wave(rate, rate / 10, 2, (i,c) => c ? Math.round(8192 * Math.sin(i * angle)) : 8192));
    const [left, right] = played.pop().buffer.data;
    assert.ok(left.every(x => x === 0.25));
    let peak = 0;
    for (let i = 128; i < right.length; i++) {
        const ideal = folded ? 0 : 0.25 * Math.sin((i * rate / hz - 10) * angle);
        peak = Math.max(peak, Math.abs(right[i] - ideal));
    }
    return peak;
}

test('rate conversion preserves high tones and rejects folded tones', async () => {
    for (const [rate,hz] of [[44100,48000], [48000,44100]]) {
        for (const [tone,limit] of [[8000,0.00025], [1000,0.0002], [15000,0.001]]) {
            const peak = await toneError(rate, hz, tone);
            assert.ok(peak < limit, `${rate} to ${hz}, ${tone} Hz: ${peak} >= ${limit}`);
        }
    }
    for (const tone of [23000, 23700]) assert.ok(await toneError(48000, 44100, tone, true) < 0.005);
    for (const tone of [32000, 40000]) assert.ok(await toneError(96000, 48000, tone, true) < 0.001);
});

test('packet boundaries including one-frame writes do not change either channel', async () => {
    for (const [rate,hz] of [[44100,48000], [48000,44100], [48000,48000], [96000,48000]]) {
        for (const channels of [1,2]) {
            const w = await page(class extends Audio { sampleRate = hz; })();
            const signal = (i,c) => ((i * 1031 + c * 713) & 65535) - 32768;
            const singles = rate === 48000 && hz === 44100 && channels === 1;
            const frames = singles ? 8999 : 8000;
            played.length = 0;
            w.host.playAudio(wave(rate, frames, channels, signal));
            const expected = played.pop().buffer.data;
            w.host.clearAudio();
            let seed = 17, count = 0, pending = false;
            for (let i = 0; i < frames;) {
                seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0;
                const n = Math.min(frames - i, singles || i < 40 ? 1 : 1 + seed % 117);
                const before = played.length;
                w.host.playAudio(wave(rate, n, channels, (j,c) => signal(i + j,c)));
                i += n;
                if (played.length > before) count += played.at(-1).buffer.data[0].length;
                const whole = Math.floor((i - 1) / (rate / hz)) + 1;
                assert.ok(Math.abs(count - whole) <= (pending ? 0 : 1));
                pending = count !== whole;
            }
            for (let c = 0; c < 2; c++) {
                const actual = played.flatMap(s => [...s.buffer.data[c]]);
                assert.deepEqual(actual, [...expected[c]]);
                if (rate === hz) assert.ok(actual.every((x,i) => x === signal(Math.max(0, i - 10), c % channels) / 32768));
            }
        }
    }
});

test('a clear, rate change or overload refusal starts fresh history', async () => {
    const ctx = new Audio();
    ctx.sampleRate = 48000;
    const w = await page(class { constructor() { return ctx; } })();
    const send = (rate, level) => w.host.playAudio(wave(rate, rate / 5, 1, () => level));
    send(44100, 8192);
    w.host.clearAudio();
    send(44100, -8192);
    assert.ok(played.pop().buffer.data[0].every(x => x === -0.25));
    send(44100, 16384);
    assert.equal(w.host.window.relift.audioDropped, 8820);
    ctx.currentTime += 0.2;
    send(44100, 8192);
    assert.ok(played.pop().buffer.data[0].every(x => x === 0.25));
    ctx.currentTime += 0.2;
    send(48000, -16384);
    assert.ok(played.pop().buffer.data[0].every(x => x === -0.5));
});

test('an 8 kHz tone stays continuous through fast and slow recovery', async () => {
    const ctx = new Audio();
    const w = await page(class { constructor() { return ctx; } })();
    const sine = i => 0.25 * Math.sin(i * Math.PI / 3);
    const bytes = wave(48000, 960, 1, i => Math.round(32768 * sine(i)));
    let cursor = 0, end = 0;
    for (const [lead, target] of [[0.25,1.01], [0.05,1], [0.002,0.995], [0.05,1]]) {
        for (let i = 0; i < 350; i++) {
            if (end) ctx.currentTime = end - lead;
            w.host.playAudio(bytes);
            const source = played.pop();
            end = source.until;
            const ratio = w.host.window.relift.audioRatio;
            for (const x of source.buffer.data[0]) {
                if (cursor >= 24) assert.ok(Math.abs(x - sine(cursor - 10)) < 0.00025);
                cursor += ratio;
            }
        }
        assert.equal(w.host.window.relift.audioRatio, target);
    }
});

test('convert guest packets to the default device rate', async () => {
    const rates = [];
    const w = await page(class extends Audio {
        constructor({sampleRate}) {
            super();
            rates.push(sampleRate);
            this.sampleRate = sampleRate ?? 48000;
        }
    })();
    for (const rate of [44100, 48000, 44100]) {
        const audio = new ArrayBuffer(8 + 4 * rate / 50);
        new Uint8Array(audio).set(new Uint8Array(packet(rate)));
        w.onmessage({data:{audio}});
        const {buffer} = played.pop();
        assert.equal(buffer.rate, 48000);
        assert.ok(Math.abs(buffer.data[0].length - buffer.rate / 50) <= 1);
    }
    assert.deepEqual(rates, [undefined]);
});
test('page schedules signed stereo at guest rate with no gap', async () => {
    played.length = 0;
    const w = await page()();
    for (let i=0; i<6; i++) w.onmessage({data:{audio:packet()}});
    assert.equal(played.length, 6);
    assert.equal(played[0].buffer.rate, 32728);
    assert.deepEqual(played[5].buffer.data.map(c=>[...c]), [[-1,32767/32768],[0.5,-0.25]]);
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
        w.host.playAudio(wave(44100, 10, channels, () => 0));
        const {rate} = played[0].buffer;
        const [l,r] = [0,1].map(c => played.flatMap(s => [...s.buffer.data[c]]).slice(10));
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
test('opening the device uses the same budget as waiting for it', async () => {
    let now = 0;
    const w = await page(class extends Audio {
        constructor() { super(); now = 110; this.state = 'suspended'; }
    }, {}, {performance:{now: () => now}})();
    w.onmessage({data:{audio:packet()}});
    w.onmessage({data:{want:true, paced:true}});
    assert.equal(Atomics.load(new Int32Array(w.sent.sab), 0), 1);
    assert.equal(w.host.window.relift.audioBeforeStart, 2);
});
for (const state of ['ready', 'late', 'blocked', 'hidden']) {
    test(`first packet on a cold device: ${state}`, async () => {
        played.length = 0;
        let tick, now = 0;
        const ctx = new Audio();
        ctx.state = 'suspended';
        const w = await page(class { constructor() { return ctx; } }, {}, {
            requestAnimationFrame(f) { tick = f; }, performance:{now: () => now},
        })();
        const ctl = new Int32Array(w.sent.sab);
        w.onmessage({data:{audio:packet()}});
        w.onmessage({data:{want:true, paced:true}});
        tick(now = 10);
        assert.equal(Atomics.load(ctl, 0), 0);
        assert.equal(played.length, 0);
        if (state === 'hidden') {
            w.host.document.hidden = true;
            w.host.document.dispatchEvent(new Event('visibilitychange'));
            w.host.document.hidden = false;
        }
        if (state !== 'blocked') ctx.state = 'running';
        tick(now = state === 'ready' || state === 'hidden' ? 30 : 150);
        assert.equal(Atomics.load(ctl, 0), 1);
        assert.equal(Atomics.load(ctl, 3), 2);
        assert.equal(w.host.window.relift.audioBeforeStart, state === 'ready' ? 0 : 2);
        assert.equal(played.length, Number(state === 'ready'));
        w.onmessage({data:{audio:packet()}});
        w.onmessage({data:{want:true, paced:true}});
        assert.equal(Atomics.load(ctl, 0), 2);
        assert.equal(Atomics.load(ctl, 3), 0);
        assert.equal(played.length, Number(state === 'ready') + Number(state !== 'blocked'));
        assert.equal(w.host.window.relift.audioDropped, 0);
    });
}
const block = new ArrayBuffer(8 + 160 * 4);
new Uint8Array(block).set(new Uint8Array(packet(8000)));
for (const skew of [-0.004, 0, 0.004]) {
    test(`ten minutes of audio with clock skew ${skew} and bounded stall recovery`, async () => {
        played.length = 0;
        const ctx = new Audio();
        const w = await page(class { constructor() { return ctx; } })();
        const ctl = new Int32Array(w.sent.sab);
        let end, previous = 1, low = 1, high = 1, peak = 0, sent = 0, gaps = 0;
        for (let i = 0; i < 30000; i++) {
            const burst = !skew && i % 5000 >= 1000 && i % 5000 < 1010;
            if (!burst) ctx.currentTime += 0.02 * (1 + skew);
            w.onmessage({data:{audio:block}});
            w.onmessage({data:{want:true, paced:true}});
            assert.equal(Atomics.load(ctl, 0), i + 1);
            const source = played.pop();
            if (!source) continue;
            assert.equal(source.playbackRate.value, 1);
            const rate = w.host.window.relift.audioRatio ?? 1;
            sent += source.buffer.data[0].length * rate;
            low = Math.min(low, rate);
            high = Math.max(high, rate);
            if (end !== undefined && Math.abs(source.t - end) > 1e-8) gaps++;
            end = source.t + source.buffer.duration;
            peak = Math.max(peak, end - ctx.currentTime);
            assert.ok(Math.abs(rate - previous) < 0.001);
            if (!skew && i < 1000) assert.equal(rate, 1);
            previous = rate;
        }
        assert.ok(Math.abs(sent - 600 * 8000) < 1, `source frames covered: ${sent}`);
        assert.ok(Math.abs(sent - 600 * 8000 - w.host.window.relift.audioPhase) < 1e-4);
        assert.equal(gaps, 0);
        assert.ok(low >= 0.995 && high <= (skew ? 1.005 : 1.01) && peak < 0.3);
        assert.ok(end - ctx.currentTime < 0.125);
    });
}
test('one 300 ms stall recovers smoothly with less than 150 ms left at 23 seconds', async () => {
    played.length = 0;
    const ctx = new Audio();
    const w = await page(class { constructor() { return ctx; } })();
    let peak = 1, previous = 1, falling = false, end;
    for (let i = 0; i < 2000; i++) {
        if (i === 1) ctx.currentTime += 0.3;
        if (i > 15) ctx.currentTime += 0.02;
        w.onmessage({data:{audio:block}});
        const source = played.pop();
        assert.equal(source.t, i < 2 ? ctx.currentTime + 0.04 : end);
        end = source.until;
        const ratio = w.host.window.relift.audioRatio;
        if (ratio < previous) falling = true;
        if (falling) assert.ok(ratio <= previous);
        assert.ok(Math.abs(ratio - previous) < 0.001);
        if (i > 1165) assert.ok(end - ctx.currentTime < 0.15);
        peak = Math.max(peak, ratio);
        previous = ratio;
    }
    assert.equal(peak, 1.01);
    assert.equal(w.host.window.relift.audioDropped, 0);
});
test('filtering carries a stereo ramp across packet boundaries', async () => {
    played.length = 0;
    const ctx = new Audio();
    const w = await page(class { constructor() { return ctx; } })();
    const audio = block.slice(0), samples = new Int16Array(audio, 8);
    let cursor = 0;
    for (let i = 0; i < 160; i++) {
        if (i >= 8) ctx.currentTime += 0.02;
        for (let j = 0; j < samples.length; j += 2) {
            samples[j] = 160 * i + j / 2;
            samples[j + 1] = -samples[j];
        }
        w.onmessage({data:{audio}});
        const source = played.pop();
        assert.equal(source.until, source.t + source.buffer.duration);
        const [l,r] = source.buffer.data;
        for (let j = 0; j < l.length; j++) {
            if (cursor >= 16) assert.ok(Math.abs(l[j] * 32768 - (cursor - 8)) < 0.002);
            assert.equal(r[j], -l[j] || 0);
            cursor += w.host.window.relift.audioRatio ?? 1;
        }
    }
    assert.ok(w.host.window.relift.audioRatio > 1);
});
test('a 200 ms page stall re-primes once and sends the entire catch-up burst', async () => {
    played.length = 0;
    const ctx = new Audio();
    const w = await page(class { constructor() { return ctx; } })();
    w.onmessage({data:{audio:block}});
    ctx.currentTime += 0.2;
    for (let i = 0; i < 10; i++) w.onmessage({data:{audio:block}});
    assert.equal(played.length, 11);
    assert.equal(played[1].t, ctx.currentTime + 0.04);
    for (let i = 1; i < 10; i++) {
        const source = played[i];
        assert.equal(played[i + 1].t, source.t + source.buffer.duration / source.playbackRate.value);
    }
});
test('tab and context suspension cancel queued sources and resume at fresh lead', async () => {
    played.length = 0;
    const ctx = new Audio();
    const w = await page(class { constructor() { return ctx; } })();
    for (const hidden of [true, false]) {
        const change = off => {
            if (hidden) {
                w.host.document.hidden = off;
                w.host.document.dispatchEvent(new Event('visibilitychange'));
            } else {
                ctx.state = off ? 'suspended' : 'running';
                ctx.onstatechange?.();
            }
        };
        w.onmessage({data:{audio:block}});
        const last = played.at(-1);
        change(true);
        w.onmessage({data:{audio:block}});
        assert.equal(played.at(-1), last);
        assert.ok(last.stopped);
        assert.equal(last.until, undefined);
        change(false);
        w.onmessage({data:{audio:block}});
        assert.equal(played.at(-1).t, ctx.currentTime + 0.04);
    }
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
    assert.ok(played.length > 1 && played.at(-1).t < 1.4);
    assert.equal(w.host.window.relift.audioDropped, (60 - played.length) * 1024);
    assert.equal(w.host.window.relift.audioSent, played.length * 1024);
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
