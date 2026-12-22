// The browser's sound: the guest's 'A' channel messages are decoded in the run Worker and written into a
// shared ring; an AudioWorklet reads the ring on the audio thread. The page starts the engine on the Run click.

export const RING_FRAMES = 1 << 15;
export const CONTEXT_RATE = 48000;
const HEAD = 8;
const READ = 0, WRITE = 1, RATE = 2, UNDERRUNS = 3, DROPPED = 4;

/**
 * Decode an 'A' message given as its 8 metadata bytes (u32 rate, u16 channels, u16 zero) and its PCM bytes,
 * which are copied once into a buffer of their own; null when malformed.
 */
export function decodeAudioParts(meta, pcm) {
  if (meta.length < 8) return null;
  const v = new DataView(meta.buffer, meta.byteOffset, meta.length);
  const rate = v.getUint32(0, true), channels = v.getUint16(4, true);
  if (rate === 0 || channels === 0 || channels > 8) return null;
  const body = pcm.slice();
  const whole = Math.floor(body.length / (2 * channels)) * channels;
  return { rate, channels, samples: new Int16Array(body.buffer, 0, whole) };
}

/** Decode the payload of an 'A' message (u32 rate, u16 channels, u16 zero, s16 samples); null when malformed. */
export function decodeAudio(payload) {
  if (payload.length < 8) return null;
  return decodeAudioParts(payload.subarray(0, 8), payload.subarray(8));
}

/** A shared ring of stereo float frames; `sab` goes to the writer's Worker and to the worklet. */
export function createRing() {
  return { sab: new SharedArrayBuffer(HEAD * 4 + RING_FRAMES * 2 * 4) };
}

/** The producing end of the ring: converts the guest's s16 samples to stereo floats. */
export class RingWriter {
  constructor(sab) {
    this.head = new Int32Array(sab, 0, HEAD);
    this.data = new Float32Array(sab, HEAD * 4);
  }

  /** Write what fits; returns the frames written and counts the rest as dropped. */
  write({ rate, channels, samples }) {
    const frames = Math.floor(samples.length / channels);
    const used = (Atomics.load(this.head, WRITE) - Atomics.load(this.head, READ)) | 0;
    const n = Math.min(frames, RING_FRAMES - used);
    const mask = RING_FRAMES - 1;
    let at = Atomics.load(this.head, WRITE);
    for (let i = 0; i < n; i++, at++) {
      const l = samples[i * channels] / 32768;
      const r = channels > 1 ? samples[i * channels + 1] / 32768 : l;
      this.data[(at & mask) * 2] = l;
      this.data[(at & mask) * 2 + 1] = r;
    }
    Atomics.store(this.head, RATE, rate);
    Atomics.store(this.head, WRITE, at);
    if (n < frames) Atomics.add(this.head, DROPPED, frames - n);
    return n;
  }

  dropped() { return Atomics.load(this.head, DROPPED); }
  underruns() { return Atomics.load(this.head, UNDERRUNS); }

  /** Forget what is queued (a new run). */
  flush() { Atomics.store(this.head, READ, Atomics.load(this.head, WRITE)); }
}

/**
 * The AudioWorklet module, as a function so its source can be loaded from a Blob and run under Node
 * with fake globals. Reads the ring with linear resampling to the context rate, waits for a short
 * buffer before it starts or after it runs dry, ramps gain across a block, and can record its output.
 */
export function workletModule() {
  class RingPlayer extends AudioWorkletProcessor {
    constructor(options) {
      super(options);
      const sab = options.processorOptions.ring;
      this.head = new Int32Array(sab, 0, 8);
      this.data = new Float32Array(sab, 32);
      this.mask = (this.data.length / 2) - 1;
      this.playing = false;
      this.frac = 0;
      this.gain = 1;
      this.target = 1;
      this.recording = false;
      this.rec = [[], []];
      this.port.onmessage = ({ data }) => {
        if (data.gain !== undefined) this.target = data.gain;
        if (data.record !== undefined) {
          this.recording = data.record;
          if (!data.record) this.flush(true);
        }
      };
    }

    flush(done) {
      const l = Float32Array.from(this.rec[0]), r = Float32Array.from(this.rec[1]);
      this.rec = [[], []];
      this.port.postMessage({ rec: [l, r], done }, [l.buffer, r.buffer]);
    }

    process(_, outputs) {
      const out = outputs[0];
      const left = out[0], right = out[1] || out[0];
      const n = left.length;
      const rate = Atomics.load(this.head, 2);
      const step = rate > 0 ? rate / sampleRate : 0;
      let read = Atomics.load(this.head, 0);
      const write = Atomics.load(this.head, 1);
      const need = step === 1 ? 1 : 2;
      const g1 = this.target;
      const g0 = this.playing ? this.gain : g1;
      for (let k = 0; k < n; k++) {
        let l = 0, r = 0;
        const fill = (write - read) | 0;
        if (!this.playing && step > 0 && fill >= Math.ceil(rate * 0.04)) this.playing = true;
        if (this.playing && fill >= need) {
          const a = (read & this.mask) * 2;
          l = this.data[a];
          r = this.data[a + 1];
          if (this.frac > 0) {
            const b = ((read + 1) & this.mask) * 2;
            l += (this.data[b] - l) * this.frac;
            r += (this.data[b + 1] - r) * this.frac;
          }
          this.frac += step;
          const adv = Math.floor(this.frac);
          this.frac -= adv;
          read += adv;
        } else if (this.playing) {
          this.playing = false;
          this.frac = 0;
          Atomics.add(this.head, 3, 1);
        }
        const g = g0 === g1 ? g1 : g0 + (g1 - g0) * ((k + 1) / n);
        left[k] = l * g;
        right[k] = r * g;
      }
      this.gain = g1;
      Atomics.store(this.head, 0, read);
      if (this.recording) {
        for (let k = 0; k < n; k++) { this.rec[0].push(left[k]); this.rec[1].push(right[k]); }
        if (this.rec[0].length >= 4096) this.flush(false);
      }
      return true;
    }
  }
  registerProcessor('relift-ring', RingPlayer);
}

