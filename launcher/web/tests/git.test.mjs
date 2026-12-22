import test from 'node:test';
import { createHash } from 'node:crypto';
import { deflateSync, inflateSync } from 'node:zlib';
import { unpack } from '../git-pack.js';
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtempSync, rmSync, mkdirSync, writeFileSync, readFileSync, truncateSync } from 'node:fs';
import { createServer } from 'node:http';
import { devNull } from 'node:os';
import { fetchGitProject } from '../git.js';

// A hook's GIT_DIR and GIT_WORK_TREE can redirect even `git init` out of cwd.
function fixtureGit(cwd, args, input) {
  const env = Object.fromEntries(Object.entries(process.env).filter(([key]) => !/^GIT_/i.test(key)));
  env.GIT_CONFIG_GLOBAL = devNull;
  env.GIT_CONFIG_NOSYSTEM = '1';
  return execFileSync('git', args, {cwd, input, env, stdio:'pipe'});
}

test('read a Git HTTP default branch and project tree without credentials', async t => {
  const cwd = mkdtempSync('./git-test-');
  t.after(() => rmSync(cwd, {recursive:true, force:true}));
  const git = (...args) => fixtureGit(cwd, args).toString().trim();
  git('init', '-q', '-b', 'topic');
  mkdirSync(`${cwd}/src`);
  writeFileSync(`${cwd}/src/x`, Buffer.from([0,255]));
  writeFileSync(`${cwd}/relift.toml`, 'name="test"');
  git('add','.');
  git('-c','user.name=test','-c','user.email=test@example.invalid','commit','-qm','fixture');
  git('update-server-info');
  const server = createServer((req,res) => {
    res.setHeader('Access-Control-Allow-Origin','*');
    assert.equal(req.headers.cookie, undefined);
    assert.equal(req.headers.authorization, undefined);
    if (req.url === '/smart/info/refs?service=git-upload-pack') {
      res.write('001e# service=git-upload-pack\n0000');
      return res.end(fixtureGit(cwd,['upload-pack','--stateless-rpc','--advertise-refs','.git']));
    }
    if (req.url === '/smart/git-upload-pack') {
      assert.equal(req.method,'POST');
      const chunks = [];
      req.on('data',chunk=>chunks.push(chunk));
      req.on('end',()=>{
        const input = Buffer.concat(chunks);
        assert.match(input.toString(),/^0032want [0-9a-f]{40}\n000ddeepen 1\n00000009done\n$/);
        res.end(fixtureGit(cwd,['upload-pack','--stateless-rpc','.git'],input));
      });
      return;
    }
    assert.equal(req.method,'GET');
    const path = new URL(req.url,'http://localhost').pathname;
    if (!/^\/(HEAD|info\/refs|objects\/[a-f0-9]{2}\/[a-f0-9]{38})$/.test(path)) return res.writeHead(404).end();
    res.end(readFileSync(`${cwd}/.git${path}`));
  });
  await new Promise(resolve => server.listen(0,'127.0.0.1',resolve));
  t.after(() => server.close());
  const url = `http://127.0.0.1:${server.address().port}`;
  const result = await fetchGitProject(url);
  assert.equal(result.commit, git('rev-parse','HEAD'));
  assert.deepEqual(result.files.map(f=>[f.path,Array.from(f.bytes)]), [['relift.toml',Array.from(Buffer.from('name="test"'))],['src/x',[0,255]]]);
  assert.deepEqual(await fetchGitProject(url+'/smart'), result);
  // A shallow upload can delta-compress similar files even with no history.
  const common = 'line of shared data\n'.repeat(8000);
  writeFileSync(`${cwd}/a`, common+'first');
  writeFileSync(`${cwd}/b`, common+'second');
  git('add','.');
  git('-c','user.name=test','-c','user.email=test@example.invalid','commit','-qm','similar files');
  const similar = await fetchGitProject(url+'/smart');
  assert.equal(similar.commit,git('rev-parse','HEAD'));
  assert.deepEqual(similar.files.slice(0,2).map(f=>Buffer.from(f.bytes).toString()),[common+'first',common+'second']);
  // Repeated paths reference a single blob. Neither the wire data nor the
  // live objects need 65 MiB of storage for this project.
  writeFileSync(`${cwd}/large`,Buffer.alloc(1024*1024,42));
  git('add','large');
  const id = git('rev-parse',':large');
  for (let i=0;i<64;i++) git('update-index','--add','--cacheinfo',`100644,${id},alias${i}`);
  git('-c','user.name=test','-c','user.email=test@example.invalid','commit','-qm','aliased blobs');
  const large = await fetchGitProject(url+'/smart');
  assert.equal(large.files.filter(f=>f.bytes.length===1024*1024).length,65);
  assert.ok(large.files.filter(f=>f.path.startsWith('alias')).every(f=>f.bytes[0]===42));
  // Also cross the old ceiling with a single distinct blob. The sparse
  // working file and Git's compressed object take little space on disk.
  writeFileSync(`${cwd}/single`,Buffer.from([123]));
  const length = 65*1024*1024;
  truncateSync(`${cwd}/single`,length);
  git('add','single');
  git('-c','user.name=test','-c','user.email=test@example.invalid','commit','-qm','large blob');
  const one = (await fetchGitProject(url+'/smart')).files.find(f=>f.path==='single');
  assert.equal(one.bytes.length,length);
  assert.equal(one.bytes[0],123);
  assert.equal(one.bytes.at(-1),0);
  assert.equal(git('rev-parse','HEAD:single'), createHash('sha1').update(`blob ${length}\0`).update(one.bytes).digest('hex'));
  await assert.rejects(fetchGitProject('git@localhost:test.git'), /SSH/);
  await assert.rejects(fetchGitProject(url+'/missing'), /404/);
});
test('static Git finds mixed and fully packed trees without refetching packs', async t => {
  const cwd = mkdtempSync('./git-static-');
  t.after(()=>rmSync(cwd,{recursive:true,force:true}));
  const git = (...args)=>fixtureGit(cwd,args).toString().trim();
  git('init','-q','--object-format=sha1','-b','stable');
  function commit(name,bytes) {
    writeFileSync(`${cwd}/${name}`,bytes);
    git('add',name);
    git('-c','user.name=test','-c','user.email=test@example.invalid','commit','-qm',name);
  }
  commit('relift.toml','name="test"');
  git('repack','-ad');
  // A nonbreaking space is part of the branch name, not HEAD whitespace.
  git('checkout','-q','-b','stable\u00a0');
  commit('extra',Buffer.from([0,255]));
  const paths = [];
  let missing = 404;
  let servedPack;
  const server = createServer((req,res)=>{
    const path = new URL(req.url,'http://localhost').pathname;
    paths.push(path);
    assert.equal(req.method,'GET');
    assert.match(path,/^\/(HEAD|info\/refs|objects\/(info\/packs|pack\/pack-[0-9a-f]{40}\.pack|[a-f0-9]{2}\/[a-f0-9]{38}))$/);
    if (servedPack && path.endsWith('.pack')) return res.end(servedPack);
    try { res.end(readFileSync(`${cwd}/.git${path}`)); }
    catch (e) { if (e.code!=='ENOENT') throw e; res.writeHead(missing).end(); }
  });
  await new Promise(resolve=>server.listen(0,'127.0.0.1',resolve));
  t.after(()=>server.close());
  const url = `http://127.0.0.1:${server.address().port}`;
  const list = `${cwd}/.git/objects/info/packs`;
  for (const packs of [1,2]) {
    if (packs===2) git('repack','-d');
    git('update-server-info');
    const lines = readFileSync(list,'utf8').trim().split('\n');
    assert.equal(lines.length,packs);
    writeFileSync(list,[lines[0],...lines].join('\r\n')+'\r\n');
    paths.length = 0;
    const result = await fetchGitProject(url);
    assert.equal(result.commit,git('rev-parse','HEAD'));
    assert.deepEqual(result.files.map(f=>[f.path,Buffer.from(f.bytes)]),
      [['extra',Buffer.from([0,255])],['relift.toml',Buffer.from('name="test"')]]);
    assert.equal(paths.filter(p=>p==='/objects/info/packs').length,1);
    assert.equal(paths.filter(p=>p.endsWith('.pack')).length,packs);
    assert.equal(new Set(paths).size,paths.length);
  }
  paths.length = 0;
  missing = 403;
  await assert.rejects(fetchGitProject(url),/Git HTTP 403/);
  assert.ok(!paths.includes('/objects/info/packs'));
  missing = 404;
  const name = readFileSync(list,'utf8').split('\r')[0].slice(2);
  writeFileSync(list,`P ${name}\nP ../other.pack\n`);
  await assert.rejects(fetchGitProject(url),/Invalid Git pack list/);
  assert.ok(!paths.some(p=>p.endsWith('.pack')));
  // Valid contents under the wrong advertised name must not be trusted.
  const wrong = `pack-${'0'.repeat(40)}.pack`;
  writeFileSync(list,`P ${wrong}\n`);
  servedPack = readFileSync(`${cwd}/.git/objects/pack/${name}`);
  await assert.rejects(fetchGitProject(url),/Invalid Git pack name/);
  writeFileSync(list,`P ${name}\n`);
  servedPack[12] ^= 1;
  await assert.rejects(fetchGitProject(url),/Invalid Git pack$/);
});
const hex = bytes => Buffer.from(bytes).toString('hex');
const digest = bytes => createHash('sha1').update(bytes).digest('hex');
const options = {hex,digest,inflate:bytes=>inflateSync(bytes),encode:s=>Buffer.from(s),limit:1024*1024};
function pack(...entries) {
  const body = Buffer.concat([Buffer.from('PACK'),Buffer.from([0,0,0,2,0,0,0,entries.length]),...entries]);
  return Buffer.concat([body,Buffer.from(digest(body),'hex')]);
}

