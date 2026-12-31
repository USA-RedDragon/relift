import { sharedAsset } from './shared-asset.mjs';
import { createServer } from 'node:http';
import { readFileSync, mkdtempSync, rmSync } from 'node:fs';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { join, resolve } from 'node:path';
import assert from 'node:assert/strict';

const web = resolve(new URL('..', import.meta.url).pathname);
const visibility = !!process.env.VISIBILITY_WASM;
const fixture = readFileSync(process.env.VISIBILITY_WASM || process.env.GBA_RETRY_WASM);
const page = `<!doctype html><script type="module">
import {dataScope,saveData,loadData} from './data.js';
const bytes=await (await fetch('/fixture.wasm')).arrayBuffer();
const scope=await dataScope(await WebAssembly.compile(bytes),bytes);
const channel=new BroadcastChannel('failure-test');
let report; const retry=new Promise(r=>report=r);
channel.onmessage=({data})=>{if(data==='retry')report()};
window.seed=async()=>saveData('/data/cart.sav',Uint8Array.of(1),scope);
window.saved=async()=>{const data=new Map(await loadData(scope)).get('/data/cart.sav');return data?[data.length,data[0]]:null};
window.run=async()=>{
  const worker=new Worker('/test-run-worker.js',{type:'module'}), ctl=new SharedArrayBuffer(20);
  let exit; const done=new Promise((r,j)=>{worker.onmessage=({data})=>{if('exit' in data)r(data.exit);else if(data.error)j(Error(data.error))};worker.onerror=e=>j(Error(e.message))});
  worker.postMessage({bytes,sab:ctl});
  await retry;
  const previous=await saved();
  channel.postMessage('release');
  exit=await done;
  return {previous,exit,saved:await saved()};
};
window.ready=true;
</script>`;
const visibilityPage = `<!doctype html><script type="module">
import * as bridge from './bridge.js';
import {dataScope,loadData} from './data.js';
const bytes=await(await fetch('/fixture.wasm')).arrayBuffer();
const scope=await dataScope(await WebAssembly.compile(bytes),bytes);
const channel=new BroadcastChannel('save-observed');
window.commits=[]; channel.onmessage=({data})=>window.commits.push({name:data,at:performance.now()});
window.hiddenAt=null; addEventListener('visibilitychange',()=>{if(document.hidden)window.hiddenAt=performance.now()});
window.game=()=>new Promise((resolve,reject)=>{
  const r=bridge.relift_run(bytes,[]); window.gameRun=r; bridge.relift_run_keys(r,1);
  r.worker.addEventListener('message',({data})=>{if(data.video)resolve(true);else if(data.error||'exit'in data)reject(Error(JSON.stringify(data)))});
});
window.saved=async()=>[...(await loadData(scope))].filter(([p])=>p.endsWith('.sav')).map(([p,b])=>[p,b.length,b[0]]);
window.ready=true;
</script>`;
const observeRunWorker = `import '/actual-run-worker.js';const Original=Worker;globalThis.Worker=class extends Original{constructor(url,opts){super('/observe-save-worker.js',opts)}};`;
const observeSaveWorker = `import '/save-worker.js'; const ch=new BroadcastChannel('save-observed');const create=FileSystemFileHandle.prototype.createWritable;FileSystemFileHandle.prototype.createWritable=async function(...args){const s=await create.apply(this,args),name=this.name,close=s.close.bind(s);s.close=async()=>{await close();ch.postMessage(name)};return s};`;
const runWorker = `import '/run-worker.js'; const Original=Worker; globalThis.Worker=class extends Original {constructor(url,options){super('/test-save-worker.js',options)}};`;
const saveWorker = `import '/save-worker.js';
const channel=new BroadcastChannel('failure-test'); let release; const gate=new Promise(r=>release=r);
channel.onmessage=({data})=>{if(data==='release')release()};
const create=FileSystemFileHandle.prototype.createWritable; let attempts=0;
FileSystemFileHandle.prototype.createWritable=async function(...args){const s=await create.apply(this,args);if(this.name==='cart.sav'){const close=s.close.bind(s);s.close=async()=>{if(++attempts===1)throw Error('injected close failure');channel.postMessage('retry');await gate;return close()}}return s};`;
const server = createServer((req,res)=>{
  let body, type='text/javascript';
  if(req.url==='/') { body=visibility ? visibilityPage : page; type='text/html'; }
  else if(req.url==='/run-worker.js' && visibility) body=observeRunWorker;
  else if(req.url==='/actual-run-worker.js') body=readFileSync(join(web,'run-worker.js'));
  else if(req.url==='/observe-save-worker.js') body=observeSaveWorker;
  else if(req.url==='/fixture.wasm') { body=fixture; type='application/wasm'; }
  else if(req.url==='/test-run-worker.js') body=runWorker;
  else if(req.url==='/test-save-worker.js') body=saveWorker;
  else { try { const p=resolve(web,'.'+req.url); if(!p.startsWith(web+'/'))throw Error(); body=readFileSync(sharedAsset(req.url) ?? p); } catch {res.writeHead(404);return res.end()} }
  res.writeHead(200,{'Content-Type':type,'Cross-Origin-Opener-Policy':'same-origin','Cross-Origin-Embedder-Policy':'require-corp'});res.end(body);
});
await new Promise(r=>server.listen(0,'127.0.0.1',r));
const url=`http://127.0.0.1:${server.address().port}/`, profile=mkdtempSync(join(process.env.TMPDIR,'opfs-'));
const firefox=process.env.BROWSER==='firefox';
const browser=firefox?spawn('firefox',['--headless','--no-remote','--profile',profile,'--remote-debugging-port','0','about:blank'],{stdio:['ignore','ignore','pipe']}):spawn('chromium',['--headless','--no-sandbox','--disable-gpu','--remote-debugging-port=0',`--user-data-dir=${profile}`,url],{stdio:['ignore','ignore','pipe']});
const watchdog=setTimeout(()=>{console.error('browser test watchdog expired');browser.kill('SIGKILL');process.exit(1)},45000);let ws;
try {
  let output=''; const endpoint=await new Promise((ok,no)=>{browser.stderr.on('data',b=>{output+=b;const m=output.match(firefox?/WebDriver BiDi listening on (ws:\/\/\S+)/:/DevTools listening on (ws:\/\/\S+)/);if(m)ok(m[1])});browser.on('exit',c=>no(Error(`browser exited ${c}: ${output}`)))});
  let initialId;
  if(firefox)ws=new WebSocket(endpoint+'/session');else {const list=await(await fetch(endpoint.replace('ws:','http:').replace(/\/devtools\/browser\/.*/,'/json/list'))).json();const first=list.find(t=>t.type==='page');initialId=first.id;ws=new WebSocket(first.webSocketDebuggerUrl)}
  let seq=0;const pending=new Map();
  const connect=async socket=>{await once(socket,'open');socket.onmessage=({data})=>{const m=JSON.parse(data);if(pending.has(m.id)){const [ok,no]=pending.get(m.id);pending.delete(m.id);m.error?no(Error(JSON.stringify(m))):ok(m.result)}}};
  await connect(ws);
  const send=(method,params={})=>new Promise((ok,no)=>{const id=++seq;pending.set(id,[ok,no]);ws.send(JSON.stringify({id,method,params}))});
  let context;if(firefox){await send('session.new',{capabilities:{}});context=(await send('browsingContext.getTree')).contexts[0].context}
  const evaluate=async expression=>{if(firefox){const r=await send('script.evaluate',{expression:`Promise.resolve(${expression}).then(v=>JSON.stringify(v))`,target:{context},awaitPromise:true});if(r.type==='exception')throw Error(JSON.stringify(r.exceptionDetails));return r.result.type==='undefined'?undefined:JSON.parse(r.result.value)}const r=await send('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(r.exceptionDetails)throw Error(JSON.stringify(r.exceptionDetails));return r.result.value};
  const navigate=async()=>{if(firefox)await send('browsingContext.navigate',{context,url,wait:'complete'});else await send('Page.navigate',{url});await evaluate(`new Promise((r,j)=>{const check=()=>{if(window.ready)r(true);else setTimeout(check,20)};check();setTimeout(()=>j(Error('page initialization timed out')),10000)})`)};
  console.log('browser connected');
  await navigate(); console.log('page loaded');
  if (visibility) {
    assert.equal(await evaluate('game()'),true);
    assert.deepEqual(await evaluate('commits'),[]);
    let other;
    if (firefox) {
      other=(await send('browsingContext.create',{type:'tab'})).context;
      await send('browsingContext.activate',{context:other});
    } else {
      other=(await send('Target.createTarget',{url:'about:blank'})).targetId;
      await send('Target.activateTarget',{targetId:other});
    }
    const report=await evaluate(`new Promise((resolve,reject)=>{const end=performance.now()+5000;const check=()=>{const c=commits.find(c=>c.name.endsWith('.sav'));if(hiddenAt!==null&&c)resolve({hiddenAt,commitAt:c.at,hidden:document.hidden});else if(performance.now()>end)reject(Error(JSON.stringify({hiddenAt,commits})));else setTimeout(check,20)};check()})`);
    console.log('hide commit timing ms',report.commitAt-report.hiddenAt);
    assert.equal(report.hidden,true);assert.ok(report.commitAt-report.hiddenAt>=0 && report.commitAt-report.hiddenAt<500,JSON.stringify(report));
    const saved=await evaluate('saved()');assert.equal(saved.length,1);assert.equal(saved[0][1],32768);assert.equal(saved[0][2],90);
    if (firefox) { await send('browsingContext.close',{context}); context=other; }
    else {
      const list=await(await fetch(endpoint.replace('ws:','http:').replace(/\/devtools\/browser\/.*/,'/json/list'))).json();
      const socket=new WebSocket(list.find(t=>t.id===other).webSocketDebuggerUrl);
      await connect(socket); ws.close(); ws=socket;
      await send('Target.closeTarget',{targetId:initialId});
    }
    await navigate(); assert.deepEqual(await evaluate('saved()'),saved);
    console.log(`${firefox?'Firefox':'Chromium'} full GBA: real tab hide -> OPFS close ack <1s -> close original, fresh tab restored SRAM`);
  } else {
    assert.equal(await evaluate('seed()'),true); console.log('seed saved');
    assert.deepEqual(await evaluate('run()'),{previous:[1,1],exit:0,saved:[32768,90]}); console.log('retry completed');
    await navigate();assert.deepEqual(await evaluate('saved()'),[32768,90]);
    console.log(`${firefox?'Firefox':'Chromium'} real GBA: failed OPFS close preserved old bytes, dirty retry committed, reload restored bytes`);
  }
  if(!firefox)ws.send(JSON.stringify({id:++seq,method:'Browser.close'}));
} finally {clearTimeout(watchdog);ws?.close();if(browser.exitCode===null){browser.kill();await once(browser,'exit')}await new Promise(r=>server.close(r));rmSync(profile,{recursive:true,force:true})}
