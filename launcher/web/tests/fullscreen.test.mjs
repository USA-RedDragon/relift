import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';

test('window fullscreen is judged by the browser, never by the window matching the screen size', () => {
  const src = readFileSync(new URL('../bridge.js', import.meta.url), 'utf8');
  const body = src.slice(src.indexOf('export function relift_window_fullscreen'));
  const fn = body.slice(0, body.indexOf('\n}\n') + 3);
  assert.ok(fn.includes('fullscreenElement') && fn.includes('display-mode: fullscreen'));
  assert.ok(!/innerHeight|innerWidth|screen\./.test(fn), 'no size comparison: ' + fn);
});
