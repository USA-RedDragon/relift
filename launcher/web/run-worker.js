// Runs one built program live. Shared control words: [0] change counter, [1] pad mask, [2] stop, [3] draining saves.
// The program's own loop is paced here: each input request waits out the rest of the frame time.
import { runStream } from './build.js';
import { RingWriter } from './audio.js';
import { EventRing, OverlayAssembler } from './events.js';
import { dataScope, loadData, saveData, saveLocation, withCartridgeFlash, withPlayData } from './data.js';

onmessage = async ({ data: { bytes, sab, ring, files, events, transfer, transferPicker } }) => {
  const ctl = new Int32Array(sab);
  try {
    const module = await WebAssembly.compile(bytes);
    const scope = await dataScope(module, bytes);
    postMessage(await withPlayData(scope, () => withCartridgeFlash(module, transfer, flash =>
      play({ module, scope: { ...scope, ...flash }, ctl, ring, files, events, transfer, transferPicker }))));
  } catch (e) {
    postMessage({ error: String((e && e.stack) || e) });
  }
};

async function play({ module, scope, ctl, ring, files, events, transfer, transferPicker }) {
    const writer = ring ? new RingWriter(ring) : null;
    const queue = events ? new EventRing(events) : null;
    const overlay = new OverlayAssembler();
    const font = await fetch(new URL('assets/fonts/NotoSans-Bold.ttf', self.location.href))
      .then(r => r.ok ? r.arrayBuffer() : null).catch(() => null);
    const assets = font ? [['/assets/fonts/0.ttf', new Uint8Array(font)]] : [];
    const data = await loadData(scope, { lazy: true });
    for (const id of scope.flashWriters) data.push([`/work/.relift-flash-writers/${id}`, new Uint8Array()]);
    // Older programs without a frame period use Game Boy timing.
    let frame = 1000 * 70224 / 4194304;
    let due = performance.now();
    let canFlush = false;
    let saver, saveState, saveBuffer;
    if (typeof Worker !== 'undefined') {
      saver = new Worker(new URL('save-worker.js', self.location.href), { type: 'module' });
      const channel = new SharedArrayBuffer(8 + 256 * 1024);
      saveState = new Int32Array(channel, 0, 2);
      saveBuffer = new Uint8Array(channel, 8);
      await new Promise((resolve, reject) => {
        saver.onmessage = () => resolve();
        saver.onerror = (event) => reject(new Error('Cannot start save worker: ' + event.message));
        saver.postMessage(channel);
      });
    }
    let pendingSave;
    const result = await runStream({
      module,
      files,
      assets,
      data,
      transfer,
      transferPicker,
      onTransferPicker: (port) => postMessage({ transferPort: port }),
      onRelativeMouse: (enabled) => postMessage({ relativeMouse: enabled }),
      onRumble: (...rumble) => postMessage({ rumble }),
      durableData: !!saver,
      onData: (path, bytes, destination) => {
        if (saveLocation(path, scope)?.transient) return true;
        if (!saver) {
          pendingSave = saveData(path, bytes ? bytes.slice() : null, scope, destination);
          return pendingSave;
        }
        const request = (command, data) => {
          if (data.length > saveBuffer.length) return false;
          saveBuffer.set(data);
          Atomics.store(saveState, 1, data.length);
          Atomics.store(saveState, 0, command);
          Atomics.notify(saveState, 0);
          Atomics.wait(saveState, 0, command);
          return Atomics.load(saveState, 0) === 0;
        };
        Atomics.store(ctl, 3, 1);
        try {
          const meta = new TextEncoder().encode(JSON.stringify({ path, scope }));
          if (!request(bytes === null ? 4 : 1, meta)) return false;
          if (bytes === null) return true;
          for (let i = 0; i < bytes.length; i += saveBuffer.length) {
            if (!request(2, bytes.subarray(i, i + saveBuffer.length))) return false;
          }
          return request(3, new Uint8Array());
        } finally { Atomics.store(ctl, 3, 0); }
      },
      nextEvents: () => {
        const batch = queue?.drain();
        if (batch?.length && ctl.length > 5 && Atomics.load(ctl, 5)) postMessage({ eventsDrained: true });
        return batch;
      },
      onOverlay: (payload) => { const u = overlay.apply(payload); postMessage({ overlay: u }, [u.rgba.buffer]); },
      onPicture: (r) => postMessage({ picture: r }),
      onOpenURL: (openURL) => postMessage({ openURL }),
      onAudio: (audio) => writer?.write(audio),
      onTiming: (hz) => { frame = 1000 / hz; },
      flushRequested: () => ctl.length > 4 && !!Atomics.exchange(ctl, 4, 0) && canFlush,
      flushBeforeEOF: () => {
        const send = canFlush;
        canFlush = false;
        return send;
      },
      onExports: ({ relift_frame_ms, relift_save_flush, relift_relative_mouse, relift_controls_scheme }) => {
        canFlush = typeof relift_save_flush === 'function';
        if (typeof relift_controls_scheme === 'function' && relift_controls_scheme()) postMessage({ controlsScheme: true });
        if (typeof relift_relative_mouse === 'function' && relift_relative_mouse()) postMessage({ relativeMouse: true });
        if (typeof relift_frame_ms !== 'function') return;
        try {
          const ms = relift_frame_ms();
          if (Number.isFinite(ms) && ms > 0) frame = ms;
        } catch { /* A broken timing export should not prevent startup. */ }
      },
      nextKeys: () => {
        due += frame;
        for (;;) {
          if (Atomics.load(ctl, 2)) return null;
          const wait = due - performance.now();
          if (wait <= 0) break;
          Atomics.wait(ctl, 0, Atomics.load(ctl, 0), Math.min(wait, 50));
        }
        if (performance.now() - due > 250) due = performance.now();
        return Atomics.load(ctl, 1);
      },
      onFrame: (rgb, w, h) => postMessage({ video: rgb.buffer, w, h }, [rgb.buffer]),
    }).finally(async () => {
      if (pendingSave) Atomics.store(ctl, 3, 1);
      try { await pendingSave; } finally { saver?.terminate(); }
    });
    return { exit: result.code };
}
