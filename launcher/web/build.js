// The in-page build of a cartridge to a wasm32-wasip1 program:
// relift.wasm lifts the ROM to C, clang.wasm compiles it and the runtime, wasm-ld.wasm links.
// Pure host logic over a Tree: the same code runs in the page's Worker and under Node.
import { runWasi, Tree } from './wasi-host.js';
import { decodeAudio, decodeAudioParts } from './audio.js';

/** modules: {relift, clang, lld} compiled WebAssembly.Modules. Tree holds /tc, /runtime and either /w/<rom> or a project rooted at /w. */
export async function buildProgram({ modules, tree, rom, importGuest, originals = {}, jobs, checkpoint, log = () => {}, gate = async () => {} }) {
  const pack = JSON.parse(new TextDecoder().decode(tree.read('/runtime/manifest.json')));
  tree.mkdir('/cache');
  const jspi = ['nds', 'genesis'].includes(pack.guest);
  const library = pack.guest === 'library';
  // Plain WASI cannot spawn analysis threads. Limit the CLI, not the JS worker pool.
  const cliJobs = jspi || library || ['gba', 'n64', 'sms', 'supervision'].includes(pack.guest) ? 1 : jobs;
  const workers = cliJobs ? ['--jobs', String(cliJobs)] : [];
  const lift = async (args) => {
    const r = await runWasi({ module: modules.relift, args: ['relift', '--cache-dir', '/cache', ...workers, ...args], tree, preopens: { '/cache': '/cache', '/w': '/w', '.': '/w' }, env: { PWD: '/w' }, cwd: '/w' });
    if (r.code !== 0) throw new Error('relift ' + args.join(' ') + ': ' + r.stderr + r.stdout);
    log(r.stdout.trim());
  };
  // A staged project is authoritative. Let build diagnose missing inputs
  // instead of treating the manifest itself as a new cartridge.
  const importing = !tree.isFile('/w/relift.toml');
  if (importing) {
    await gate('Importing source', 0, 0);
    await lift(['import', rom, ...(importGuest ? ['--guest', importGuest] : [])]);
  }
  await gate('Lifting code', importing ? 1 : 0, 0);
  const bindings = importing ? [] : Object.entries(originals).flatMap(([slot, path]) =>
    ['--original', slot, `/w/${path}`]);
  await lift([...bindings, 'build', '--target', 'wasm32-wasip1']);
  const project = tree.list('/cache/projects')[0];
  // Compile only the lift output. A project may have its own c/ sources and headers.
  const build = `/cache/projects/${project}/build/wasm32-wasip1`;
  const generated = build + '/c';
  // Generated .incbin paths (e.g. c/rom.bin) are relative to the build directory.
  const preopens = { '/tc': '/tc', '/w': '/w', '/runtime': '/runtime', '/cache': '/cache', '.': build };
  tree.mkdir('/w/obj');
  const flags = ['--target=wasm32-wasip1', '-mcpu=generic', '-mtail-call', '-std=gnu11', '-O2', '-ffp-contract=off', ...pack.defines, '--sysroot=/tc/sysroot', '-resource-dir', '/tc/resource', '-I' + generated, ...pack.include_dirs.map((d) => '/runtime/include/' + d).map((d) => '-I' + d)];
  if (library) flags.push('-I/runtime/include');
  const sources = [...tree.files.keys()].filter((p) => p.startsWith(generated + '/') && p.endsWith('.c')).sort();
  const units = await checkpoint?.(generated, flags);
  const objects = [];
  let i = 0;
  const lifted = importing ? 2 : 1;
  const total = lifted + sources.length + 1;
  // Keep clang at one in-flight invocation, including the explicit one-job retry.
  for (const src of sources) {
    await gate('Compiling', lifted + i, total);
    const obj = `/w/obj/${String(i++).padStart(3, '0')}.o`;
    const saved = await units?.get(i);
    if (saved) {
      tree.write(obj, saved);
      log(`reused ${src}`);
    } else {
      const r = await runWasi({ module: modules.clang, args: ['clang', ...flags, '-c', src, '-o', obj], tree, preopens });
      if (r.code !== 0) throw new Error('clang ' + src + ': ' + r.stderr);
      await units?.put(i, tree.read(obj));
      log(`compiled ${src}`);
    }
    objects.push(obj);
  }
  await gate('Linking', total - 1, total);
  if (pack.guest === 'gb' && !pack.devices) throw new Error('Runtime manifest missing devices archive');
  // The embed runtime is header-only. Export the CLI's exact typed surface,
  // plus the allocator the host needs for configuration and result buffers.
  const exports = [];
  if (library) {
    const path = generated + '/symbols';
    if (!tree.isFile(path)) throw new Error('Missing generated library symbols');
    const names = new TextDecoder().decode(tree.read(path)).trim().split('\n');
    if (names.some(name => !/^[A-Za-z_][A-Za-z0-9_]*$/.test(name))) throw new Error('Invalid library symbol');
    exports.push('--entry=_initialize', '--export=malloc', '--export=free', ...names.map(name => '--export=' + name));
  }
  const ld = await runWasi({ module: modules.lld, args: [
    'wasm-ld', '-o', '/w/program.wasm', `/tc/sysroot/lib/wasm32-wasip1/crt1-${library ? 'reactor' : 'command'}.o`,
    ...objects, ...(library ? exports : ['/runtime/' + pack.runtime]), ...(pack.devices ? ['/runtime/' + pack.devices] : []),
    '-L/tc/sysroot/lib/wasm32-wasip1', ...(pack.link_libs || []).map((l) => '-l' + l),
    '-lc', '/tc/resource/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a', '--gc-sections', '-z', 'stack-size=1048576',
    // JSPI saves Wasm frames; wasi-host swaps the C stack between DS CPUs.
    ...(jspi ? ['--export=__stack_pointer'] : []),
  ], tree, preopens });
  if (ld.code !== 0) throw new Error('wasm-ld: ' + ld.stderr);
  // Finalize before the worker transfers the program for hashing and storage.
  // Keep the separate notice for the running game's license reader.
  const program = withRuntimeNotices(tree.read('/w/program.wasm'), tree.read('/runtime/licenses/runtime-NOTICES'));
  await units?.clear();
  return program;
}

