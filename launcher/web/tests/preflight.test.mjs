import assert from 'node:assert/strict';
import { test } from 'node:test';
import { createServer } from 'node:http';

test('Settings and Resources leave all pack requests to Build', async (t) => {
  const requests = [];
  const server = createServer((req, res) => {
    requests.push(req.url);
    res.writeHead(404).end();
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(() => server.close());
  const base = `http://127.0.0.1:${server.address().port}/packs`;
  const packs = { relift: `${base}/relift.wasm`, toolchain: `${base}/toolchain`, runtime: `${base}/runtime` };
  globalThis.onmessage = undefined;
  const replies = [];
  globalThis.postMessage = message => replies.push(message);
  t.after(() => { delete globalThis.onmessage; delete globalThis.postMessage; });
  await import('../worker.js');
  async function ask(args, files = [], cwd = '') {
    const id = replies.length + 1;
    await onmessage({ data: { id, op: 'cli', args, cwd, files, packs } });
    assert.deepEqual(requests, []);
    const { done, error } = replies.at(-1);
    assert.equal(error, undefined);
    assert.equal(done.code, 0);
    assert.deepEqual(done.written, []);
    assert.equal(done.stderr.length, 0);
    return JSON.parse(new TextDecoder().decode(done.stdout));
  }
  const schema = await ask(['settings', '--json']);
  assert.ok(schema.properties.emit.properties);
  assert.ok(schema['x-relift-build-types']);
  assert.ok(schema['x-relift-targets'].some(t => t.id === 'host'));
  const probe = source => ['settings', '--resources', 'host', '--source', source];
  const project = await ask(probe('input/project-1'), [['input/project-1/relift.toml', new Uint8Array()]], 'input/project-1');
  assert.equal(project.work, null);
  assert.ok(project.job_bytes > 0 && project.cpus > 0);
  const cart = await ask(probe('input/game.gb'), [['input/game.gb', new Uint8Array(32768)]], 'library/game');
  assert.deepEqual(cart.work, ['image', 32768]);
  const web = await ask(['settings', '--resources', 'wasm32-wasip1', '--source', 'input/project'],
    [['input/project/rom.nds', new Uint8Array(4096)]], 'input/project');
  assert.deepEqual(web.work, ['image', 4096]);
  assert.deepEqual(web.logs, ['/cache/projects/project/build/wasm32-wasip1/.ninja_log']);
  await onmessage({ data: { op: 'build', id: 5, sab: new SharedArrayBuffer(16), packs } });
  assert.deepEqual(requests, ['/packs/toolchain/manifest.json']);
});
