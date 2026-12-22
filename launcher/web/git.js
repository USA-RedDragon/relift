// Anonymous browser checkout. Only Git object IDs cross the wire, never local files.
const utf8 = new TextDecoder('utf-8', {fatal:true, ignoreBOM:true});
const encode = s => new TextEncoder().encode(s);
const hex = bytes => Array.from(bytes,b=>b.toString(16).padStart(2,'0')).join('');
const oid = /^[a-f0-9]{40}$/;
// Working storage for a wasm32 build, not a limit on the sum of paths
// (many paths can share one blob). Never trust an advertised size alone.
const addressSpace = 2**32 - 1;

// Stage unknown-size responses through the browser's Blob store rather
// than retaining every network/decompression chunk on the JS heap.
async function read(stream, max) {
  const bounded = stream.pipeThrough(new TransformStream({
    transform(chunk, controller) {
      if ((max -= chunk.length)<0) throw Error('Git checkout exceeds available working memory');
      controller.enqueue(chunk);
    },
  }));
  const blob = await new Response(bounded).blob();
  return new Uint8Array(await blob.arrayBuffer());
}

async function digest(bytes) {
  return hex(new Uint8Array(await crypto.subtle.digest('SHA-1', bytes)));
}

async function inflate(bytes, max, target) {
  const stream = new Blob([bytes]).stream().pipeThrough(new DecompressionStream('deflate'));
  if (!target) return read(stream,max);
  // Pack entry sizes were checked against the deflate codes. Write into
  // the final object buffer as data arrives, without a second full copy.
  let pos = 0;
  await stream.pipeTo(new WritableStream({
    write(chunk) {
      if (pos+chunk.length>target.length) throw Error('Invalid Git object size');
      target.set(chunk,pos);
      pos += chunk.length;
    },
  }));
  if (pos!==target.length) throw Error('Invalid Git object size');
  return target;
}

/** Returns the pinned commit and relift_build's projectFiles array. */
export async function fetchGitProject(input) {
  try {
    return await fetchProject(input);
  } catch (error) {
    if (error instanceof RangeError) throw Error('Not enough browser memory for Git checkout', {cause:error});
    throw error;
  }
}

