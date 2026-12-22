import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runWasi, Tree } from '../../launcher/web/wasi-host.js';

const [cli, gba, n64] = process.argv.slice(2);
const module = await WebAssembly.compile(await readFile(cli));
const probe = await readFile(new URL('./wasm-mod.c', import.meta.url), 'utf8');
const bytes = text => new TextEncoder().encode(text);
for (const [name, path, site] of [['game.gba', gba, 'rom, 0xc0'], ['game.z64', n64, 'rdram, 0x400']]) {
  const tree = new Tree();
  tree.mkdir('/cache');
  tree.write('/w/' + name, new Uint8Array(await readFile(path)));
  async function lift(...args) {
    const r = await runWasi({ module, tree, args: ['relift', '--cache-dir', '/cache', '--jobs', '1', ...args],
      cwd: '/w', env: { PWD: '/w' }, preopens: { '/cache': '/cache', '/w': '/w', '.': '/w' } });
    assert.equal(r.code, 0, r.stderr + r.stdout);
  }
  await lift('import', name);
  const manifest = new TextDecoder().decode(tree.read('/w/relift.toml'));
  tree.write('/w/relift.toml', bytes(manifest + '\n[[mods.bundled]]\nname="probe"\nsource="probe.c"\n'));
  tree.write('/w/probe.c', bytes(probe.replace('HOOK_SITE', site)));
  await lift('build', '--target', 'wasm32-wasip1');
  const root = '/cache/projects/w/build/wasm32-wasip1/c/';
  for (const unit of ['game_settings.c', 'hook_mods.c', 'mods/hooks_probe.c']) {
    assert.ok(tree.read(root + unit)?.length, `${name}: missing ${unit}`);
  }
  console.log(`${name}: WASI CLI emitted bundled hooks without a native runtime directory`);
}
