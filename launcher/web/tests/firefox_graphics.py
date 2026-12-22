#!/usr/bin/env python3
"""Linux Firefox launcher smoke tests (requires Python websockets and Pillow).

Usage: python launcher/web/tests/firefox_graphics.py failure /path/to/pkg
       python launcher/web/tests/firefox_graphics.py frame /path/to/pkg
Frame mode uses headless Firefox with EGL software graphics; no display server is needed.
Run each in its own systemd user scope with MemoryMax=2G and MemorySwapMax=0.
The package is wasm-bindgen --target web output for the launcher, not a stub.
"""
import argparse
import asyncio
import base64
from collections import Counter
from contextlib import contextmanager
import functools
import http.server
import io
import json
import os
from pathlib import Path
import re
import tempfile
import threading
import time

from PIL import Image
import websockets

WEB = Path(__file__).resolve().parents[1]
MESSAGE = "Graphics are unavailable in this browser. Try another browser or enable hardware acceleration."
STARTUP_PROBE = r"""
    const errors = [], contexts = [], alerts = new Set();
    let attempted;
    const contextAttempt = new Promise(resolve => { attempted = resolve; });
    window.testGraphics = {errors, contexts, alerts, contextAttempt};
    addEventListener('error', e => errors.push(e.message || String(e.error)));
    addEventListener('unhandledrejection', e => errors.push(String(e.reason)));
    new MutationObserver(records => {
        for (const {addedNodes} of records) for (const node of addedNodes) {
            if (node.matches?.('[role=alert]')) alerts.add(node);
            for (const alert of node.querySelectorAll?.('[role=alert]') ?? []) alerts.add(alert);
        }
    }).observe(document, {childList: true, subtree: true});
    const original = HTMLCanvasElement.prototype.getContext;
    HTMLCanvasElement.prototype.getContext = function (type, ...args) {
        if (type !== 'webgl2') return original.call(this, type, ...args);
        const gl = FORCE_NULL ? null : original.call(this, type, ...args);
        contexts.push({ok: !!gl, attrs: args[0] ?? null});
        attempted(true);
        return gl;
    };
"""


class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, pkg, *args):
        self.pkg = pkg
        super().__init__(*args, directory=WEB)

    def translate_path(self, path):
        local = Path(super().translate_path(path))
        if local.is_relative_to(WEB / "pkg"):
            return str(self.pkg / local.relative_to(WEB / "pkg"))
        return str(local)

    def end_headers(self):
        self.send_header("Cross-Origin-Opener-Policy", "same-origin")
        self.send_header("Cross-Origin-Embedder-Policy", "require-corp")
        super().end_headers()

    def log_message(self, *args):
        pass


@contextmanager
def local_site(pkg):
    with http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Handler, pkg)) as server:
        thread = threading.Thread(target=server.serve_forever)
        thread.start()
        try:
            yield f"http://127.0.0.1:{server.server_port}/"
        finally:
            server.shutdown()
            thread.join()


def content_rss(pid):
    """RSS sum (KiB) for this Firefox's ordinary/isolated web content processes."""
    pending, rows = [pid], {}
    while pending:
        proc = Path(f"/proc/{pending.pop()}")
        try:
            for child_list in proc.glob("task/*/children"):
                try:
                    pending.extend(map(int, child_list.read_text().split()))
                except (FileNotFoundError, ProcessLookupError):
                    pass
            role = (proc / "comm").read_text().strip()
            if role in {"Web Content", "Isolated Web Co"}:
                rows[proc.name] = int(re.search(r"^VmRSS:\s+(\d+)", (proc / "status").read_text(), re.M)[1])
        except (FileNotFoundError, ProcessLookupError):
            pass
    assert rows, "no Firefox web-content RSS samples"
    return sum(rows.values())


