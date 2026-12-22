#!/usr/bin/env python3
"""Check Chromium's composited launcher picture against a forced-WebGL2 control.

Usage: headless-webgpu.py SITE DRIVE.py PAD.gb PAD.wasm RELIFT.toml OUT
Add --firefox-driver DRIVE_FF.py to include Firefox EGL in the pixel checks.
Use --mode to select individual profiles; by default runs the full matrix.
The inputs are the built launcher, the lane CDP driver, and the authored pad
fixture plus its prebuilt guest. Only the build operation is substituted; the
launcher and real run worker still deliver and present the guest's RGB frames.
Requires Pillow and the CDP driver's existing dependencies.
"""
import argparse
from hashlib import sha256
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Thread

from PIL import Image
from picture import check as check_picture


SOFTWARE_GL = ('--use-gl=angle', '--use-angle=swiftshader', '--enable-unsafe-swiftshader')
# Headless Dawn can configure WebGPU without a presentable SharedImage. Use the
# Vulkan compositor and SwiftShader Vulkan together; leave the GL control alone.
SOFTWARE_WEBGPU = (*SOFTWARE_GL, '--use-vulkan=swiftshader', '--enable-features=Vulkan')
NATIVE_VULKAN = ('--use-vulkan=native', '--use-angle=vulkan', '--enable-features=Vulkan',
                 '--disable-vulkan-surface')
PROFILES = {'webgl2': SOFTWARE_GL, 'webgpu': SOFTWARE_WEBGPU,
            'fallback': NATIVE_VULKAN, 'firefox': ()}
CROP = (291, 81, 989, 710)  # Game picture only at 1280x800, DPR 1, light theme.
PALETTE = {(224, 248, 208), (8, 24, 32)}

SEED = '''(async () => {
    const response = await fetch('/pad.wasm');
    if (!response.ok) throw Error(`pad.wasm: ${response.status}`);
    const program = new Uint8Array(await response.arrayBuffer());
    window.padFrames = 0;
    let builds = 0;
    let fault = null;
    const observed = new WeakMap();
    const nextFrame = () => new Promise(requestAnimationFrame);
    const state = () => ({
        builds,
        running: window.RELIFT_RUNNING === true,
        frames: window.padFrames,
        worker: window.RELIFT_RUN_TEST?.state() ?? null,
        fault,
    });
    async function waitFor(test, description, timeout) {
        const until = performance.now() + timeout;
        for (;;) {
            if (fault) throw Error(fault);
            const result = test();
            if (result) return result;
            if (performance.now() >= until) throw Error(`Timed out ${description}`);
            await nextFrame();
        }
    }
    window.padProbe = {nextFrame, state, waitFor};
    const post = Worker.prototype.postMessage;
    const terminate = Worker.prototype.terminate;
    Worker.prototype.terminate = function () {
        if (observed.has(this)) fault ??= `${observed.get(this)} worker was terminated`;
        return terminate.call(this);
    };
    Worker.prototype.postMessage = function (message, ...args) {
        if (!observed.has(this)) {
            const role = message.bytes instanceof Uint8Array ? 'run' : 'build';
            observed.set(this, role);
            this.addEventListener('error', (e) => { fault ??= `${role} worker error: ${e.message}`; });
            this.addEventListener('messageerror', () => { fault ??= `${role} worker messageerror`; });
            this.addEventListener('message', ({data}) => {
                if (data == null || typeof data !== 'object') return;
                if ('error' in data) fault ??= `${role} worker error: ${data.error}`;
                if ('exit' in data) fault ??= `${role} worker exited: ${data.exit}`;
                if (role === 'run' && data.w === 160 && data.h === 144 &&
                        data.video?.byteLength === 160 * 144 * 3) {
                    window.padFrames++;
                }
            });
        }
        if (message.op === 'build' && message.rom.name === 'pad.gb') {
            builds++;
            queueMicrotask(() => this.dispatchEvent(new MessageEvent('message', {
                data: {id: message.id, done: {program}},
            })));
            return;
        }
        return post.call(this, message, ...args);
    };
    return true;
})()'''

