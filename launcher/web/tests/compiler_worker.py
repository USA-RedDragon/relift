#!/usr/bin/env python3
"""Build pad.gb in the headless launcher, then check worker lifetime and live pixels.

Usage on Linux (Python websockets/Pillow, Chromium or Firefox):
  python launcher/web/tests/compiler_worker.py BROWSER PKG PACKS RUNTIME CLI ROM OUT

Use a short private TMPDIR and a fresh output directory. PACKS contains the
cached toolchain; RUNTIME and CLI are the real runtime pack and CLI Wasm. Run
in a memory-limited scope (4 GiB recommended). --measure accepts a retained
compiler so the same workload can measure an unpatched baseline.

Exercise the staged project Worker directly via e2e.html with --staged.
Pass . for PKG and use the selected guest's RUNTIME directory:
  --staged gb                       same pinned pad.gb
  --staged nds --rom-sha256 HEX     synthetic fifo.nds from relift/tests/e2e_nds.rs
"""

import argparse
import asyncio
import base64
import hashlib
import http.server
import json
import os
from pathlib import Path
import re
import sys
import tempfile
import threading
import time

from PIL import Image

import run_repaint as browser
from picture import check as check_pixels

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from serve import LauncherSite

ROM_SHA = '30498a132b2818377e505b406c8baaf6622f997b52d4892d2815f15b811bd361'
ENGINE_PROBE = r'''
(() => {
  const p = window.cycle = {compiler: new Set(), players: new Set(),
    requested: [], results: [], logs: [], errors: [], frames: 0};
  const choose = HTMLInputElement.prototype.click;
  HTMLInputElement.prototype.click = function () {
    if (this.type !== 'file' || !p.rom) return choose.call(this);
    const files = new DataTransfer();
    files.items.add(new File([p.rom], 'pad.gb'));
    this.files = files.files;
    p.rom = null;
    queueMicrotask(() => this.dispatchEvent(new Event('change')));
  };
  const RealWorker = Worker;
  let next = 0;
  window.Worker = class extends RealWorker {
    constructor(url, ...args) {
      super(url, ...args);
      const name = new URL(url, location.href).pathname.split('/').pop();
      this.probeId = ++next;
      this.probeRole = name === 'worker.js' ? p.compiler : name === 'run-worker.js' ? p.players : null;
      this.probeRole?.add(this.probeId);
      this.addEventListener('error', e => p.errors.push([name, e.message]));
      this.addEventListener('messageerror', () => p.errors.push([name, 'messageerror']));
      this.addEventListener('message', ({data}) => {
        if (data.error) p.errors.push([name, data.error]);
        if (name === 'worker.js') {
          if (data.log) p.logs.push(data.log);
          if (data.done?.program) p.results.push([this.probeId, data.done.program.byteLength]);
        }
        if (name === 'run-worker.js') {
          if (data.exit !== undefined && RELIFT_RUNNING) p.errors.push([name, 'exited during play', data.exit]);
          if (data.w === 160 && data.h === 144 && data.video?.byteLength === 160*144*3) ++p.frames;
        }
      });
    }
    postMessage(data, ...args) {
      if (this.probeRole === p.compiler && data.op === 'build') {
        p.requested.push(this.probeId);
        if (data.projectFiles) {
          p.staged = {guest: data.projectGuest, paths: data.projectFiles.map(f => f.path), originals: data.originals ?? {}};
          if ('rom' in data) p.errors.push(['worker.js', 'unexpected ROM field in staged build']);
        }
      }
      return super.postMessage(data, ...args);
    }
    terminate() {
      super.terminate();
      this.probeRole?.delete(this.probeId);
    }
  };
  p.state = () => JSON.stringify({compiler: [...p.compiler], players: [...p.players], requested: p.requested,
    staged: p.staged, results: p.results, logs: p.logs, errors: [...p.errors, ...probe.errors], frames: p.frames,
    uploads: probe.uploads, time: performance.now(), running: window.RELIFT_RUNNING});
})();
'''


async def wait_for(b, expr, label, seconds=15):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        value = await asyncio.wait_for(b.evaluate(expr), 10)
        if value:
            return value
        state = json.loads(await asyncio.wait_for(b.evaluate('cycle.state()'), 10))
        assert not state['errors'], state
        await asyncio.wait_for(browser.timer(b, 120), 10)
    raise AssertionError(f'{label}: {state}')


async def click_target(b, name, seconds=15):
    expr = f'(() => {{ const t = window.RELIFT_RUN_TEST?.takeTarget({json.dumps(name)}); return t ? JSON.stringify(t) : null; }})()'
    target = json.loads(await wait_for(b, expr, name, seconds))
    await b.click(target['x'], target['y'])


def scope_path():
    group = next(line[3:] for line in Path('/proc/self/cgroup').read_text().splitlines() if line.startswith('0::'))
    return Path('/sys/fs/cgroup') / group.lstrip('/')


