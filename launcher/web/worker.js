// The build Worker: runs relift.wasm, clang.wasm and wasm-ld.wasm (wasi-host.js) off the page's thread.
// Packs are folders of files listed by a manifest.json {files:[{path,size,sha256}]}; each file is fetched
// on a cache miss, verified against the manifest, and cached in OPFS when the pack fits.
// Messages in:  {id, op:'build', rom:{name, bytes}, projectGuest?, packs:{toolchain, runtime, runtimes?, relift}}
//               {id, op:'build', projectFiles:[{path, bytes}], projectKind:'game'|'library', projectGuest, originals?, packs}
//               {id, op:'run', program: ArrayBuffer, keys: [..]}
// Messages out: {compilerSha256} once a compiler is ready; then per-request {id, log}, {id, progress:true, bytes?},
//               {id, done:{program, notices, compilerSha256}}, {id, cancelled:true} or {id, error, stack}.
import { Tree, runWasi } from './wasi-host.js';
import { buildProgram, runFrames } from './build.js';
import { schema, resources } from './preflight.js';
import { dataScope, placeDisk } from './data.js';

const modules = new Map();

async function opfsDir(parts, create) {
  let dir = await navigator.storage.getDirectory();
  for (const part of parts) dir = await dir.getDirectoryHandle(part, { create });
  return dir;
}

async function sha256(bytes) {
  const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
  return Array.from(digest, (b) => b.toString(16).padStart(2, '0')).join('');
}

// Count decoded body bytes as they arrive, not request time or a periodic heartbeat.
function downloadProgress(id) {
  let last = -Infinity;
  return (bytes) => {
    const now = performance.now();
    if (now - last < 250) return;
    last = now;
    postMessage({ id, progress: true, bytes });
  };
}

async function download(url, reportBytes, label = url.split('/').pop()) {
  const response = await fetch(url);
  if (!response.ok) throw new Error(`Could not download ${label} (HTTP ${response.status}).`);
  if (!response.body) return new Uint8Array(await response.arrayBuffer());
  let bytes = 0;
  const body = response.body.pipeThrough(new TransformStream({
    transform(chunk, controller) {
      if (chunk.byteLength) reportBytes(bytes += chunk.byteLength);
      controller.enqueue(chunk);
    },
  }));
  return new Uint8Array(await new Response(body).arrayBuffer());
}

// Charge only wall time with lookups in flight, shared by all six lanes and all packs.
// Network, compilation and background writes do not spend the read budget on their own.
function cacheReadBudget() {
  let remaining = 1000;
  let active = 0;
  let start, timer, expire;
  const signal = new AbortController();
  const expired = new Promise((resolve) => { expire = resolve; });
  const stop = () => { signal.abort(); expire(undefined); };
  return async (work) => {
    if (signal.signal.aborted) return;
    if (active++ === 0) {
      start = performance.now();
      timer = setTimeout(stop, remaining);
    }
    try {
      return await Promise.race([work(signal.signal), expired]);
    } catch { /* cache miss or unavailable storage */ }
    finally {
      if (--active === 0) {
        clearTimeout(timer);
        remaining -= performance.now() - start;
        if (remaining <= 0) stop();
      }
    }
  };
}

// Writes use their own circuit breaker and never delay the build. Chromium's synchronous
// access handle can wedge after creating an empty file; use async, atomic writes instead.
async function persistCache(cache, work) {
  if (cache.signal.aborted) return;
  let timer;
  try {
    return await Promise.race([
      work(cache.signal),
      new Promise((resolve) => {
        timer = setTimeout(() => { cache.abort(); resolve(undefined); }, 3000);
      }),
    ]);
  } catch { /* cache miss or unavailable storage */ }
  finally { clearTimeout(timer); }
}

// Reserve a whole pack, including tools loaded later. Earlier reservations still count if
// their background writes have not shown up in the browser's reported usage yet.
async function reservePack(cache, files, signal) {
  const bytes = files.reduce((sum, entry) => sum + entry.size, 0);
  const { quota, usage } = await navigator.storage.estimate();
  if (signal.aborted || !Number.isFinite(quota) || !Number.isFinite(usage) || !Number.isSafeInteger(bytes) || bytes < 0) return false;
  // Estimates are approximate. Leave space for metadata and user files.
  cache.free = Math.min(cache.free, quota - usage - 16 * 1024 ** 2);
  if (bytes > cache.free) return false;
  cache.free -= bytes;
  return true;
}

