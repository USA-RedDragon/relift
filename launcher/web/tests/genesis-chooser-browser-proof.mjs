import { sharedAsset } from './shared-asset.mjs';
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdtemp, mkdir, readFile, rm, writeFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

const [, , browser, program, output, webDir, mode] = process.argv;
const web = new URL('file://' + resolve(webDir) + '/');
const html = `<!doctype html><meta charset="utf-8"><title>Shared runtime menu browser proof</title>
<style>html,body{margin:0;overflow:hidden}canvas{position:absolute;inset:0;width:100vw;height:100vh}#overlay{pointer-events:none}</style>
<canvas id="game"></canvas><canvas id="overlay"></canvas>
<script type="module">
import {relift_run,relift_run_frame,relift_run_keys,relift_run_overlay,relift_run_stop,relift_run_view} from '/bridge.js';
const game=document.querySelector('#game'), menu=document.querySelector('#overlay');
addEventListener('keydown', e => { if (e.code === 'Tab') e.preventDefault(); });
const g=game.getContext('2d'), o=menu.getContext('2d',{willReadFrequently:true});
const state=window.proof={gameFrames:0,overlays:0,opened:false,pixel:null};
const run=relift_run(new Uint8Array(await (await fetch('/probe.wasm')).arrayBuffer()), []);
state.stop=()=>relift_run_stop(run);
state.palette=()=>{
  const pixels=o.getImageData(0,0,menu.width,menu.height).data;
  let light=0, dark=0;
  for(let i=0;i<pixels.length;i+=4){
    if(pixels[i+3]!==255) continue;
    if(pixels[i]===244 && pixels[i+1]===245 && pixels[i+2]===247) ++light;
    if(pixels[i]===20 && pixels[i+1]===22 && pixels[i+2]===26) ++dark;
  }
  return {light,dark};
};
relift_run_view(run,0,0,innerWidth,innerHeight,1);
function present(){
  if(run.finished){state.finished=true;return;}
  relift_run_keys(run,0);
  const frame=relift_run_frame(run);
  if(frame){
    ++state.gameFrames;
    state.pixel=[...frame.rgb.subarray(0,3)];
    if(game.width!==frame.w) game.width=frame.w;
    if(game.height!==frame.h) game.height=frame.h;
    const image=g.createImageData(frame.w,frame.h);
    for(let s=0,d=0;s<frame.rgb.length;s+=3,d+=4){
      image.data[d]=frame.rgb[s]; image.data[d+1]=frame.rgb[s+1]; image.data[d+2]=frame.rgb[s+2]; image.data[d+3]=255;
    }
    g.putImageData(image,0,0);
  }
  for(let msg;(msg=relift_run_overlay(run));){
    state.opened=msg.width>0;
    if(!state.opened){o.clearRect(0,0,menu.width,menu.height);continue;}
    if(menu.width!==msg.width) menu.width=msg.width;
    if(menu.height!==msg.height) menu.height=msg.height;
    o.putImageData(new ImageData(new Uint8ClampedArray(msg.rgba),msg.w,msg.h),msg.x,msg.y);
    ++state.overlays;
  }
  requestAnimationFrame(present);
}
requestAnimationFrame(present);
</script>`;

