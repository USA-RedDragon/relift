"""Run with python3 -B; requires Chromium, wat2wasm and Python websockets."""
import json
import os
import subprocess
import tempfile
import threading
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.request import urlopen

from websockets.sync.client import connect

WEB = Path(__file__).resolve().parents[1]
MARKER = 'relift_save_v1_gb_' + 'a' * 64
WAT = r'''
(module
  (import "wasi_snapshot_preview1" "path_open" (func $open (param i32 i32 i32 i32 i32 i64 i64 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_read" (func $read (param i32 i32 i32 i32) (result i32)))
  (import "wasi_snapshot_preview1" "fd_write" (func $write (param i32 i32 i32 i32) (result i32)))
  (memory (export "memory") 1)
  (data (i32.const 100) "inoutsave\2a")
  (data (i32.const 120) "V\00\00\00\07\00\00\00\01\00\01\00\ff\00\00")
  (func $marker)
  EXPORT
  (func (export "_start")
    (drop (call $open (i32.const 3) (i32.const 0) (i32.const 100) (i32.const 2) (i32.const 0)
        (i64.const 0) (i64.const 0) (i32.const 0) (i32.const 0)))
    (drop (call $open (i32.const 3) (i32.const 0) (i32.const 102) (i32.const 3) (i32.const 0)
        (i64.const 0) (i64.const 0) (i32.const 0) (i32.const 4)))
    (i32.store (i32.const 12) (i32.const 120))
    (i32.store (i32.const 16) (i32.const 15))
    (drop (call $write (i32.load (i32.const 4)) (i32.const 12) (i32.const 1) (i32.const 20)))
    (i32.store (i32.const 12) (i32.const 256))
    (i32.store (i32.const 16) (i32.const 12))
    (loop $frames
      (drop (call $read (i32.load (i32.const 0)) (i32.const 12) (i32.const 1) (i32.const 20)))
      (br_if $frames (i32.load (i32.const 20))))
    (drop (call $open (i32.const 5) (i32.const 0) (i32.const 105) (i32.const 4) (i32.const 9)
        (i64.const 0) (i64.const 0) (i32.const 0) (i32.const 4)))
    (i32.store (i32.const 12) (i32.const 109))
    (i32.store (i32.const 16) (i32.const 1))
    (drop (call $write (i32.load (i32.const 4)) (i32.const 12) (i32.const 1) (i32.const 20)))))
'''
HTML = '''<!doctype html><script>
const runs = new Map();
const gateChannel = new BroadcastChannel('relift-test-save-gate');
gateChannel.onmessage = ({data}) => {
  if (data === 'draining') runs.get('holder').messages.push({draining: true});
  if (data === 'retry') runs.get('retry-gba').messages.push({retry: true});
};
window.launch = async (id, program, gate = false) => {
  const bytes = await (await fetch('/' + program + '.wasm')).arrayBuffer();
  const sab = new SharedArrayBuffer(16);
  const worker = new Worker(gate === 'fail-read' ? '/fail-read-worker.js' : gate === 'fail-commit' ? '/fail-commit-worker.js' : gate ? '/hold-worker.js' : '/run-worker.js', {type: 'module'});
  const run = {ctl: new Int32Array(sab), worker, messages: []};
  runs.set(id, run);
  worker.onmessage = ({data}) => run.messages.push(data);
  worker.onerror = e => run.messages.push({workerError: e.message});
  worker.postMessage({bytes, sab});
  return await receive(id);
};
window.receive = async id => {
  const run = runs.get(id), end = performance.now() + 5000;
  while (!run.messages.length && performance.now() < end)
    await new Promise(resolve => setTimeout(resolve, 10));
  if (!run.messages.length) throw Error('No worker reply for ' + id);
  const message = run.messages.shift();
  if (id === 'retry-gba' && 'exit' in message) return ['exit', message.exit];
  return Object.keys(message);
};
window.stop = id => {
  const {ctl} = runs.get(id);
  Atomics.store(ctl, 2, 1);
  Atomics.add(ctl, 0, 1);
  Atomics.notify(ctl, 0);
  return receive(id);
};
window.release = () => gateChannel.postMessage('release');
window.gbaData = async value => {
  const bytes = await (await fetch('/retry.wasm')).arrayBuffer();
  const {dataScope, saveData, loadData} = await import('/data.js');
  const scope = await dataScope(await WebAssembly.compile(bytes), bytes);
  if (value !== undefined) await saveData('/data/cart.sav', Uint8Array.of(value), scope);
  return [...new Map(await loadData(scope)).get('/data/cart.sav')];
};
window.saved = async root => {
  const base = await navigator.storage.getDirectory();
  const dir = await base.getDirectoryHandle(root);
  const file = await (await dir.getFileHandle('save')).getFile();
  return [...new Uint8Array(await file.arrayBuffer())];
};
</script>'''
FAIL_READ_WORKER = '''
import '/run-worker.js';
FileSystemFileHandle.prototype.getFile = async function() {
  throw new Error('injected OPFS read failure');
};
'''

