// A WASI preview1 host over an in-memory file tree. It runs one wasm command
// (relift, clang, wasm-ld, or a built program) to completion with chosen
// preopened folders, argv and environment, and returns its exit code and output.
// It holds no policy: the launcher decides what to stage and what to read back.
// Runs in a Worker (or Node for tests); never touches the network or the page.

const ESUCCESS = 0, EBADF = 8, EEXIST = 20, EFAULT = 21, EINVAL = 28, EIO = 29, EISDIR = 31, ENOENT = 44, ENOSYS = 52, ENOTDIR = 54, ENOTEMPTY = 55, ENOTSUP = 58, ESPIPE = 70;
const DIR = 3, FILE = 4, CHAR = 2, APPEND = 1;
const ALL = 0xffffffffffffffffn;
const CLOCK = 0, FD_READ = 1, FD_WRITE = 2, REALTIME = 0, MONOTONIC = 1, ABSTIME = 1;
const SUBSCRIPTION_BYTES = 48, EVENT_BYTES = 32;
const clockNs = id => BigInt(Math.floor((id === REALTIME ? Date.now() : performance.now()) * 1e6));
const waitMs = ns => Math.min(0x7fffffff, Math.ceil(Number(ns) / 1e6));

export function normalize(path) {
  const out = [];
  for (const part of path.split('/')) {
    if (part === '' || part === '.') continue;
    if (part === '..') out.pop();
    else out.push(part);
  }
  return '/' + out.join('/');
}

export class Tree {
  constructor() { this.files = new Map(); this.lazy = new Map(); this.dirs = new Set(['/']); this.inodes = new Map(); this.watching = null; this.changed = new Set(); }
  /** Notify fn(path, bytes) at flush. A returned write promise accompanies any
   * subsequent fn(oldPath, null, writePromise) for that rename. */
  watch(prefix, fn, { durable = false } = {}) {
    prefix = normalize(prefix) + '/';
    const published = new Set([...this.files.keys(), ...this.lazy.keys()].filter((p) => p.startsWith(prefix)));
    this.watching = { prefix, fn, published, retire: new Map(), durable };
  }
  persist(path, bytes = this.files.get(path) ?? null) {
    const w = this.watching;
    if (!w?.durable || !path?.startsWith(w.prefix)) return true;
    try { return w.fn(path, bytes) === true; } catch { return false; }
  }
  sync(path) {
    if (!this.watching?.durable || !path) return true;
    for (const p of this.changed) {
      if (p !== path && !p.startsWith(path + '/')) continue;
      if (!this.persist(p)) return false;
      this.changed.delete(p);
      if (this.files.has(p)) this.watching.published.add(p);
      else this.watching.published.delete(p);
    }
    return true;
  }
  flush() {
    if (!this.watching) return;
    if (this.watching.durable) return this.sync(this.watching.prefix.slice(0, -1));
    const { fn, published, retire } = this.watching;
    for (const p of this.changed) {
      const bytes = this.files.get(p) ?? null;
      const saved = fn(p, bytes);
      if (bytes === null) { published.delete(p); continue; }
      published.add(p);
      for (const source of retire.get(p) ?? []) {
        if (this.files.has(source)) continue; // The guest reused the old name.
        // Async sinks can condition deletion on the destination's write result.
        if (saved instanceof Promise) fn(source, null, saved);
        else fn(source, null);
      }
    }
    retire.clear();
    this.changed.clear();
  }
  /** A stable inode per path: clang drops "duplicate" directories by (device, inode). */
  inode(path) {
    path = normalize(path);
    if (!this.inodes.has(path)) this.inodes.set(path, BigInt(this.inodes.size + 2));
    return this.inodes.get(path);
  }
  mkdir(path) {
    path = normalize(path);
    for (let p = path; p !== '/'; p = p.slice(0, p.lastIndexOf('/')) || '/') this.dirs.add(p);
  }
  write(path, bytes) { path = normalize(path); this.mkdir(path.slice(0, path.lastIndexOf('/')) || '/'); this.dropLazy(path); this.files.set(path, bytes); }
  /** A file read on demand: entry is {size, read(offset, length) -> Uint8Array, close()}. */
  writeLazy(path, entry) { path = normalize(path); this.mkdir(path.slice(0, path.lastIndexOf('/')) || '/'); this.dropLazy(path); this.files.delete(path); this.lazy.set(path, entry); }
  dropLazy(path) { const entry = this.lazy.get(path); this.lazy.delete(path); entry?.close(); }
  /** Read a lazy file whole into memory and make it an ordinary file; its source is closed. */
  materialize(path) {
    path = normalize(path);
    const entry = this.lazy.get(path);
    if (!entry) return this.files.get(path);
    const bytes = new Uint8Array(entry.size);
    for (let at = 0; at < bytes.length;) {
      const got = entry.read(at, bytes.length - at);
      if (!got.length) throw new Error('Short read of ' + path);
      bytes.set(got, at);
      at += got.length;
    }
    this.dropLazy(path);
    this.files.set(path, bytes);
    return bytes;
  }
  closeLazy() { for (const path of [...this.lazy.keys()]) this.dropLazy(path); }
  read(path) { path = normalize(path); return this.lazy.has(path) ? this.materialize(path) : this.files.get(path); }
  isDir(path) { return this.dirs.has(normalize(path)); }
  isFile(path) { path = normalize(path); return this.files.has(path) || this.lazy.has(path); }
  list(path) {
    path = normalize(path);
    const prefix = path === '/' ? '/' : path + '/', names = new Set();
    for (const p of [...this.files.keys(), ...this.lazy.keys(), ...this.dirs]) {
      if (p !== path && p.startsWith(prefix)) names.add(p.slice(prefix.length).split('/')[0]);
    }
    return [...names].sort();
  }
  remove(path) {
    path = normalize(path);
    const prefix = path + '/';
    this.files.delete(path);
    for (const p of [...this.files.keys()]) if (p.startsWith(prefix)) this.files.delete(p);
    for (const p of [...this.lazy.keys()]) if (p === path || p.startsWith(prefix)) this.dropLazy(p);
    for (const p of [...this.dirs]) if (p === path || p.startsWith(prefix)) this.dirs.delete(p);
  }
}

