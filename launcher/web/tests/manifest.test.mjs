import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

const dir = new URL('..', import.meta.url);

test('the manifest opens the installed app fullscreen and the page links it', () => {
  const manifest = JSON.parse(readFileSync(new URL('manifest.webmanifest', dir)));
  assert.equal(manifest.display, 'fullscreen');
  assert.ok(manifest.display_override.includes('standalone'), 'standalone fallback');
  assert.ok(manifest.start_url);
  const page = readFileSync(new URL('index.html', dir), 'utf8');
  assert.match(page, /<link rel="manifest" href="manifest.webmanifest">/);
});