class BiDi:
    def __init__(self, ws):
        self.ws, self.seq, self.exceptions = ws, 0, []

    async def call(self, method, **params):
        self.seq += 1
        await self.ws.send(json.dumps(dict(id=self.seq, method=method, params=params)))
        while True:
            msg = json.loads(await self.ws.recv())
            if msg.get("id") == self.seq:
                assert msg["type"] == "success", msg
                return msg["result"]
            if msg.get("method") == "log.entryAdded" and msg["params"]["type"] == "javascript":
                self.exceptions.append(msg["params"].get("text"))

    async def evaluate(self, ctx, expression):
        result = await self.call("script.evaluate", expression=expression, target={"context": ctx}, awaitPromise=True)
        assert result["type"] == "success", result
        return result["result"]["value"]


async def check(ws, pid, url, mode, out):
    client = BiDi(ws)
    await client.call("session.new", capabilities={})
    await client.call("session.subscribe", events=["log.entryAdded"])
    ctx = (await client.call("browsingContext.getTree"))["contexts"][0]["context"]
    await client.call("browsingContext.setViewport", context=ctx, viewport={"width": 800, "height": 600}, devicePixelRatio=1)
    shim = STARTUP_PROBE.replace("FORCE_NULL", json.dumps(mode == "failure"))
    await client.call("script.addPreloadScript", functionDeclaration="() => {" + shim + "}")
    await client.call("browsingContext.navigate", context=ctx, url=url, wait="complete")
    ev = functools.partial(client.evaluate, ctx)
    # Wait for the real launcher to attempt its context, not merely for HTML to load.
    await ev("testGraphics.contextAttempt")
    if mode == "failure":
        # Give the async result/first redraw a chance to settle before measuring.
        await ev("new Promise(resolve => setTimeout(() => resolve(true), 500))")
        start = time.monotonic()
        rss = [content_rss(pid)]
        while time.monotonic() - start < 12:
            await ev("new Promise(resolve => setTimeout(() => resolve(true), 500))")
            rss.append(content_rss(pid))
        duration = time.monotonic() - start
        print(f"content RSS KiB over {duration:.2f}s: {rss}", flush=True)
    else:
        # Take a compositor screenshot, not canvas.toDataURL (which may read a discarded
        # WebGL backbuffer). Wait for widget/render callbacks before reading pixels.
        await ev("new Promise(resolve => setTimeout(() => resolve(true), 700))")
        result = await client.call("browsingContext.captureScreenshot", context=ctx, origin="viewport")
        png = base64.b64decode(result["data"])
        (out / "frame.png").write_bytes(png)
        image = Image.open(io.BytesIO(png)).convert("RGB")
        colors = Counter(image.get_flattened_data() if hasattr(image, "get_flattened_data") else image.getdata())
        print(f"presented viewport {image.size}: {len(colors)} RGB colors; common {colors.most_common(5)}", flush=True)
    state = json.loads(await ev("""JSON.stringify({
        gpu: !!navigator.gpu, contexts: testGraphics.contexts, seenAlerts: testGraphics.alerts.size,
        errors: testGraphics.errors, alerts: [...document.querySelectorAll('[role=alert]')]
            .filter(e => e.getClientRects().length && getComputedStyle(e).visibility === 'visible')
            .map(e => e.innerText), canvas: !!document.querySelector('canvas')
    })"""))
    print(json.dumps(dict(state=state, exceptions=client.exceptions)), flush=True)
    assert not state["gpu"], "Firefox unexpectedly exposed WebGPU"
    if mode == "failure":
        failures = []
        if [c["ok"] for c in state["contexts"]] != [False]:
            failures.append(f"expected one failed WebGL2 attempt: {state['contexts']}")
        if state["alerts"] != [MESSAGE] or state["seenAlerts"] != 1:
            failures.append(f"expected one visible graphics-unavailable result: {state['alerts']}")
        if state["errors"] or client.exceptions:
            failures.append(f"uncaught errors: {state['errors'] + client.exceptions}")
        # Allow ordinary Firefox accounting jitter, not runaway growth. Check peak
        # as well as final RSS so a transient spike cannot hide behind a GC.
        if max(rss) - rss[0] > 32 * 1024 or max(rss) > 512 * 1024:
            failures.append("Firefox content RSS was not stable")
        assert not failures, "\n" + "\n".join(failures)
    else:
        assert any(c["ok"] for c in state["contexts"]), "launcher WebGL2 context failed (headless EGL required)"
        assert not (state["alerts"] or state["errors"] or client.exceptions), state
        assert state["canvas"] and image.size == (800, 600), state
        # Blank CSS background, transparent canvas and a single clear color do not
        # contain the launcher UI's pixels. Require both detail and substantial ink.
        assert len(colors) >= 16 and sum(colors.values()) - max(colors.values()) > 5_000, "no presented launcher frame"