function uleb32(n) {
  if (n > 0xffffffff) throw new Error('Wasm section too large');
  const bytes = [];
  while (n >= 128) { bytes.push((n & 127) | 128); n >>>= 7; }
  return [...bytes, n];
}

function withRuntimeNotices(program, notices) {
  if (!notices?.length) throw new Error('Missing runtime-NOTICES in runtime pack');
  const name = new TextEncoder().encode('runtime-NOTICES');
  // Walk only section headers. Compiling the whole game just to inspect metadata
  // would add another large allocation while the compiler is still resident.
  let pos = 8; // wasm-ld wrote the magic and version.
  const readSize = (limit) => {
    let size = 0;
    for (let shift = 0; shift <= 28 && pos < limit; shift += 7) {
      const byte = program[pos++];
      if (shift === 28 && byte > 15) break;
      size += (byte & 127) * 2 ** shift;
      if (byte < 128) return size;
    }
    throw new Error('Invalid Wasm section length');
  };
  let found = false;
  while (pos < program.length) {
    const id = program[pos++];
    const size = readSize(program.length);
    const end = pos + size;
    if (end > program.length) throw new Error('Truncated Wasm section');
    if (id === 0) {
      const length = readSize(end);
      if (pos + length > end) throw new Error('Truncated Wasm section name');
      if (length === name.length && name.every((byte, i) => byte === program[pos + i])) {
        if (found) throw new Error('Duplicate runtime-NOTICES section');
        pos += length;
        if (end - pos !== notices.length || !notices.every((byte, i) => byte === program[pos + i])) {
          throw new Error('Conflicting runtime-NOTICES section');
        }
        found = true;
      }
    }
    pos = end;
  }
  if (found) return program;
  const label = [...uleb32(name.length), ...name];
  const header = [0, ...uleb32(label.length + notices.length), ...label];
  const result = new Uint8Array(program.length + header.length + notices.length);
  result.set(program);
  result.set(header, program.length);
  result.set(notices, program.length + header.length);
  return result;
}

