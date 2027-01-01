#!/usr/bin/env python3
"""Real launcher + GB worker; only the build result uses a prebuilt fixture.

Run on Linux with Python websockets and Pillow, no display server needed:
  python launcher/web/tests/run_repaint.py chromium PKG FIXTURE OUT CLI
Use `firefox` to measure the same path with headless EGL. PKG is wasm-bindgen's
web package, FIXTURE contains pad.gb and its prebuilt pad.wasm (the same fixture
picture.py checks), and CLI is the relift CLI Wasm used to query build settings.
Set TMPDIR to a short private path for the browser profile and Unix sockets.
"""

import argparse
import asyncio
import base64
from contextlib import contextmanager
import hashlib
import http.server
import json
import os
from pathlib import Path
import re
import tempfile
import threading

import websockets

from picture import check as check_pixels

WEB = Path(__file__).resolve().parents[1]
FIXTURE_HASHES = {
    'pad.gb': '30498a132b2818377e505b406c8baaf6622f997b52d4892d2815f15b811bd361',
    'pad.wasm': '4c773b7555cfdb768d95ba00f800704d09ed5ad22584c6f328c2ca74d75e5f12',
}

PRELOAD = r"""
(() => {
  delete Navigator.prototype.gpu;
  const p = window.probe = { draws: 0, uploads: 0, gaps: [], last: 0, stall: null, errors: [] };
  addEventListener('error', e => { if (e.message) p.errors.push(e.message); });
  addEventListener('unhandledrejection', e => p.errors.push(String(e.reason)));
  if (window.scheduler) {
    const postTask = scheduler.postTask;
    scheduler.postTask = function(callback, ...options) {
      const stall = p.stall;
      if (!stall) return postTask.call(this, callback, ...options);
      return postTask.call(this, (...args) => {
        ++stall.tasks;
        return callback(...args);
      }, ...options);
    };
  }
  const gl = WebGL2RenderingContext.prototype;
  for (const name of ['drawArrays', 'drawElements', 'drawArraysInstanced', 'drawElementsInstanced', 'drawRangeElements']) {
    const original = gl[name];
    gl[name] = function(...args) {
      ++p.draws;
      return original.apply(this, args);
    };
  }
  const upload = gl.texSubImage2D;
  gl.texSubImage2D = function(...args) {
    if (args[4] === 160 && args[5] === 144) {
      ++p.uploads;
      const now = performance.now();
      if (p.last) p.gaps.push(now - p.last);
      p.last = now;
    }
    return upload.apply(this, args);
  };
  const choose = HTMLInputElement.prototype.click;
  HTMLInputElement.prototype.click = function() {
    if (this.type !== 'file' || !p.rom) return choose.call(this);
    const dt = new DataTransfer();
    dt.items.add(new File([p.rom], 'pad.gb'));
    this.files = dt.files;
    queueMicrotask(() => this.dispatchEvent(new Event('change')));
  };
  p.seed = async () => {
    const bytes = async name => new Uint8Array(await (await fetch('/fixture/' + name)).arrayBuffer());
    const [rom, program] = await Promise.all([bytes('pad.gb'), bytes('pad.wasm')]);
    p.rom = rom;
    const send = Worker.prototype.postMessage;
    const sameRom = bytes => bytes.length === rom.length && rom.every((b, i) => b === bytes[i]);
    Worker.prototype.postMessage = function(message, ...args) {
      if (message.op !== 'build') return send.call(this, message, ...args);
      if (message.rom.name !== 'pad.gb' || !sameRom(message.rom.bytes)) throw Error('unexpected build input');
      p.built = true;
      queueMicrotask(() => this.dispatchEvent(new MessageEvent('message', {
        data: { id: message.id, done: { program } }
      })));
    };
    return true;
  };
  p.freeze = async () => {
    const { run } = window.RELIFT_BRIDGE;
    if (!run || !window.RELIFT_RUNNING) throw Error('guest not running');
    const original = run.worker.onmessage;
    const stall = p.stall = { tasks: 0, suppressed: 0 };
    run.worker.onmessage = function(e) {
      if (e.data.video) {
        if (!p.allowOne) { ++stall.suppressed; return; }
        p.allowOne = false;
      }
      return original.call(this, e);
    };
    p.thaw = () => { run.worker.onmessage = original; };
    run.frame = undefined;
    // Exclude transition, queued redraw, and egui settling from the quiet window.
    await new Promise(resolve => setTimeout(resolve, 250));
    stall.tasks = stall.suppressed = 0;
    const draws = p.draws, uploads = p.uploads;
    const start = performance.now();
    await new Promise(resolve => setTimeout(resolve, 1500));
    p.stall = null;
    return JSON.stringify({ ...stall, elapsed_ms: performance.now() - start,
      draws: p.draws - draws, uploads: p.uploads - uploads, running: window.RELIFT_RUNNING });
  };
})();
"""


