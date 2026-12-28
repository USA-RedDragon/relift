import { encode, KIND } from './events.js';

const axis = (v) => Math.round(Math.max(-1, Math.min(1, v)) * 32767);
const pack = (axes, i) => (axis(axes[i] || 0) & 65535) | (axis(axes[i + 1] || 0) << 16);

export function forwardRawPad(run, pad) {
  const connected = pad?.mapping === 'standard' ? 1 : 0;
  const left = connected ? pack(pad.axes, 0) : 0, right = connected ? pack(pad.axes, 2) : 0;
  const sent = run.rawPad;
  if (!sent && !connected) return;
  if (sent && connected === sent.connected && left === sent.left && right === sent.right) return;
  if (run.events.push(encode(KIND.rawPad, connected, left, right))) run.rawPad = { connected, left, right };
}

/** Send raw edges. The runtime owns menu shortcuts, repeat and whether to step the guest. */
export function forwardPad(run, { buttons, axes }) {
  const sent = run.pad ??= { buttons: 0, x: 0, y: 0, ry: 0 };
  for (let changed = sent.buttons ^ buttons; changed; changed &= changed - 1) {
    const bit = changed & -changed;
    if (!run.events.push(encode(KIND.pad, 31 - Math.clz32(bit), buttons & bit ? 1 : 0))) return;
    sent.buttons ^= bit;
  }
  const x = axis(axes[0]), y = axis(axes[1]), ry = axis(axes[3]);
  if ((x !== sent.x || y !== sent.y || ry !== sent.ry) && run.events.push(encode(KIND.axes, x, y, ry))) {
    sent.x = x;
    sent.y = y;
    sent.ry = ry;
  }
}

/** The first connected controller in the W3C standard layout: button bits (bit i = button i) and the four stick axes. */
export function read_pad(pads) {
  return padState(Array.from(pads || []).find((p) => p && p.connected));
}

export function forwardSecondaryPad(run, pad) {
  const { buttons, axes } = padState(pad);
  const flags = pad ? (1 << 17) | buttons : 0;
  const left = pack(axes, 0), right = pack(axes, 2);
  const sent = run.secondaryPad;
  if (!sent && !flags) return;
  if (sent && flags === sent.flags && left === sent.left && right === sent.right) return;
  if (run.events.push(encode(KIND.secondaryPad, flags, left, right))) run.secondaryPad = { flags, left, right };
}

/** Drive finite browser effects while a cartridge motor is on; zero or close cancels renewal. */
export function padRumble(getPad) {
  let timer, active;
  const send = (pad, low, high) => {
    const motor = pad?.connected && pad.vibrationActuator;
    if (typeof motor?.playEffect !== 'function') return 'no device';
    try {
      Promise.resolve(motor.playEffect('dual-rumble', {
        duration: low || high ? 300 : 1,
        strongMagnitude: low / 255,
        weakMagnitude: high / 255,
      })).catch(() => {});
      return 'accepted';
    } catch { return 'no device'; }
  };
  const stop = () => {
    clearInterval(timer);
    if (active) send(active, 0, 0);
    active = undefined;
  };
  return { stop, set(low, high) {
    clearInterval(timer);
    const pad = getPad();
    if (active && active.index !== pad?.index) send(active, 0, 0);
    active = undefined;
    const status = send(pad, low, high);
    if (status === 'accepted' && (low || high)) {
      active = pad;
      timer = setInterval(() => {
        const current = getPad();
        if (current?.index !== active?.index || send(current, low, high) !== 'accepted') stop();
      }, 150);
    }
    return status;
  } };
}

function padState(pad) {
  const state = { buttons: 0, axes: [0, 0, 0, 0] };
  if (!pad) return state;
  pad.buttons.slice(0, 17).forEach((b, i) => {
    if (b.pressed || b.value > 0.5) state.buttons |= 1 << i;
  });
  for (let i = 0; i < 4; i++) state.axes[i] = pad.axes[i] || 0;
  return state;
}
