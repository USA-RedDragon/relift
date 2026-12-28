import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runWasi, Tree } from '../../../../launcher/web/wasi-host.js';

const module = await WebAssembly.compile(await readFile(process.argv[2]));
for (const [kind, type] of [['MBC1', 0x03], ['HuC1', 0xff]]) {
  const bytes = new Uint8Array(8 * 0x4000);
  for (let bank = 0; bank < 8; ++bank) bytes[0x4000 * bank] = bank;
  bytes.set([type, 2, 3], 0x147);
  const tree = new Tree();
  tree.mkdir('/data');
  tree.write('/data/cart.gb', bytes);
  const result = await runWasi({ module, args: ['tpak', '/data/cart.gb'], tree, preopens: { '/data': '/data' } });
  console.log(`${kind} exit=${result.code}\n${result.stdout.trim()}\n${result.stderr.trim()}`);
  assert.match(result.stdout, new RegExp(`^N64_WASI_TPAK_IMAGE ${type.toString(16).padStart(2, '0')} 131072$`, 'm'), result.stderr);
  assert.match(result.stdout, /^N64_WASI_TPAK_BANK [0-9a-f]{2}$/m, result.stderr);
  assert.match(result.stdout, /^N64_WASI_TPAK_BANK 03$/m, `${kind} must switch ROM bank through SI`);
  assert.equal(result.code, 0, result.stderr);
}
