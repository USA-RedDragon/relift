#!/usr/bin/env python3
"""Offline Linux AppImage install journey; requires bwrap, Xvfb, xdotool, magick and tesseract.

Usage: python3 launcher/gui_install_journey.py /absolute/launcher.AppImage /new/output-dir
The output directory must not exist. All installation writes are sandboxed there.
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time


def run(*args, **kwargs):
    return subprocess.run(args, check=True, **kwargs)


def text_of(image):
    crop = run('magick', str(image), '-crop', '960x640+0+0', '+repage', 'png:-', stdout=subprocess.PIPE).stdout
    return run('tesseract', 'stdin', 'stdout', '--psm', '6', input=crop, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL).stdout.decode(errors='replace')


def ready(stage, text):
    text = text.lower()
    return {
        'consent': 'check for launcher updates?' in text and 'yes, check automatically' in text,
        'library': 'your library is empty' in text and 'search library' in text,
        'settings': 'app settings' in text and 'check versions and manage updates' in text,
        'updates': 'running from a download' in text and 'install launcher' in text,
        'installed': 'not checked yet' in text and 'check for launcher updates automatically' in text and 'running from a download' not in text,
    }[stage]


def wait_screen(stage, pid, timeout=90):
    deadline = time.monotonic() + timeout
    image = Path('/out') / (stage + '.png')
    last = ''
    while time.monotonic() < deadline:
        if pid.poll() is not None:
            raise RuntimeError(f'launcher exited before {stage}: {pid.returncode}')
        run('import', '-window', 'root', str(image))
        last = text_of(image)
        if ready(stage, last):
            print(f'READY {stage}', flush=True)
            return
        time.sleep(0.25)
    raise TimeoutError(f'{stage} not visible; last OCR: {last!r}; screenshot: {image}')


def inner():
    env = dict(os.environ, APPIMAGE_EXTRACT_AND_RUN='1')
    with open('/out/launcher.log', 'w') as log:
        pid = subprocess.Popen(['/launcher.AppImage'], env=env, stdout=log, stderr=subprocess.STDOUT)
        try:
            win = run('timeout', '90', 'xdotool', 'search', '--sync', '--onlyvisible', '--name', '[Rr]elift', stdout=subprocess.PIPE).stdout.decode().splitlines()[-1]
            run('xdotool', 'windowfocus', win)
            for stage, x, y in [('consent', 486, 364), ('library', 713, 32), ('settings', 71, 146), ('updates', 125, 388)]:
                wait_screen(stage, pid)
                run('xdotool', 'mousemove', '--window', win, str(x), str(y), 'click', '1')
            wait_screen('installed', pid)
            target = Path('/out/home/Applications/relift-launcher.AppImage')
            assert target.is_file() and os.access(target, os.X_OK), 'installed executable missing'
            source = Path('/launcher.AppImage')
            digest = hashlib.sha256(target.read_bytes()).hexdigest()
            assert digest == hashlib.sha256(source.read_bytes()).hexdigest(), 'installed image differs'
            data = Path('/out/home/.local/share')
            assert (data / 'icons/hicolor/scalable/apps/dev.relift.Launcher.svg').read_bytes() == Path('/icon.svg').read_bytes()
            desktop = (data / 'applications/dev.relift.Launcher.desktop').read_text().splitlines()
            assert f'Exec="{target}"' in desktop
            receipt = json.loads((data / 'relift/launcher-install.json').read_text())
            assert receipt['path'] == str(target) and receipt['digest'] == digest
            run(str(target), '--dump', env=env, stdout=subprocess.DEVNULL)
            run(str(target), '--screenshot', '/out/relaunch.png', env=env)
            assert Path('/out/relaunch.png').stat().st_size > 0
            print('PASS installed image, desktop, icon, receipt and relaunch', flush=True)
        finally:
            pid.terminate()
            try:
                pid.wait(timeout=10)
            except subprocess.TimeoutExpired:
                pid.kill()
                pid.wait()


def main():
    if sys.argv[1:] == ['--inner']:
        inner()
        return
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    image = Path(sys.argv[1]).resolve(strict=True)
    out = Path(sys.argv[2]).absolute()
    out.mkdir(mode=0o700)
    for name in ('home', 'private', 'run'):
        (out / name).mkdir(mode=0o700)
    icon = Path(__file__).resolve().parent / 'assets/dev.relift.Launcher.svg'
    run('timeout', '300', 'bwrap', '--die-with-parent', '--unshare-net', '--clearenv',
        '--ro-bind', '/usr', '/usr', '--ro-bind', '/etc', '/etc',
        '--symlink', 'usr/lib', '/lib', '--symlink', 'usr/lib', '/lib64', '--symlink', 'usr/bin', '/bin',
        '--dev', '/dev', '--proc', '/proc', '--ro-bind', '/sys', '/sys',
        '--ro-bind', str(image), '/launcher.AppImage', '--ro-bind', str(Path(__file__).resolve()), '/journey.py',
        '--ro-bind', str(icon), '/icon.svg', '--bind', str(out), '/out', '--bind', str(out / 'private'), '/tmp',
        '--setenv', 'PATH', '/usr/bin', '--setenv', 'HOME', '/out/home', '--setenv', 'TMPDIR', '/out/private',
        '--setenv', 'XDG_RUNTIME_DIR', '/out/run', '--setenv', '__EGL_VENDOR_LIBRARY_FILENAMES', '/usr/share/glvnd/egl_vendor.d/50_mesa.json',
        '--setenv', 'VK_DRIVER_FILES', '/usr/share/vulkan/icd.d/lvp_icd.json', '--setenv', 'LIBGL_ALWAYS_SOFTWARE', '1',
        '--setenv', 'LP_NUM_THREADS', '2', '--setenv', 'OMP_THREAD_LIMIT', '1', '--setenv', 'LANG', 'C.UTF-8', '--chdir', '/out',
        '/usr/bin/xvfb-run', '-a', '-e', '/out/X.log', '-s', '-screen 0 1440x960x24 -nolisten tcp',
        '/usr/bin/python3', '/journey.py', '--inner')


if __name__ == '__main__':
    main()