# The launcher paints egui controls into a canvas; the opt-in page probe
# publishes the current control's center rather than assuming a layout.
LAUNCH = '''(async () => {
    const {nextFrame, state, waitFor} = window.padProbe;
    async function click(name, timeout) {
        const target = await waitFor(() => window.RELIFT_RUNNING ? true :
            window.RELIFT_RUN_TEST?.takeTarget?.(name), `waiting for '${name}'`, timeout);
        if (target === true) return;
        const canvas = document.querySelector('canvas');
        const box = canvas.getBoundingClientRect();
        for (const [type, button, buttons] of [['pointermove', -1, 0],
                ['pointerdown', 0, 1], ['pointerup', 0, 0]]) {
            canvas.dispatchEvent(new PointerEvent(type, {
                bubbles: true, cancelable: true, pointerType: 'mouse', pointerId: 1,
                isPrimary: true, clientX: box.left + target.x, clientY: box.top + target.y,
                button, buttons,
            }));
            await nextFrame();
        }
    }
    try {
        for (const step of ['Source', 'Settings', 'Resources', 'Review']) {
            await click(step, 15000);
        }
        await click('Run in browser', 30000);
        await click('Run', 10000);
        await waitFor(() => window.RELIFT_RUNNING && window.padFrames >= 10,
            'waiting for running state and 10 valid RGB frames', 15000);
        const startupFrames = window.padFrames;
        await waitFor(() => window.RELIFT_RUNNING && window.padFrames >= startupFrames + 3,
            'waiting for fresh RGB frames before screenshot', 3000);
        // Leave the compositor time to present those incoming frames.
        for (let i = 0; i < 2; i++) await nextFrame();
        const canvas = document.querySelector('canvas');
        const webgpu = canvas?.getContext('webgpu')?.getConfiguration();
        const webgl2 = canvas?.getContext('webgl2');
        return JSON.stringify({
            ...state(),
            startupFrames,
            gpuAPI: !!navigator.gpu,
            webgpu: webgpu?.format ?? null,
            adapter: webgpu?.device.adapterInfo?.architecture ?? null,
            webgl2: !!webgl2 && !webgl2.isContextLost(),
        });
    } catch (error) {
        return JSON.stringify({...state(), error: String(error)});
    }
})()'''