/** One file of a pack: from OPFS when it is there and still verifies, else fetched and verified. */
async function packFile(base, cacheParts, entry, cache, admission, reportBytes) {
  const parts = [...cacheParts, ...entry.path.split('/').slice(0, -1)];
  const name = entry.path.split('/').pop();
  const cached = await cache.read(async (signal) => {
    const dir = await opfsDir(parts, false);
    signal.throwIfAborted();
    const file = await dir.getFileHandle(name);
    signal.throwIfAborted();
    const have = await file.getFile();
    signal.throwIfAborted();
    if (have.size !== entry.size) return;
    const bytes = new Uint8Array(await have.arrayBuffer());
    signal.throwIfAborted();
    if ((await sha256(bytes)) === entry.sha256) return bytes;
  });
  if (cached) return cached;
  const bytes = await download(`${base}/${entry.path}`, reportBytes, entry.path);
  if (bytes.length !== entry.size || (await sha256(bytes)) !== entry.sha256) throw new Error(`${entry.path} does not match its manifest`);
  // Verified bytes are ready for the build; never block a fetch lane on cache persistence.
  void persistCache(cache.write, async (signal) => {
    if (!(await admission) || signal.aborted) return;
    const dir = await opfsDir(parts, true);
    signal.throwIfAborted();
    const file = await dir.getFileHandle(name, { create: true });
    signal.throwIfAborted();
    const writer = await file.createWritable();
    try {
      signal.throwIfAborted();
      await writer.write(bytes);
      signal.throwIfAborted();
      await writer.close();
    } catch (error) {
      await writer.abort().catch(() => {});
      throw error;
    }
  });
  return bytes;
}

async function loadPack(base, into, mount, cache, progress, reportBytes, { only, guest, transferPak }) {
  const manifest = JSON.parse(new TextDecoder().decode(await download(`${base}/manifest.json`, reportBytes)));
  progress();
  if (guest && (manifest.guest !== guest || manifest.target !== 'wasm32-wasip1')) {
    throw new Error(`Expected a ${guest} runtime pack for wasm32-wasip1.`);
  }
  if (transferPak) {
    const devices = 'lib/librelift_gb_devices.a';
    if (typeof manifest.version !== 'string' || !/^[A-Za-z0-9][A-Za-z0-9._+-]{0,127}$/.test(manifest.version) ||
        !Array.isArray(manifest.defines) || !manifest.defines.includes('-DRL_N64_GB_CART') ||
        manifest.devices !== devices || !Array.isArray(manifest.files) ||
        !manifest.files.some(entry => entry?.path === devices && Number.isSafeInteger(entry.size) && entry.size > 0)) {
      throw new Error('Expected an N64 Transfer Pak runtime pack with a GB devices archive.');
    }
  }
  const version = manifest.version ?? manifest.guest ?? 'pack';
  const namespace = transferPak ? 'transfer-pak-n64' : guest;
  const cacheParts = ['packs', namespace ? `${namespace}-${version}` : version];
  const admission = persistCache(cache.write, (signal) => reservePack(cache, manifest.files, signal));
  const wanted = manifest.files.filter((f) => !only || only(f.path));
  const queue = [...wanted];
  await Promise.all(Array.from({ length: 6 }, async () => {
    for (let entry; (entry = queue.shift());) {
      const bytes = await packFile(base, cacheParts, entry, cache, admission, reportBytes);
      if (into) into.write(`${mount}/${entry.path}`, bytes);
      progress();
    }
  }));
  into?.write(`${mount}/manifest.json`, new TextEncoder().encode(JSON.stringify(manifest)));
  return { manifest, cacheParts, admission };
}

// CLI commands and builds share the same compiled module. Keep its identity
// with it: fetching the URL again can return an entirely different compiler.
let compiler;
async function loadCompiler(url, reportBytes) {
  // A stalled CLI download must not block a build's progress or Stop acknowledgement.
  // Share only the first completed module and digest, not an in-flight request.
  if (compiler) return compiler;
  const bytes = await download(url, reportBytes);
  if (compiler) return compiler;
  const [relift, compilerSha256] = await Promise.all([WebAssembly.compile(bytes), sha256(bytes)]);
  if (!compiler) {
    compiler = { relift, compilerSha256 };
    postMessage({ compilerSha256 });
  }
  return compiler;
}

async function module(name, bytesOf) {
  if (!modules.has(name)) modules.set(name, WebAssembly.compile(await bytesOf()));
  return modules.get(name);
}

