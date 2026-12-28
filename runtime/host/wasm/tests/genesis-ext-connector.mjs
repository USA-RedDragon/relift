import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../../../launcher/web/build.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
const tag = Buffer.from('c4d368f5ae19627b', 'hex');
const profiles = [
  ['md1-va0-va5', true], ['md1-va4-samsung', false],
  ['md1-va6', true], ['md1-va65', false], ['md1-va68', false],
  ['md1-va7-japan', true], ['md1-va7-taiwan', false], ['md1-va7-export', false],
  ['md2', false], ['genesis3-va1', false],
  ['genesis3-va2', false],
];
for (const [profile, fitted] of profiles) for (const attached of [false, true]) {
  const device = attached ? 'pad3' : 'none';
  const ext = fitted && attached ? 0x33 : 0x3f;
  const label = `${profile} with ${device}`;
  const options = { 'genesis.p1.device': 'pad3', 'genesis.ext.device': device, 'genesis.board': profile };
  let frame = 0, memory;
  const result = await runStream({
    module,
    files: [['.relift-mods/options.json', new TextEncoder().encode(JSON.stringify(options))]],
    onExports(exports) { memory = exports.memory; },
    nextKeys: () => frame < 5 ? 0 : null,
    onFrame() { ++frame; },
  });
  assert.equal(result.code, 0, result.stderr);
  const ram = Buffer.from(memory.buffer);
  const start = ram.indexOf(tag);
  assert.ok(start >= 0, `${label}: cartridge did not record guest bus data`);
  assert.equal(ram[start + 8], 0x33, `${label}: front pad still connected`);
  assert.equal(ram[start + 10], 0x28, `${label}: EXT serial register remains writable and readable`);
  assert.equal(ram[start + 9], ext, `${label}: EXT connector read`);
  console.log(`${label}: front, EXT and serial register reads match`);
}
