/** Browser physical devices to menu_wire.h events. Console bindings live in ports.c. */
export const KIND = Object.freeze({
    view: 1, nav: 2, pointer: 3, wheel: 4, key: 5, pad: 6, axes: 7, touch: 8,
    device: 9, rawPad: 10, hidKey: 11, mouse: 12, secondaryPad: 13, theme: 17, settings: 18,
});

export function encode(kind, a = 0, b = 0, c = 0) {
    const packet = new Uint8Array(24);
    const view = new DataView(packet.buffer);
    packet[0] = 69;
    packet[4] = 16;
    [kind, a, b, c].forEach((word, i) => view.setInt32(8 + i * 4, word, true));
    return packet;
}

/** USB HID keyboard page, indexed by KeyboardEvent.code. */
const hid = new Map();
function usages(start, codes) {
    codes.split(' ').forEach((code, offset) => hid.set(code, start + offset));
}
for (let usage = 4; usage <= 29; usage++) hid.set('Key' + String.fromCharCode(usage + 61), usage);
for (let i = 0; i < 10; i++) {
    hid.set('Digit' + i, 29 + (i || 10));
    hid.set('Numpad' + i, 88 + (i || 10));
}
for (let i = 1; i <= 24; i++) hid.set('F' + i, (i <= 12 ? 57 : 91) + i);
usages(40, 'Enter Escape Backspace Tab Space Minus Equal BracketLeft BracketRight Backslash');
usages(51, 'Semicolon Quote Backquote Comma Period Slash CapsLock');
usages(70, 'PrintScreen ScrollLock Pause Insert Home PageUp Delete End PageDown ArrowRight ArrowLeft ArrowDown ArrowUp');
usages(83, 'NumLock NumpadDivide NumpadMultiply NumpadSubtract NumpadAdd NumpadEnter');
usages(99, 'NumpadDecimal IntlBackslash ContextMenu Power NumpadEqual');
usages(135, 'IntlRo KanaMode IntlYen Convert NonConvert');
usages(224, 'ControlLeft ShiftLeft AltLeft MetaLeft ControlRight ShiftRight AltRight MetaRight');
const navigation = [0, 58, 41, 73, 40, 42, 82, 81, 80, 79, 20, 8, 44, 43, 75, 78, 69];

export function keyLockFlags(event) {
    return ['CapsLock', 'NumLock', 'ScrollLock'].reduce((bits, name, i) =>
        event.getModifierState?.(name) ? bits | (16 << i) : bits, 0);
}

export function keyMessage(event, down, flags = keyLockFlags(event)) {
    const usage = hid.get(event.code);
    if (!usage) return null;
    const nav = navigation.indexOf(usage === 88 ? 40 : usage);
    if (nav < 0) return encode(KIND.hidKey, usage, Number(down), flags);
    if (usage === 88) flags |= usage << 8;
    if (event.shiftKey) flags |= 1;
    return encode(KIND.key, nav, Number(down), flags);
}

function gamepadState(device) {
    let buttons = 0;
    const axes = [0, 0, 0, 0];
    if (device?.connected) {
        for (let i = 0; i <= 16; i++) {
            const b = device.buttons[i];
            if (b?.pressed || b?.value > 0.5) buttons |= 1 << i;
        }
        for (let i = 0; i < axes.length; i++) axes[i] = device.axes[i] || 0;
    }
    return {buttons, axes};
}

export function read_pad(devices) {
    for (const device of devices) if (device?.connected) return gamepadState(device);
    return gamepadState(null);
}

function stick(value) {
    return Math.round(Math.min(1, Math.max(-1, value)) * 32767);
}

function sendSticks(run, device, secondary) {
    const {buttons, axes} = gamepadState(device);
    const connected = device?.connected && device.mapping === 'standard';
    const status = connected ? (secondary ? buttons | (1 << 17) : 1) : 0;
    const pair = i => (stick(axes[i]) & 65535) | (stick(axes[i + 1]) << 16);
    const slot = secondary ? 'secondaryPad' : 'rawPad';
    const next = [status, pair(0), pair(2)];
    if (next.some((value, i) => value !== (run[slot]?.[i] ?? 0)) && run.events.push(encode(KIND[slot], ...next)))
        run[slot] = next;
}

export function forwardRawPad(run, device) { sendSticks(run, device, false); }
export function forwardSecondaryPad(run, device) { sendSticks(run, device, true); }

export function forwardPad(run, state) {
    const last = run.pad ??= {buttons: 0, x: 0, y: 0, ry: 0};
    for (let i = 0; i <= 16; i++) {
        const bit = 1 << i;
        if (!((last.buttons ^ state.buttons) & bit)) continue;
        if (!run.events.push(encode(KIND.pad, i, Number(Boolean(bit & state.buttons))))) return;
        last.buttons ^= bit;
    }
    const [x, y, , ry] = state.axes.map(stick);
    if ((x !== last.x || y !== last.y || ry !== last.ry) && run.events.push(encode(KIND.axes, x, y, ry)))
        Object.assign(last, {x, y, ry});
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
  if (e.pointerType === 'pen' && e.type === 'pointermove' && !e.buttons) return null;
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