@contextmanager
def serve(pkg, fixture, cli):
    class Handler(http.server.SimpleHTTPRequestHandler):
        def __init__(self, *args):
            super().__init__(*args, directory=WEB)

        def translate_path(self, url):
            local = Path(super().translate_path(url))
            if local == WEB / "packs/relift.wasm":
                return str(cli)
            for name, root in [('pkg', pkg), ('fixture', fixture)]:
                if local.is_relative_to(WEB / name):
                    return str(root / local.relative_to(WEB / name))
            if local.is_relative_to(WEB / 'assets/fonts'):
                return str(WEB.parents[1] / local.relative_to(WEB))
            return str(local)

        def end_headers(self):
            self.send_header('Cross-Origin-Opener-Policy', 'same-origin')
            self.send_header('Cross-Origin-Embedder-Policy', 'require-corp')
            super().end_headers()

        def log_message(self, *_):
            pass

    with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield f'http://127.0.0.1:{server.server_port}/?runtest'
        finally:
            server.shutdown()
            thread.join()


class Browser:
    def __init__(self, ws):
        self.ws = ws
        self.seq = 0

    async def call(self, method, **params):
        self.seq += 1
        await self.ws.send(json.dumps(dict(id=self.seq, method=method, params=params)))
        while True:
            msg = json.loads(await self.ws.recv())
            if msg.get('id') == self.seq:
                assert 'error' not in msg, (method, msg)
                return msg.get('result', {})


class Chromium(Browser):
    async def setup(self, url):
        await self.call('Page.enable')
        await self.resize(1280, 800)
        await self.call('Emulation.setEmulatedMedia', features=[{'name': 'prefers-color-scheme', 'value': 'light'}])
        await self.call('Page.addScriptToEvaluateOnNewDocument', source=self.preload)
        await self.call('Performance.enable', timeDomain='threadTicks')
        await self.call('Page.navigate', url=url)

    async def evaluate(self, expression):
        r = await self.call('Runtime.evaluate', expression=expression, awaitPromise=True, returnByValue=True)
        assert 'exceptionDetails' not in r, r
        return r['result'].get('value')

    async def click(self, x, y):
        for kind in ('mouseMoved', 'mousePressed', 'mouseReleased'):
            await self.call('Input.dispatchMouseEvent', type=kind, x=x, y=y, button='left',
                            buttons=int(kind == 'mousePressed'), clickCount=1)

    async def resize(self, width, height):
        await self.call('Emulation.setDeviceMetricsOverride', width=width, height=height,
                        deviceScaleFactor=1, mobile=False)

    async def button_a(self, down):
        await self.call('Input.dispatchKeyEvent', type='keyDown' if down else 'keyUp',
                        key='x', code='KeyX', windowsVirtualKeyCode=88)

    async def shot(self):
        return (await self.call('Page.captureScreenshot', format='png'))['data']

    async def cpu_seconds(self):
        values = (await self.call('Performance.getMetrics'))['metrics']
        return next(v['value'] for v in values if v['name'] == 'ThreadTime')


