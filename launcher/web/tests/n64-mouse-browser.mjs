import { sharedAsset } from './shared-asset.mjs';
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdtemp, readFile, rm } from 'node:fs/promises';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { resolve, join } from 'node:path';

const [, , browser, program, webDir] = process.argv;
const web = new URL('file://' + resolve(webDir) + '/');
const html = `<!doctype html><meta charset="utf-8"><title>N64 SI test fixture</title>
<style>html,body{margin:0}canvas{width:320px;height:240px;display:block}</style><canvas id="game"></canvas>
<script type="module">
import {relift_run,relift_run_frame,relift_run_overlay,relift_run_stop,relift_run_view} from '/bridge.js';
const device = new URLSearchParams(location.search).get('device');
const config = new TextEncoder().encode(JSON.stringify({'n64.p1.device':device,'n64.p1.pak':'none'}));
const game = document.querySelector('#game');
const state = window.proof = { samples: [], captures: 0, outsideMoves: 0, pointer: [], menu: false };
for (const type of ['pointerdown', 'pointermove', 'pointerup', 'gotpointercapture', 'lostpointercapture']) {
  addEventListener(type, e => {
    state.pointer.push([type,e.clientX,e.clientY,e.buttons,e.target.id,game.hasPointerCapture(e.pointerId)]);
    if(state.pointer.length > 24) state.pointer.shift();
  });
}
game.addEventListener('gotpointercapture', () => ++state.captures);
game.addEventListener('pointermove', e => { if (e.clientX >= 320 && e.buttons) ++state.outsideMoves; });
const run = relift_run(new Uint8Array(await (await fetch('/probe.wasm')).arrayBuffer()), [['.relift-mods/options.json',config]]);
state.stop = () => relift_run_stop(run);
relift_run_view(run, 0, 0, 320, 240, 1);
function step(){
  if(run.finished){ state.finished=true; return; }
  const frame = relift_run_frame(run);
  if(frame && frame.h >= 240){
    const bytes = Array.from({length:16}, (_,i) => {
      const at = ((11+16*i)*frame.w+64)*3;
      return frame.rgb[at+1] === 0 && frame.rgb[at+2] === 0x43 ? frame.rgb[at] : -1;
    });
    if(bytes[0] === 0xA7 && bytes.every(n => n >= 0) && bytes[1] !== state.samples.at(-1)?.[1]) state.samples.push(bytes);
  }
  for(let overlay; (overlay=relift_run_overlay(run));) state.menu=overlay.width>0;
  requestAnimationFrame(step);
}
requestAnimationFrame(step);
</script>`;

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
const profile = await mkdtemp(join(tmpdir(), 'nmouse-'));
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
async function load(device) {
  if (await evaluate('Boolean(window.proof)')) {
    await evaluate('proof.stop()');
    await until('proof.finished', 'previous run stopped');
  }
  await send('Page.navigate', { url: `http://127.0.0.1:${server.address().port}/?device=${device}` });
  await until('window.proof?.samples.length >= 2', `authored SI scanout for ${device}`);
  return evaluate('proof.samples.at(-1)');
}
try {
  const { targetInfos } = await send('Target.getTargets', {}, true);
  const target = targetInfos.find(t => t.type === 'page');
  assert.ok(target, JSON.stringify(targetInfos));
  ({sessionId} = await send('Target.attachToTarget', {targetId:target.targetId, flatten: true}));
  await send('Page.bringToFront');
  await send('Emulation.setDeviceMetricsOverride', {width: 640, height: 480, deviceScaleFactor: 1, mobile: false});
  const pad = await load('controller');
  assert.deepEqual(pad.slice(2), [3,5,0,2,4,0,0,0,0,4,0,0,0,0]);
  await send('Input.dispatchKeyEvent', {type: 'keyDown', code: 'KeyX', key: 'x'});
  await until('proof.samples.at(-1)[7] === 0x80', 'controller A reaches SI');
  await send('Input.dispatchKeyEvent', {type: 'keyUp', code: 'KeyX', key: 'x'});
  await until('proof.samples.at(-1)[7] === 0', 'controller A release reaches SI');
  console.log('N64_MOUSE_BROWSER_CONTROLLER_OK');
  const mouse = await load('mouse');
  console.log('N64_MOUSE_BROWSER_ID', mouse.slice(2,6));
  assert.deepEqual(mouse.slice(2,6), [3,2,0,2], 'selected mouse identity through SI DMA');
  console.log('N64_MOUSE_BROWSER_ID_OK');
  const pointer = (type, x, y, button, buttons) => send('Input.dispatchMouseEvent', { type, x, y, button, buttons, clickCount: 1 });
  await pointer('mouseMoved', 80, 70, 'none', 0);
  await pointer('mousePressed', 80, 70, 'left', 1);
  await until('proof.samples.at(-1).slice(6,11).join() === "4,128,0,0,0"', 'left button reaches selected SI mouse');
  const before = await evaluate('proof.samples.length');
  await pointer('mouseMoved', 93, 79, 'left', 1);
  await until(`proof.samples.slice(${before}).some(s => s.slice(6).join() === '4,128,0,13,247,4,128,0,0,0')`, 'SI motion is signed and consumed once');
  console.log('N64_MOUSE_BROWSER_MOTION_INSIDE_OK');
  await pointer('mouseMoved', 327, 69, 'left', 1);
  try {
    await until('proof.captures > 0 && proof.outsideMoves > 0', 'captured motion crosses outside the canvas');
  } catch (error) {
    console.log('N64_MOUSE_CAPTURE_DIAGNOSTIC', JSON.stringify(await evaluate('({pointer:proof.pointer, captures:proof.captures, outsideMoves:proof.outsideMoves, width:innerWidth, sample:proof.samples.at(-1)})')));
    throw error;
  }
  await until(`proof.samples.slice(${before}).some(s => s.slice(6).join() === '4,128,0,127,10,4,128,0,0,0')`, 'captured movement reaches SI outside the canvas');
  await pointer('mouseReleased', 327, 69, 'left', 0);
  await until('proof.samples.at(-1).slice(6,11).join() === "4,0,0,0,0"', 'outside release reaches SI');
  await pointer('mouseMoved', 100, 100, 'none', 0);
  await pointer('mousePressed', 100, 100, 'right', 2);
  await until('proof.samples.at(-1).slice(6,11).join() === "4,64,0,0,0"', 'right button reaches selected SI mouse');
  await pointer('mouseReleased', 100, 100, 'right', 0);
  await until('proof.samples.at(-1).slice(6,11).join() === "4,0,0,0,0"', 'right release reaches SI');
  console.log('N64_MOUSE_BROWSER_MOTION_OK');
  await pointer('mousePressed', 100, 100, 'left', 1);
  await until('proof.samples.at(-1)[7] === 0x80', 'left held before pause');
  const pause = async () => {
    for (const type of ['rawKeyDown', 'keyUp'])
      await send('Input.dispatchKeyEvent', {type,code:'F1',key:'F1',windowsVirtualKeyCode:112});
  };
  await pause();
  await until('proof.menu', 'pause overlay opens');
  const pausedAt = await evaluate('proof.samples.length');
  await pause();
  await until(`!proof.menu && proof.samples.length > ${pausedAt} && proof.samples.at(-1)[7] === 0`, 'pause releases captured buttons before pointer-up');
  await pointer('mouseReleased', 100, 100, 'left', 0);
  console.log('N64_MOUSE_BROWSER_PAUSE_RELEASE_OK');
} finally {
  await send('Browser.close', {}, true).catch(() => chrome.kill());
  await exited;
  server.close();
  await rm(profile, { recursive: true, force: true });
}
