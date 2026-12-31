#!/usr/bin/env python3
"""Replay the native notice manifest corpus in actual Chromium and Firefox Wasm.

Pass the generated wasm-bindgen pkg directory and a private scratch directory.
Browser executables must already be installed; the runs are serial and headless.
"""
import argparse
import json
import os
from functools import partial
from http.server import ThreadingHTTPServer
from pathlib import Path
from queue import Empty, Queue
import shutil
import signal
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Thread

WEB = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(WEB))
from serve import LauncherSite
from stage import SHARED

PAGE = '''<!doctype html><meta charset="utf-8"><script type="module">
import init from './pkg/relift-launcher.js';
import { relift_component_notices } from './bridge.js';
try {
  await init();
  const fixture = await (await fetch('/notice-packs.json')).json();
  const outcomes = [];
  for (const { name } of fixture.cases) {
    window.RELIFT_PACKS = { toolchain: `/packs/${name}` };
    const json = await new Promise(resolve => relift_component_notices('llvm', resolve));
    outcomes.push([name, json === undefined ? null : JSON.parse(json)]);
  }
  await fetch('/result', { method: 'POST', body: JSON.stringify({ outcomes }) });
} catch (error) {
  await fetch('/result', { method: 'POST', body: JSON.stringify({ error: String(error.stack ?? error) }) });
}
</script>'''


class TestSite(LauncherSite):
    def do_POST(self):
        size = int(self.headers.get('Content-Length', '0'))
        if self.path != '/result' or not 0 < size < 65536:
            self.send_error(400)
            return
        self.server.result.put(json.loads(self.rfile.read(size)))
        self.send_response(204)
        self.end_headers()

    def log_message(self, fmt, *args):
        self.server.requests.append(fmt % args)


def stage(site, pkg):
    for asset in WEB.glob('*.js'):
        shutil.copyfile(SHARED.get(asset.name, asset), site / asset.name)
    shutil.copytree(pkg, site / 'pkg')
    fixture = WEB.parent / 'tests/fixtures/notice-packs.json'
    shutil.copyfile(fixture, site / fixture.name)
    corpus = json.loads(fixture.read_text())
    (site / 'index.html').write_text(PAGE)
    for case in corpus['cases']:
        pack = site / 'packs' / case['name']
        pack.mkdir(parents=True)
        for link in case['symlink_dirs']:
            target = site.parent / f'{case["name"]}-outside'
            target.mkdir()
            (pack / link).symlink_to(target, target_is_directory=True)
        for file in corpus['files'] + case['extra_files']:
            dst = pack / file['path']
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_text(file['text'])
        manifest = {**corpus['manifest'], 'files': corpus['manifest']['files'] + case['append']}
        (pack / 'manifest.json').write_text(json.dumps(manifest))
    return [[c['name'], corpus['files'] if c['expected'] else None] for c in corpus['cases']]


def run(browser, site, scratch, log):
    with TemporaryDirectory(dir=scratch, prefix=browser + '-') as temp:
        home = Path(temp)
        profile = home / 'profile'
        profile.mkdir()
        away = os.environ.copy()
        for k in ('DISPLAY', 'WAYLAND_DISPLAY'):
            away.pop(k, None)
        for k in ('HOME', 'TMPDIR', 'TMP', 'TEMP', 'XDG_CONFIG_HOME', 'XDG_CACHE_HOME', 'MOZ_TMPDIR'):
            away[k] = str(home)
        away['MOZ_CRASHREPORTER_DISABLE'] = '1'
        if browser == 'chromium':
            # Chromium appends its singleton socket name to TMPDIR (Unix socket length limit).
            for k in ('TMPDIR', 'TMP', 'TEMP'):
                away[k] = str(scratch)
            flags = ['--headless=new', '--disable-dev-shm-usage', '--no-first-run',
                     '--disable-background-networking', '--disable-component-update', '--disable-sync',
                     '--disk-cache-size=1048576', '--media-cache-size=1048576',
                     '--use-gl=angle', '--use-angle=swiftshader', '--enable-unsafe-swiftshader',
                     f'--user-data-dir={profile}']
            if os.environ.get('RELIFT_CHROMIUM_NO_SANDBOX') == '1':
                flags += ['--no-sandbox']
        else:
            flags = ['--headless', '--no-remote', '--profile', str(profile)]
            (profile / 'user.js').write_text('user_pref("browser.shell.checkDefaultBrowser", false);\n'
                                             'user_pref("browser.cache.disk.enable", false);\n')
        with ThreadingHTTPServer(('127.0.0.1', 0), partial(TestSite, directory=site)) as http:
            http.requests = []
            http.result = Queue()
            thread = Thread(target=http.serve_forever, daemon=True)
            thread.start()
            url = f'http://127.0.0.1:{http.server_port}/'
            with log.open('wb') as out:
                process = subprocess.Popen([browser, *flags, url], env=away, cwd=home,
                                           stdout=out, stderr=out, start_new_session=True)
                try:
                    raw = http.result.get(timeout=75)
                except Empty:
                    raise RuntimeError(f'{browser} did not report; see {log}') from None
                finally:
                    try:
                        os.killpg(process.pid, signal.SIGTERM)
                    except ProcessLookupError:
                        pass
                    try:
                        process.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        os.killpg(process.pid, signal.SIGKILL)
                        process.wait()
                    http.shutdown()
                    thread.join()
                    print(f'{browser} HTTP: {http.requests}', flush=True)
            if 'error' in raw:
                raise RuntimeError(raw['error'])
            return raw['outcomes'], [request for request in http.requests if request.startswith('"GET /packs/')]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('pkg', type=Path)
    parser.add_argument('scratch', type=Path)
    args = parser.parse_args()
    with TemporaryDirectory(dir=args.scratch, prefix='notice-packs-') as temp:
        site = Path(temp) / 'site'
        site.mkdir()
        expected = stage(site, args.pkg.resolve())
        expected_requests = []
        for case, notices in expected:
            expected_requests.append((f'/packs/{case}/manifest.json', '200'))
            if notices:
                expected_requests.extend((f'/packs/{case}/{notice["path"]}', '200') for notice in notices)
            elif case == 'symlink-directory':
                expected_requests.append((f'/packs/{case}/docs/LICENSE.txt', '404'))
        results = {}
        transfers = {}
        for browser in ('chromium', 'firefox'):
            outcomes, requests = run(browser, site, args.scratch.resolve(), args.scratch / (browser + '-notice-packs.log'))
            results[browser] = outcomes
            transfers[browser] = [(line.split()[1], line.split()[3]) for line in requests]
            print(f'{browser}: {json.dumps(outcomes)}', flush=True)
        if any(outcomes != expected for outcomes in results.values()):
            raise SystemExit(f'Outcomes differ from the shared native fixture: {expected!r}')
        if any(requests != expected_requests for requests in transfers.values()):
            raise SystemExit(f'Unexpected requests: {transfers!r}; expected {expected_requests!r}')


if __name__ == '__main__':
    main()
