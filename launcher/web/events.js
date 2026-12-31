import { KIND, encode } from './input.js';
export { KIND, encode, keyLockFlags, keyMessage } from './input.js';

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

/** The run area's size in physical pixels, and the scale (CSS pixels to physical, times 1000 on the wire). */
export function viewMessage(area, scale) {
  return encode(KIND.view, Math.round(area.w * scale), Math.round(area.h * scale), Math.round(scale * 1000));
}

/** What the page has: `touch` (a touch screen) and how many gamepads are connected. */
export function deviceMessage(touch, pads) {
  return encode(KIND.device, touch ? 1 : 0, pads, 0);
}

const PHASE = { pointerdown: 0, pointermove: 1, pointerup: 2, pointercancel: 3 };

/**
 * A pointer event as the guest's message, or null when it is not for the program: a finger or pen contact
 * inside `area` keeps its id. The mouse uses relative movement when requested; otherwise menu coordinates
 * and contact coordinates go out in physical pixels.
 */
export function pointerMessage(e, area, scale, relativeMouse = false, captured = false) {
  const phase = PHASE[e.type];
  if (!area || phase === undefined) return null;
  const x = e.clientX - area.x, y = e.clientY - area.y;
  if (!captured && e.type !== 'pointerup' && e.type !== 'pointercancel' && (x < 0 || y < 0 || x > area.w || y > area.h)) return null;
  if (relativeMouse && e.pointerType === 'mouse') {
    return encode(KIND.mouse, phase === 3 ? 0 : e.buttons & 7,
      phase === 1 ? e.movementX : 0, phase === 1 ? e.movementY : 0);
  }
  const px = Math.round(x * scale), py = Math.round(y * scale);
  if (e.pointerType === 'pen' && e.type === 'pointermove' && !e.buttons) return null; // Hover.
  if (e.pointerType === 'touch' || e.pointerType === 'pen') return encode(KIND.touch, (e.pointerId << 2) | phase, px, py);
  if (e.pointerType === 'mouse') return encode(KIND.pointer, phase, px, py);
  return null;
}

/** Keeps the program's overlay from its 'M' messages (menu_wire.h) and hands out each change whole. */
export class OverlayAssembler {
  apply(payload) {
    const v = new DataView(payload.buffer, payload.byteOffset, payload.byteLength);
    const [width, height, x, y, w, h] = [0, 2, 4, 6, 8, 10].map((o) => v.getUint16(o, true));
    return { width, height, x, y, w, h, rgba: payload.slice(12, 12 + w * h * 4) };
  }
}
