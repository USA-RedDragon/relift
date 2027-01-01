/** Serve the same runtime sources as stage.py in the raw browser fixtures. */
const names = new Set(['/input.js']);
export function sharedAsset(path) {
    if (path === '/assets/fonts/NotoSans-Bold.ttf' || path === '/assets/fonts/LICENSE-NotoSans.txt')
        return new URL('../../..' + path, import.meta.url);
    return names.has(path) ? new URL('../../../runtime/host/wasm' + path, import.meta.url) : null;
}