/** The page's sound: one engine, started by the Run click, with volume and mute. */
export class AudioEngine {
  constructor() {
    this.ring = createRing();
    this.writer = new RingWriter(this.ring.sab);
    this.ctx = null;
    this.node = null;
    this.started = false;
    this.volume = 1;
    this.muted = false;
    this.chunks = null;
    this.finished = null;
  }

  /** Create the context inside the user's click, then load the worklet; later calls do nothing. */
  start() {
    if (this.started) return this.ready;
    this.started = true;
    this.ctx = new AudioContext({ sampleRate: CONTEXT_RATE, latencyHint: 'interactive' });
    const wake = () => { if (this.ctx.state === 'suspended') this.ctx.resume(); };
    for (const type of ['pointerdown', 'keydown']) addEventListener(type, wake, { capture: true });
    wake();
    const url = URL.createObjectURL(new Blob([`(${workletModule})()`], { type: 'text/javascript' }));
    this.ready = this.ctx.audioWorklet.addModule(url).then(() => {
      this.node = new AudioWorkletNode(this.ctx, 'relift-ring', {
        numberOfInputs: 0, outputChannelCount: [2], processorOptions: { ring: this.ring.sab },
      });
      this.node.port.onmessage = ({ data }) => this.heard(data);
      this.node.connect(this.ctx.destination);
      this.send();
      wake();
    });
    return this.ready;
  }

  heard(data) {
    if (!data.rec || !this.chunks) return;
    this.chunks[0].push(data.rec[0]); this.chunks[1].push(data.rec[1]);
    if (data.done) this.finished();
  }

  send() { this.node?.port.postMessage({ gain: this.muted ? 0 : this.volume }); }

  setVolume(volume) {
    this.volume = Number.isNaN(volume) ? 0 : Math.min(1, Math.max(0, volume));
    this.send();
  }

  setMuted(muted) { this.muted = !!muted; this.send(); }

  record() {
    this.chunks = [[], []];
    this.node.port.postMessage({ record: true });
  }

  /** Stop recording; resolves to the output as one Float32Array per side. */
  async stopRecording() {
    const done = new Promise((resolve) => { this.finished = resolve; });
    this.node.port.postMessage({ record: false });
    await done;
    const join = (parts) => {
      const all = new Float32Array(parts.reduce((n, p) => n + p.length, 0));
      let at = 0;
      for (const p of parts) { all.set(p, at); at += p.length; }
      return all;
    };
    const [l, r] = this.chunks.map(join);
    this.chunks = null;
    return { rate: this.ctx.sampleRate, left: l, right: r };
  }
}

export const engine = new AudioEngine();

/** The hidden hook the browser tests drive; only present when the page is opened with ?audiotest. */
export function installTestHook(extra) {
  if (!new URLSearchParams(location.search).has('audiotest')) return;
  const b64 = (f32) => { let s = ''; const u = new Uint8Array(f32.buffer); for (let i = 0; i < u.length; i += 8192) s += String.fromCharCode(...u.subarray(i, i + 8192)); return btoa(s); };
  window.RELIFT_AUDIO_TEST = {
    ...extra,
    state: () => ({ started: engine.started, context: engine.ctx?.state ?? null, rate: engine.ctx?.sampleRate ?? null, volume: engine.volume, muted: engine.muted, dropped: engine.writer.dropped(), underruns: engine.writer.underruns() }),
    start: () => engine.start(),
    setVolume: (v) => engine.setVolume(v),
    setMuted: (m) => engine.setMuted(m),
    record: async () => { await engine.ready; engine.record(); },
    stop: async () => { const o = await engine.stopRecording(); return { rate: o.rate, left: b64(o.left), right: b64(o.right) }; },
  };
}
