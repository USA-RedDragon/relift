
import { WASI } from 'node:wasi';
import fs from 'node:fs';
const [,, mod, ...args] = process.argv;
const root = process.env.TC;
const wasi = new WASI({ version: 'preview1', args: [mod, ...args],
  preopens: { '/tc': root, '/w': process.env.W, '.': process.env.W }, returnOnExit: true, env: {} });
const m = await WebAssembly.compile(fs.readFileSync(root + '/' + mod));
const inst = await WebAssembly.instantiate(m, wasi.getImportObject());
process.exit(wasi.start(inst));
