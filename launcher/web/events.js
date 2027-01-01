export { KIND, encode, keyLockFlags, keyMessage, viewMessage, deviceMessage, pointerMessage, OverlayAssembler } from './input.js';

const MESSAGE = 24, HEAD = 4;

export class EventRing {
  /** Bytes of shared memory for a ring that holds `messages` messages. */
  static bytes(messages) { return HEAD * 4 + (messages + 1) * MESSAGE; }

  constructor(sab) {
    this.ctl = new Int32Array(sab, 0, HEAD);
    this.data = new Uint8Array(sab, HEAD * 4);
    this.size = Math.floor(this.data.length / MESSAGE) * MESSAGE;
  }

  /** Queue one message; false (nothing written) when the ring is full. */
  push(message) {
    const head = Atomics.load(this.ctl, 0), tail = Atomics.load(this.ctl, 1);
    const next = (head + MESSAGE) % this.size;
    if (next === tail) return false;
    this.data.set(message, head);
    Atomics.store(this.ctl, 0, next);
    return true;
  }

  /** Everything queued so far, oldest first. */
  drain() {
    const head = Atomics.load(this.ctl, 0);
    let tail = Atomics.load(this.ctl, 1);
    const out = [];
    while (tail !== head) {
      out.push(this.data.slice(tail, tail + MESSAGE));
      tail = (tail + MESSAGE) % this.size;
    }
    Atomics.store(this.ctl, 1, tail);
    const all = new Uint8Array(out.length * MESSAGE);
    out.forEach((m, i) => all.set(m, i * MESSAGE));
    return all;
  }
}