async def launch(args, url, root):
    profile = root / "profile"
    profile.mkdir()
    prefs = {
        "dom.webgpu.enabled": False, "webgl.force-enabled": True, "webgl.out-of-process": False,
        "browser.shell.checkDefaultBrowser": False, "browser.aboutwelcome.enabled": False,
        "browser.newtabpage.enabled": False, "browser.cache.disk.enable": False,
        "browser.cache.memory.enable": False, "dom.ipc.processCount": 1,
        "dom.ipc.processPrelaunch.enabled": False, "javascript.options.wasm_optimizingjit": False,
        "layout.css.prefers-color-scheme.content-override": 1,
    }
    (profile / "user.js").write_text(''.join(f'user_pref({json.dumps(k)}, {json.dumps(v)});\n' for k, v in prefs.items()))
    env = dict(os.environ, HOME=str(root), TMPDIR=str(root), XDG_RUNTIME_DIR=str(root),
               XDG_CACHE_HOME=str(root / "cache"), XDG_CONFIG_HOME=str(root / "config"),
               XDG_DATA_HOME=str(root / "data"), DBUS_SESSION_BUS_ADDRESS=f"unix:path={root / 'no-dbus'}",
               MOZ_CRASHREPORTER_DISABLE="1", LIBGL_ALWAYS_SOFTWARE="1", LP_NUM_THREADS="1")
    for key in ("DISPLAY", "WAYLAND_DISPLAY", "MOZ_HEADLESS"):
        env.pop(key, None)
    # Without this, Firefox may exhaust its default GL driver options even for
    # a bare canvas. Route the real-frame test to headless EGL, not GLX/X11.
    if args.mode == "frame":
        env["MOZ_WEBGL_FORCE_EGL"] = "1"
    proc = await asyncio.create_subprocess_exec(
        "firefox", "--headless", "--no-remote", "--profile", str(profile),
        "--remote-debugging-port", "0", "about:blank",
        stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.STDOUT, env=env,
    )
    try:
        async with asyncio.timeout(27):
            with (args.out / "firefox.log").open("wb", buffering=0) as log:
                while line := await proc.stdout.readline():
                    log.write(line)
                    match = re.search(rb"WebDriver BiDi listening on (ws://\S+)", line)
                    if match:
                        break
                else:
                    raise RuntimeError("Firefox exited before BiDi was ready; see firefox.log")

                async def drain():
                    while line := await proc.stdout.readline():
                        log.write(line)

                stream = asyncio.create_task(drain())
                try:
                    async with websockets.connect(match[1].decode() + "/session", max_size=8 * 1024 * 1024) as ws:
                        await check(ws, proc.pid, url, args.mode, args.out)
                finally:
                    stream.cancel()
    finally:
        if proc.returncode is None:
            proc.terminate()
            try:
                await asyncio.wait_for(proc.wait(), 4)
            except TimeoutError:
                proc.kill()
                await proc.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("failure", "frame"))
    parser.add_argument("pkg", type=Path)
    parser.add_argument("--out", type=Path, default=Path.cwd())
    args = parser.parse_args()
    args.out = args.out.resolve()
    args.out.mkdir(parents=True, exist_ok=True)
    assert (args.pkg / "relift-launcher_bg.wasm").is_file(), "pass the built launcher pkg directory"
    with tempfile.TemporaryDirectory(prefix="firefox-", dir=args.out) as temp, local_site(args.pkg.resolve()) as url:
        asyncio.run(launch(args, url, Path(temp)))


if __name__ == "__main__":
    main()