test('validate inflated size before allocating a claimed pack entry', async () => {
  const wrong = pack(Buffer.concat([Buffer.from([0x35]),deflateSync('abc')]));
  let inflated = false;
  await assert.rejects(unpack(wrong,{...options,inflate:bytes=>{
    inflated = true;
    return inflateSync(bytes);
  }}), /object size/);
  assert.equal(inflated,false);
});
test('read real Git offset and reference deltas with canonical blob IDs', async t => {
  const cwd = mkdtempSync('./git-pack-');
  t.after(()=>rmSync(cwd,{recursive:true,force:true}));
  const git = (args,input) => fixtureGit(cwd,args,input);
  git(['init','-q','--object-format=sha1']);
  const common = Array.from({length:5000},(_,i)=>`matching line ${i}\n`).join('');
  const blobs = ['first','second'].map(s=>Buffer.from(common+s));
  const ids = blobs.map(b=>git(['hash-object','-w','--stdin'],b).toString().trim());
  for (const ofs of [true,false]) {
    const bytes = git(['pack-objects','--stdout','--threads=1',ofs?'--delta-base-offset':'--no-delta-base-offset'],ids.join('\n')+'\n');
    writeFileSync(`${cwd}/test.pack`,bytes);
    git(['index-pack','test.pack']);
    const delta = git(['verify-pack','-v','test.idx']).toString().split('\n')
      .map(line=>line.split(/ +/)).find(row=>row[1]==='blob' && row.length===7);
    assert.ok(delta,'fixture must exercise a delta');
    assert.equal((bytes[Number(delta[4])]>>4)&7,ofs?6:7);
    const object = await unpack(bytes,options);
    for (const [i,id] of ids.entries()) assert.ok(blobs[i].equals(object(id,'blob')));
  }
});

