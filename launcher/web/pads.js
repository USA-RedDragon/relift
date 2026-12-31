export { forwardPad, forwardRawPad, forwardSecondaryPad, read_pad } from './input.js';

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