# Take a new baseline after the driver has returned from capturing the screenshot.
# Frames already received by then cannot certify that the worker survived capture.
AFTER_SHOT = '''(async () => {
    const {state, waitFor} = window.padProbe;
    const shotFrames = window.padFrames;
    try {
        await waitFor(() => window.RELIFT_RUNNING && window.padFrames >= shotFrames + 3,
            'waiting for fresh RGB frames after screenshot', 3000);
        return JSON.stringify({...state(), shotFrames});
    } catch (error) {
        return JSON.stringify({...state(), shotFrames, error: String(error)});
    }
})()'''


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def capture(args, server, work, mode, flags):
    out = args.out / mode
    out.mkdir()  # Refuse stale evidence from a previous run.
    eval_out = out / 'eval.jsonl'
    steps = work / 'steps.json'
    firefox = mode == 'firefox'
    chooser = ([{'choose': str(args.rom)}, {'click': [529, 289]}] if firefox
               else [{'click': [529, 289], 'choose': [str(args.rom)]}])
    steps.write_text(json.dumps([
        {'eval': SEED},
        {'wait': 1}, {'click': [1215, 33]},
        {'wait': 1}, *chooser,
        {'eval': LAUNCH}, {'shot': 'game'}, {'eval': AFTER_SHOT},
    ]))
    env = {k: v for k, v in os.environ.items()
           if k not in ('DISPLAY', 'WAYLAND_DISPLAY') and not k.startswith(('DRIVE_', 'FF_'))}
    for var in ('TMPDIR', 'TMP', 'TEMP', 'XDG_CACHE_HOME', 'XDG_CONFIG_HOME', 'XDG_RUNTIME_DIR'):
        env[var] = str(work)
    env['DRIVE_GPU'] = ' '.join((*flags, '--disable-dev-shm-usage', '--disable-background-networking',
                                '--disk-cache-size=1000000', '--no-first-run', '--renderer-process-limit=1'))
    env['EVAL_OUT'] = str(eval_out)
    if mode == 'webgl2':
        env['DRIVE_WEBGL'] = '1'
    if firefox:
        env.update(MOZ_HEADLESS='1', MOZ_WEBGL_FORCE_EGL='1', EGL_PLATFORM='surfaceless',
                   LIBGL_ALWAYS_SOFTWARE='1', MOZ_CRASHREPORTER_DISABLE='1',
                   FF_PREFS='"browser.cache.disk.enable",false;"webgl.force-enabled",true;'
                            '"webgl.disabled",false;"webgl.out-of-process",false;"gfx.webrender.software",true')
    driver = args.firefox_driver if firefox else args.drive
    try:
        with (out / 'output.log').open('w') as log:
            subprocess.run([sys.executable, str(driver), f'http://127.0.0.1:{server.server_port}/?runtest',
                            str(out), '1280', '800', 'light', '3', str(steps)],
                           check=True, timeout=150, env=env, stdout=log, stderr=subprocess.STDOUT)
    except subprocess.SubprocessError as error:
        raise AssertionError(f'browser driver failed before live gameplay: {error}; see {out / "output.log"}') from error
    finally:
        for profile in out.glob('*profile-light-1280'):
            shutil.rmtree(profile)
    probes = [json.loads(line) for line in eval_out.read_text().splitlines()] if eval_out.exists() else []
    if not firefox:
        probes = [probe.get('value') for probe in probes]
    require(len(probes) == 3 and probes[0] is True and all(isinstance(p, str) for p in probes[1:]),
            f'{mode}: invalid browser probes; see {eval_out} and {out / "output.log"}')
    ready, after = map(json.loads, probes[1:])
    print(f'{mode}: before screenshot: {ready}', flush=True)
    print(f'{mode}: after screenshot: {after}', flush=True)
    require(not ready.get('error') and not ready['fault'] and ready['builds'] == 1 and ready['running']
            and ready['startupFrames'] >= 10 and ready['frames'] >= ready['startupFrames'] + 3,
            f'{mode}: guest was not live before screenshot: {ready}; see {out / "output.log"}')
    require(not after.get('error') and not after['fault'] and after['builds'] == 1 and after['running']
            and after['shotFrames'] >= ready['frames'] and after['frames'] >= after['shotFrames'] + 3,
            f'{mode}: guest was not live after screenshot: {after}; see {out / "output.log"}')
    if mode == 'webgpu':
        require(ready['webgpu'] is not None and not ready['webgl2'],
                'webgpu: expected configured WebGPU canvas with no WebGL2 fallback')
    else:
        require(ready['webgl2'] and ready['webgpu'] is None, f'{mode}: expected a WebGL2 canvas')
        if mode in ('webgl2', 'fallback'):
            require(ready['gpuAPI'] == (mode == 'fallback'), f'{mode}: wrong navigator.gpu policy')
    shot = out / 'game-light-1280.png'
    with Image.open(shot) as image:
        require(image.size == (1280, 800), f'{mode}: unexpected screenshot size {image.size}')
        crop = image.convert('RGB').crop(CROP)
    pixels = crop.tobytes()
    colors = crop.getcolors(2)
    print(f'{mode}: crop colors={colors}, RGB sha256={sha256(pixels).hexdigest()}', flush=True)
    return pixels, colors, shot


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('site', 'drive', 'rom', 'guest', 'config', 'out'):
        parser.add_argument(name, type=lambda p: Path(p).resolve())
    parser.add_argument('--firefox-driver', type=lambda p: Path(p).resolve())
    parser.add_argument('--mode', choices=PROFILES, action='append',
                        help='profile to exercise (repeatable)')
    args = parser.parse_args()
    modes = args.mode or [mode for mode in PROFILES if mode != 'firefox' or args.firefox_driver]
    if 'firefox' in modes and not args.firefox_driver:
        parser.error('--mode firefox requires --firefox-driver')
    if args.rom.name != 'pad.gb':
        parser.error('fixture ROM must be named pad.gb')

    class Handler(SimpleHTTPRequestHandler):
        def __init__(self, *a):
            super().__init__(*a, directory=str(args.site))

        def translate_path(self, path):
            fixtures = {'/pad.wasm': args.guest, '/relift.toml': args.config}
            return str(fixtures[path]) if path in fixtures else super().translate_path(path)

        def end_headers(self):
            self.send_header('Cross-Origin-Opener-Policy', 'same-origin')
            self.send_header('Cross-Origin-Embedder-Policy', 'require-corp')
            self.send_header('Cache-Control', 'no-store')
            super().end_headers()

    args.out.mkdir(mode=0o700)
    # Chromium's singleton socket has a short Unix-domain path limit.
    with TemporaryDirectory(prefix='c', dir=args.out.parent) as work, \
            ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server:
        thread = Thread(target=server.serve_forever)
        thread.start()
        try:
            captures = {}
            failures = []
            for mode in modes:
                try:
                    captures[mode] = capture(args, server, Path(work), mode, PROFILES[mode])
                    _, colors, shot = captures[mode]
                    require(colors and {color for _, color in colors} == PALETTE,
                            f'{mode}: crop does not contain both authored palette colors')
                    require(check_picture(shot) == 0, f'{mode}: exact-pixel oracle failed')
                except (AssertionError, OSError, ValueError, subprocess.SubprocessError) as error:
                    failures.append(f'{mode}: {error}')
            if 'webgl2' in captures and 'webgpu' in captures:
                gl, _, _ = captures['webgl2']
                gpu, gpu_colors, _ = captures['webgpu']
                if gpu != gl:
                    diffs = sum(gpu[i:i+3] != gl[i:i+3] for i in range(0, len(gpu), 3))
                    failures.append(f'webgpu: {diffs}/{len(gpu)//3} RGB pixels differ from forced WebGL2; '
                                    f'WebGPU crop colors={gpu_colors}')
                else:
                    print(f'PASS: configured WebGPU matches forced WebGL2 exactly ({len(gpu)//3} RGB pixels)')
            require(not failures, '\n'.join(failures))
        finally:
            server.shutdown()
            thread.join()


if __name__ == '__main__':
    main()
