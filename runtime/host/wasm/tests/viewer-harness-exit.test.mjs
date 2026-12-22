import {test} from 'node:test';
import assert from 'node:assert/strict';
import {mkdtempSync, writeFileSync, rmSync} from 'node:fs';
import {spawnSync} from 'node:child_process';
import {join} from 'node:path';
import {fileURLToPath} from 'node:url';

function probe(stall) {
    const tmp = mkdtempSync(join(process.env.TMPDIR, 'viewer-harness-test-'));
    try {
        const fake = `#!${process.execPath}\n` + `
const http=require('node:http'), crypto=require('node:crypto');
const server=http.createServer((req,res)=>res.end(JSON.stringify([{type:'page',id:'p',webSocketDebuggerUrl:'ws://127.0.0.1:'+server.address().port+'/page'}])));
server.on('upgrade',(req,socket)=>{
 const accept=crypto.createHash('sha1').update(req.headers['sec-websocket-key']+'258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest('base64');
 socket.write('HTTP/1.1 101 Switching Protocols\\r\\nUpgrade: websocket\\r\\nConnection: Upgrade\\r\\nSec-WebSocket-Accept: '+accept+'\\r\\n\\r\\n');
 socket.once('data',()=>{ if (!process.env.FAKE_STALL) process.exit(9); });
});
server.listen(0,'127.0.0.1',()=>console.error('DevTools listening on ws://127.0.0.1:'+server.address().port+'/devtools/browser/fake'));
`;
        writeFileSync(join(tmp, 'chromium'), fake, {mode: 0o755});
        const result = spawnSync(process.execPath, [fileURLToPath(new URL('./viewer-durability-browser.mjs', import.meta.url))], {
            env: {...process.env, PATH: tmp + ':' + process.env.PATH, BROWSER: 'chromium', GBA_GAME: '0',
                ...(stall ? {FAKE_STALL: '1', HARNESS_TIMEOUT_MS: '500'} : {})},
            timeout: 5000, encoding: 'utf8',
        });
        assert.notEqual(result.error?.code, 'ETIMEDOUT', 'harness hung after browser exit');
        assert.notEqual(result.status, 0);
        assert.match(result.stderr, stall ? /timed out/i : /browser|websocket|debugger/i);
    } finally { rmSync(tmp, {recursive:true, force:true}); }
}
test('browser exit while a debugger command is pending fails promptly', () => probe(false));
test('watchdog rejects a stalled debugger command and exits', () => probe(true));
