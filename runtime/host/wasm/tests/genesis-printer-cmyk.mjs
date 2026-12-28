import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../../../launcher/web/build.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
const options = new TextEncoder().encode(JSON.stringify({ 'genesis.p2.device': 'printer' }));
const saves = new Map();
let frames = 0;
const result = await runStream({
  module,
  nextKeys: () => frames < 5 ? 0 : null,
  files: [['.relift-mods/options.json', options]],
  onFrame(_rgb, width, height) {
    assert.equal(width, 320);
    assert.equal(height, 224);
    ++frames;
  },
  onData(name, bytes) {
    if (bytes) saves.set(name, Buffer.from(bytes));
    else saves.delete(name);
    return true;
  },
});
assert.equal(result.code, 0);
assert.equal(frames, 5);
const row = Buffer.from('ffffff00000000ffffff00ffffff00ffff00ffff0000ffffff00ff', 'hex');
const image = Buffer.concat([Buffer.from('P6\n9 16\n255\n'), row, row, Buffer.alloc(27 * 14, 255)]);
assert.deepEqual([...saves.keys()], ['/data/relift/save/printer.ppm']);
assert.deepEqual(saves.get('/data/relift/save/printer.ppm'), image);
console.log('WASI/JSPI exact Genesis color print');