async function checkpoints(tree, scope, generated, flags, compiler, originals, log) {
  const io = new AbortController();
  const inputs = [];
  for (const path of [...tree.files.keys()].sort()) {
    if (path.startsWith('/w/') || path.startsWith(generated + '/') ||
        path === '/tc/manifest.json' || path === '/runtime/manifest.json') {
      inputs.push([path, await sha256(tree.read(path))]);
    }
  }
  const encoder = new TextEncoder();
  const key = await sha256(encoder.encode(JSON.stringify([compiler, flags, Object.entries(originals ?? {}).sort(), inputs])));
  const prefix = key + '-';
  const opened = await persistCache(io, async signal => {
    const root = await opfsDir(['packs', 'relift-partials'], true);
    const dir = await root.getDirectoryHandle(scope, { create: true });
    for await (const name of dir.keys()) {
      signal.throwIfAborted();
      if (!name.startsWith(prefix)) await dir.removeEntry(name);
    }
    return { root, dir };
  });
  if (!opened) return;
  const { root, dir } = opened;
  let status;
  const report = saved => {
    if (status !== saved) log(saved ? 'resume: saved' : 'resume: unavailable');
    status = saved;
  };
  const tag = async (name, bytes) => sha256(encoder.encode(name + ':' + await sha256(bytes)));
  return {
    async get(index) {
      const name = `${prefix}${index}.o`;
      const bytes = await persistCache(io, async () => {
        const handle = await dir.getFileHandle(name);
        const record = new Uint8Array(await (await handle.getFile()).arrayBuffer());
        const body = record.subarray(64);
        if (body.length && new TextDecoder().decode(record.subarray(0, 64)) === await tag(name, body)) return body;
      });
      if (bytes && status === undefined) report(true);
      return bytes;
    },
    async put(index, bytes) {
      const name = `${prefix}${index}.o`;
      const saved = await persistCache(io, async signal => {
        const digest = await tag(name, bytes);
        const file = await dir.getFileHandle(name, { create: true });
        const writer = await file.createWritable();
        try {
          signal.throwIfAborted();
          await writer.write(new Blob([digest, bytes]));
          signal.throwIfAborted();
          await writer.close();
          return true;
        } catch (error) {
          await writer.abort().catch(() => {});
          throw error;
        }
      });
      if (!saved) io.abort();
      report(!!saved);
    },
    clear: () => persistCache(new AbortController(), () => root.removeEntry(scope, { recursive: true })),
  };
}

function stageProject(tree, files, originals = {}) {
  if (!Array.isArray(files)) throw new Error('Invalid project file list.');
  const paths = new Set();
  for (const file of files) {
    const path = file?.path;
    if (typeof path !== 'string' || !(file.bytes instanceof Uint8Array) ||
        /^[a-z]:/i.test(path) || /[\\\0]/.test(path) ||
        path.split('/').some(part => !part || part === '.' || part === '..')) {
      throw new Error('Invalid project file or relative path.');
    }
    // Only objects and the final program are written inside the project tree.
    if (/^(obj|program\.wasm)(\/|$)/.test(path)) throw new Error(`Project file conflicts with build output: ${path}`);
    if (paths.has(path)) throw new Error(`Duplicate project file: ${path}`);
    paths.add(path);
  }
  // Check every ancestor against the complete list, independent of selection order.
  for (const path of paths) {
    for (let i = path.indexOf('/'); i !== -1; i = path.indexOf('/', i + 1)) {
      if (paths.has(path.slice(0, i))) throw new Error(`Project file conflicts with a directory: ${path}`);
    }
  }
  if (!paths.has('relift.toml')) throw new Error('The project needs a root relift.toml.');
  const staged = files.filter(({ path }) => !/^\.relift-mods(\/|$)/.test(path) ||
    path === '.relift-mods/bundled-order.json');
  // Only bind canonical names in this snapshot. A directory is represented by its children.
  if (!originals || Object.getPrototypeOf(originals) !== Object.prototype) {
    throw new Error('Invalid original bindings.');
  }
  for (const [slot, name] of Object.entries(originals)) {
    if (!slot || slot.includes('\0') || typeof name !== 'string' ||
        !staged.some(file => file.path === name || file.path.startsWith(name + '/'))) {
      throw new Error('Invalid original slot or unstaged path.');
    }
  }
  for (const { path, bytes } of staged) tree.write(`/w/${path}`, bytes);
}