class Exit { constructor(code) { this.code = code; } }

/** Run `module` as a command. `preopens` maps guest names to tree folders. */
export async function runWasi({ module, args, tree, preopens, env = {}, stdin = new Uint8Array(0), cwd, devices = {}, onExports }) {
  const text = new TextDecoder(), enc = new TextEncoder();
  let memory, out = [], err = [], inPos = 0;
  const argv = args.map((a) => enc.encode(a + '\0'));
  const envv = Object.entries(env).map(([k, v]) => enc.encode(k + '=' + v + '\0'));
  const mem = () => new Uint8Array(memory.buffer), view = () => new DataView(memory.buffer);
  // fd 0-2 stdio, then one per preopen, then opened files.
  const fds = new Map();
  const names = Object.keys(preopens);
  names.forEach((n, i) => fds.set(3 + i, { kind: 'dir', path: normalize(preopens[n]), guest: n }));
  let next = 3 + names.length;

  const resolve = (fd, ptr, len) => {
    const bytes = new Uint8Array(memory.buffer, ptr, len);
    const rel = text.decode(bytes.buffer instanceof ArrayBuffer ? bytes : bytes.slice());
    const base = fds.get(fd);
    if (!base || base.kind !== 'dir') return null;
    return normalize(base.path + '/' + rel);
  };
  const filestat = (p, size, type, path) => {
    const v = view();
    mem().fill(0, p, p + 64);
    v.setBigUint64(p + 8, path === undefined ? 1n : tree.inode(path), true);
    v.setUint8(p + 16, type); v.setBigUint64(p + 24, 1n, true); v.setBigUint64(p + 32, BigInt(size), true);
  };
  const iovs = (ptr, n) => {
    const v = view(), list = [];
    for (let i = 0; i < n; i++) list.push([v.getUint32(ptr + i * 8, true), v.getUint32(ptr + i * 8 + 4, true)]);
    return list;
  };
  const grow = (f, need) => {
    if (need > f.buf.length) {
      const bigger = new Uint8Array(Math.max(need, f.buf.length * 2, 4096));
      bigger.set(f.buf.subarray(0, f.len)); f.buf = bigger;
    }
  };
  const markChanged = (path) => {
    if (tree.watching && path.startsWith(tree.watching.prefix)) tree.changed.add(path);
  };
  const detach = (path) => {
    for (const f of fds.values()) if (f.kind === 'file' && f.path === path) f.path = undefined;
  };
  const settle = (f) => {
    if (!f.lazy) return true;
    const entry = f.lazy;
    let bytes;
    try { bytes = tree.materialize(f.path); } catch { return false; }
    for (const other of fds.values()) {
      if (other.kind === 'file' && other.lazy === entry) { other.lazy = undefined; other.buf = bytes; other.len = bytes.length; }
    }
    return true;
  };
  const settlePath = (path, keep) => {
    const entry = tree.lazy.get(path);
    if (!entry) return true;
    const open = [...fds.values()].find((f) => f.kind === 'file' && f.lazy === entry);
    if (open) return settle(open);
    if (keep) {
      try { tree.materialize(path); } catch { return false; }
    } else tree.dropLazy(path);
    return true;
  };
  // Publish at mutation time only. Close and exit must never replay stale file data.
  const commit = (f) => {
    if (f.path === undefined) return;
    const previous = tree.files.get(f.path);
    // Other opens keep independent offsets, but see the same length and storage.
    if (previous && (previous.length !== f.len || previous.buffer !== f.buf.buffer)) {
      for (const other of fds.values()) {
        if (other.kind === 'file' && other.path === f.path) {
          other.buf = f.buf;
          other.len = f.len;
        }
      }
    }
    tree.files.set(f.path, f.buf.subarray(0, f.len));
    markChanged(f.path);
  };

  let sleepWord;
  const poll = (input, output, n, count, asyncWait) => {
    input >>>= 0; output >>>= 0; n >>>= 0; count >>>= 0;
    const v = view(), end = v.byteLength;
    if (!n) return EINVAL;
    if (input + n * SUBSCRIPTION_BYTES > end || output + n * EVENT_BYTES > end || count + 4 > end) return EFAULT;
    const subs = [];
    const start = clockNs(MONOTONIC);
    for (let i = 0; i < n; i++) {
      const p = input + i * SUBSCRIPTION_BYTES;
      const userdata = v.getBigUint64(p, true), type = v.getUint8(p + 8);
      const id = v.getUint32(p + 16, true);
      if (type === FD_READ || type === FD_WRITE) {
        subs.push({ userdata, type, error: id < 3 || fds.has(id) ? ENOTSUP : EBADF });
      } else if (type === CLOCK) {
        const flags = v.getUint16(p + 40, true);
        if ((id !== REALTIME && id !== MONOTONIC) || (flags & ~ABSTIME)) {
          subs.push({ userdata, type, error: EINVAL });
        } else {
          const timeout = v.getBigUint64(p + 24, true);
          subs.push({ userdata, type, clock: flags ? id : MONOTONIC, deadline: flags ? timeout : start + timeout });
        }
      } else return EINVAL;
    }
    const ready = (cannotWait = false) => {
      const now = [clockNs(REALTIME), clockNs(MONOTONIC)];
      const data = view(), bytes = mem();
      let written = 0, next;
      for (const sub of subs) {
        const left = sub.error ? 0n : sub.deadline - now[sub.clock];
        if (left > 0n && !cannotWait) {
          if (next === undefined || left < next) next = left;
          continue;
        }
        const p = output + written++ * EVENT_BYTES;
        bytes.fill(0, p, p + EVENT_BYTES);
        data.setBigUint64(p, sub.userdata, true);
        data.setUint16(p + 8, sub.error ?? (left > 0n ? ENOTSUP : 0), true);
        data.setUint8(p + 10, sub.type);
      }
      data.setUint32(count, written, true);
      return written ? undefined : next;
    };
    if (asyncWait) return (async () => {
      for (let left; (left = ready()) !== undefined;) await new Promise(resolve => setTimeout(resolve, waitMs(left)));
      return ESUCCESS;
    })();
    for (let left; (left = ready()) !== undefined;) {
      if (typeof document !== 'undefined' || typeof SharedArrayBuffer === 'undefined') {
        ready(true);
        break;
      }
      sleepWord ??= new Int32Array(new SharedArrayBuffer(4));
      try { Atomics.wait(sleepWord, 0, 0, waitMs(left)); }
      catch (e) {
        if (!(e instanceof TypeError)) throw e;
        ready(true);
        break;
      }
    }
    return ESUCCESS;
  };

  const wasi = {
    args_sizes_get(n, size) { view().setUint32(n, argv.length, true); view().setUint32(size, argv.reduce((a, s) => a + s.length, 0), true); return 0; },
    args_get(p, b) { for (const s of argv) { view().setUint32(p, b, true); mem().set(s, b); b += s.length; p += 4; } return 0; },
    environ_sizes_get(n, size) { view().setUint32(n, envv.length, true); view().setUint32(size, envv.reduce((a, s) => a + s.length, 0), true); return 0; },
    environ_get(p, b) { for (const s of envv) { view().setUint32(p, b, true); mem().set(s, b); b += s.length; p += 4; } return 0; },
    clock_time_get(id, _precision, p) {
      view().setBigUint64(p, clockNs(id), true);
      return 0;
    },
    clock_res_get(_id, p) { view().setBigUint64(p, 1000n, true); return 0; },
    random_get(p, n) { for (let i = 0; i < n; i += 65536) crypto.getRandomValues(new Uint8Array(memory.buffer, p + i, Math.min(n - i, 65536))); return 0; },
    sched_yield() { return 0; },
    poll_oneoff(inPtr, outPtr, n, count) { return poll(inPtr, outPtr, n, count, false); },
    proc_exit(code) { throw new Exit(code); },
    proc_raise() { return ENOSYS; },

    fd_prestat_get(fd, p) {
      const f = fds.get(fd);
      if (!f || f.guest === undefined) return EBADF;
      view().setUint8(p, 0); view().setUint32(p + 4, enc.encode(f.guest).length, true);
      return 0;
    },
    fd_prestat_dir_name(fd, p, n) {
      const f = fds.get(fd);
      if (!f || f.guest === undefined) return EBADF;
      mem().set(enc.encode(f.guest).subarray(0, n), p);
      return 0;
    },
    fd_fdstat_get(fd, p) {
      const f = fds.get(fd);
      if (fd < 3) { mem().fill(0, p, p + 24); mem()[p] = CHAR; view().setBigUint64(p + 8, ALL, true); return 0; }
      if (!f) return EBADF;
      mem().fill(0, p, p + 24);
      view().setUint8(p, f.kind === 'dir' ? DIR : FILE);
      view().setUint16(p + 2, f.append ? APPEND : 0, true);
      view().setBigUint64(p + 8, ALL, true); view().setBigUint64(p + 16, ALL, true);
      return 0;
    },
    fd_fdstat_set_flags(fd, flags) {
      const f = fds.get(fd);
      if (!f) return fd < 3 ? ENOSYS : EBADF;
      if (f.kind !== 'file' || (flags & ~APPEND)) return ENOSYS;
      f.append = !!(flags & APPEND);
      return ESUCCESS;
    },
    fd_fdstat_set_rights() { return ENOSYS; },
    fd_filestat_get(fd, p) {
      const f = fds.get(fd);
      if (fd < 3) { filestat(p, 0, CHAR); return 0; }
      if (!f) return EBADF;
      filestat(p, f.kind === 'dir' ? 0 : f.len, f.kind === 'dir' ? DIR : FILE, f.path);
      return 0;
    },
    fd_filestat_set_size(fd, size) {
      const f = fds.get(fd);
      if (!f || f.kind !== 'file') return EBADF;
      size = Number(size);
      if (size === f.len) return 0;
      if (!settle(f)) return EIO;
      grow(f, size); if (size > f.len) f.buf.fill(0, f.len, size); f.len = size; f.write = true; commit(f);
      return 0;
    },
    fd_filestat_set_times() { return ENOSYS; },
    fd_allocate() { return ENOSYS; },
    fd_advise() { return 0; },
    fd_sync(fd) { const f = fds.get(fd); if (!f) return fd < 3 ? 0 : EBADF; return tree.sync(f.path) ? 0 : EIO; },
    fd_datasync(fd) { return wasi.fd_sync(fd); },
    fd_close(fd) {
      const f = fds.get(fd);
      if (fd < 3) return 0;
      if (!f) return EBADF;
      fds.delete(fd);
      return 0;
    },
    fd_renumber(from, to) { const f = fds.get(from); if (!f) return EBADF; fds.set(to, f); fds.delete(from); return 0; },
    fd_seek(fd, offset, whence, p) {
      const f = fds.get(fd);
      if (fd < 3) return ESPIPE;
      if (!f || f.kind !== 'file') return EBADF;
      const o = Number(offset);
      const at = whence === 0 ? o : whence === 1 ? f.pos + o : f.len + o;
      if (at < 0) return EINVAL;
      f.pos = at; view().setBigUint64(p, BigInt(at), true);
      return 0;
    },
    fd_tell(fd, p) { const f = fds.get(fd); if (!f || f.kind !== 'file') return EBADF; view().setBigUint64(p, BigInt(f.pos), true); return 0; },
    fd_read(fd, iov, n, count) {
      let total = 0;
      if (fd === 0) {
        for (const [ptr, len] of iovs(iov, n)) { const k = Math.min(len, stdin.length - inPos); mem().set(stdin.subarray(inPos, inPos + k), ptr); inPos += k; total += k; }
      } else {
        const f = fds.get(fd);
        if (f && f.kind === 'device') {
          for (const [ptr, len] of iovs(iov, n)) { const got = f.device.read(len); if (!got) break; mem().set(got, ptr); total += got.length; if (got.length < len) break; }
          view().setUint32(count, total, true);
          return 0;
        }
        if (!f || f.kind !== 'file') return f ? EISDIR : EBADF;
        for (const [ptr, len] of iovs(iov, n)) {
          const k = Math.max(0, Math.min(len, f.len - f.pos));
          mem().set(f.lazy ? f.lazy.read(f.pos, k) : f.buf.subarray(f.pos, f.pos + k), ptr); f.pos += k; total += k;
        }
      }
      view().setUint32(count, total, true);
      return 0;
    },
    fd_pread(fd, iov, n, offset, count) {
      const f = fds.get(fd);
      if (!f || f.kind !== 'file') return EBADF;
      let at = Number(offset), total = 0;
      for (const [ptr, len] of iovs(iov, n)) {
        const k = Math.max(0, Math.min(len, f.len - at));
        mem().set(f.lazy ? f.lazy.read(at, k) : f.buf.subarray(at, at + k), ptr); at += k; total += k;
      }
      view().setUint32(count, total, true);
      return 0;
    },
    fd_write(fd, iov, n, count) {
      let total = 0;
      if (fd === 1 || fd === 2) {
        for (const [ptr, len] of iovs(iov, n)) { (fd === 1 ? out : err).push(mem().slice(ptr, ptr + len)); total += len; }
      } else {
        const f = fds.get(fd);
        if (f && f.kind === 'device') {
          if (f.device.writev) {
            // Borrowed only until this synchronous call returns. The device must copy
            // any bytes it retains; the guest can overwrite or grow memory afterwards.
            const bytes = mem(), vectors = iovs(iov, n).map(([ptr, len]) => bytes.subarray(ptr, ptr + len));
            f.device.writev(vectors);
            for (const b of vectors) total += b.length;
          } else {
            for (const [ptr, len] of iovs(iov, n)) { f.device.write(mem().slice(ptr, ptr + len)); total += len; }
          }
          view().setUint32(count, total, true);
          return 0;
        }
        if (!f || f.kind !== 'file' || !f.write) return EBADF;
        if (!settle(f)) return EIO;
        for (const [ptr, len] of iovs(iov, n)) {
          if (!len) continue;
          if (f.append) f.pos = f.len;
          grow(f, f.pos + len);
          if (f.pos > f.len) f.buf.fill(0, f.len, f.pos);
          f.buf.set(mem().subarray(ptr, ptr + len), f.pos); f.pos += len; f.len = Math.max(f.len, f.pos); total += len;
        }
        if (total) commit(f);
      }
      view().setUint32(count, total, true);
      return 0;
    },
    fd_pwrite(fd, iov, n, offset, count) {
      const f = fds.get(fd);
      if (!f || f.kind !== 'file' || !f.write) return EBADF;
      if (!settle(f)) return EIO;
      let at = Number(offset), total = 0;
      for (const [ptr, len] of iovs(iov, n)) {
        if (!len) continue;
        grow(f, at + len);
        if (at > f.len) f.buf.fill(0, f.len, at);
        f.buf.set(mem().subarray(ptr, ptr + len), at); at += len; f.len = Math.max(f.len, at); total += len;
      }
      if (total) commit(f);
      view().setUint32(count, total, true);
      return 0;
    },
    fd_readdir(fd, buf, len, cookie, used) {
      const f = fds.get(fd);
      if (!f || f.kind !== 'dir') return EBADF;
      const names = ['.', '..', ...tree.list(f.path)];
      let at = 0;
      for (let i = Number(cookie); i < names.length; i++) {
        const name = enc.encode(names[i]), full = f.path === '/' ? '/' + names[i] : f.path + '/' + names[i];
        const rec = new Uint8Array(24 + name.length), v = new DataView(rec.buffer);
        v.setBigUint64(0, BigInt(i + 1), true); v.setUint32(16, name.length, true);
        v.setUint8(20, i < 2 || tree.isDir(full) ? DIR : FILE);
        rec.set(name, 24);
        const k = Math.min(rec.length, len - at);
        mem().set(rec.subarray(0, k), buf + at); at += k;
        if (k < rec.length) break;
      }
      view().setUint32(used, at, true);
      return 0;
    },
    path_open(dir, _lookup, p, n, oflags, _base, _inherit, fdflags, outFd) {
      const path = resolve(dir, p, n);
      if (path === null) return EBADF;
      const creat = oflags & 1, directory = oflags & 2, excl = oflags & 4, trunc = oflags & 8;
      if (devices[path]) { fds.set(next, { kind: 'device', path, device: devices[path] }); view().setUint32(outFd, next++, true); return 0; }
      if (tree.isDir(path)) {
        fds.set(next, { kind: 'dir', path }); view().setUint32(outFd, next++, true);
        return 0;
      }
      if (directory) return tree.isFile(path) ? ENOTDIR : ENOENT;
      const entry = tree.lazy.get(path);
      if (entry && !trunc) {
        if (creat && excl) return EEXIST;
        fds.set(next, { kind: 'file', path, buf: new Uint8Array(0), len: entry.size, pos: 0, write: true, append: !!(fdflags & 1), lazy: entry });
        view().setUint32(outFd, next++, true);
        return 0;
      }
      if (entry) {
        const replaced = [...fds.values()].filter((f) => f.kind === 'file' && f.lazy === entry);
        tree.dropLazy(path);
        const empty = new Uint8Array(0);
        for (const f of replaced) { f.lazy = undefined; f.buf = empty; f.len = 0; }
        tree.files.set(path, empty);
      }
      const have = tree.files.get(path);
      if (have === undefined && !creat) return ENOENT;
      if (have !== undefined && creat && excl) return EEXIST;
      if (have === undefined && !tree.isDir(path.slice(0, path.lastIndexOf('/')) || '/')) return ENOENT;
      const write = have === undefined || trunc || true;
      const data = have === undefined || trunc ? new Uint8Array(0) : have;
      const f = { kind: 'file', path, buf: data, len: data.length, pos: 0, write, append: !!(fdflags & 1) };
      if (have === undefined || trunc) commit(f);
      fds.set(next, f); view().setUint32(outFd, next++, true);
      return 0;
    },
    path_filestat_get(dir, _flags, p, n, buf) {
      const path = resolve(dir, p, n);
      if (path === null) return EBADF;
      if (tree.isDir(path)) { filestat(buf, 0, DIR, path); return 0; }
      const f = tree.files.get(path) ?? tree.lazy.get(path);
      if (f === undefined) return ENOENT;
      filestat(buf, f.length ?? f.size, FILE, path);
      return 0;
    },
    path_filestat_set_times() { return ENOSYS; },
    path_create_directory(dir, p, n) {
      const path = resolve(dir, p, n);
      if (path === null) return EBADF;
      if (tree.isDir(path) || tree.isFile(path)) return EEXIST;
      if (!tree.isDir(path.slice(0, path.lastIndexOf('/')) || '/')) return ENOENT;
      tree.mkdir(path);
      return 0;
    },
    path_unlink_file(dir, p, n) {
      const path = resolve(dir, p, n);
      if (path === null) return EBADF;
      if (!tree.isFile(path)) return tree.isDir(path) ? EISDIR : ENOENT;
      if (!settlePath(path)) return EIO;
      tree.files.delete(path);
      if (tree.watching?.durable && tree.watching.published.has(path)) markChanged(path);
      else if (tree.watching?.durable) tree.changed.delete(path);
      detach(path);
      return 0;
    },
    path_remove_directory(dir, p, n) {
      const path = resolve(dir, p, n);
      if (path === null) return EBADF;
      if (!tree.isDir(path)) return ENOENT;
      if (tree.list(path).length) return ENOTEMPTY;
      tree.dirs.delete(path);
      return 0;
    },
    path_rename(dir, p, n, ndir, np, nn) {
      const from = resolve(dir, p, n);
      const to = resolve(ndir, np, nn);
      if (from === null || to === null) return EBADF;
      if (!settlePath(from, true) || !settlePath(to)) return EIO;
      const data = tree.read(from);
      if (data === undefined) return ENOENT;
      if (from === to) return 0;
      const durable = tree.watching?.durable && to.startsWith(tree.watching.prefix);
      if (durable && !tree.persist(to, data)) return EIO;
      tree.files.delete(from); tree.write(to, data);
      // Open handles follow the source; handles to the replaced file lose their name.
      detach(to);
      for (const f of fds.values()) if (f.kind === 'file' && f.path === from) f.path = to;
      // An atomic save writes and closes a temporary file before publishing it.
      tree.changed.delete(from);
      markChanged(to);
      if (durable) {
        const { published } = tree.watching;
        tree.changed.delete(to);
        published.add(to);
        if (published.delete(from)) tree.changed.add(from);
      } else if (tree.watching && to.startsWith(tree.watching.prefix)) {
        // Carry prior names through chained renames, but never publish a transient temp.
        const { published, retire } = tree.watching;
        const sources = retire.get(to) ?? new Set();
        if (published.delete(from)) sources.add(from);
        for (const source of retire.get(from) ?? []) sources.add(source);
        retire.delete(from);
        if (sources.size) retire.set(to, sources);
      }
      return 0;
    },
    path_readlink() { return EINVAL; },
    path_symlink() { return ENOSYS; },
    path_link() { return ENOSYS; },
    sock_accept() { return ENOSYS; }, sock_recv() { return ENOSYS; }, sock_send() { return ENOSYS; }, sock_shutdown() { return ENOSYS; },
  };

  const imports = { wasi_snapshot_preview1: wasi };
  const fibers = module instanceof WebAssembly.Module && WebAssembly.Module.imports(module).some((i) => i.module === 'relift_fiber');
  let startFiber, failFiber, stopFibers;
  if (fibers) {
    if (!WebAssembly.Suspending || !WebAssembly.promising) throw new Error('This program requires WebAssembly JSPI');
    wasi.poll_oneoff = new WebAssembly.Suspending((inPtr, outPtr, n, count) => poll(inPtr, outPtr, n, count, true));
    // JSPI preserves Wasm frames, not the shared C stack pointer. Save both at
    // each hand-off; only the CPU chosen by the guest scheduler may resume.
    const parked = new Map();
    const cancelled = Symbol('fiber cancelled');
    const drop = (id) => {
      const fiber = parked.get(id);
      parked.delete(id);
      fiber?.reject(cancelled);
    };
    stopFibers = () => { for (const id of parked.keys()) drop(id); };
    imports.relift_fiber = {
      drop(id) { parked.delete(id); },
      swap: new WebAssembly.Suspending((from, to, top) => new Promise((resume, reject) => {
        const sp = instance.exports.__stack_pointer;
        parked.set(from, { resume, reject, stack: sp.value });
        const next = parked.get(to);
        parked.delete(to);
        // Let the current Wasm call suspend before entering another stack.
        Promise.resolve().then(() => {
          sp.value = next ? next.stack : top;
          if (next) next.resume();
          else return startFiber(to);
        }).catch((e) => { if (e !== cancelled) failFiber(e); });
      })),
    };
  }
  const instance = await WebAssembly.instantiate(module, imports);
  memory = instance.exports.memory;
  onExports?.(instance.exports);
  let code = 0;
  try {
    if (cwd) env.PWD = cwd;
    if (fibers) {
      if (!instance.exports.__stack_pointer) throw new Error('Missing fiber stack pointer export');
      startFiber = WebAssembly.promising(instance.exports.relift_fiber_start);
      const failure = new Promise((_, reject) => { failFiber = reject; });
      await Promise.race([WebAssembly.promising(instance.exports._start)(), failure]);
    } else instance.exports._start();
  } catch (e) {
    if (e instanceof Exit) code = e.code; else throw e;
  } finally {
    stopFibers?.();
  }
  const join = (chunks) => text.decode(Uint8Array.from(chunks.flatMap((c) => [...c])));
  return { code, stdout: join(out), stderr: join(err) };
}