FAIL_COMMIT_WORKER = '''
import '/run-worker.js';
const OriginalWorker = Worker;
globalThis.Worker = class extends OriginalWorker {
  constructor(url, options) { super('/failing-save-worker.js', options); }
};
'''
FAILING_SAVE_WORKER = '''
import '/save-worker.js';
const channel = new BroadcastChannel('relift-test-save-gate');
let release;
const gate = new Promise(resolve => { release = resolve; });
channel.onmessage = ({data}) => { if (data === 'release') release(); };
const create = FileSystemFileHandle.prototype.createWritable;
let attempts = 0;
FileSystemFileHandle.prototype.createWritable = async function(...args) {
  const stream = await create.apply(this, args);
  if (this.name === 'cart.sav') {
    const close = stream.close.bind(stream);
    stream.close = async () => {
      if (++attempts === 1) throw new Error('injected OPFS close failure');
      channel.postMessage('retry');
      await gate;
      return close();
    };
  }
  return stream;
};
'''

HOLD_WORKER = '''
import '/run-worker.js';
const OriginalWorker = Worker;
globalThis.Worker = class extends OriginalWorker {
  constructor(url, options) { super('/gated-save-worker.js', options); }
};
'''
GATED_SAVE_WORKER = '''
import '/save-worker.js';
const channel = new BroadcastChannel('relift-test-save-gate');
let release;
const gate = new Promise(resolve => { release = resolve; });
channel.onmessage = ({data}) => { if (data === 'release') release(); };
const close = FileSystemWritableFileStream.prototype.close;
FileSystemWritableFileStream.prototype.close = async function() {
  channel.postMessage('draining');
  await gate;
  return close.call(this);
};
'''


class Site(SimpleHTTPRequestHandler):
    def __init__(self, *args):
        super().__init__(*args, directory=WEB)

    def log_message(self, *_):
        pass

    def end_headers(self):
        self.send_header('Cross-Origin-Opener-Policy', 'same-origin')
        self.send_header('Cross-Origin-Embedder-Policy', 'require-corp')
        super().end_headers()

    def do_GET(self):
        if self.path not in self.server.fixtures:
            return super().do_GET()
        mime, content = self.server.fixtures[self.path]
        self.send_response(200)
        self.send_header('Content-Type', mime)
        self.send_header('Content-Length', str(len(content)))
        self.end_headers()
        self.wfile.write(content)


def cdp(ws, method, **params):
    ws.send(json.dumps(dict(id=1, method=method, params=params)))
    while True:
        reply = json.loads(ws.recv(timeout=12))
        if reply.get('id') == 1:
            assert 'error' not in reply, (method, reply)
            return reply['result']


def evaluate(ws, script):
    reply = cdp(ws, 'Runtime.evaluate', expression=script,
                awaitPromise=True, returnByValue=True)
    assert 'exceptionDetails' not in reply, (script, reply)
    return reply['result'].get('value')


def expect(ws, script, value):
    actual = evaluate(ws, script)
    assert actual == value, (script, 'expected', value, 'got', actual)


def cases(first, second):
    expect(first, "launch('holder', 'a', true)", ['video', 'w', 'h'])
    expect(second, "launch('same', 'a')", ['playBlocked'])
    expect(second, "launch('independent', 'b')", ['video', 'w', 'h'])
    expect(second, "stop('independent')", ['exit'])
    expect(first, "stop('holder')", ['draining'])
    expect(second, "launch('while-draining', 'a')", ['playBlocked'])
    evaluate(first, "release('holder')")
    expect(first, "receive('holder')", ['exit'])
    expect(second, f"saved('{MARKER}')", [42])
    expect(second, "launch('bad-read', 'a', 'fail-read')", ['error'])
    expect(second, f"saved('{MARKER}')", [42])
    print('injected OPFS read failure blocks guest and preserves existing bytes')
    expect(second, "launch('retry', 'a')", ['video', 'w', 'h'])
    expect(second, "stop('retry')", ['exit'])
    print('same cartridge denied through OPFS commit; independent cartridge playable; retry succeeds')
    expect(first, "launch('legacy', 'legacyA')", ['video', 'w', 'h'])
    expect(second, "launch('legacy-conflict', 'legacyB')", ['playBlocked'])
    expect(second, "launch('marked', 'a')", ['video', 'w', 'h'])
    expect(second, "stop('marked')", ['exit'])
    expect(first, "stop('legacy')", ['exit'])
    expect(second, "launch('legacy-retry', 'legacyB')", ['video', 'w', 'h'])
    expect(second, "stop('legacy-retry')", ['exit'])
    print('different legacy binaries serialize shared settings; marked cartridge remains independent')
    if os.environ.get('GBA_RETRY_WASM'):
        expect(first, 'gbaData(1)', [1])
        expect(first, "launch('retry-gba', 'retry', 'fail-commit')", ['retry'])
        expect(first, 'gbaData()', [1])
        evaluate(first, 'release()')
        expect(first, "receive('retry-gba')", ['exit', 0])
        expect(first, '(async()=>{const b=await gbaData();return [b.length,b[0]]})()', [32768, 90])
        cdp(first, 'Page.reload')
        expect(first, "new Promise(r=>{if(window.gbaData)r(true);else addEventListener('load',()=>r(true),{once:true})})", True)
        expect(first, '(async()=>{const b=await gbaData();return [b.length,b[0]]})()', [32768, 90])
        print('GBA save: failed close preserves old bytes; dirty retry succeeds and survives page reload')