async function build({ id, rom, projectFiles, projectKind = 'game', projectGuest, originals, packs, sab, jobs, n64TransferPak }) {
  const say = (log) => postMessage({ id, log });
  const progress = () => postMessage({ id, progress: true });
  const reportBytes = downloadProgress(id);
  const ctl = new Int32Array(sab);
  // ctl[0]: acknowledged pause token. ctl[1]: next token counter (page only).
  // ctl[2]: requested pause token (zero to run). ctl[3]: stop.
  const gate = async (_label, done, total) => {
    if (Atomics.load(ctl, 3)) throw new Error('Build stopped.');
    if (total) say(`progress: ${done} of ${total}`);
    for (let pause; (pause = Atomics.load(ctl, 2)) && !Atomics.load(ctl, 3);) {
      Atomics.store(ctl, 0, pause);
      await new Promise((r) => setTimeout(r, 50));
    }
    Atomics.store(ctl, 0, 0);
    if (Atomics.load(ctl, 3)) throw new Error('Build stopped.');
    progress();
  };
  const tree = new Tree();
  if (projectFiles !== undefined) stageProject(tree, projectFiles, originals);
  let guest;
  if (projectKind === 'library') {
    if (projectFiles === undefined || projectGuest !== 'linux') {
      throw new Error('Browser library builds require a Linux library project.');
    }
    guest = 'library';
  } else {
    if (projectKind !== 'game') throw new Error('Unknown project kind.');
    // Prefer the launcher's inspected guest. Only raw cartridges can use a filename hint.
    const source = projectGuest ?? (projectFiles === undefined ? rom?.name.split('.').pop().toLowerCase() : undefined);
    if (!source && packs.runtimes) throw new Error('Could not determine the guest for this build.');
    if (source === 'library') throw new Error('The library runtime cannot build a game.');
    guest = !source || ['gbc', 'cgb', 'sgb'].includes(source) ? 'gb' : source;
    if (source === 'sv') guest = 'supervision';
    if (source === 'z64' || source === 'v64') guest = 'n64';
    if (['gen', 'md', 'smd'].includes(source)) guest = 'genesis';
  }
  const runtimes = packs.runtimes ?? { gb: packs.runtime };
  const transferPak = n64TransferPak === true;
  if (transferPak && guest !== 'n64') throw new Error('Transfer Pak requires an N64 game.');
  const runtimeBase = transferPak ? packs.n64TransferPak : runtimes[guest];
  if (typeof runtimeBase !== 'string' || !runtimeBase) {
    throw new Error(`No browser runtime pack configured for ${transferPak ? 'N64 Transfer Pak' : guest}.`);
  }
  if (transferPak && runtimeBase === runtimes.n64) {
    throw new Error('Transfer Pak requires a distinct N64 runtime pack.');
  }
  const cache = { read: cacheReadBudget(), write: new AbortController(), free: Infinity };
  say('Preparing tools');
  const tc = await loadPack(packs.toolchain, tree, '/tc', cache, progress, reportBytes, {
    only: (p) => p.startsWith('sysroot/') || p.startsWith('resource/'),
  });
  const toolchain = tc.manifest;
  const { manifest: runtime } = await loadPack(runtimeBase, tree, '/runtime', cache, progress, reportBytes, {
    guest: packs.runtimes || transferPak ? guest : undefined, transferPak,
  });
  const labels = { gb: 'Game Boy', gba: 'Game Boy Advance', n64: 'Nintendo 64', nds: 'Nintendo DS', sms: 'Master System', supervision: 'Supervision' };
  say(`runtime: ${labels[runtime.guest] ?? runtime.guest} runtime ${runtime.version} · ${runtime.target} pack`);
  const bin = (file) => async () => {
    const entry = toolchain.files.find((f) => f.path === file);
    if (!entry) throw new Error(`The toolchain pack is missing ${file ?? 'a required tool'}.`);
    return packFile(packs.toolchain, tc.cacheParts, entry, cache, tc.admission, reportBytes);
  };
  const { relift, compilerSha256 } = await loadCompiler(packs.relift, reportBytes);
  progress();
  const clang = await module('clang:' + toolchain.files.find(f => f.path === toolchain.clang)?.sha256, bin(toolchain.clang));
  progress();
  const lld = await module('lld:' + toolchain.files.find(f => f.path === toolchain.wasm_ld)?.sha256, bin(toolchain.wasm_ld));
  progress();
  if (projectFiles === undefined) tree.write(`/w/${rom.name}`, new Uint8Array(rom.bytes));
  const sourceScope = await sha256(tree.read('/w/relift.toml') ?? tree.read(`/w/${rom.name}`));
  const scope = transferPak ? `transfer-pak-n64-${sourceScope}` : sourceScope;
  const compile = lock => buildProgram({
    modules: { relift, clang, lld }, tree, rom: rom?.name, originals, log: say, gate, jobs,
    importGuest: rom?.manual ? projectGuest : undefined,
    checkpoint: lock ? (generated, flags) => checkpoints(tree, scope, generated, flags, compilerSha256, originals, say) : undefined,
  });
  const program = navigator.locks
    ? await navigator.locks.request(`relift-partials:${scope}`, { ifAvailable: true }, compile)
    : await compile(true);
  const disks = Object.keys(originals ?? {}).filter(k => /^game\.disk[0-9]*$/.test(k))
    .map(k => tree.read(`/w/${originals[k]}`)).filter(Boolean);
  if (disks.length) {
    const scoped = await dataScope(await WebAssembly.compile(program), program);
    for (const disk of disks) await placeDisk(scoped, await sha256(disk), disk);
  }
  const notices = tree.read('/runtime/licenses/runtime-NOTICES');
  return { program, notices, compilerSha256, ...(transferPak ? { n64TransferPak: true } : {}) };
}

