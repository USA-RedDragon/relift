'use strict';
// The folders a program sees besides /relift: /data (read and write; the page keeps what changes) and /assets
// (read only, the menu's font): an in-memory tree behind the WASI file calls the menu's settings need. Files are
// small, so each keeps an exactly sized buffer.
const E = {EXIST: 20, ISDIR: 31, NOENT: 44, NOTDIR: 54, ROFS: 69, BADF: 8};
class ReliftFs {
    /** preopens: {'/data': 'rw', '/assets': 'ro'}; onWrite(path, bytes) and onRemove(path) tell the page. */
    constructor(preopens, onWrite, onRemove) {
        this.dirs = new Set(Object.keys(preopens));
        this.readonly = new Set(Object.keys(preopens).filter(k => preopens[k] === 'ro'));
        this.files = new Map();
        this.onWrite = onWrite; this.onRemove = onRemove;
        this.fds = new Map(); this.next = 8;
    }
    put(path, bytes) {
        this.files.set(path, bytes);
        for (let d = path.slice(0, path.lastIndexOf('/')); d; d = d.slice(0, d.lastIndexOf('/'))) this.dirs.add(d);
    }
    top(path) { return '/' + path.split('/')[1]; }
    resolve(base, rel) {
        const out = [];
        for (const p of (base + '/' + rel).split('/')) { if (p === '..') out.pop(); else if (p && p !== '.') out.push(p); }
        return '/' + out.join('/');
    }
    parent(path) { return path.slice(0, path.lastIndexOf('/')) || '/'; }
    /** Opens (oflags: 1 create, 2 directory, 4 exclusive, 8 truncate); returns [errno, fd]. */
    open(base, rel, oflags) {
        const path = this.resolve(base, rel), creat = oflags & 1, excl = oflags & 4, trunc = oflags & 8;
        if (this.dirs.has(path)) { this.fds.set(this.next, {dir: path}); return [0, this.next++]; }
        if (oflags & 2) return [this.files.has(path) ? E.NOTDIR : E.NOENT];
        const have = this.files.get(path);
        if (have === undefined && !creat) return [E.NOENT];
        if (have !== undefined && creat && excl) return [E.EXIST];
        const changes = have === undefined || trunc;
        if (changes && this.readonly.has(this.top(path))) return [E.ROFS];
        if (!this.dirs.has(this.parent(path))) return [E.NOENT];
        this.fds.set(this.next, {path, buf: changes ? new Uint8Array(0) : have, pos: 0, dirty: changes});
        return [0, this.next++];
    }
    commit(f) {
        if (!f.dirty) return;
        this.files.set(f.path, f.buf); f.dirty = false;
        this.onWrite?.(f.path, f.buf);
    }
    close(fd) { const f = this.fds.get(fd); if (!f) return E.BADF; if (!f.dir) this.commit(f); this.fds.delete(fd); return 0; }
    read(fd, len) {
        const f = this.fds.get(fd); if (!f || f.dir) return null;
        const k = Math.max(0, Math.min(len, f.buf.length - f.pos)), r = f.buf.subarray(f.pos, f.pos + k);
        f.pos += k; return r;
    }
    write(fd, bytes) {
        const f = this.fds.get(fd); if (!f || f.dir || this.readonly.has(this.top(f.path))) return -1;
        const end = f.pos + bytes.length;
        if (end > f.buf.length) { const b = new Uint8Array(end); b.set(f.buf); f.buf = b; }
        else if (f.buf === this.files.get(f.path)) f.buf = f.buf.slice();
        f.buf.set(bytes, f.pos); f.pos = end; f.dirty = true;
        return bytes.length;
    }
    seek(fd, off, whence) {
        const f = this.fds.get(fd); if (!f || f.dir) return -1;
        const at = whence === 0 ? off : whence === 1 ? f.pos + off : f.buf.length + off;
        if (at < 0) return -1;
        f.pos = at; return at;
    }
    mkdir(base, rel) {
        const p = this.resolve(base, rel);
        if (this.dirs.has(p) || this.files.has(p)) return E.EXIST;
        if (!this.dirs.has(this.parent(p))) return E.NOENT;
        if (this.readonly.has(this.top(p))) return E.ROFS;
        this.dirs.add(p); return 0;
    }
    stat(path) { return this.dirs.has(path) ? {dir: true, size: 0} : this.files.has(path) ? {dir: false, size: this.files.get(path).length} : null; }
    statFd(fd) { const f = this.fds.get(fd); return !f ? null : f.dir ? {dir: true, size: 0} : {dir: false, size: f.buf.length}; }
    unlink(base, rel) {
        const p = this.resolve(base, rel);
        if (!this.files.has(p)) return this.dirs.has(p) ? E.ISDIR : E.NOENT;
        if (this.readonly.has(this.top(p))) return E.ROFS;
        this.files.delete(p); this.onRemove?.(p); return 0;
    }
    rename(base, rel, toBase, toRel) {
        const a = this.resolve(base, rel), b = this.resolve(toBase, toRel), data = this.files.get(a);
        if (data === undefined) return E.NOENT;
        if (this.readonly.has(this.top(a)) || this.readonly.has(this.top(b))) return E.ROFS;
        if (!this.dirs.has(this.parent(b))) return E.NOENT;
        this.files.delete(a); this.onRemove?.(a); this.files.set(b, data); this.onWrite?.(b, data);
        return 0;
    }
}
if (typeof module !== 'undefined') module.exports = ReliftFs;
