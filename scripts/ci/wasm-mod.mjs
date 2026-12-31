import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runStream } from '../../launcher/web/build.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
const exports = WebAssembly.Module.exports(module);
for (const name of ['relift_width', 'relift_key_legend'])
  assert.ok(exports.some(e => e.name === name && e.kind === 'function'), `missing browser export: ${name}`);
for (const enabled of [true, false]) {
  const options = new TextEncoder().encode(JSON.stringify({ 'mod.probe': enabled }));
  let keys = 0;
  const { code } = await runStream({ module, files: [['.relift-mods/options.json', options]],
    nextKeys: () => keys++ < 3 ? 0 : null, onFrame() {} });
  assert.equal(code, enabled ? 21 : 0, `mod.probe=${enabled}`);
}
console.log('WASI hook: enabled wrote and reopened fixture.bin; disabled ran stock');