// Review is where the user agrees to get the tools. Before that, the browser
// has one target, a fixed WASI resource model and no native build history.
// Keep source size local and per request; never send a picker path to a server.
function preflight(args, files, cwd) {
  if (args[0] !== 'settings') return;
  if (args.length === 2 && args[1] === '--json') return schema;
  if (args.length !== 5 || args[1] !== '--resources' || args[3] !== '--source') return;
  if (!['host', 'wasm32-wasip1'].includes(args[2])) return;
  const source = args[4];
  const staged = new Map(files);
  const image = staged.get(source) ?? ['rom.gb', 'rom.gba', 'rom.nds', 'rom.z64', 'rom.bin']
    .map(name => staged.get(`${source}/${name}`)).find(Boolean);
  const project = cwd?.split('/').pop() || 'w';
  return {
    ...resources,
    logs: [`/cache/projects/${project}/build/${args[2]}/.ninja_log`],
    work: image ? ['image', image.byteLength] : null,
  };
}

/** One relift.wasm command over the files the launcher staged; reports what it wrote. */
async function cli({ id, args, cwd, files, packs }) {
  const metadata = preflight(args, files, cwd);
  if (metadata) {
    const stdout = new TextEncoder().encode(JSON.stringify(metadata));
    return { code: 0, stdout, stderr: new Uint8Array(), written: [] };
  }
  const tree = new Tree();
  tree.mkdir('/w'); tree.mkdir('/cache');
  const before = new Map();
  for (const [path, bytes] of files) { tree.write('/w/' + path, bytes); before.set('/w/' + path, bytes); }
  const { relift } = await loadCompiler(packs.relift, downloadProgress(id));
  const start = '/w' + (cwd ? '/' + cwd : '');
  const r = await runWasi({ module: relift, args: ['relift', '--cache-dir', '/cache', ...args], tree, preopens: { '/w': '/w', '/cache': '/cache', '.': '/w' }, env: { PWD: start }, cwd: start });
  const written = [];
  for (const [path, bytes] of tree.files) {
    if (path.startsWith('/w/') && before.get(path) !== bytes) written.push([path.slice(3), bytes]);
  }
  const enc = new TextEncoder();
  return { code: r.code, stdout: enc.encode(r.stdout), stderr: enc.encode(r.stderr), written };
}

onmessage = async ({ data }) => {
  const stopped = () => data.op === 'build' && Atomics.load(new Int32Array(data.sab), 3) !== 0;
  const cancel = () => postMessage({ id: data.id, cancelled: true });
  try {
    if (data.op === 'cli') {
      postMessage({ id: data.id, done: await cli(data) });
      return;
    }
    if (data.op === 'build') {
      const done = await build(data);
      if (stopped()) cancel();
      else {
        const moved = [done.program.buffer];
        if (done.notices) moved.push(done.notices.buffer);
        postMessage({ id: data.id, done }, moved);
      }
    } else if (data.op === 'run') {
      const out = await runFrames({ module: await WebAssembly.compile(data.program), keys: data.keys });
      postMessage({ id: data.id, done: out }, out.frames.map((f) => f.buffer));
    }
  } catch (e) {
    if (stopped()) { cancel(); return; }
    const message = String(e?.message || e);
    const oom = data.op === 'build' && /out of memory|(?:could not|failed to) allocate memory/i.test(message);
    const error = oom ? 'The browser ran out of memory while compiling.' : message;
    const kind = oom ? { errorKind: 'out-of-memory' } : {};
    postMessage({ id: data.id, error, stack: typeof e?.stack === 'string' ? e.stack : '', ...kind });
  }
};
