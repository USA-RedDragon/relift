import assert from 'node:assert/strict';
import { openAsBlob } from 'node:fs';
import { readFile } from 'node:fs/promises';
import { extname, join } from 'node:path';
import { runInNewContext } from 'node:vm';

const [before, after, snippet] = process.argv.slice(2);
const scope = 'https://localhost/launcher/';
const unrelated = 'relift-shell:https://localhost/other/:1';
const storage = new Map([[unrelated, new Map()]]);
let deployment = before;
const fetched = [];
const mime = { '.js': 'text/javascript', '.wasm': 'application/wasm', '.html': 'text/html' };

async function worker(site) {
  const handlers = new Map();
  runInNewContext(await readFile(join(site, 'sw.js'), 'utf8'), {
    self: {
      registration: { scope },
      addEventListener(type, handler) { handlers.set(type, handler); },
    },
    URL,
    caches: {
      keys: () => [...storage.keys()],
      delete: name => storage.delete(name),
      async open(name) {
        if (!storage.has(name)) storage.set(name, new Map());
        const files = storage.get(name);
        return {
          put: (url, response) => files.set(url.href, response),
          match: url => files.get(url.href)?.clone(),
        };
      },
    },
    async fetch(url) {
      assert.ok(deployment, `unexpected offline fetch: ${url}`);
      assert.ok(url.href.startsWith(scope));
      const path = url.href.slice(scope.length);
      fetched.push(path);
      const headers = {
        'Cross-Origin-Opener-Policy': 'same-origin',
        'Cross-Origin-Embedder-Policy': 'require-corp',
      };
      return new Response(await openAsBlob(join(deployment, path), { type: mime[extname(path)] }), { headers });
    },
  }, { filename: join(site, 'sw.js') });
  return (type, request) => {
    const results = [];
    const capture = promise => results.push(promise);
    handlers.get(type)({ request, waitUntil: capture, respondWith: capture });
    assert.equal(results.length, 1, `${type}: expected one event response`);
    return results[0];
  };
}

async function serves(dispatch, expected) {
  const response = await dispatch('fetch', new Request(new URL(snippet, scope)));
  assert.deepEqual(Buffer.from(await response.arrayBuffer()), expected);
}

const oldBytes = await readFile(join(before, snippet));
const newBytes = await readFile(join(after, snippet));
assert.notDeepEqual(oldBytes, newBytes);
const active = await worker(before);
await active('install');
await active('activate');
const [, oldKey] = [...storage.keys()];
assert.ok(oldKey);
await serves(active, oldBytes);

const requestsPerInstall = fetched.length;
deployment = after;
const update = await worker(after);
await update('install');
const [, , newKey] = [...storage.keys()];
assert.ok(newKey);
assert.deepEqual([...storage.keys()], [unrelated, oldKey, newKey]);
assert.equal(fetched.length, requestsPerInstall * 2);
assert.equal(fetched.filter(path => path === snippet).length, 2);
assert.ok(fetched.every(path => !path.startsWith('packs/')));
await serves(active, oldBytes);
assert.equal(fetched.length, requestsPerInstall * 2, 'waiting upgrade must not change active fetches');

await update('activate');
assert.deepEqual([...storage.keys()], [unrelated, newKey]);
deployment = null;
await serves(update, newBytes);
console.log(`JS-only upgrade: ${oldKey} -> ${newKey}; ${requestsPerInstall} shell responses per install`);
