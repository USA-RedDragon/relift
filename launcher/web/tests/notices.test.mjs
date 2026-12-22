import assert from 'node:assert/strict';
import { test } from 'node:test';
import { readBounded, readPackBytes } from '../notices.js';

const pack = 'https://example.org/packs/toolchain';

test('notice transport supplies raw bytes without interpreting manifest JSON or UTF-8', async () => {
  const bytes = Uint8Array.of(0xff, 1, 2);
  const received = await readPackBytes(pack, 'manifest.json', 64, async (url, options) => {
    assert.equal(url, `${pack}/manifest.json`);
    assert.equal(options.redirect, 'error');
    assert.ok(options.signal instanceof AbortSignal);
    return new Response(bytes);
  });
  assert.deepEqual(received, bytes);
});

test('notice transport reports missing files and rejects other HTTP failures', async () => {
  for (const status of [404, 410]) {
    assert.equal(await readPackBytes(pack, 'docs/LICENSE.txt', 8, async () => new Response(null, { status })), null);
  }
  await assert.rejects(readPackBytes(pack, 'docs/LICENSE.txt', 8, async () => new Response(null, { status: 500 })), /500/);
});

test('rejects a response that exceeds its notice limit even without Content-Length', async () => {
  const tooLong = new Response(new Uint8Array(5));
  await assert.rejects(readBounded(tooLong, 4), /size limit/);
  const justRight = new Response(Uint8Array.of(1, 2, 3, 4));
  assert.deepEqual(await readBounded(justRight, 4), Uint8Array.of(1, 2, 3, 4));
});