async def sample(scope, phase, dest, scratch):
    with dest.open('w', buffering=1) as out:
        i = 0
        while True:
            procs = {}
            for pid in (scope / 'cgroup.procs').read_text().split():
                status = Path('/proc') / pid
                try:
                    rss = re.search(r'^VmRSS:\s+(\d+)', (status / 'status').read_text(), re.M)
                    cmd = (status / 'cmdline').read_bytes()
                    role = re.search(rb'--type=([^\0 ]+)', cmd)
                    if rss:
                        procs[pid] = [role[1].decode() if role else (status / 'comm').read_text().strip(), int(rss[1])]
                except (FileNotFoundError, ProcessLookupError):
                    pass
            row = dict(phase=phase[0], time=time.monotonic(), processes=procs,
                       current=(scope / 'memory.current').read_text().strip())
            if i % 10 == 0:
                # du's allocated-byte accounting includes the isolated browser profile and OPFS.
                proc = await asyncio.create_subprocess_exec('du', '-sB1', str(scratch), stdout=asyncio.subprocess.PIPE)
                output, _ = await proc.communicate()
                row['scratch_bytes'] = int(output.split()[0])
                assert row['scratch_bytes'] < 384 * 1024**2, row
            out.write(json.dumps(row) + '\n')
            i += 1
            await asyncio.sleep(0.1)


def check_staged(result, guest):
    assert result.get('staged') == guest and result['isolated'] and result['code'] == 0, result
    hashes = result['hashes']
    assert all(re.fullmatch('[0-9a-f]{64}', h) for h in hashes), result
    if guest == 'nds':
        assert result['count'] == len(hashes) == 1, result
    else:
        assert result['count'] >= 40 and len(hashes) == 40, result
        assert hashes[8] != hashes[23], 'pad.gb did not respond to A'


async def verify_staged(b, out, guest):
    await wait_for(b, '!!window.result', 'e2e module ready')
    report = json.loads(await asyncio.wait_for(b.evaluate(
        'window.result.then(result => JSON.stringify({result, state: JSON.parse(cycle.state())}))'), 480))
    (out / 'result.json').write_text(json.dumps(report, indent=2))
    check_staged(report['result'], guest)
    state = report['state']
    assert not state['errors'] and not state['compiler'], state
    staged = state['staged']
    path = f'input/rom.{guest}'
    assert staged['guest'] == guest and sorted(staged['paths']) == [path, 'relift.toml'], staged
    assert staged['originals'] == ({'game.rom': path} if guest == 'nds' else {}), staged
    assert len(state['requested']) == len(state['results']) == 1 and state['results'][0][1] > 0, state
    assert state['requested'][0] == state['results'][0][0], state
    label = 'Nintendo DS' if guest == 'nds' else 'Game Boy'
    assert any(s.startswith(f'runtime: {label} runtime ') for s in state['logs']), state
    assert any(s.startswith('compiled ') for s in state['logs']), state
    print('staged', guest, report['result']['count'], 'frames', flush=True)