/** Run a built program through the host channel: key messages in, framed video out. */
export async function runFrames({ module, keys, events = [] }) {
  const tree = new Tree();
  tree.mkdir('/relift');
  const input = new Uint8Array(keys.length * 12 + events.reduce((n, e) => n + (e?.length ?? 0), 0));
  let pos = 0;
  keys.forEach((k, i) => {
    if (events[i]) { input.set(events[i], pos); pos += events[i].length; }
    input.set([75, 0, 0, 0, 4, 0, 0, 0, k & 255, (k >> 8) & 255, (k >> 16) & 255, k >>> 24], pos);
    pos += 12;
  });
  tree.write('/relift/in', input); tree.write('/relift/out', new Uint8Array(0));
  const r = await runWasi({ module, args: ['program'], tree, preopens: { '/relift': '/relift' } });
  const data = tree.read('/relift/out'), frames = [];
  for (let pos = 0; pos + 12 <= data.length;) {
    const n = new DataView(data.buffer, data.byteOffset + pos + 4).getUint32(0, true);
    if (data[pos] === 86) frames.push(data.slice(pos + 12, pos + 8 + n));
    pos += 8 + n;
  }
  return { code: r.code, frames };
}

/**
 * Run a built program live over the host channel. Optional `onExports` runs before `_start`.
 * `nextKeys()` is asked for the frame word (DS pen, otherwise zero) and may block (it paces the program);
 * returning null ends the run. `onFrame(rgb, w, h)`
 * gets each video frame as it is written and `onAudio({rate, channels, samples})` each audio message.
 */
