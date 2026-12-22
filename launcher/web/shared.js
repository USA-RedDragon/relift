// State and listeners the page needs exactly once. bridge.js is loaded twice in a page (once by the page,
// once as wasm-bindgen's snippet copy), so everything stateful lives here, on `window`, and the listeners
// are installed by whichever copy gets there first.
export function shared(scope = globalThis) {
  return (scope.RELIFT_BRIDGE ??= { run: null, targets: [], handledAt: -1e9, installed: new Set() });
}

/** Run `install` the first time `name` is asked for, on any copy of the module. */
export function once(name, install, scope = globalThis) {
  const s = shared(scope);
  if (s.installed.has(name)) return false;
  s.installed.add(name);
  install(s);
  return true;
}
