// Git packs give inflated sizes only. Walk RFC 1951 codes to locate each
// zlib boundary; DecompressionStream does the actual decoding/checksum.
function zlibEnd(data,start,expected) {
  let size = 0;
  let bit = (start+2)*8;
  function take(n) {
    const p = Math.floor(bit/8);
    const word = data[p] | data[p+1]<<8 | data[p+2]<<16;
    const value = (word >>> (bit%8)) & ((1<<n)-1);
    bit += n;
    if (bit > data.length*8) throw Error('Truncated Git pack');
    return value;
  }
  function decoder(lengths) {
    const codes = new Map();
    let code = 1;
    for (let width=1; width<=15; width++) {
      code *= 2;
      lengths.forEach((n,i)=>{ if (n===width) codes.set(code++,i); });
    }
    return () => {
      let key = 1;
      while (key < 32768) {
        key = key*2 + take(1);
        if (codes.has(key)) return codes.get(key);
      }
      throw Error('Invalid Git pack Huffman code');
    };
  }
  let last;
  do {
    last = take(1);
    const type = take(2);
    if (type===0) {
      bit = Math.ceil(bit/8)*8;
      const len = take(16);
      take(16);
      bit += len*8;
      size += len;
      continue;
    }
    let literal, distance;
    if (type===1) {
      literal = decoder(Array.from({length:288},(_,i)=>i<144?8:i<256?9:i<280?7:8));
      distance = decoder(Array(32).fill(5));
    } else if (type===2) {
      const n = take(5)+257, d = take(5)+1, m = take(4)+4;
      const order = [16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15];
      const widths = Array(19).fill(0);
      for (let i=0;i<m;i++) widths[order[i]]=take(3);
      const next = decoder(widths), lengths = [];
      while (lengths.length < n+d) {
        const c = next();
        if (c<16) lengths.push(c);
        else lengths.push(...Array(c===16?take(2)+3:c===17?take(3)+3:take(7)+11).fill(c===16?lengths.at(-1):0));
      }
      literal = decoder(lengths.slice(0,n));
      distance = decoder(lengths.slice(n));
    } else throw Error('Invalid Git deflate block');
    for (;;) {
      const symbol = literal();
      if (symbol===256) break;
      if (symbol<256) {
        size++;
        continue;
      }
      if (symbol>285) throw Error('Invalid Git deflate length');
      // RFC 1951 section 3.2.5: each group of four lengths doubles
      // the step, except for the final special length (258).
      const extra = Math.max(0, ((symbol-257)>>2)-1);
      size += symbol===285 ? 258 : symbol<265 ? symbol-254 :
        3 + ((4+((symbol-257)&3))<<extra) + take(extra);
      take(Math.max(0,(distance()>>1)-1));
    }
  } while (!last);
  if (size!==expected) throw Error('Invalid Git object size');
  return Math.ceil(bit/8)+4;
}

// Pack sizes for deltas describe the instruction stream, not the resulting
// object. Validate both lengths and reserve the result before allocating it.
function applyDelta(base, program, allocate) {
  let pos = 0;
  function next() {
    if (pos >= program.length) throw Error('Truncated Git delta');
    return program[pos++];
  }
  function size() {
    let value = 0;
    for (let factor=1;factor<=2**49;factor*=128) {
      const b = next();
      value += (b&127)*factor;
      if (!(b&128) && Number.isSafeInteger(value)) return value;
    }
    throw Error('Invalid Git delta size');
  }
  if (size() !== base.length) throw Error('Invalid Git delta base size');
  const length = size();
  const startOps = pos;
  function walk(result) {
    pos = startOps;
    let written = 0;
    while (pos < program.length) {
      const op = next();
      if (!op) throw Error('Invalid Git delta opcode');
      let source, start, count;
      if (op&128) {
        source = base;
        start = count = 0;
        for (let i=0;i<4;i++) if (op & (1<<i)) start += next()*256**i;
        for (let i=0;i<3;i++) if (op & (16<<i)) count += next()*256**i;
        if (!count) count = 65536;
      } else {
        source = program;
        start = pos;
        count = op;
        pos += count;
      }
      if (start+count > source.length || written+count > length) throw Error('Invalid Git delta range');
      if (result) result.set(source.subarray(start,start+count),written);
      written += count;
    }
    if (written !== length) throw Error('Invalid Git delta result size');
  }
  // A short, corrupt program must not trigger a result-sized allocation.
  walk(null);
  const result = allocate(length);
  walk(result);
  return result;
}

