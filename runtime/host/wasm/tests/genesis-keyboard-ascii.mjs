import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../../../launcher/web/build.js';
import { keyMessage } from '../../../../launcher/web/events.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
const letters = Array.from('abcdefghijklmnopqrstuvwxyz', c => [`Key${c.toUpperCase()}`, c, c.toUpperCase()]);
const digits = Array.from('1234567890', (c, i) => [`Digit${c}`, c, '!@#$%^&*()'[i]]);
const symbols = ['Backquote', 'Minus', 'Equal', 'BracketLeft', 'BracketRight', 'Backslash',
  'Semicolon', 'Quote', 'Comma', 'Period', 'Slash', 'Space'].map((code, i) =>
  [code, '`-=[]\\;\',./ '[i], '~_+{}|:\"<>? '[i]]);
const numpad = Array.from('0123456789', c => [`Numpad${c}`, c, c]);
for (const [name, value] of [['Decimal', '.'], ['Divide', '/'], ['Multiply', '*'], ['Subtract', '-'], ['Add', '+']])
  numpad.push([`Numpad${name}`, value, value]);
const editing = ['Enter', 'Backspace', 'Delete', 'ArrowLeft', 'ArrowUp', 'Home', 'End', 'NumpadEnter', 'F7']
  .map(code => [code, '\0', '\0']);

const keys = [...letters, ...digits, ...symbols, ...numpad, ...editing];
const phases = [
  ['plain', [], false, keys],
  ['left Shift', ['ShiftLeft'], false, keys],
  ['right Shift', ['ShiftRight'], false, keys],
  ['Caps Lock', [], true, keys],
  ['Caps Lock + both Shift', ['ShiftLeft', 'ShiftRight'], true, keys],
  ['one Shift released', ['ShiftLeft'], true, letters.slice(0, 2)],
];
const events = new Map();
const expected = [];
let step = 2;
let held = [];
for (const [label, modifiers, caps, cases] of phases) {
  const locks = 0x20 | (caps ? 0x10 : 0);
  const send = (code, down) => {
    const message = keyMessage({ code }, down, locks);
    assert.ok(message, `${code} must be forwarded`);
    events.set(step++, message);
  };
  for (const code of held) if (!modifiers.includes(code)) send(code, false);
  for (const code of modifiers) if (!held.includes(code)) send(code, true);
  held = modifiers;
  const begin = expected.length;
  for (const [code, plain, shifted] of cases) {
    send(code, true);
    send(code, false);
    let char = modifiers.length ? shifted : plain;
    if (caps && /^Key[A-Z]$/.test(code)) char = modifiers.length ? plain : shifted;
    expected.push(char.charCodeAt(0));
  }
  phases.find(phase => phase[0] === label).push(begin, expected.length);
}
const tag = Buffer.from('9bc6f35ae94dc8d4', 'hex');
let frame = 0, memory;
const result = await runStream({
  module,
  files: [['.relift-mods/options.json', new TextEncoder().encode(JSON.stringify({ 'genesis.p2.device': 'keyboard' }))]],
  onExports(exports) { memory = exports.memory; },
  nextKeys: () => frame <= step + 2 ? 0 : null,
  nextEvents() {
    const event = events.get(frame);
    events.delete(frame);
    return event;
  },
  onFrame() { ++frame; },
});
assert.equal(result.code, 0, result.stderr);
assert.equal(events.size, 0);
const ram = Buffer.from(memory.buffer);
const start = ram.indexOf(tag);
assert.ok(start >= 0, 'guest keyboard trace did not start');
const trace = ram.subarray(start + tag.length, start + tag.length + expected.length * 2 + 1);
assert.equal(trace.at(-1), 0xff, 'guest logged the exact number of key makes');
const actual = Array.from({ length: expected.length }, (_, i) => trace[i * 2 + 1]);
for (const [label,,,, begin, end] of phases)
  assert.deepEqual(actual.slice(begin, end), expected.slice(begin, end), label);
console.log(`Saturn keyboard: ${expected.length} guest ASCII results, ${frame} frames`);
