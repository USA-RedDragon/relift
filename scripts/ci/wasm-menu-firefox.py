"""The shared menu in headless Firefox (WebDriver BiDi, no window): F1 opens it over the running game, the keyboard
navigates it, a changed setting reaches OPFS and survives a reload. Same checks as wasm-menu-browser.mjs.

Usage: wasm-menu-firefox.py PROGRAM.wasm FONT_DIR OUTDIR
"""
import asyncio
import base64
import json
import os
import socket
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

import websockets

program, assets, out = (Path(a).resolve() for a in sys.argv[1:4])
out.mkdir(parents=True, exist_ok=True)
page_dir = Path(__file__).resolve().parents[2] / 'runtime/host/wasm'
TYPES = {'.html': 'text/html', '.js': 'text/javascript', '.ttf': 'font/ttf', '.wasm': 'application/wasm'}


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        path = self.path.split('?')[0]
        if path == '/__program.wasm':
            file = program
        elif path.startswith('/assets/'):
            file = assets / path[len('/assets/'):]
        else:
            file = page_dir / ('index.html' if path == '/' else path.lstrip('/'))
        if not file.is_file():
            self.send_response(404)
            self.end_headers()
            return
        body = file.read_bytes()
        self.send_response(200)
        self.send_header('content-type', TYPES.get(file.suffix, 'text/html'))
        self.send_header('cross-origin-opener-policy', 'same-origin')
        self.send_header('cross-origin-embedder-policy', 'require-corp')
        self.send_header('cross-origin-resource-policy', 'same-origin')
        self.send_header('content-length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *a):
        pass


server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
url = 'http://127.0.0.1:%d/' % server.server_address[1]
profile = tempfile.mkdtemp(prefix='relift-ff-')
with open(os.path.join(profile, 'user.js'), 'w') as f:
    f.write('user_pref("browser.shell.checkDefaultBrowser", false);\n')
s = socket.socket(); s.bind(('127.0.0.1', 0)); port = s.getsockname()[1]; s.close()
env = {k: v for k, v in os.environ.items() if k not in ('WAYLAND_DISPLAY', 'DISPLAY')}
env['MOZ_HEADLESS'] = '1'
ff = subprocess.Popen(['firefox', '--headless', '--no-remote', '--profile', profile, '--remote-debugging-port', str(port),
                       '--width', '1400', '--height', '1400', 'about:blank'],
                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=env)

KEYS = {'F1': '\ue031', 'Enter': '\ue006', 'ArrowDown': '\ue015', 'ArrowUp': '\ue013', 'ArrowRight': '\ue014', 'Escape': '\ue00c'}


async def main():
    for _ in range(300):
        try:
            ws = await websockets.connect('ws://127.0.0.1:%d/session' % port, max_size=None)
            break
        except OSError:
            await asyncio.sleep(0.1)
    ident = 0

    async def call(method, **params):
        nonlocal ident
        ident += 1
        mine = ident
        await ws.send(json.dumps({'id': mine, 'method': method, 'params': params}))
        while True:
            msg = json.loads(await ws.recv())
            if msg.get('id') == mine:
                if msg.get('type') == 'error':
                    raise RuntimeError('%s: %s' % (method, msg.get('message')))
                return msg['result']

    await call('session.new', capabilities={})
    ctx = (await call('browsingContext.getTree'))['contexts'][0]['context']

    async def js(expr):
        r = await call('script.evaluate', expression=expr, target={'context': ctx}, awaitPromise=True, resultOwnership='none')
        if r.get('type') == 'exception':
            raise RuntimeError(json.dumps(r['exceptionDetails'])[:400])
        v = r['result']
        return v.get('value', v.get('type'))

    async def until(cond, what):
        for _ in range(1000):
            if await js('!!(%s)' % cond):
                return
            await asyncio.sleep(0.02)
        raise AssertionError('timeout: ' + what)

    async def key(code):
        await call('input.performActions', context=ctx, actions=[{'type': 'key', 'id': 'k', 'actions': [
            {'type': 'keyDown', 'value': KEYS[code]}, {'type': 'keyUp', 'value': KEYS[code]}]}])
        await asyncio.sleep(0.25)

    async def shot(name):
        r = json.loads(await js("JSON.stringify(document.querySelector('#stage').getBoundingClientRect())"))
        data = await call('browsingContext.captureScreenshot', context=ctx, origin='document',
                          clip={'type': 'box', 'x': r['x'], 'y': r['y'] + await js('scrollY'), 'width': r['width'], 'height': r['height']})
        (out / (name + '.png')).write_bytes(base64.b64decode(data['data']))

    async def load():
        await call('browsingContext.navigate', context=ctx, url=url, wait='complete')
        await js("""(async () => { const b = await (await fetch('/__program.wasm')).arrayBuffer();
            const dt = new DataTransfer(); dt.items.add(new File([b], 'program.wasm'));
            const p = document.querySelector('#file'); p.files = dt.files; p.onchange(); })()""")
        await until('window.relift && relift.frames > 3', 'game frames')

    await call('browsingContext.setViewport', context=ctx, viewport={'width': 1400, 'height': 1400}, devicePixelRatio=1)
    await load()
    await asyncio.sleep(0.4)
    assert not await js('menuOpen')
    await key('F1')
    await until('menuOpen', 'the pause sheet')
    await asyncio.sleep(0.3)
    await shot('firefox-pause')
    f0 = await js('relift.frames')
    await asyncio.sleep(0.5)
    assert await js('relift.frames') <= f0 + 1, 'the game is paused behind the menu'
    await key('Enter')
    await asyncio.sleep(0.3)
    await shot('firefox-settings')
    await key('ArrowDown'); await key('ArrowDown'); await key('ArrowRight')
    await key('Enter'); await key('ArrowDown'); await key('Enter')
    await asyncio.sleep(0.4)
    await shot('firefox-chosen')
    await js('relift.saved')
    stored = json.loads(await js("navigator.storage.getDirectory().then(async r => JSON.stringify([...await ReliftMenu.load(r)].map(([k, v]) => [k, new TextDecoder().decode(v)])))"))
    print('stored:', json.dumps(stored)[:300])
    assert any(k.endswith('settings.json') and len(v) > 2 for k, v in stored), 'a settings.json was written to OPFS'
    await load()
    again = json.loads(await js("navigator.storage.getDirectory().then(async r => JSON.stringify([...await ReliftMenu.load(r)].map(([k]) => k)))"))
    assert sorted(again) == sorted(k for k, _ in stored)
    for _ in range(6):
        if not await js('menuOpen'):
            break
        await key('Escape')
    print('Firefox: F1 opens the menu over the game, the game pauses, a setting persists in OPFS across a reload')


try:
    asyncio.run(main())
finally:
    ff.terminate()
    try:
        ff.wait(timeout=10)
    except subprocess.TimeoutExpired:
        ff.kill()
    server.shutdown()
