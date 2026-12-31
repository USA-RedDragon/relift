// stage.py stamps a revision from the worker, shell and wasm-bindgen package.
// Don't skip waiting: existing tabs must finish using their matching workers.
const scope = self.registration.scope;
const prefix = `relift-shell:${scope}:`;
const cacheName = prefix + '__SHELL_REVISION__';
const glue = 'pkg/relift-launcher.js';
const files = [
  'index.html', 'manifest.webmanifest', glue, 'pkg/relift-launcher_bg.wasm',
  'assets/fonts/NotoSans-Bold.ttf', 'assets/fonts/LICENSE-NotoSans.txt',
  'audio.js', 'bridge.js', 'build.js', 'data.js', 'events.js', 'input.js', 'git.js', 'git-pack.js',
  'n64-transfer-picker.css', 'n64-transfer-picker.js', 'notice-link.js',
  'notices.js', 'pads.js', 'preflight.js', 'run-worker.js', 'save-worker.js', 'slice-worker.js', 'shared.js', 'wasi-host.js', 'worker.js',
];
const paths = new Set(files.map(file => new URL(file, scope).href));
const snippet = /^pkg\/snippets\/[\w-]+\/web\/bridge\.js$/;

async function install() {
  const cache = await caches.open(cacheName);
  async function store(file) {
    const url = new URL(file, scope);
    const response = await fetch(url, { cache: 'reload', redirect: 'error' });
    const mime = response.headers.get('Content-Type')?.split(';')[0];
    if (response.status !== 200 ||
        (file.endsWith('.js') && !['text/javascript', 'application/javascript'].includes(mime)) ||
        (file.endsWith('.wasm') && mime !== 'application/wasm') ||
        (file === 'index.html' && (mime !== 'text/html' ||
          response.headers.get('Cross-Origin-Opener-Policy') !== 'same-origin' ||
          response.headers.get('Cross-Origin-Embedder-Policy') !== 'require-corp'))) {
      throw new Error(`Invalid launcher response: ${file}`);
    }
    const source = file === glue ? await response.clone().text() : null;
    // Keep the original headers, including COOP/COEP and streaming Wasm MIME.
    await cache.put(url, response);
    return source;
  }
  // wasm-bindgen copies bridge.js into a build-specific snippet directory.
  const source = await store(glue);
  const bridges = new Set(Array.from(source.matchAll(/from\s+['"]\.\/(snippets\/[\w-]+\/web\/bridge\.js)['"]/g),
    match => `pkg/${match[1]}`));
  if (!bridges.size) throw new Error('Missing launcher bridge import');
  await Promise.all([...files.filter(file => file !== glue), ...bridges].map(store));
}

self.addEventListener('install', event => event.waitUntil((async () => {
  // Never overwrite a working cache if a release forgot the revision bump.
  if ((await caches.keys()).includes(cacheName)) throw new Error('Launcher cache revision already in use');
  try {
    await install();
  } catch (error) {
    await caches.delete(cacheName);
    throw error;
  }
})()));
self.addEventListener('activate', event => event.waitUntil((async () => {
  for (const key of await caches.keys()) {
    if (key.startsWith(prefix) && key !== cacheName) await caches.delete(key);
  }
})()));

self.addEventListener('fetch', event => {
  const request = event.request;
  if (request.method !== 'GET' || request.headers.has('Range') || !request.url.startsWith(scope)) return;
  const url = new URL(request.url);
  if (request.mode === 'navigate') {
    url.search = '';
    if (url.href === scope) url.pathname += 'index.html';
  }
  // No runtime cache writes. Packs (including manifests), games, and user
  // storage stay entirely outside the shell service worker.
  if (!paths.has(url.href) && !snippet.test(url.href.slice(scope.length))) return;
  event.respondWith((async () => {
    const cache = await caches.open(cacheName);
    return await cache.match(url) || fetch(request);
  })());
});
