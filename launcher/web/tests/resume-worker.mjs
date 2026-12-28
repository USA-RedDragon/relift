import { createHash } from 'node:crypto';
import { mkdir, readFile, readdir, rm, writeFile } from 'node:fs/promises';
import { registerHooks } from 'node:module';
import { join } from 'node:path';
import { parentPort, workerData } from 'node:worker_threads';
import { Tree } from '../wasi-host.js';

const { root, interrupt, input, compiler, clang, failWrite, n64 } = workerData;
const devices = 'lib/librelift_gb_devices.a';
const n64Pack = { guest: 'n64', target: 'wasm32-wasip1', version: '1.0.0',
  defines: [], include_dirs: [], runtime: 'rt.a' };
const wasm = version => Uint8Array.of(0, 97, 115, 109, 1, 0, 0, 0, 0, 3, 1, 120, version);
const tool = wasm(clang);
const notices = Uint8Array.of(1);
const entry = (path, bytes) => ({ path, size: bytes.length, sha256: createHash('sha256').update(bytes).digest('hex') });
globalThis.fetch = async url => {
  switch (url) {
    case '/cli': return new Response(wasm(compiler));
    case '/tc/tool': return new Response(tool);
    case '/tc/manifest.json': return Response.json({ clang: 'tool', wasm_ld: 'tool', files: [entry('tool', tool)] });
    case '/tpak/lib/librelift_gb_devices.a':
    case '/tpak/licenses/runtime-NOTICES':
    case '/rt/licenses/runtime-NOTICES': return new Response(notices);
    case '/tpak/manifest.json': return Response.json({ ...n64Pack, devices, defines: ['-DRL_N64_GB_CART'],
      files: [entry('licenses/runtime-NOTICES', notices), entry(devices, notices)] });
    case '/rt/manifest.json': return Response.json({ ...n64Pack, guest: n64 ? 'n64' : 'nds', files: [entry('licenses/runtime-NOTICES', notices)] });
    default: throw new Error(url);
  }
};

function directory(path) {
  return {
    async getDirectoryHandle(name, { create } = {}) {
      const sub = join(path, name);
      if (create) await mkdir(sub, { recursive: true });
      return directory(sub);
    },
    async getFileHandle(name) {
      const file = join(path, name);
      return {
        getFile: async () => new File([await readFile(file)], name),
        createWritable: async () => {
          let pending;
          return {
            write(bytes) { pending = bytes; },
            async close() {
              if (failWrite) throw new Error('quota exceeded');
              await writeFile(file, pending instanceof Blob ? new Uint8Array(await pending.arrayBuffer()) : pending);
            },
            async abort() {},
          };
        },
      };
    },
    async *keys() { yield* await readdir(path); },
    removeEntry: (name, options) => rm(join(path, name), options),
  };
}
Object.defineProperty(navigator, 'storage', { value: { getDirectory: async () => directory(root) } });

globalThis.Tree = Tree;
globalThis.runWasi = async ({ args, tree }) => {
  if (args[0] === 'relift') {
    for (const n of [1, 2, 3]) tree.write(`/cache/projects/demo/build/wasm32-wasip1/c/${n}.c`, Uint8Array.of(n));
  } else if (args[0] === 'clang') {
    const source = args.at(-3);
    parentPort.postMessage({ clang: source });
    tree.write(args.at(-1), Uint8Array.of(tree.read(source)[0] + tree.read('/w/cart.nds')[0]));
  } else {
    const objects = args.filter(a => a.startsWith('/w/obj/'));
    tree.write('/w/program.wasm', wasm(objects.reduce((sum, path) => sum + tree.read(path)[0], 0)));
  }
  return { code: 0, stdout: '' };
};
registerHooks({ resolve(specifier, context, next) {
  if (specifier !== './wasi-host.js') return next(specifier, context);
  return { shortCircuit: true, url: 'data:text/javascript,export const {Tree,runWasi}=globalThis' };
} });
const sab = new SharedArrayBuffer(16);
let completed = 0;
globalThis.onmessage = undefined;
globalThis.postMessage = reply => {
  if (reply.log?.startsWith('compiled ') && ++completed === interrupt) Atomics.store(new Int32Array(sab), 2, 1);
  parentPort.postMessage(reply);
};
await import('../worker.js');
await onmessage({ data: {
  op: 'build', id: 1, sab, packs: { relift: '/cli', toolchain: '/tc', runtime: '/rt',
    ...(n64 ? { runtimes: { n64: '/rt' }, n64TransferPak: '/tpak' } : {}) },
  ...(n64 ? { projectGuest: 'n64', n64TransferPak: workerData.n64TransferPak } : {}),
  projectFiles: [{ path: 'relift.toml', bytes: Uint8Array.of(1) }, { path: 'cart.nds', bytes: Uint8Array.of(input) }],
  originals: { 'game.rom': 'cart.nds' },
} });