await mkdir(output, { recursive: true });
const fixture = await readFile(program);
const server = createServer(async (req, res) => {
  try {
    const path = new URL(req.url, 'http://localhost').pathname;
    assert.match(path, /^\/[a-zA-Z0-9_./-]*$/);
    assert.ok(!path.includes('..'));
    let type, body;
    if (path === '/') [type, body] = ['text/html', html];
    else if (path === '/probe.wasm') [type, body] = ['application/wasm', fixture];
    else [type, body] = [path.endsWith('.ttf') ? 'font/ttf' : 'text/javascript', await readFile(sharedAsset(path) ?? new URL('.' + path, web))];
    res.writeHead(200, { 'content-type': type, 'cross-origin-opener-policy': 'same-origin', 'cross-origin-embedder-policy': 'require-corp' });
    res.end(body);
  } catch {
    res.writeHead(404);
    res.end();
  }
}).listen(0, '127.0.0.1');
await once(server, 'listening');
const profile = await mkdtemp(join(tmpdir(), 'chrome-'));
const chrome = spawn(browser, ['--headless=new', '--remote-debugging-pipe', '--no-first-run', '--disable-background-networking', `--user-data-dir=${profile}`, 'about:blank'], { stdio: ['ignore', 'ignore', 'inherit', 'pipe', 'pipe'] });
const exited = once(chrome, 'exit');
const pending = new Map();
let sequence = 0, buffer = '', sessionId;
chrome.stdio[4].setEncoding('utf8').on('data', bytes => {
  const lines = (buffer + bytes).split('\0');
  buffer = lines.pop();
  for (const line of lines) {
    const event = JSON.parse(line);
    if (pending.has(event.id)) {
      pending.get(event.id)(event);
      pending.delete(event.id);
    }
  }
});
async function send(method, params = {}, root = false) {
  const id = ++sequence;
  let timer;
  const reply = new Promise((done, fail) => {
    timer = setTimeout(() => fail(Error(`CDP timeout: ${method}`)), 18000);
    pending.set(id, done);
  });
  chrome.stdio[3].write(JSON.stringify({ id, method, params, ...(!root && sessionId ? { sessionId } : {}) }) + '\0');
  try {
    const { result, error } = await reply;
    assert.ok(!error, JSON.stringify(error));
    return result;
  } finally {
    clearTimeout(timer);
    pending.delete(id);
  }
}
async function evaluate(expression) {
  const { result, exceptionDetails } = await send('Runtime.evaluate', { expression, returnByValue: true, awaitPromise: true });
  assert.ok(!exceptionDetails, JSON.stringify(exceptionDetails));
  return result.value;
}
const until = (where, label) => evaluate(`new Promise((ok, no) => {
  const deadline=performance.now()+12000;
  function tick(){if(${where}) ok(true); else if(performance.now()>deadline) no(Error(${JSON.stringify(label)}));else requestAnimationFrame(tick);}
  tick();
})`);
const scheme = value => send('Emulation.setEmulatedMedia', { features: [{ name: 'prefers-color-scheme', value }] });
async function shot(name) {
  const { data } = await send('Page.captureScreenshot', { format: 'png' });
  await writeFile(resolve(output, name + '.png'), Buffer.from(data, 'base64'));
}
async function key(code) {
  const windowsVirtualKeyCode = { F1: 112, Tab: 9, Enter: 13, Escape: 27, ArrowUp: 38, ArrowDown: 40 }[code];
  const prior = await evaluate('proof.overlays');
  for (const type of ['rawKeyDown', 'keyUp'])
    await send('Input.dispatchKeyEvent', { type, key: code, code, windowsVirtualKeyCode });
  if (code !== 'F1')
    await until(`proof.overlays>${prior}`, `menu reaction to ${code}`);
}
async function load(width, height, theme) {
  if (await evaluate('Boolean(window.proof)')) {
    await evaluate('proof.stop()');
    await until('proof.finished', 'waiting for the previous run to finish and release saved data');
  }
  await send('Emulation.setDeviceMetricsOverride', { width, height, deviceScaleFactor: 1, mobile: false });
  await scheme(theme);
  await send('Page.navigate', { url: `http://127.0.0.1:${server.address().port}/` });
  await until('window.proof?.gameFrames > 2', 'waiting for the authored guest to paint');
  return evaluate('proof.pixel');
}
async function controls() {
  await key('F1');
  await until('proof.opened && proof.overlays > 0', 'real pause sheet');
  await key('Enter');
  for (const [index, code] of ['Tab','Tab','Tab'].entries()) {
    await shot(`navigate-${index}`);
    await key(code);
  }
}
try {
  const { targetId } = await send('Target.createTarget', { url: 'about:blank' });
  ({ sessionId } = await send('Target.attachToTarget', { targetId, flatten: true }));
  if (mode === '--theme-only') {
    await load(1024, 640, 'dark');
    await key('F1');
    await until('proof.opened && proof.overlays > 0', 'real pause sheet');
    await key('Enter');
    await until('proof.palette().dark > 1000', 'initial dark menu');
    const frame = await evaluate('proof.gameFrames');
    await scheme('light');
    await until('proof.palette().light > 1000', 'live light theme did not repaint the open menu');
    await shot('live-theme-light');
    await scheme('dark');
    await until('proof.palette().dark > 1000', 'live dark theme did not repaint the open menu');
    await shot('live-theme-dark');
    assert.equal(await evaluate('proof.gameFrames'), frame, 'theme changes must not advance guest frames');
  } else {
    assert.deepEqual(await load(1024, 640, 'light'), [0, 0, 255], 'default six-button pad IDs');
    await controls();
    await until('proof.palette().light > 1000', 'light Genesis Controls palette');
    await shot('desktop-controls-light');
    await key('Enter');
    await shot('desktop-chooser-light');
    for (let i = 0; i < 3; i++) await key('ArrowDown');
    await key('Enter');
    await key('Escape');
    await key('ArrowDown');
    await key('Enter');
    for (let i = 0; i < 6; i++) await key('ArrowDown');
    await shot('desktop-controller-2-choices-light');
    await key('ArrowUp');
    await key('ArrowUp');
    await key('Enter');
    await key('F1');
    await until('!proof.opened && proof.gameFrames > 8', 'resume and flush saved choices');
    assert.deepEqual(await load(1024, 640, 'dark'), [0, 255, 0], 'Sports Pad and Mega Mouse IDs after reload');
    await controls();
    await until('proof.palette().dark > 1000', 'dark Genesis Controls palette');
    await shot('desktop-controls-dark');
    await key('Enter');
    await shot('desktop-chooser-dark');
    for (const color of ['light', 'dark']) {
      assert.deepEqual(await load(390, 844, color), [0, 255, 0]);
      await controls();
      await shot(`phone-controls-${color}`);
      await key('Enter');
      await shot(`phone-chooser-${color}`);
    }
    for (let i = 0; i < 8; i++) await key('ArrowDown');
    await key('Enter');
    await key('Escape');
    await shot('phone-ea-four-way-play-dark');
    console.log('Chrome: defaults, independent saved selections, restart IDs, EA paired rows, desktop and phone captures in both schemes');
  }
} finally {
  await send('Browser.close', {}, true).catch(() => chrome.kill());
  await exited;
  server.close();
  await rm(profile, { recursive: true, force: true });
}