async def verify(b, url, out, measure, staged=None):
    await b.setup(url)
    if not staged:
        await wait_for(b, 'window.probe?.draws > 0', 'launcher draw', 90)

    async def approach_build():
        await click_target(b, 'New build')
        await b.evaluate("(async () => { cycle.rom = new Uint8Array(await (await fetch('/fixture/pad.gb')).arrayBuffer()); return true; })()")
        await click_target(b, 'Choose file…')
        await wait_for(b, 'cycle.rom === null', 'source chosen')
        for name in ('Source', 'Settings', 'Resources'):
            await click_target(b, name, 90)

    snap = lambda: b.evaluate('cycle.state()')
    scope = scope_path()
    cap = (scope / 'memory.max').read_text().strip()
    assert cap.isdecimal() and int(cap) <= 4 * 1024**3, f'use a dedicated scope capped at 4 GiB (have {cap})'
    assert str(b.pid) in (scope / 'cgroup.procs').read_text().split(), 'browser escaped the memory scope'
    phase = ['source']
    monitor = asyncio.create_task(sample(scope, phase, out / 'rss.jsonl', Path(os.environ['TMPDIR']).parent))
    try:
        if staged:
            phase[0] = 'staged-' + staged
            return await verify_staged(b, out, staged)
        await approach_build()
        phase[0] = 'compile'
        await click_target(b, 'Review')
        await wait_for(b, 'cycle.results.length === 1', 'real compiler result', 240)
        phase[0] = 'result'
        before = json.loads(await snap())
        (out / 'result.json').write_text(json.dumps(before, indent=2))
        assert before['requested'] and len(before['requested']) == 1 and before['results'][0][1] > 0, before
        assert any(s.startswith('compile') for s in before['logs']), before
        if not measure:
            assert not before['compiler'], f'compiler still alive after Build: {before["compiler"]}'
        await click_target(b, 'Run in browser')
        phase[0] = 'play'
        await click_target(b, 'Run')
        await wait_for(b, 'RELIFT_RUNNING && cycle.frames >= 12', 'live GB frames')
        assert await b.evaluate('!!document.querySelector("canvas")?.getContext("webgl2")'), 'expected WebGL2'
        start = json.loads(await snap())
        shot = out / 'playing.png'
        shot.write_bytes(base64.b64decode(await asyncio.wait_for(b.shot(), 12)))
        assert check_pixels(shot) == 0, 'incorrect game pixels'
        await browser.timer(b, 15000 if measure else 500)
        end = json.loads(await snap())
        assert not end['errors'] and len(end['players']) == 1 and end['frames'] >= start['frames'] + 15, end
        if not measure:
            assert not end['compiler'], end
        with Image.open(shot) as im:
            pixels = im.convert('RGB').crop((291, 81, 989, 710)).tobytes()
        elapsed = (end['time'] - start['time']) / 1000
        report = dict(start=start, end=end, elapsed_seconds=elapsed,
                      guest_fps=(end['frames'] - start['frames']) / elapsed,
                      display_fps=(end['uploads'] - start['uploads']) / elapsed,
                      rgb_sha256=hashlib.sha256(pixels).hexdigest(), memory_peak_bytes=int((scope / 'memory.peak').read_text()))
        (out / 'play.json').write_text(json.dumps(report, indent=2))
        print('play', {k:v for k,v in report.items() if k not in ('start', 'end')}, flush=True)
        phase[0] = 'back'
        await b.click(75, 763)  # The running view's Back.
        await wait_for(b, '!RELIFT_RUNNING && !cycle.players.size', 'game stopped')
        if not measure:
            await b.click(75, 763)  # Result Back to Library.
            await browser.timer(b, 150)
            await approach_build()
            phase[0] = 'compile-again'
            await click_target(b, 'Review')
            await wait_for(b, 'cycle.results.length === 2', 'second real compiler result', 240)
            final = json.loads(await snap())
            assert len(final['requested']) == 2 and len(set(final['requested'])) == 2, final
            assert not final['compiler'] and not final['errors'], final
            assert final['results'][0][1] == final['results'][1][1], final
            (out / 'rebuild.json').write_text(json.dumps(final, indent=2))
            print('build workers', final['requested'], 'both disposed', flush=True)
    except BaseException:
        (out / 'failed.json').write_text(await asyncio.wait_for(snap(), 10))
        (out / 'failed.png').write_bytes(base64.b64decode(await asyncio.wait_for(b.shot(), 10)))
        raise
    finally:
        monitor.cancel()
        result = (await asyncio.gather(monitor, return_exceptions=True))[0]
        if not isinstance(result, asyncio.CancelledError):
            raise result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('engine', choices=['chromium', 'firefox'])
    for name in ('pkg', 'packs', 'runtime', 'cli', 'rom', 'out'):
        parser.add_argument(name, type=lambda p: Path(os.path.abspath(p)))
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--measure', action='store_true')
    mode.add_argument('--staged', choices=['gb', 'nds'])
    parser.add_argument('--rom-sha256', help='required for the staged DS fixture only')
    parser.add_argument('--site', type=lambda p: Path(os.path.abspath(p)), default=browser.WEB,
                        help='serve an archived baseline web source instead of this checkout')
    args = parser.parse_args()
    ds = args.staged == 'nds'
    if ds and not re.fullmatch('[0-9a-fA-F]{64}', args.rom_sha256 or ''):
        parser.error('--staged nds needs --rom-sha256 with the expected fifo.nds digest')
    if not ds and args.rom_sha256 is not None:
        parser.error('pad.gb uses the built-in digest; --rom-sha256 is only for --staged nds')
    expected = args.rom_sha256.lower() if ds else ROM_SHA
    assert hashlib.sha256(args.rom.read_bytes()).hexdigest() == expected, args.rom
    args.out.mkdir()
    rom_route = 'packs/fifo.nds' if ds else 'packs/pad.gb' if args.staged else 'fixture/pad.gb'
    runtime_route = 'packs/runtime-nds' if ds else 'packs/runtime'

    class Handler(LauncherSite):
        def __init__(self, *a):
            super().__init__(*a, directory=args.site, mounts={
                'packs/relift.wasm': args.cli, rom_route: args.rom,
                runtime_route: args.runtime, **({} if args.staged else {'pkg': args.pkg}),
                'packs/toolchain': args.packs / 'toolchain', 'assets': args.packs.parent / 'assets',
            })

        def end_headers(self):
            self.send_header('Cache-Control', 'no-store')
            super().end_headers()

        def log_message(self, *_):
            pass

    async def check(b, url, out):
        await verify(b, url, out, args.measure, args.staged)
    with tempfile.TemporaryDirectory(prefix='cw-') as tmp, http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) as site:
        thread = threading.Thread(target=site.serve_forever, daemon=True)
        thread.start()
        try:
            page = f'e2e.html?staged={args.staged}' if args.staged else '?runtest'
            url = f'http://127.0.0.1:{site.server_port}/{page}'
            asyncio.run(browser.launch(args.engine, url, Path(tmp), args.out,
                                       preload=browser.PRELOAD + ENGINE_PROBE, check=check,
                                       timeout=540, optimizing_jit=True))
        finally:
            site.shutdown()
            thread.join()


if __name__ == '__main__':
    main()
