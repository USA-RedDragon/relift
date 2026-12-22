import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { shared, once } from '../shared.js';

test('two copies of the bridge see one state and install each listener once', () => {
  const scope = {};
  const a = shared(scope), b = shared(scope);
  assert.equal(a, b);
  let installs = 0;
  assert.equal(once('keys', () => installs++, scope), true);
  assert.equal(once('keys', () => installs++, scope), false);
  assert.equal(installs, 1);
});

test('bridge.js keeps its run, targets and listeners in the shared state', () => {
  const src = readFileSync(new URL('../bridge.js', import.meta.url), 'utf8');
  assert.ok(!/^let (currentRun|fsTargets|handledAt)\b/m.test(src), 'no module-level copy of shared state');
  const bare = src.match(/^(addEventListener)\(/gm) || [];
  assert.equal(bare.length, 0, 'every listener is installed through once()');
});
