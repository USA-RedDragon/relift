// The program's /data folder in the browser's private storage (OPFS), read before a run and
// written as the program changes files.
const LEGACY = 'relift-data';
const DEVICE = 'relift-settings-device';
const deviceSettings = /^\/data\/relift\/settings\.json(?:\.tmp)?$/;
const settings = /^\/data\/(?:relift\/(?:games\/[^/]+\/)?)?settings\.json(?:\.tmp)?$/;

// Use a sibling of the legacy tree, never a child: older launchers walk that tree recursively.
// Unmarked GB programs still use their settings; never guess which cartridge owns a legacy save.
export async function dataScope(module, bytes) {
  const exports = WebAssembly.Module.exports(module);
  const keys = exports.filter(({ name }) => name.startsWith('relift_save_') && name !== 'relift_save_flush');
  const [key] = keys;
  if (keys.length === 1 && key.kind === 'function' && /^relift_save_v1_(?:gb|gba|n64|nds|sms|genesis)_[0-9a-f]{64}$/.test(key.name)) {
    const shared = exports.some(({ name, kind }) => name === 'relift_device_settings' && kind === 'function');
    return { root: key.name, legacy: false, ...(shared && { device: true }) };
  }
  // Without a unique marker only this exact executable may reuse its own saves.
  let root = null;
  if (globalThis.crypto?.subtle) {
    const digest = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
    root = 'relift-wasm-' + Array.from(digest, (b) => b.toString(16).padStart(2, '0')).join('');
  }
  return { root, legacy: !keys.length };
}

function rootFor(path, scope) {
  if (scope.device && deviceSettings.test(path)) return DEVICE;
  return scope.legacy && settings.test(path) ? LEGACY : scope.root;
}

function dataRoots(scope) {
  return [scope.root, scope.legacy && LEGACY, scope.device && DEVICE].filter(Boolean);
}

export function withPlayData(scope, play) {
  const roots = dataRoots(scope);
  if (!roots.length || !navigator.storage?.getDirectory) return play();
  const locks = navigator.locks;
  if (!locks) return { playBlocked: 'This browser cannot lock your game data. Use a browser that supports Web Locks to play.' };
  function acquire(index) {
    if (index === roots.length) return play();
    return locks.request(`relift:play:${roots[index]}`, { ifAvailable: true }, lock =>
      lock ? acquire(index + 1) : { playBlocked: 'This save or its settings are in use in another tab. Close that game and try again.' });
  }
  return acquire(0);
}

async function dir(root, parts, create) {
  let d = await (await navigator.storage.getDirectory()).getDirectoryHandle(root, { create: true });
  for (const part of parts) d = await d.getDirectoryHandle(part, { create });
  return d;
}

/**
 * Files at least this big are read on demand in a run instead of loaded whole: 4 MiB keeps
 * settings, saves and small assets in memory, while a 64DD disk image of 68 MB, ROMs and disc
 * images are not copied into memory on every run.
 */
export const LAZY_DATA_BYTES = 4 * 1024 * 1024;

const disks = /^\/data\/relift\/disk\/[0-9a-f]{64}\.n64dd$/;

/** A file read through a sync access handle, which only a worker can open; close is idempotent. */
async function lazyEntry(handle, size) {
  if (typeof handle.createSyncAccessHandle !== 'function') {
    throw new Error('This browser cannot read large game files on demand (no FileSystemSyncAccessHandle). Use a browser that supports it to play.');
  }
  const access = await handle.createSyncAccessHandle();
  let open = true;
  return {
    size,
    read(offset, length) {
      const bytes = new Uint8Array(length);
      let got = 0;
      while (got < length) {
        const n = access.read(bytes.subarray(got), { at: offset + got });
        if (!n) break;
        got += n;
      }
      return got === length ? bytes : bytes.subarray(0, got);
    },
    close() {
      if (!open) return;
      open = false;
      access.close();
    },
  };
}

async function walkData(root, d, prefix, scope, out, skip, lazy) {
  for await (const [name, handle] of d.entries()) {
    const path = prefix + name;
    if (handle.kind === 'directory') await walkData(root, handle, path + '/', scope, out, skip, lazy);
    else if (rootFor(path, scope) === root && !skip?.test(path)) {
      const file = await handle.getFile();
      if (lazy && file.size >= LAZY_DATA_BYTES) out.push([path, await lazyEntry(handle, file.size)]);
      else out.push([path, new Uint8Array(await file.arrayBuffer())]);
    }
  }
}

function closeEntries(out) {
  for (const [, entry] of out) if (!(entry instanceof Uint8Array)) entry.close();
}

/**
 * Files visible to this program as [path, bytes], e.g. /data/relift/settings.json. With
 * `lazy` (run worker only), files of LAZY_DATA_BYTES or more come as {size, read(offset, length),
 * close()} entries over sync access handles; the caller closes them when the run ends.
 */
export async function loadData(scope, { lazy = false } = {}) {
  const out = [];
  try {
    for (const root of dataRoots(scope)) {
      await walkData(root, await dir(root, [], true), '/data/', scope, out, undefined, lazy);
    }
  } catch (error) {
    closeEntries(out);
    throw error;
  }
  return out;
}

export async function exportData(bytes) {
  if (!navigator.storage?.getDirectory) return [];
  const scope = await dataScope(await WebAssembly.compile(bytes), bytes);
  if (!scope.root) return [];
  const storage = await navigator.storage.getDirectory();
  let folder;
  try { folder = await storage.getDirectoryHandle(scope.root, { create: false }); }
  catch (error) {
    if (error.name === 'NotFoundError') return [];
    throw error;
  }
  const out = [];
  await walkData(scope.root, folder, '/data/', scope, out, disks);
  return out.map(([path, data]) => [scope.root + path.slice('/data'.length), data]);
}

let chain = Promise.resolve();

/** Put a 64DD disk the user picked where the program reads it, /data/relift/disk/<sha256>.n64dd; false when it is already there. */
export async function placeDisk(scope, sha256, bytes) {
  if (!scope.root || !navigator.storage?.getDirectory || !/^[0-9a-f]{64}$/.test(sha256)) return false;
  const path = `/data/relift/disk/${sha256}.n64dd`;
  const have = await dir(scope.root, ['relift', 'disk'], true)
    .then((d) => d.getFileHandle(`${sha256}.n64dd`)).then((h) => h.getFile()).catch(() => null);
  if (have && have.size === bytes.length) return false;
  return (await saveData(path, bytes, scope)) === true;
}

/** Queue a write or delete. Rename cleanup depends on a successful destination write. */
export function saveData(path, bytes, scope = { legacy: true }, destination) {
  chain = chain.then(async () => {
    const root = rootFor(path, scope);
    if (!root) return false;
    const parts = path.split('/').filter(Boolean).slice(1);
    const name = parts.pop();
    if (bytes === null) {
      if (destination && !(await destination)) return false;
      try {
        const d = await dir(root, parts, false);
        await d.removeEntry(name);
      } catch (error) {
        if (error.name !== 'NotFoundError') throw error;
      }
      return true;
    }
    const handle = await (await dir(root, parts, true)).getFileHandle(name, { create: true });
    const writable = await handle.createWritable();
    try {
      await writable.write(bytes);
      await writable.close();
    } catch (error) {
      await writable.abort().catch(() => {});
      throw error;
    }
    return true;
  }).catch((e) => { console.error('settings', e); return false; });
  return chain;
}