class Firefox(Browser):
    async def setup(self, url):
        await self.call('session.new', capabilities={})
        self.ctx = (await self.call('browsingContext.getTree'))['contexts'][0]['context']
        await self.resize(1280, 800)
        await self.call('script.addPreloadScript', functionDeclaration='() => {' + self.preload + '}')
        await self.call('browsingContext.navigate', context=self.ctx, url=url, wait='complete')
        await self.call('browsingContext.activate', context=self.ctx)

    async def evaluate(self, expression):
        r = await self.call('script.evaluate', expression=expression, target={'context': self.ctx}, awaitPromise=True)
        assert r['type'] == 'success', r
        return r['result'].get('value')

    async def click(self, x, y):
        await self.call('input.performActions', context=self.ctx, actions=[{
            'type': 'pointer', 'id': 'm', 'parameters': {'pointerType': 'mouse'}, 'actions': [
                {'type': 'pointerMove', 'x': x, 'y': y}, {'type': 'pointerDown', 'button': 0},
                {'type': 'pointerUp', 'button': 0},
            ],
        }])

    async def resize(self, width, height):
        await self.call('browsingContext.setViewport', context=self.ctx,
                        viewport={'width': width, 'height': height}, devicePixelRatio=1)

    async def button_a(self, down):
        await self.call('input.performActions', context=self.ctx, actions=[{
            'type': 'key', 'id': 'keyboard',
            'actions': [{'type': 'keyDown' if down else 'keyUp', 'value': 'z'}],
        }])

    async def shot(self):
        return (await self.call('browsingContext.captureScreenshot', context=self.ctx, origin='viewport'))['data']

    async def cpu_seconds(self):
        # /proc/<pid>/stat aggregates the process, but /proc/<pid>/task/<pid>/stat
        # is the main thread only, excluding game workers and graphics threads.
        pending, seen, processes = [self.pid], set(), {}
        while pending:
            pid = pending.pop()
            if pid in seen:
                continue
            seen.add(pid)
            proc = Path(f'/proc/{pid}')
            try:
                processes[proc] = (proc / 'comm').read_text().strip()
            except (FileNotFoundError, ProcessLookupError):
                continue
            # Firefox spawns content processes from a non-main thread.
            for children in proc.glob('task/*/children'):
                try:
                    pending.extend(map(int, children.read_text().split()))
                except (FileNotFoundError, ProcessLookupError):
                    continue
        content = [p for p, role in processes.items() if role == 'Isolated Web Co']
        if not content:
            content = [p for p, role in processes.items() if role == 'Web Content']
        assert len(content) == 1, f'cannot uniquely identify renderer: {processes}'
        proc = content[0]
        if hasattr(self, 'renderer'):
            assert proc == self.renderer, 'renderer changed during measurement'
        self.renderer = proc
        stat = (proc / 'task' / proc.name / 'stat').read_text().rsplit(') ', 1)[1].split()
        return (int(stat[11]) + int(stat[12])) / os.sysconf('SC_CLK_TCK')


async def timer(browser, ms):
    await browser.evaluate(f'new Promise(resolve => setTimeout(() => resolve(true), {ms}))')


