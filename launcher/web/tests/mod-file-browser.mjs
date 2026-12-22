import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const web = resolve(fileURLToPath(new URL('..', import.meta.url)));
const program = readFileSync(process.argv[2]);
const page = `<!doctype html><script type="module">
import {dataScope,loadData} from '/data.js';
window.check = async () => {
  const bytes = await (await fetch('/program.wasm')).arrayBuffer();
  const scope = await dataScope(await WebAssembly.compile(bytes), bytes);
  const saved = async () => [...await loadData(scope)].map(([name,data]) => [name, [...data]]);
  const before = await saved();
  const worker = new Worker('/run-worker.js', {type:'module'});
  try {
    const outcome = await new Promise((finish,reject) => {
      worker.onmessage = ({data}) => { if ('exit' in data || data.error || data.playBlocked) finish(data); };
      worker.onerror = event => reject(new Error(event.message));
      worker.postMessage({bytes, sab:new SharedArrayBuffer(20)});
    });
    return {before, outcome, after:await saved()};
  } finally { worker.terminate(); }
};
</script>`;
const server = createServer((req, res) => {
  let content, type = 'application/javascript';
  try {
    if (req.url === '/') { content = page; type = 'text/html'; }
    else if (req.url === '/program.wasm') { content = program; type = 'application/wasm'; }
    else {
      const path = resolve(web, '.' + req.url);
      if (!path.startsWith(web + '/')) throw new Error('invalid path');
      content = readFileSync(path);
    }
  } catch { res.writeHead(404).end(); return; }
  res.writeHead(200, {'Content-Type':type, 'Cross-Origin-Opener-Policy':'same-origin', 'Cross-Origin-Embedder-Policy':'require-corp'});
  res.end(content);
});
server.listen(0, '127.0.0.1');
await once(server, 'listening');
const url = `http://127.0.0.1:${server.address().port}/`;
const profile = mkdtempSync(join(tmpdir(), 'mod-chrome-'));
const browser = spawn(process.env.CHROMIUM || 'chromium', ['--headless', '--disable-gpu', '--disable-background-networking', '--remote-debugging-port=0', `--user-data-dir=${profile}`, 'about:blank'], {stdio:['ignore', 'ignore', 'pipe']});
const exited = once(browser, 'exit');
const watchdog = setTimeout(() => { console.error('Chromium mod-file test timed out'); browser.kill('SIGKILL'); }, 45000);
let ws;
try {
  let stderr = '';
  const gone = exited.then(([code, signal]) => { throw new Error(`Chromium exited (${code ?? signal}): ${stderr}`); });
  const endpoint = await Promise.race([gone, new Promise((ready, reject) => {
    browser.on('error', reject);
    browser.stderr.on('data', chunk => {
      stderr += chunk;
      const match = stderr.match(/DevTools listening on (ws:\/\/\S+)/);
      if (match) ready(match[1]);
    });
  })]);
  const listURL = endpoint.replace('ws:', 'http:').replace(/\/devtools\/browser\/.*/, '/json/list');
  const [tab] = (await (await fetch(listURL)).json()).filter(t => t.type === 'page');
  ws = new WebSocket(tab.webSocketDebuggerUrl);
  await Promise.race([once(ws, 'open'), gone]);
  let seq = 0;
  const pending = new Map();
  ws.onmessage = ({data}) => {
    const response = JSON.parse(data);
    const reply = pending.get(response.id);
    if (reply) { pending.delete(response.id); reply(response); }
  };
  const request = async (method, params) => {
    const id = ++seq;
    const response = await Promise.race([gone, new Promise(reply => {
      pending.set(id, reply);
      ws.send(JSON.stringify({id, method, params}));
    })]);
    if (response.error) throw new Error(JSON.stringify(response.error));
    return response.result;
  };
  await request('Page.enable');
  async function launch() {
    const loaded = new Promise(resolvePage => {
      function load({data}) {
        if (JSON.parse(data).method !== 'Page.loadEventFired') return;
        ws.removeEventListener('message', load);
        resolvePage();
      }
      ws.addEventListener('message', load);
    });
    await request('Page.navigate', {url});
    await Promise.race([loaded, gone]);
    const result = await request('Runtime.evaluate', {expression:'window.check()', awaitPromise:true, returnByValue:true});
    if (result.exceptionDetails) throw new Error(JSON.stringify(result.exceptionDetails));
    return result.result.value;
  }
  const first = await launch();
  assert.deepEqual(first.before, []);
  assert.equal(first.outcome.exit, 21, JSON.stringify(first));
  assert.equal(first.after.length, 1);
  assert.match(first.after[0][0], /^\/data\/.+\/global\/fixture\.bin$/);
  assert.deepEqual(first.after[0][1], [0, 97, 128, 255]);
  const second = await launch();
  assert.deepEqual(second.before, first.after);
  assert.equal(second.outcome.exit, 22, JSON.stringify(second));
  assert.deepEqual(second.after, first.after);
  console.log('Chromium NDS mod file: write and read on first launch, exact OPFS bytes read without rewriting on second launch');
} finally {
  if (ws?.readyState === WebSocket.OPEN) ws.send(JSON.stringify({id:0, method:'Browser.close'}));
  else browser.kill('SIGTERM');
  await exited.catch(() => {});
  ws?.close();
  clearTimeout(watchdog);
  server.close();
  rmSync(profile, {recursive:true, force:true});
}
