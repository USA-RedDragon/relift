// node runtime/host/wasm/tests/nds_slot1.mjs program-with-slot1.wasm
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runWasi, Tree } from '../../../../launcher/web/wasi-host.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
const key = [75, 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0];
for (const [mode, count, code] of [['reject', 3, 1], ['empty', 0, 0], ['eof', 1, 0], ['power', 3, 0]]) {
  const tree = new Tree();
  tree.write('/relift/in', Uint8Array.from(Array(count).fill(key).flat()));
  tree.mkdir('/data');
  const preopens = { '/relift': '/relift', '/data': '/data' };
  const result = await runWasi({ module, args: ['nds', mode], tree, preopens });
  assert.equal(result.code, code, result.stderr);
  assert.equal(tree.read('/relift/out').length > 0, mode === 'eof' || mode === 'power');
  assert.equal(result.stderr.includes('turned the console off'), mode === 'power');
  assert.deepEqual(result.stderr.match(/slot (?:reset|destroy)/g), ['slot reset', 'slot destroy'], mode);
  const saves = [...tree.files.keys()].filter(path => path.startsWith('/data/'));
  assert.equal(saves.length, mode === 'reject' ? 0 : 1, mode);
  if (saves.length) {
    const [path] = saves;
    assert.equal(path, '/data/relift/save/cart.sav');
    assert.deepEqual([...tree.read(path)], [0x12, 0x34], 'save before destroy');
    // Changing the display title must not strand the installed save.
    tree.write(path, Uint8Array.of(0xab, 0xcd));
    tree.write('/relift/in', new Uint8Array());
    const reload = await runWasi({ module, args: ['nds', 'renamed'], tree, preopens });
    assert.equal(reload.code, 0, reload.stderr);
    assert.match(reload.stderr, /slot destroy abcd/);
    const other = '/data/relift/save/other.sav';
    tree.write(other, Uint8Array.of(0x56, 0x78));
    const explicit = await runWasi({ module, args: ['nds', 'renamed', '--save', other], tree, preopens });
    assert.equal(explicit.code, 0, explicit.stderr);
    assert.match(explicit.stderr, /slot destroy 5678/);
    const disabled = await runWasi({ module, args: ['nds', '--no-save'], tree, preopens });
    assert.equal(disabled.code, 0, disabled.stderr);
    assert.match(disabled.stderr, /slot destroy 1234/);
    assert.deepEqual([...tree.read(path)], [0xab, 0xcd]);
  }
  console.log(`${mode}: ${result.stderr.trim()}`);
}
