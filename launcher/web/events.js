// The host-to-guest 'E' messages (core/menu_wire.h): four little-endian i32 (kind, a, b, c) framed as a
// 24-byte channel message, and a single-producer single-consumer ring of them in shared memory, so the page
// can queue input while the program's Worker is blocked inside the guest.
export const KIND = { view: 1, nav: 2, pointer: 3, wheel: 4, key: 5, pad: 6, axes: 7, touch: 8, device: 9, rawPad: 10, hidKey: 11, mouse: 12, secondaryPad: 13, theme: 17 };

/** One 'E' message: header (kind 'E', three zeros, length 16) and four i32. */
export function encode(kind, a = 0, b = 0, c = 0) {
  const m = new Uint8Array(24), v = new DataView(m.buffer);
  m[0] = 69; v.setUint32(4, 16, true);
  [kind, a, b, c].forEach((x, i) => v.setInt32(8 + i * 4, Math.round(x), true));
  return m;
}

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

const KEYS = ['', 'F1', 'Escape', 'Insert', 'Enter', 'Backspace', 'ArrowUp', 'ArrowDown', 'ArrowLeft', 'ArrowRight', 'KeyQ', 'KeyE', 'Space', 'Tab', 'PageUp', 'PageDown', 'F12'];

const HID_CODES = new Map([
  ...Array.from('ABCDEFGHIJKLMNOPQRSTUVWXYZ', (letter, i) => [`Key${letter}`, i + 4]),
  ...Array.from('1234567890', (digit, i) => [`Digit${digit}`, i + 30]),
  ...Array.from('1234567890', (digit, i) => [`Numpad${digit}`, i + 89]),
  ...['Minus', 'Equal', 'BracketLeft', 'BracketRight', 'Backslash'].map((code, i) => [code, i + 45]),
  ...['Semicolon', 'Quote', 'Backquote', 'Comma', 'Period', 'Slash', 'CapsLock'].map((code, i) => [code, i + 51]),
  ...Array.from({ length: 10 }, (_, i) => [`F${i + 2}`, i + 59]),
  ...['NumLock', 'NumpadDivide', 'NumpadMultiply', 'NumpadSubtract', 'NumpadAdd'].map((code, i) => [code, i + 83]),
  ...['ControlLeft', 'ShiftLeft', 'AltLeft', 'MetaLeft', 'ControlRight', 'ShiftRight', 'AltRight', 'MetaRight'].map((code, i) => [code, i + 224]),
  ['PrintScreen', 70], ['ScrollLock', 71], ['Pause', 72], ['Home', 74], ['Delete', 76], ['End', 77],
  ['NumpadDecimal', 99], ['ContextMenu', 101],
  ['IntlRo', 135], ['KanaMode', 136], ['IntlYen', 137], ['Convert', 138], ['NonConvert', 139],
]);

export function keyLockFlags(e) {
  return (e.getModifierState?.('CapsLock') ? 0x10 : 0) |
    (e.getModifierState?.('NumLock') ? 0x20 : 0) |
    (e.getModifierState?.('ScrollLock') ? 0x40 : 0);
}

/** The menu keeps its original key indexes; an alternate usage distinguishes keypad Enter. */
export function keyMessage(e, down, locks = keyLockFlags(e)) {
  const index = KEYS.indexOf(e.code === 'NumpadEnter' ? 'Enter' : e.code);
  if (index > 0) {
    const physical = e.code === 'NumpadEnter' ? 88 << 8 : 0;
    return encode(KIND.key, index, down ? 1 : 0, locks | physical | (e.shiftKey ? 1 : 0));
  }
  const usage = HID_CODES.get(e.code);
  return usage ? encode(KIND.hidKey, usage, down ? 1 : 0, locks) : null;
}