async def verify(browser, url, out):
    await browser.setup(url)
    ev = browser.evaluate
    # Wait on actual post-start drawing (chromium's navigate returns before JS runs).
    async def ready():
        while not await ev('window.probe?.draws > 0'):
            await timer(browser, 100)
    await asyncio.wait_for(ready(), 15)
    assert await ev('crossOriginIsolated && probe.seed()')
    for x, y, ms in [(1215, 33, 600), (529, 289, 600), (1206, 763, 2600),
                     (1206, 763, 2600), (1206, 763, 1000), (1206, 763, 3000),
                     (355, 260, 600), (1206, 763, 1800)]:
        await browser.click(x, y)
        await timer(browser, ms)
    state = json.loads(await ev('JSON.stringify({ built: probe.built, running: window.RELIFT_RUNNING, errors: probe.errors, uploads: probe.uploads })'))
    if not (state.get('built') and state.get('running') and state['uploads'] > 10 and not state['errors']):
        (out / 'setup-failure.png').write_bytes(base64.b64decode(await browser.shot()))
        raise AssertionError(state)

    screenshot = out / 'flow.png'
    screenshot.write_bytes(base64.b64decode(await browser.shot()))
    assert check_pixels(screenshot) == 0, 'incorrect game pixels during delivery'

    begin = await browser.cpu_seconds()
    flow = json.loads(await ev('''(async () => {
      const start = performance.now(), uploads = probe.uploads, draws = probe.draws;
      probe.gaps = []; probe.last = 0;
      await new Promise(resolve => setTimeout(resolve, 6000));
      return JSON.stringify({ elapsed_ms: performance.now() - start, uploads: probe.uploads - uploads,
        draws: probe.draws - draws, max_gap_ms: Math.max(0, ...probe.gaps) });
    })()'''))
    flow['cpu_seconds'] = await browser.cpu_seconds() - begin
    flow['uploads_per_second'] = 1000 * flow['uploads'] / flow['elapsed_ms']
    flow['cpu_ms_per_upload'] = 1000 * flow['cpu_seconds'] / flow['uploads']
    idle = json.loads(await ev('probe.freeze()'))
    extra = {}
    # The dedicated checks below exercise waking the quiet view; don't obscure
    # a scheduler/draw regression with secondary failures on the RED binary.
    if not idle['draws'] and idle['tasks'] <= 4:
        paused_at = await ev('probe.uploads')
        draws = await ev('probe.draws')
        await ev('probe.allowOne = true')
        await timer(browser, 250)
        extra['single_uploads'] = await ev('probe.uploads') - paused_at
        extra['single_frame_draws'] = await ev('probe.draws') - draws
        assert extra['single_uploads'] == 1 and extra['single_frame_draws'] > 0, extra
        draws = await ev('probe.draws')
        await timer(browser, 200)
        assert await ev('probe.draws') == draws, 'single frame did not settle'

        await browser.resize(1280, 760)
        await timer(browser, 250)
        extra['resized_draws'] = await ev('probe.draws') - draws
        assert extra['resized_draws'] > 0 and await ev('document.querySelector("canvas").height') == 760, extra
        await browser.resize(1280, 800)
        await timer(browser, 250)
        frozen = out / 'frozen.png'
        frozen.write_bytes(base64.b64decode(await browser.shot()))
        assert check_pixels(frozen) == 0, 'resize did not retain the exact last game frame'

        await browser.button_a(True)
        try:
            await timer(browser, 100)
            assert await ev('RELIFT_BRIDGE.run.menuKeys.has("KeyX")'), 'game lost button press while stalled'
        finally:
            await browser.button_a(False)
        await timer(browser, 100)
        assert await ev('!RELIFT_BRIDGE.run.menuKeys.has("KeyX")'), 'game lost button release while stalled'
        extra['input_while_stalled'] = True
        assert await ev('probe.uploads') - paused_at == 1, 'video unintentionally resumed during resize/input'
    await ev('probe.thaw(); probe.gaps = []; probe.last = 0; true')
    resumed_at = await ev('probe.uploads')
    await timer(browser, 750)
    resumed = await ev('probe.uploads') - resumed_at
    assert await ev('probe.errors.length === 0'), await ev('JSON.stringify(probe.errors)')
    report = dict(flow=flow, idle=idle, resumed_uploads=resumed, wakeups=extra)
    (out / 'result.json').write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report), flush=True)
    assert 50 <= flow['uploads_per_second'] <= 65 and flow['max_gap_ms'] < 200, flow
    assert idle['running'] and idle['elapsed_ms'] >= 1500 and idle['suppressed'] > 30 and idle['uploads'] == 0, idle
    assert resumed >= 30, f'delivery did not recover: {resumed}'
    problems = []
    if isinstance(browser, Chromium) and idle['tasks'] > 4:
        problems.append(f"busy scheduler: {idle['tasks']} postTask callbacks in a clean stalled RunView (limit 4)")
    if idle['draws']:
        problems.append(f"{idle['draws']} WebGL draws in a clean stalled RunView (expected 0)")
    assert not problems, '\n'.join(problems)