async function fetchProject(input) {
  if (!/^https?:\/\//i.test(input)) throw Error('Browser Git requires HTTP(S); SSH is unavailable. Use a local ZIP instead.');
  const url = new URL(input);
  if (url.username || url.password || url.search || url.hash) throw Error('Use a public Git URL without credentials, query or fragment');
  const base = url.href.replace(/\/+$/, '');
  let budget = addressSpace;
  async function request(path, options = {}, allowMissing = false) {
    const res = await fetch(`${base}/${path}`, {
      credentials:'omit', redirect:'error', referrerPolicy:'no-referrer', cache:'no-store',
      mode:'cors', signal:AbortSignal.timeout(30000), ...options,
    }).catch(() => { throw Error('Git network request failed. Check CORS, HTTPS and the direct repository URL or use a local ZIP.'); });
    if (allowMissing && res.status===404) {
      await res.body?.cancel();
      return null;
    }
    if (!res.ok || !res.body) throw Error(`Git HTTP ${res.status} for ${path}`);
    return read(res.body,budget);
  }
  const refs = utf8.decode(await request('info/refs?service=git-upload-pack'));
  if (refs.startsWith('001e# service=git-upload-pack')) {
    const commit = refs.match(/\n0000[0-9a-f]{4}([0-9a-f]{40}) HEAD\x00/)?.[1];
    if (!commit || !refs.includes(' shallow')) throw Error('Git remote requires a SHA-1 HEAD and shallow fetch support');
    const pkt = line => (line.length+4).toString(16).padStart(4,'0')+line;
    const body = pkt(`want ${commit}\n`) + pkt('deepen 1\n') + '0000' + pkt('done\n');
    const response = await request('git-upload-pack', {method:'POST',body,headers:{
      'Content-Type':'application/x-git-upload-pack-request',Accept:'application/x-git-upload-pack-result',
    }});
    const marker = encode('0008NAK\n');
    const start = response.findIndex((_,i)=>marker.every((b,j)=>response[i+j]===b));
    if (start<0) throw Error('Git remote refused shallow fetch');
    const {unpack} = await import('./git-pack.js');
    const object = await unpack(response.subarray(start+marker.length),{digest,hex,inflate,encode,limit:budget-response.length});
    return checkout(commit,object);
  }
  // Strip the line ending only; Unicode whitespace can distinguish two refs.
  const head = utf8.decode(await request('HEAD')).replace(/\r?\n$/, '');
  const commit = head.startsWith('ref: ')
    ? refs.split(/\r?\n/).find(line=>line.slice(40)==='\t'+head.slice(5))?.slice(0,40)
    : head;
  if (!commit || !oid.test(commit)) throw Error('Git remote has no SHA-1 default HEAD');
  const cache = new Map();
  // Static HTTP may mix loose objects with several self-contained packs.
  // Keep the iterator across tree visits; fetch each pack at most once.
  let packs;
  async function packed(id) {
    if (!packs) {
      const list = utf8.decode(await request('objects/info/packs'));
      const names = new Set();
      for (const line of list.split(/\r?\n/)) {
        if (!line) continue;
        const match = /^P pack-([a-f0-9]{40})\.pack$/.exec(line);
        if (!match) throw Error('Invalid Git pack list');
        names.add(match[1]);
      }
      packs = names.values();
    }
    const {unpackRecords} = await import('./git-pack.js');
    while (!cache.has(id)) {
      const {value:name,done} = packs.next();
      if (done) throw Error('Missing Git object');
      const pack = await request(`objects/pack/pack-${name}.pack`);
      if (hex(pack.subarray(-20))!==name) throw Error('Invalid Git pack name');
      const records = await unpackRecords(pack,{digest,hex,inflate,encode,limit:budget-pack.length});
      for (const [key,record] of records) {
        if (cache.has(key)) continue;
        budget -= record.bytes.buffer.byteLength;
        if (budget<0) throw Error('Git pack too large');
        cache.set(key,record);
      }
    }
  }
  async function object(id,type) {
    if (!cache.has(id)) {
      const compressed = await request(`objects/${id.slice(0,2)}/${id.slice(2)}`,{},true);
      if (compressed===null) await packed(id);
      else {
        const raw = await inflate(compressed,budget-compressed.length);
        const end = raw.indexOf(0);
        if (end<0 || await digest(raw) !== id || utf8.decode(raw.subarray(0,end)) !== `${type} ${raw.length-end-1}`) throw Error('Invalid Git object');
        budget -= raw.length;
        cache.set(id,{type,bytes:raw.subarray(end+1)});
      }
    }
    const record = cache.get(id);
    if (record.type!==type) throw Error('Invalid Git object type');
    return record.bytes;
  }
  return checkout(commit,object);
}

async function checkout(commit,object) {
  const root = utf8.decode((await object(commit,'commit')).subarray(0,46));
  if (!/^tree [a-f0-9]{40}\n$/.test(root)) throw Error('Invalid Git commit');
  const files = [];
  let count = 0;
  async function visit(id,prefix,depth) {
    if (depth > 64) throw Error('Git tree too deep');
    const tree = await object(id,'tree');
    const seen = new Set();
    for (let pos = 0; pos < tree.length;) {
      const end = tree.indexOf(0,pos);
      if (end < pos || end+21 > tree.length || ++count > 20000) throw Error('Invalid or oversized Git tree');
      const entry = utf8.decode(tree.subarray(pos,end));
      const mode = entry.split(' ')[0];
      const name = entry.slice(mode.length+1);
      if (!name || /[\\/:\x00-\x1f]/.test(name) || ['.','..','.git'].includes(name.toLowerCase()) || seen.has(name)) throw Error('Unsafe Git path');
      seen.add(name);
      const child = hex(tree.subarray(end+1,end+21));
      pos = end+21;
      const path = prefix+name;
      if (mode === '40000') await visit(child,path+'/',depth+1);
      else {
        if (!['100644','100755'].includes(mode)) throw Error('Git symlinks and submodules are unsupported');
        const bytes = await object(child,'blob');
        files.push({path,bytes});
      }
    }
  }
  await visit(root.slice(5,45),'',0);
  if (!files.some(f=>f.path === 'relift.toml')) throw Error('Missing root relift.toml');
  return {commit,files};
}