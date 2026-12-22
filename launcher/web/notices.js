const componentPack = new Map([
  ['llvm', 'toolchain'], ['wasi-libc', 'toolchain'], ['runtime', 'runtime'],
  ['cli', 'reliftNotices'], ['appimagetool', 'appimagetool'], ['openorbis', 'openorbis'],
]);

/** Read at most the declared bytes, independent of the server's Content-Length. */
export async function readBounded(response, max) {
  if (!response.body) return new Uint8Array();
  const reader = response.body.getReader();
  const bytes = new Uint8Array(max);
  let used = 0;
  try {
    for (;;) {
      const { value, done } = await reader.read();
      if (done) return bytes.subarray(0, used);
      if (value.byteLength > max - used) {
        await reader.cancel().catch(() => {});
        throw new Error('Component notice response exceeds its size limit');
      }
      bytes.set(value, used);
      used += value.byteLength;
    }
  } finally {
    reader.releaseLock();
  }
}

/** Transport only: Rust selects files and authenticates the exact bytes returned. */
export async function readPackBytes(base, path, max, fetchFile = fetch) {
  const url = `${base}/${path.split('/').map(encodeURIComponent).join('/')}`;
  const response = await fetchFile(url, { signal: AbortSignal.timeout(15000), redirect: 'error' });
  if (response.status === 404 || response.status === 410) return null;
  if (!response.ok) throw new Error(`${path}: ${response.status}`);
  return readBounded(response, max);
}

export async function readComponentNotices(component, packs, guest) {
  // Multi-runtime sites require an explicit selection, never the last build or a default pack.
  let base;
  let expectedGuest;
  if (component === 'runtime' && packs?.runtimes) {
    if (!guest || !Object.hasOwn(packs.runtimes, guest)) return '[]';
    base = packs.runtimes[guest];
    expectedGuest = guest;
  } else {
    base = packs?.[componentPack.get(component)];
  }
  if (typeof base !== 'string' || !base) return '[]';
  // This module is used from the page after init(), not from the build worker.
  const { read_notice_pack } = await import('./pkg/relift-launcher.js');
  return read_notice_pack(component, (path, max) => readPackBytes(base, path, max), expectedGuest);
}