async def launch(engine, url, root, out, *, preload=PRELOAD, check=verify, timeout=50, optimizing_jit=False):
    profile = root / 'profile'
    profile.mkdir()
    env = dict(os.environ, HOME=str(root), TMPDIR=str(root), TMP=str(root), TEMP=str(root),
               XDG_RUNTIME_DIR=str(root), XDG_CACHE_HOME=str(root / 'cache'),
               XDG_CONFIG_HOME=str(root / 'config'), DBUS_SESSION_BUS_ADDRESS=f'unix:path={root}/no-dbus',
               LIBGL_ALWAYS_SOFTWARE='1', LP_NUM_THREADS='1')
    for key in ('DISPLAY', 'WAYLAND_DISPLAY'):
        env.pop(key, None)
    if engine == 'chromium':
        browser_type = Chromium
        # The desktop wrapper can launch Chromium outside the test's memory scope.
        direct = Path('/usr/lib/chromium/chromium')
        command = [str(direct) if direct.is_file() else 'chromium', '--headless',
                   f'--user-data-dir={profile}', '--remote-debugging-port=0', '--no-first-run',
                   '--no-default-browser-check', '--disable-background-networking', '--disable-component-update',
                   '--no-proxy-server', '--window-size=1280,800', '--force-device-scale-factor=1',
                   '--disk-cache-size=1048576', '--use-angle=swiftshader', '--enable-unsafe-swiftshader',
                   '--autoplay-policy=no-user-gesture-required']
        pattern = rb'DevTools listening on (ws://\S+)'
    else:
        browser_type = Firefox
        env.update(MOZ_WEBGL_FORCE_EGL='1', MOZ_CRASHREPORTER_DISABLE='1')
        prefs = {'browser.cache.disk.enable': False, 'browser.cache.memory.enable': False,
                 'javascript.options.wasm_optimizingjit': optimizing_jit, 'browser.aboutwelcome.enabled': False,
                 'browser.newtabpage.enabled': False, 'browser.shell.checkDefaultBrowser': False,
                 'webgl.force-enabled': True, 'dom.webgpu.enabled': False,
                 'dom.ipc.processPrelaunch.enabled': False, 'layout.css.prefers-color-scheme.content-override': 1}
        (profile / 'user.js').write_text(''.join(f'user_pref({json.dumps(k)}, {json.dumps(v)});\n' for k, v in prefs.items()))
        command = ['firefox', '--headless', '--no-remote', '--profile', str(profile), '--remote-debugging-port', '0']
        pattern = rb'WebDriver BiDi listening on (ws://\S+)'
    proc = await asyncio.create_subprocess_exec(*command, 'about:blank', stdout=asyncio.subprocess.PIPE,
                                                stderr=asyncio.subprocess.STDOUT, env=env)
    try:
        async with asyncio.timeout(timeout):
            with (out / 'browser.log').open('wb') as log:
                while line := await proc.stdout.readline():
                    log.write(line)
                    match = re.search(pattern, line)
                    if match:
                        break
                else:
                    raise RuntimeError('browser exited before debugger started')

                async def drain():
                    while line := await proc.stdout.readline():
                        log.write(line)

                task = asyncio.create_task(drain())
                try:
                    endpoint = match[1].decode()
                    if engine == 'chromium':
                        async with websockets.connect(endpoint, max_size=None) as ws:
                            tabs = await Browser(ws).call('Target.getTargets')
                        tab = next(t for t in tabs['targetInfos'] if t['type'] == 'page' and t['url'] == 'about:blank')
                        endpoint = endpoint.split('/devtools/')[0] + '/devtools/page/' + tab['targetId']
                    else:
                        endpoint += '/session'
                    async with websockets.connect(endpoint, max_size=None) as ws:
                        browser = browser_type(ws)
                        browser.pid = proc.pid
                        browser.preload = preload
                        await check(browser, url, out)
                finally:
                    task.cancel()
    finally:
        if proc.returncode is None:
            proc.terminate()
            try:
                await asyncio.wait_for(proc.wait(), 5)
            except TimeoutError:
                proc.kill()
                await proc.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('browser', choices=['chromium', 'firefox'])
    for name in ['pkg', 'fixture', 'out', 'cli']:
        parser.add_argument(name, type=lambda p: Path(p).resolve())
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    for name, expected in FIXTURE_HASHES.items():
        assert hashlib.sha256((args.fixture / name).read_bytes()).hexdigest() == expected, name
    with tempfile.TemporaryDirectory(prefix='rw-') as tmp, serve(args.pkg, args.fixture, args.cli) as url:
        asyncio.run(launch(args.browser, url, Path(tmp), args.out))


if __name__ == '__main__':
    main()