function ref(base, program) {
  return Buffer.concat([Buffer.from([0x70+program.length]),Buffer.from(base,'hex'),deflateSync(Buffer.from(program))]);
}
const abc = Buffer.concat([Buffer.from([0x33]),deflateSync('abc')]);
const blobId = text => digest(Buffer.from(`blob ${text.length}\0${text}`));

test('resolve forward references and chained deltas with inherited type', async () => {
  const entries = pack(ref(blobId('abcd'),[4,3,0x91,1,3]),ref(blobId('abc'),[3,4,0x90,3,1,100]),abc);
  const get = await unpack(entries,options);
  assert.equal(Buffer.from(get(blobId('bcd'),'blob')).toString(),'bcd');
  assert.throws(()=>get(blobId('bcd'),'tree'),/Missing/);
});

test('reject corrupt deltas and charge reconstructed output to live storage', async () => {
  for (const program of [[2,3,0x90,3],[3,3,0],[3,3,0x91,2,3],[3,3,3,65],[3,2,0x90,3],[3,4,0x90,3],[3,3,0x90],[3,128]]) {
    await assert.rejects(unpack(pack(abc,ref(blobId('abc'),program)),options),/delta/);
  }
  await assert.rejects(unpack(pack(ref(blobId('abc'),[3,3,0x90,3])),options),/Missing Git delta base/);
  await assert.rejects(unpack(pack(abc,ref(blobId('abc'),[3,3,0x90,3])),{...options,limit:7}),/too large/);
});

test('delta scratch is reused across siblings instead of charging cumulative bytes', async () => {
  const base = blobId('abc');
  const siblings = pack(abc,ref(base,[3,2,0x90,2]),ref(base,[3,2,0x91,1,2]));
  const get = await unpack(siblings,{...options,limit:12}); // 3 + 2 + 2 retained, 5 scratch
  assert.ok(Buffer.from('ab').equals(get(blobId('ab'),'blob')));
  assert.ok(Buffer.from('bc').equals(get(blobId('bc'),'blob')));
});