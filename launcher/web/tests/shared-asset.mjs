/** Serve the same runtime sources as stage.py in the raw browser fixtures. */
const names = new Set(['/input.js']);
export function sharedAsset(path) {
    return names.has(path) ? new URL('../../../runtime/host/wasm' + path, import.meta.url) : null;
}