export async function runStream({ module, onExports, nextKeys, nextEvents = () => null, onFrame, onAudio = () => {}, onOverlay = () => {}, onPicture = () => {}, onOpenURL = () => {}, onTransferPicker = () => {}, onRelativeMouse = () => {}, onRumble = () => {}, transfer = [], transferPicker = false, onTiming = () => {}, flushBeforeEOF = () => false, flushRequested = () => false, onData = () => {}, durableData = false, files = [], assets = [], data = [] }) {
  const tree = new Tree();
  tree.mkdir('/relift');
  tree.mkdir('/work');
  tree.mkdir('/data');
  tree.mkdir('/assets');
  for (const [path, bytes] of assets) tree.write(path, bytes);
  for (const [path, bytes] of data) {
    if (bytes instanceof Uint8Array) tree.write(path, bytes);
    else tree.writeLazy(path, bytes);
  }
  tree.watch('/data', onData, { durable: durableData });
  for (const [name, bytes] of files) {
    // The launcher gives this file from beside the module, not from picked working files.
    tree.write((name === 'licenses/runtime-NOTICES' ? '/assets/' : '/work/') + name, bytes);
  }
  const transferArgs = [];
  for (let port = 0; port < 4; port++) {
    if (!(transfer[port] instanceof Uint8Array)) continue;
    const path = `/work/.relift-transfer/cart-${port + 1}.gb`;
    tree.write(path, transfer[port]);
    transferArgs.push(`--relift-set=n64.p${port + 1}.pak=transfer`, `--relift-set=n64.p${port + 1}.transfer_rom=${path}`);
  }
  let pending = new Uint8Array(0);
  const parsev = (chunks) => {
    if (!pending.length && chunks.length === 2 && chunks[0].length === 12 && chunks[0][0] === 86) {
      const [header, rgb] = chunks;
      const v = new DataView(header.buffer, header.byteOffset, header.byteLength);
      if (v.getUint32(4, true) === 4 + rgb.length) {
        // The channel's usual writev splits V at the payload. Copy only the RGB
        // bytes into the transferable callback buffer, never hand out a guest view.
        onFrame(rgb.slice(), v.getUint16(8, true), v.getUint16(10, true));
        return;
      }
    }
    if (!pending.length && chunks.length === 2 && chunks[0].length === 16 && chunks[0][0] === 65) {
      const [header, pcm] = chunks;
      const h = new DataView(header.buffer, header.byteOffset, header.byteLength);
      if (h.getUint32(4, true) === 8 + pcm.length) {
        // An audio packet that arrives as header plus samples is copied once, into the buffer the
        // callback owns; a valid or invalid one is consumed here either way.
        const audio = decodeAudioParts(header.subarray(8), pcm);
        if (audio) onAudio(audio);
        return;
      }
    }
    const joined = new Uint8Array(pending.length + chunks.reduce((n, b) => n + b.length, 0));
    joined.set(pending);
    let at = pending.length;
    for (const chunk of chunks) { joined.set(chunk, at); at += chunk.length; }
    pending = joined;
    for (;;) {
      if (pending.length < 8) return;
      const n = new DataView(pending.buffer, pending.byteOffset).getUint32(4, true);
      if (pending.length < 8 + n) return;
      if (pending[0] === 86) {
        const v = new DataView(pending.buffer, pending.byteOffset + 8);
        onFrame(pending.slice(12, 8 + n), v.getUint16(0, true), v.getUint16(2, true));
      }
      if (pending[0] === 77) onOverlay(pending.subarray(8, 8 + n));
      if (pending[0] === 67 && n === 1 && pending[8] < 4) onTransferPicker(pending[8]);
      if (pending[0] === 82 && n === 1 && pending[8] <= 1) onRelativeMouse(pending[8] === 1);
      if (pending[0] === 72 && n === 3 && pending[8] < 4) onRumble(pending[8], pending[9], pending[10]);
      if (pending[0] === 85 && n > 0 && n <= 4096) {
        let url;
        try { url = new TextDecoder('utf-8', { fatal: true }).decode(pending.subarray(8, 8 + n)); } catch { /* reject invalid UTF-8 */ }
        if (url) onOpenURL(url);
      }
      if (pending[0] === 80 && n === 8) {
        const p = new DataView(pending.buffer, pending.byteOffset + 8);
        onPicture({ x: p.getUint16(0, true), y: p.getUint16(2, true), w: p.getUint16(4, true), h: p.getUint16(6, true) });
      }
      if (pending[0] === 84 && (n === 4 || n === 8)) {
        const rate = new DataView(pending.buffer, pending.byteOffset + 8, n);
        const hz = rate.getUint32(0, true) / (n === 8 ? rate.getUint32(4, true) : 1);
        if (hz >= 1 && hz <= 240) onTiming(hz);
      }
      if (pending[0] === 65) {
        const audio = decodeAudio(pending.subarray(8, 8 + n));
        if (audio) onAudio(audio);
      }
      pending = pending.slice(8 + n);
    }
  };
  let queued = new Uint8Array(0);
  const devices = {
    '/relift/out': { write: (chunk) => parsev([chunk]), writev: parsev },
    '/relift/in': {
      read(len) {
        if (!queued.length) {
          tree.flush();
          if (flushRequested()) {
            queued = Uint8Array.of(70, 0, 0, 0, 0, 0, 0, 0);
            const out = queued.subarray(0, len);
            queued = queued.subarray(out.length);
            return out;
          }
          const mask = nextKeys();
          if (mask === null) {
            if (!flushBeforeEOF()) return null;
            queued = Uint8Array.of(70, 0, 0, 0, 0, 0, 0, 0);
          } else {
            const events = nextEvents() || new Uint8Array(0);
            queued = new Uint8Array(events.length + 12);
            queued.set(events);
            queued.set([75, 0, 0, 0, 4, 0, 0, 0, mask & 255, (mask >> 8) & 255, (mask >> 16) & 255, (mask >>> 24) & 255], events.length);
          }
        }
        const out = queued.subarray(0, len);
        queued = queued.subarray(out.length);
        return out;
      },
    },
  };
  const args = ['program'];
  // Picked working files are basenames; only the launcher supplies this nested path.
  if (files.some(([name]) => name === '.relift-mods/options.json')) {
    args.push('--relift-settings', '/work/.relift-mods/options.json');
  }
  if (transferPicker) args.push('--relift-n64-transfer-picker');
  args.push(...transferArgs);
  try {
    const r = await runWasi({ module, args, tree, preopens: { '/relift': '/relift', '/work': '/work', '/data': '/data', '/assets': '/assets' }, devices, onExports });
    return { code: r.code };
  } finally {
    // Shutdown can write saves after the last input request, including after EOF.
    try { if (tree.flush() === false) throw new Error('Could not save program data'); }
    finally { tree.closeLazy(); }
  }
}