export async function unpackRecords(pack,{digest,hex,inflate,encode,limit}) {
  const view = new DataView(pack.buffer,pack.byteOffset,pack.length);
  if (pack.length<32 || view.getUint32(0)!==0x5041434b || ![2,3].includes(view.getUint32(4)) ||
      await digest(pack.subarray(0,-20)) !== hex(pack.subarray(-20))) throw Error('Invalid Git pack');
  const data = pack.subarray(0,-20);
  let pos = 12;
  function next() {
    if (pos>=data.length) throw Error('Truncated Git pack');
    return data[pos++];
  }
  function reserve(size) {
    if (!Number.isSafeInteger(size) || size>limit) throw Error('Git pack too large');
    limit -= size;
  }
  // A reference delta can precede its base. Resolve dependants iteratively
  // by object ID (REF_DELTA) or pack entry position (OFS_DELTA).
  const records = new Map(), waiting = new Map(), ready = [];
  const count = view.getUint32(8);
  if (count>20000) throw Error('Git pack too large');
  for (let i=0;i<count;i++) {
    const offset = pos;
    let byte = next();
    const kind = (byte>>4)&7;
    const type = [null,'commit','tree','blob','tag'][kind];
    let size = byte&15;
    for (let factor=16;byte&128;factor*=128) {
      if (factor>2**52) throw Error('Invalid Git object size');
      byte = next();
      size += factor*(byte&127);
    }
    if (!Number.isSafeInteger(size) || size>limit) throw Error('Git pack too large');
    let base;
    if (kind===6) {
      byte = next();
      let distance = byte&127;
      while (byte&128) {
        byte = next();
        distance = (distance+1)*128+(byte&127);
        if (distance>offset) throw Error('Invalid Git delta offset');
      }
      base = offset-distance;
      if (!distance || base<12) throw Error('Invalid Git delta offset');
    } else if (kind===7) {
      base = hex(data.subarray(pos,pos+20));
      pos += 20;
    } else if (!type) throw Error('Invalid Git object type');
    const end = zlibEnd(data,pos,size);
    if (end>data.length) throw Error('Truncated Git pack');
    // Retain views of the compressed pack; inflate just one entry at a time.
    const entry = {offset,size,compressed:data.subarray(pos,end)};
    pos = end;
    if (type) ready.push({...entry,type});
    else {
      if (!waiting.has(base)) waiting.set(base,[]);
      waiting.get(base).push(entry);
    }
  }
  if (pos!==data.length) throw Error('Invalid Git pack length');
  while (ready.length) {
    const {offset,type,compressed,size,base} = ready.pop();
    let raw;
    function allocate(length) {
      reserve(length);
      const header = encode(`${type} ${length}\0`);
      raw = new Uint8Array(header.length+length);
      raw.set(header);
      return raw.subarray(header.length);
    }
    let bytes;
    if (base) {
      reserve(size);
      const program = await inflate(compressed,size,new Uint8Array(size));
      if (program.length!==size) throw Error('Invalid Git object size');
      bytes = applyDelta(base,program,allocate);
      limit += size; // the instruction stream is no longer live
    } else {
      bytes = allocate(size);
      const inflated = await inflate(compressed,size,bytes);
      if (inflated.length!==size) throw Error('Invalid Git object size');
      if (inflated!==bytes) bytes.set(inflated);
    }
    const id = await digest(raw);
    records.set(id,{type,bytes});
    for (const key of [offset,id]) {
      for (const delta of waiting.get(key) ?? []) {
        ready.push({...delta,type,base:bytes});
      }
      waiting.delete(key);
    }
  }
  if (waiting.size) throw Error('Missing Git delta base');
  return records;
}

export async function unpack(pack,options) {
  const records = await unpackRecords(pack,options);
  return (id,type)=>{
    const record = records.get(id);
    if (record?.type!==type) throw Error('Missing Git object');
    return record.bytes;
  };
}