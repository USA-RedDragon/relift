// Real compiled modules: vary a custom section to model a rebuild, without
// instantiating or calling the metadata export. All functions alias index 0.
export function programBytes(names, build = 0, kind = 0) {
  const size = (n) => n < 128 ? [n] : [(n & 127) | 128, n >> 7];
  const exports = [names.length, ...names.flatMap((name) => {
    const bytes = new TextEncoder().encode(name);
    return [...size(bytes.length), ...bytes, kind, 0];
  })];
  return Uint8Array.from([
    0, 97, 115, 109, 1, 0, 0, 0, 0, 2, 0, build,
    1, 4, 1, 96, 0, 0, 3, 2, 1, 0, 5, 3, 1, 0, 1,
    7, ...size(exports.length), ...exports, 10, 4, 1, 2, 0, 11,
  ]);
}
