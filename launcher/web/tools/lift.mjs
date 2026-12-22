// Node: run relift.wasm in the page's WASI host: import a ROM and build for wasm32-wasip1 up to the written C.
import fs from 'node:fs';
import { runWasi, Tree } from '../wasi-host.js';
const [, , relift, rom] = process.argv;
const tree = new Tree();
tree.mkdir('/cache'); tree.mkdir('/w');
tree.write('/w/' + rom.split('/').pop(), new Uint8Array(fs.readFileSync(rom)));
const module = await WebAssembly.compile(fs.readFileSync(relift));
const preopens = { '/cache': '/cache', '/w': '/w', '.': '/w' };
for (const args of [['import', rom.split('/').pop()], ['build', '--target', 'wasm32-wasip1']]) {
  const t = Date.now();
  const r = await runWasi({ module, args: ['relift', '--cache-dir', '/cache', ...args], tree, preopens, env: { PWD: '/w' }, cwd: '/w' });
  console.log(args.join(' '), '->', r.code, ((Date.now() - t) / 1000).toFixed(1) + 's');
  console.log(r.stdout.slice(-800), r.stderr.slice(-800));
}
const walk = (d, depth = 0) => { for (const n of tree.list(d)) { const p = d + '/' + n; console.log(' '.repeat(depth) + p, tree.isFile(p) ? tree.read(p).length : ''); if (tree.isDir(p) && depth < 6) walk(p, depth + 1); } };
walk('/cache'); walk('/w');
