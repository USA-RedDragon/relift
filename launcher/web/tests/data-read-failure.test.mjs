import assert from 'node:assert/strict';
import test from 'node:test';
import { loadData } from '../data.js';

test('a failed existing save read rejects instead of starting with empty data', async (t) => {
  const failed = new Error('injected read failure');
  const dir = { async *entries() { yield ['save', { kind: 'file', async getFile() { throw failed; } }]; } };
  Object.defineProperty(navigator, 'storage', { configurable: true, value: { getDirectory: async () => ({ getDirectoryHandle: async () => dir }) } });
  t.after(() => delete navigator.storage);
  await assert.rejects(loadData({ root: 'test', legacy: false }), failed);
});