def main():
    with tempfile.TemporaryDirectory() as tmp, ThreadingHTTPServer(('127.0.0.1', 0), Site) as site:
        site.fixtures = {
            '/': ('text/html', HTML.encode()),
            '/hold-worker.js': ('text/javascript', HOLD_WORKER.encode()),
            '/gated-save-worker.js': ('text/javascript', GATED_SAVE_WORKER.encode()),
            '/fail-read-worker.js': ('text/javascript', FAIL_READ_WORKER.encode()),
            '/fail-commit-worker.js': ('text/javascript', FAIL_COMMIT_WORKER.encode()),
            '/failing-save-worker.js': ('text/javascript', FAILING_SAVE_WORKER.encode()),
        }
        if os.environ.get('GBA_RETRY_WASM'):
            site.fixtures['/retry.wasm'] = ('application/wasm', Path(os.environ['GBA_RETRY_WASM']).read_bytes())
        for name, marker in [('a', MARKER), ('b', MARKER.replace('a' * 64, 'b' * 64)),
                             ('legacyA', ''), ('legacyB', 'other_export')]:
            path = Path(tmp) / (name + '.wasm')
            export = f'(export "{marker}" (func $marker))' if marker else ''
            subprocess.run(['wat2wasm', '-', '-o', path], check=True,
                           input=WAT.replace('EXPORT', export).encode())
            site.fixtures['/' + path.name] = ('application/wasm', path.read_bytes())
        with open(os.devnull, 'w') as log:
            threading.Thread(target=site.serve_forever, daemon=True).start()
            url = f'http://127.0.0.1:{site.server_port}/'
            proc = subprocess.Popen(['chromium', '--headless=new', '--no-first-run',
                                     '--disable-background-networking', '--disable-gpu',
                                     '--remote-debugging-port=0', '--user-data-dir=' + tmp,
                                     *(['--no-sandbox'] if os.geteuid() == 0 else []),
                                     'about:blank'], stderr=subprocess.PIPE, stdout=log, text=True)
            try:
                startup = []
                for line in proc.stderr:
                    startup.append(line)
                    if 'DevTools listening on' in line:
                        break
                else:
                    raise AssertionError('Chromium did not start:\n' + ''.join(startup))
                debugger = line.split('ws://', 1)[1].split('/')[0]
                with urlopen('http://' + debugger + '/json/version', timeout=5) as response:
                    browser = json.load(response)['webSocketDebuggerUrl']
                with connect(browser) as ws:
                    cdp(ws, 'Target.createTarget', url='about:blank')
                with urlopen('http://' + debugger + '/json/list', timeout=5) as response:
                    pages = [p for p in json.load(response) if p['type'] == 'page']
                assert len(pages) == 2, pages
                with connect(pages[0]['webSocketDebuggerUrl']) as a, connect(pages[1]['webSocketDebuggerUrl']) as b:
                    for tab in (a, b):
                        cdp(tab, 'Page.enable')
                        params = cdp(tab, 'Page.navigate', url=url)
                        assert 'errorText' not in params, params
                        expect(tab, '''(async () => {
                          const end = performance.now() + 5000;
                          while (typeof launch !== 'function' && performance.now() < end)
                            await new Promise(resolve => setTimeout(resolve, 10));
                          return crossOriginIsolated && typeof launch === 'function';
                        })()''', True)
                    cases(a, b)
                    cdp(a, 'Browser.close')
                proc.wait(timeout=10)
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    proc.wait(timeout=10)
                site.shutdown()


if __name__ == '__main__':
    main()
