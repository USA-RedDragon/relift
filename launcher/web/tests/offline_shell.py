"""python3 -B launcher/web/tests/offline_shell.py /path/to/staged-site

Requires Chromium and Python websockets. Restart with HTTP server down and
network disabled; the second launch must draw from service worker storage.
"""
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
from urllib.request import urlopen

from websockets.sync.client import connect

WEB = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(WEB))
from serve import LauncherSite
from stage import ASSETS


class Site(LauncherSite):
    def __init__(self, *args):
        super().__init__(*args, directory=sys.argv[1])

    def log_message(self, *_):
        pass

    def send_file(self, body):
        self.server.requests.add(self.path)
        super().send_file(body)


def launch(url, profile, offline):
    with subprocess.Popen(['chromium', '--headless=new', '--no-first-run', '--disable-background-networking',
                           '--enable-unsafe-swiftshader', '--use-angle=swiftshader', '--remote-debugging-port=0',
                           '--user-data-dir=' + profile, 'about:blank'], stderr=subprocess.PIPE, text=True) as proc:
        try:
            line = next(line for line in proc.stderr if 'DevTools listening on' in line)
            host = line.split('ws://')[1].split('/')[0]
            with urlopen('http://' + host + '/json/list', timeout=5) as response:
                page = next(p for p in json.load(response) if p['type'] == 'page')
            with connect(page['webSocketDebuggerUrl']) as ws:
                def call(method, **params):
                    ws.send(json.dumps(dict(id=1, method=method, params=params)))
                    while True:
                        msg = json.loads(ws.recv(timeout=15))
                        if msg.get('method') == 'Network.requestWillBeSent':
                            assert msg['params']['request']['url'] != url + 'favicon.ico', msg
                        if msg.get('id') == 1:
                            assert 'error' not in msg, msg
                            return msg['result']

                call('Page.enable')
                call('Network.enable')
                call('Page.addScriptToEvaluateOnNewDocument', source='''
                  delete Navigator.prototype.gpu;
                  window.draws = 0;
                  const gl = WebGL2RenderingContext.prototype;
                  for (const key of ['drawArrays', 'drawElements', 'drawElementsInstanced']) {
                    const original = gl[key];
                    gl[key] = function(...args) { ++draws; return original.apply(this, args); };
                  }
                ''')
                if offline:
                    call('Network.clearBrowserCache')
                    call('Network.emulateNetworkConditions', offline=True, latency=0,
                         downloadThroughput=0, uploadThroughput=0)
                nav = call('Page.navigate', url=url)
                assert 'errorText' not in nav, nav
                result = call('Runtime.evaluate', awaitPromise=True, returnByValue=True, expression='''
                  (async () => {
                    const end = performance.now() + 8000;
                    while ((!window.draws || !(await navigator.serviceWorker.getRegistration())?.active)
                           && performance.now() < end) await new Promise(requestAnimationFrame);
                    const files = [];
                    for (const key of await caches.keys()) {
                      for (const request of await (await caches.open(key)).keys()) files.push(request.url);
                    }
                    const settings = await new Promise((resolve, reject) => {
                      const worker = new Worker('./worker.js', {type: 'module'});
                      worker.onerror = () => reject(new Error('settings worker failed to load'));
                      worker.onmessage = ({data}) => {
                        if (data.error) reject(new Error(data.error));
                        if (data.done) {
                          worker.terminate();
                          resolve(JSON.parse(new TextDecoder().decode(data.done.stdout)));
                        }
                      };
                      worker.postMessage({id: 1, op: 'cli', args: ['settings', '--json'],
                                          files: [], cwd: '', packs: window.RELIFT_PACKS});
                    });
                    return {draws, isolated: crossOriginIsolated, online: navigator.onLine,
                      settings: !!settings.properties?.emit?.properties,
                      controlled: !!navigator.serviceWorker.controller, files};
                  })()
                ''')
                assert 'exceptionDetails' not in result, result
                state = result['result']['value']
                print(state, flush=True)
                assert state['draws'] and state['isolated'] and state['settings']
                assert url + 'pkg/relift-launcher_bg.wasm' in state['files'], 'launcher Wasm not cached'
                assert url + 'preflight.js' in state['files']
                assert all(path.startswith(url) and allowed(path[len(url):]) for path in state['files'])
                if offline:
                    assert state['controlled'] and not state['online']
                call('Browser.close')
                proc.wait(timeout=10)
        finally:
            if proc.poll() is None:
                proc.terminate()


def allowed(path):
    # Only launcher resources are expected, not even a pack manifest or game.
    return (path in ('', 'sw.js', 'index.html', *ASSETS,
                     'pkg/relift-launcher.js', 'pkg/relift-launcher_bg.wasm') or
            (path.startswith('pkg/snippets/') and path.endswith('/web/bridge.js')))


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as profile:
        with ThreadingHTTPServer(('127.0.0.1', 0), Site) as server:
            server.requests = set()
            url = f'http://127.0.0.1:{server.server_port}/'
            threading.Thread(target=server.serve_forever, daemon=True).start()
            try:
                launch(url, profile, False)
                print('Requests:', sorted(server.requests), flush=True)
                assert all(allowed(path.removeprefix('/')) for path in server.requests)
            finally:
                server.shutdown()
        launch(url, profile, True)
