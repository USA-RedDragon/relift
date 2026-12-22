import argparse
from functools import partial
from http.server import ThreadingHTTPServer
import json
from pathlib import Path
import sys
import threading

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from serve import LauncherSite


VIEWPORTS = [(1280, 800, 'light'), (1366, 768, 'dark'), (1920, 1080, 'light'),
             (390, 844, 'dark'), (360, 640, 'light')]
RECTS = ['card', 'pane', 'content', 'footer', 'footer-clip', 'primary', 'back', 'reset']
HOOK = '''
window.wizardErrors = [];
addEventListener('error', event => wizardErrors.push(event.message));
addEventListener('unhandledrejection', event => wizardErrors.push(String(event.reason)));
'''


def layout(cdp, reset):
    cdp.mouse(10, 8, 'mouseMoved')
    cdp.mouse(11, 8, 'mouseMoved')
    cdp.settle()
    names = RECTS if reset else RECTS[:-1]
    return cdp.ev(f'''Object.fromEntries({json.dumps(names)}.map(name =>
        [name, window.RELIFT_RUN_TEST.takeTarget('wizard-' + name)?.rect ?? null]))''')


def inside(inner, outer):
    l, t, r, b = inner
    return outer[0] <= l < r <= outer[2] and outer[1] <= t < b <= outer[3]


def scroll(cdp, pane, delta):
    l, t, r, b = pane
    x, y = l+(r-l)*0.65, (t+b)/2
    cdp.mouse(x, y, 'mouseMoved')
    cdp.settle()
    cdp.call('Input.dispatchMouseEvent', type='mouseWheel', x=x, y=y, deltaX=0, deltaY=delta)
    cdp.settle(36)


def verify_step(cdp, label, viewport, failures, reset=True):
    before = layout(cdp, reset)
    assert all(before.values()), (label, before)
    assert cdp.dimensions(cdp.shot(label, read=False)) == tuple(viewport[2:])
    scroll(cdp, before['pane'], 4000)
    after = layout(cdp, reset)
    assert all(after.values()), (label, after)
    if label in ('settings', 'resources', 'review'):
        cdp.shot(f'{label}-bottom', read=False)
    for state in (before, after):
        if not inside(state['card'], viewport):
            failures.append((label, 'card outside viewport', state))
        for action in ('primary', 'back', 'reset') if reset else ('primary', 'back'):
            if not all(inside(state[action], state[bounds])
                       for bounds in ('card', 'footer', 'footer-clip')) or not inside(state[action], viewport):
                failures.append((label, f'{action} clipped', state))
    if before['footer'] != after['footer'] or before['footer'][3] != before['card'][3]:
        failures.append((label, 'action bar not pinned to card bottom', before, after))
    if not after['pane'][1] < after['content'][3] <= min(after['pane'][3], after['footer'][1]):
        failures.append((label, 'end of content not reachable above footer', after))
    if before['content'][3] > before['pane'][3] and after['content'][3] >= before['content'][3]:
        failures.append((label, 'content pane did not scroll', before, after))
    print(label, 'content bottom', before['content'][3], 'to', after['content'][3],
          'footer', before['footer'][1], 'to', after['footer'][1], flush=True)
    return before, after


def wizard(cdp, url, fixture, viewport, failures):
    cdp.call('Page.addScriptToEvaluateOnNewDocument', source=HOOK)
    nav = cdp.call('Page.navigate', url=url)
    assert 'errorText' not in nav, nav
    cdp.wait('()=>crossOriginIsolated && document.querySelector("canvas") && window.RELIFT_RUN_TEST', 20)
    cdp.target('New build', 20)
    reset = viewport[2] >= 600
    verify_step(cdp, 'source-empty', viewport, failures, reset=reset)
    cdp.target('Choose file…')
    cdp.browse(fixture / 'dual-pixels.zip')
    cdp.wait('()=>window.RELIFT_RUN_TEST.takeTarget("Choose file…")', 20)
    _, after = verify_step(cdp, 'original-needed', viewport, failures, reset=False)
    cdp.target('Choose file…')
    cdp.browse(fixture / 'pixels.nds')
    for name in ('Source', 'Settings', 'Resources', 'Review'):
        p = cdp.target(name, 25, click=False)
        if name == 'Source':
            scroll(cdp, after['pane'], -4000)
        before, after = verify_step(cdp, name.lower(), viewport, failures, reset=reset)
        if name != 'Review':
            if inside(before['primary'], before['footer-clip']):
                scroll(cdp, after['pane'], -4000)
            cdp.target(name, 20)
            if name == 'Settings':
                picture = cdp.shot('after-settings')
                if 'Build resources' not in picture.with_suffix('.txt').read_text():
                    before, after = verify_step(cdp, 'mods', viewport, failures, reset=reset)
                    cdp.target('Settings', 20)
        else:
            assert p['name'] == 'Review'
    assert not cdp.ev('wizardErrors'), cdp.ev('wizardErrors')


def main():
    parser = argparse.ArgumentParser()
    for arg in ('harness', 'site', 'fixtures', 'output'):
        parser.add_argument(arg, type=Path)
    args = parser.parse_args()
    sys.path.insert(0, str(args.harness.resolve()))
    from chrome import chromium

    with ThreadingHTTPServer(('127.0.0.1', 0), partial(LauncherSite, directory=args.site.resolve())) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            failed = 0
            for width, height, theme in VIEWPORTS:
                tag = f'{width}x{height}-{theme}'
                failures = []
                with chromium(args.output / tag) as cdp:
                    try:
                        cdp.configure(width, height, theme, width < 600)
                        wizard(cdp, f'http://127.0.0.1:{server.server_port}/?runtest',
                               args.fixtures, [0, 0, width, height], failures)
                    finally:
                        for record in failures:
                            print('FAIL', tag, json.dumps(record), flush=True)
                failed += len(failures)
                print(tag, f'{len(failures)} geometry failures', flush=True)
            assert not failed, f'{failed} wizard geometry failures'
        finally:
            server.shutdown()


if __name__ == '__main__':
    main()
