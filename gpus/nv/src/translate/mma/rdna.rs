//! Opt-in wave32 HMMA. A subgroup owns one scratch tile;
//! the KHR matrix representation never escapes the subgroup. Preserve K=8
//! rounding points, even in K=16 guest instructions with half accumulators.
use super::*;
use std::collections::{HashMap, HashSet};
const TILE: u16 = 65534; // private intermediate, consumed before SPIR-V assembly
const LOAD: u16 = 4457;
const STORE: u16 = 4458;
const WG: u32 = 4;
const NON_PRIVATE: u32 = 32;
const NO_CONTRACTION: u32 = 42;
const F_ORD_EQUAL: u16 = 180;
const VECTOR_EXTRACT_DYNAMIC: u16 = 77;
const VECTOR_INSERT_DYNAMIC: u16 = 78;
const COPY_OBJECT: u16 = 83;

pub(super) fn record(c: &mut Ctx, a: &[u32], b: &[u32], acc: &[u32]) -> Vec<u32> {
    let dst: Vec<_> = acc.iter().map(|_| c.m.id()).collect();
    let mut args = vec![b.len() as u32, acc.len() as u32];
    for slice in [a, b, acc, &dst] {
        args.extend_from_slice(slice);
    }
    c.m.emit_void(TILE, &args);
    dst
}

struct Tile<'a> {
    a: &'a [u32],
    b: &'a [u32],
    acc: &'a [u32],
    d: &'a [u32],
}
impl<'a> Tile<'a> {
    fn parse(row: &'a [u32]) -> Self {
        let (n, m) = (row[1] as usize, row[2] as usize);
        let (a, r) = row[3..].split_at(2 * n);
        let (b, r) = r.split_at(n);
        let (acc, d) = r.split_at(m);
        Self { a, b, acc, d }
    }
}
struct Batch<'a> {
    one: Tile<'a>,
    two: Option<Tile<'a>>,
}
impl Batch<'_> {
    fn words(&self, dst: bool) -> Vec<u32> {
        std::iter::once(&self.one)
            .chain(self.two.iter())
            .flat_map(|t| if dst { t.d } else { t.acc })
            .copied()
            .collect()
    }
}

pub(crate) fn lower(c: &mut Ctx) {
    let body = std::mem::take(&mut c.m.body);
    let mut rows = Vec::new();
    let mut tail = &body[..];
    while !tail.is_empty() {
        let (r, rest) = tail.split_at((tail[0] >> 16) as usize);
        rows.push(r);
        tail = rest;
    }
    // Issue a pair at the later instruction. Look through straight-line
    // loads/arithmetic only as far as the first observation of the old D.
    // The two source values are SSA IDs: register re-use is immaterial.
    let mut batches = HashMap::new();
    let mut needed = HashSet::new();
    let mut previous = HashSet::new();
    let mut deferred = HashMap::new();
    for (idx, &row) in rows.iter().enumerate() {
        if row[0] as u16 != TILE {
            needed.extend(row[1..].iter().copied());
            if row[0] as u16 == op::LABEL {
                previous.clear();
            }
            continue;
        }
        let tile = Tile::parse(row);
        let batch = if let Some(first) = deferred.remove(&idx) {
            Batch {
                one: first,
                two: Some(tile),
            }
        } else {
            let mut later = None;
            for (j, &r) in rows.iter().enumerate().skip(idx + 1).take(64) {
                if matches!(
                    r[0] as u16,
                    op::LABEL | op::CONTROL_BARRIER | op::LOOP_MERGE | op::SELECTION_MERGE
                ) || r[1..].iter().any(|v| tile.d.contains(v))
                {
                    break;
                }
                if r[0] as u16 == TILE && !deferred.contains_key(&j) {
                    let t = Tile::parse(r);
                    if tile.a == t.a && tile.d.len() == t.d.len() {
                        later = Some(j);
                        break;
                    }
                }
            }
            if let Some(j) = later {
                deferred.insert(j, tile);
                continue;
            }
            Batch {
                one: tile,
                two: None,
            }
        };
        for t in std::iter::once(&batch.one).chain(batch.two.iter()) {
            needed.extend(t.a.iter().chain(t.b).copied());
        }
        let acc = batch.words(false);
        if !previous.contains(&(batch.one.d.len(), acc.clone())) {
            needed.extend(acc);
        }
        previous.insert((batch.one.d.len(), batch.words(true)));
        batches.insert(idx, batch);
    }
    if batches.is_empty() {
        c.m.body = body;
        return;
    }
    let maxp = block_batch_size(&rows);
    // A/B occupy 128 words per step, reusing the staging tile (256
    // words). The lane-striped correction slots must not alias either.
    let stride = if c.host.rdna_exact {
        (128 * maxp as u32).max(256) + 256 * maxp as u32
    } else {
        256
    };
    c.iface.host.warp_shared_bytes_per_warp += 4 * stride;
    let reason = if c.host.rdna_exact {
        "Wave32 WMMA is near-exact: its correction threshold is measured, not guaranteed"
    } else {
        "Wave32 WMMA accumulation differs from the guest tensor core"
    };
    c.inexact(reason.into());
    c.cap(CAP_COOPERATIVE_MATRIX);
    c.cap(CAP_FLOAT16);
    c.exts.insert("SPV_KHR_cooperative_matrix");
    let saved = c.m.suspend_vars();
    let u = c.u32t();
    let n = c.invocations();
    let per = c.m.c_u32(stride / 32);
    let len = c.m.spec_op(u, op::I_MUL, &[n, per]);
    let arr = c.m.t_array_of(u, len);
    let ptr = c.m.t_ptr(WG, arr);
    let var = c.m.global(ptr, WG);
    c.globals.push(var);
    let ex = c.host.rdna_exact.then(|| {
        c.use_native_f16();
        var
    });
    let mut state = State {
        maxp,
        var,
        ex,
        label: 0,
        phis: HashSet::new(),
        cache: HashMap::new(),
        pending: Vec::new(),
        pending_dst: HashSet::new(),
        fixmap: HashMap::new(),
        idx: Vec::new(),
        stride,
    };
    // A fallback branch splits its block: Phis naming the block as a parent
    // must name the block's last part instead.
    let mut renamed = HashMap::new();
    let mut orig = 0;
    for (idx, row) in rows.iter().enumerate() {
        if !state.pending.is_empty()
            && row[0] as u16 != TILE
            && (matches!(
                row[0] as u16,
                op::LABEL
                    | op::BRANCH
                    | op::BRANCH_CONDITIONAL
                    | op::SELECTION_MERGE
                    | op::LOOP_MERGE
                    | op::CONTROL_BARRIER
                    | 251..=255
            ) || row[1..].iter().any(|v| state.pending_dst.contains(v)))
        {
            state.flush(c);
        }
        if row[0] as u16 == op::LABEL {
            if state.label != orig {
                renamed.insert(orig, state.label);
            }
            state.cache.clear();
            state.label = row[1];
            orig = row[1];
        }
        if row[0] as u16 != TILE {
            c.m.body.extend_from_slice(row);
            continue;
        }
        if let Some(batch) = batches.get(&idx) {
            state.emit(c, batch, &needed);
        }
    }
    if state.label != orig {
        renamed.insert(orig, state.label);
    }
    if !renamed.is_empty() {
        let mut at = 0;
        while at < c.m.body.len() {
            let n = (c.m.body[at] >> 16) as usize;
            if c.m.body[at] as u16 == op::PHI && !state.phis.contains(&c.m.body[at + 2]) {
                for k in (at + 4..at + n).step_by(2) {
                    if let Some(&to) = renamed.get(&c.m.body[k]) {
                        c.m.body[k] = to;
                    }
                }
            }
            at += n;
        }
    }
    let funcs = std::mem::take(&mut c.funcs);
    c.m.body.extend(funcs);
    c.m.restore_vars(saved);
}
struct State {
    maxp: usize,
    var: u32,
    ex: Option<u32>,
    label: u32,
    phis: HashSet<u32>,
    cache: HashMap<Vec<u32>, u32>,
    pending: Vec<Pending>,
    pending_dst: HashSet<u32>,
    fixmap: HashMap<u32, u32>,
    idx: Vec<u32>,
    stride: u32,
}
/// One redo per step stays in registers. RADV exhausted memory compiling
/// a 2,880-HMMA block this way (>13 GB vs 7.5 GB with groups of eight).
/// Size scratch and flushes from the same module-local decision.
fn block_batch_size(rows: &[&[u32]]) -> usize {
    let mut most = 0;
    let mut here = 0;
    for r in rows {
        match r[0] as u16 {
            op::LABEL => here = 0,
            TILE => {
                here += 1;
                most = most.max(here);
            }
            _ => {}
        }
    }
    if most > 1984 { 8 } else { 1 }
}
/// A step of exact mode whose marked components are not redone yet.
struct Pending {
    slot: u32,
    words: [u32; 4],
    m16: u32,
    d: u32,
    mask: u32,
    fast: u32,
    tail: Option<Tail>,
}
/// The writeback of a batch's result to its D words, run at the flush.
struct Tail {
    start: u32,
    cd: u32,
    dst: Vec<u32>,
    offsets: Vec<u32>,
}
/// Relative bound, in units of 2^-24 times the sum of the step's absolute
/// terms, on the WMMA f32 result's distance from the guest's pre-rounding
/// sum: 9 for the guest's truncation of up to nine terms, measured at most
/// 2.9 for RDNA 3's f32 WMMA (margin to 10), 1 for the check's own f32
/// arithmetic.
const BOUND: u32 = 0x35a0_0000; // 20 * 2^-24
fn add(c: &mut Ctx, x: u32, n: u32) -> u32 {
    let t = c.u32t();
    let k = c.m.c_u32(n);
    c.m.emit(op::I_ADD, t, &[x, k])
}
fn mul(c: &mut Ctx, x: u32, n: u32) -> u32 {
    let t = c.u32t();
    let k = c.m.c_u32(n);
    c.m.emit(op::I_MUL, t, &[x, k])
}
impl State {
    fn emit(&mut self, c: &mut Ctx, b: &Batch, needed: &HashSet<u32>) {
        if !self.pending.is_empty()
            && std::iter::once(&b.one)
                .chain(b.two.iter())
                .flat_map(|t| t.a.iter().chain(t.b).chain(t.acc))
                .any(|v| self.pending_dst.contains(v))
        {
            self.flush(c);
        }
        let u = c.u32t();
        let h = c.m.t_f16();
        let fp = b.one.acc.len() == 4;
        let comp = if fp { c.m.t_f32() } else { h };
        let tc = c.m.t_coop_matrix(comp, 16, 16, USE_ACCUMULATOR);
        let ta = c.m.t_coop_matrix(h, 16, 16, USE_A);
        let tb = c.m.t_coop_matrix(h, 16, 16, USE_B);
        let z = c.m.c_u32(0);
        let k2 = c.m.c_u32(2);
        let k3 = c.m.c_u32(3);
        let (w, l) = c.stage_warp_lane();
        let base = mul(c, w, self.stride);
        let g = c.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[l, k2]);
        let q = c.m.emit(op::BITWISE_AND, u, &[l, k3]);
        let pu = c.m.t_ptr(WG, u);
        let start = c.m.emit(op::ACCESS_CHAIN, pu, &[self.var, base]);
        let addr = |c: &mut Ctx, scale| {
            let row = mul(c, g, 8 * scale);
            let col = mul(c, q, scale);
            let off = c.m.emit(op::I_ADD, u, &[row, col]);
            c.m.emit(op::I_ADD, u, &[base, off])
        };
        let ab = addr(c, 1);
        let s = if fp { 2 } else { 1 };
        let cd = if fp { addr(c, s) } else { ab };
        let svar = self.var;
        let ptr = move |c: &mut Ctx, at, off| {
            let ix = add(c, at, off);
            c.m.emit(op::ACCESS_CHAIN, pu, &[svar, ix])
        };
        let cached = self
            .cache
            .get(&[vec![tc, 0], b.words(false)].concat())
            .copied();
        let mut load = |c: &mut Ctx, ty, at, scale, transpose, words: &[(u32, u32)]| {
            let layout = c.m.c_u32(u32::from(transpose));
            let stride = c.m.c_u32(8 * scale);
            let key: Vec<_> = std::iter::once(ty)
                .chain(words.iter().map(|p| p.1))
                .collect();
            if let Some(&v) = self.cache.get(&key) {
                return v;
            }
            c.stage_barrier();
            for &(off, v) in words {
                let p = ptr(c, at, off);
                c.m.emit_void(op::STORE, &[p, v]);
            }
            c.stage_barrier();
            let val = c.m.emit(LOAD, ty, &[start, layout, stride, NON_PRIVATE]);
            self.cache.insert(key, val);
            val
        };
        let offsets: Vec<_> = (0..2)
            .flat_map(|col| {
                (0..2).flat_map(move |row| (0..s).map(move |j| (col * 4 + row * 64) * s + j))
            })
            .collect();
        let acc = b.words(false);
        let mut m = if let Some(v) = cached {
            v
        } else if acc.iter().all(|&x| x == z) {
            let zero = c.m.c_null(comp);
            c.m.emit(op::COMPOSITE_CONSTRUCT, tc, &[zero])
        } else {
            let words: Vec<_> = offsets
                .iter()
                .copied()
                .zip(acc.into_iter().chain(std::iter::repeat(z)))
                .collect();
            load(c, tc, cd, s, false, &words)
        };
        let exact = self.ex.filter(|_| !fp);
        if exact.is_some() {
            let f = c.m.t_f32();
            let tw = c.m.t_coop_matrix(f, 16, 16, USE_ACCUMULATOR);
            self.idx = self.element_index(c, tw, base, l, start);
            for (i, &v) in b.one.b.iter().enumerate() {
                let a = &b.one.a[2 * i..];
                let other = b.two.as_ref().map_or(z, |t| t.b[i]);
                let words = [a[0], a[1], v, other];
                if self.pending.iter().any(|p| p.fast == m) || self.pending.len() >= self.maxp {
                    self.flush(c);
                }
                m = *self.fixmap.get(&m).unwrap_or(&m);
                m = self.exact_step(c, &words, m, (w, ab));
            }
        } else {
            for (i, &v) in b.one.b.iter().enumerate() {
                let a = &b.one.a[2 * i..];
                let other = b.two.as_ref().map_or(z, |t| t.b[i]);
                let ma = load(
                    c,
                    ta,
                    ab,
                    1,
                    false,
                    &[(0, a[0]), (64, a[1]), (4, z), (68, z)],
                );
                let mb = load(c, tb, ab, 1, true, &[(0, v), (64, other), (4, z), (68, z)]);
                if c.host.rdna_wide && !fp {
                    let f = c.m.t_f32();
                    let tw = c.m.t_coop_matrix(f, 16, 16, USE_ACCUMULATOR);
                    let wide = c.m.emit(op::F_CONVERT, tw, &[m]);
                    let d =
                        c.m.emit(op::COOPERATIVE_MATRIX_MUL_ADD, tw, &[ma, mb, wide]);
                    m = c.m.emit(op::F_CONVERT, tc, &[d]);
                    // RADV otherwise cancels back-to-back narrow/widen across
                    // K=8 steps. Canonicalize negative zero as on the guest;
                    // observing the binary16 bits forces a real conversion.
                    let vh = c.m.t_vec(h, 2);
                    let negzero = c.m.c_u32(0x80008000);
                    let bt = c.boolt();
                    for j in (0..8).step_by(2) {
                        let x = c.m.emit(op::COMPOSITE_EXTRACT, h, &[m, j]);
                        let y = c.m.emit(op::COMPOSITE_EXTRACT, h, &[m, j + 1]);
                        let v = c.m.emit(op::COMPOSITE_CONSTRUCT, vh, &[x, y]);
                        let bits = c.m.emit(op::BITCAST, u, &[v]);
                        let both = c.m.emit(op::I_EQUAL, bt, &[bits, negzero]);
                        let fixed = c.m.emit(op::SELECT, u, &[both, z, bits]);
                        let pair = c.m.emit(op::BITCAST, vh, &[fixed]);
                        for k in 0..2 {
                            let x = c.m.emit(op::COMPOSITE_EXTRACT, h, &[pair, k]);
                            m = c.m.emit(COMPOSITE_INSERT, tc, &[x, m, j + k]);
                        }
                    }
                } else {
                    m = c.m.emit(op::COOPERATIVE_MATRIX_MUL_ADD, tc, &[ma, mb, m]);
                }
            }
        }
        let dst = b.words(true);
        if exact.is_some() {
            if dst.iter().any(|v| needed.contains(v)) {
                let last = self.pending.last_mut().expect("a pending step");
                last.tail = Some(Tail {
                    start,
                    cd,
                    dst: dst.clone(),
                    offsets: offsets.clone(),
                });
            }
            self.pending_dst.extend(dst.iter().copied());
            self.cache.insert([vec![tc, 0], dst].concat(), m);
            return;
        }
        if dst.iter().any(|v| needed.contains(v)) {
            c.stage_barrier();
            let stride = c.m.c_u32(8 * s);
            c.m.emit_void(STORE, &[start, m, z, stride, NON_PRIVATE]);
            c.stage_barrier();
            for (&out, off) in dst.iter().zip(offsets) {
                let p = ptr(c, cd, off);
                c.m.emit_void(op::LOAD, &[u, out, p]);
            }
        }
        self.cache.insert([vec![tc, 0], dst].concat(), m);
    }
    /// The row-major index (16 r + c) of each of a lane's eight f32
    /// accumulator components, read from a loaded iota matrix.
    fn element_index(&mut self, c: &mut Ctx, tw: u32, base: u32, l: u32, start: u32) -> Vec<u32> {
        let key = vec![u32::MAX, tw];
        if self.cache.contains_key(&key) {
            return (0..8).map(|j| self.cache[&vec![u32::MAX, tw, j]]).collect();
        }
        let u = c.u32t();
        let f = c.m.t_f32();
        let pu = c.m.t_ptr(WG, u);
        c.stage_barrier();
        let first = mul(c, l, 8);
        for j in 0..8 {
            let e = add(c, first, j);
            let val = c.m.emit(op::CONVERT_U_TO_F, f, &[e]);
            let bits = c.m.emit(op::BITCAST, u, &[val]);
            let at = c.m.emit(op::I_ADD, u, &[base, e]);
            let p = c.m.emit(op::ACCESS_CHAIN, pu, &[self.var, at]);
            c.m.emit_void(op::STORE, &[p, bits]);
        }
        c.stage_barrier();
        let layout = c.m.c_u32(0);
        let stride = c.m.c_u32(16);
        let iota = c.m.emit(LOAD, tw, &[start, layout, stride, NON_PRIVATE]);
        let out: Vec<u32> = (0..8)
            .map(|j| {
                let x = c.m.emit(op::COMPOSITE_EXTRACT, f, &[iota, j]);
                c.m.emit(op::CONVERT_F_TO_U, u, &[x])
            })
            .collect();
        for (j, &x) in out.iter().enumerate() {
            self.cache.insert(vec![u32::MAX, tw, j as u32], x);
        }
        self.cache.insert(key, iota);
        out
    }

    /// One guest K=8 step on the half accumulator matrix `m16`: f32 WMMA,
    /// then each component rounded to half. Components whose error bound
    /// may cross a rounding boundary are only marked: [`State::flush`]
    /// redoes them, for up to `self.maxp` steps at once. Returns the rounded
    /// matrix, which stays pending until the flush. `words` = A rows g,
    /// g+8 and B columns g, g+8 of this lane (group g, thread q).
    fn exact_step(&mut self, c: &mut Ctx, words: &[u32; 4], m16: u32, (w, ab): (u32, u32)) -> u32 {
        let u = c.u32t();
        let f = c.m.t_f32();
        let h = c.m.t_f16();
        let bt = c.boolt();
        let z = c.m.c_u32(0);
        let tw = c.m.t_coop_matrix(f, 16, 16, USE_ACCUMULATOR);
        let th = c.m.t_coop_matrix(h, 16, 16, USE_ACCUMULATOR);
        let ta = c.m.t_coop_matrix(h, 16, 16, USE_A);
        let tb = c.m.t_coop_matrix(h, 16, 16, USE_B);
        let pu = c.m.t_ptr(WG, u);
        let mask = c.m.c_u32(0x7fff_7fff);
        let abs: Vec<u32> = words
            .iter()
            .map(|&x| c.m.emit(op::BITWISE_AND, u, &[x, mask]))
            .collect();
        let start = {
            let base = mul(c, w, self.stride);
            c.m.emit(op::ACCESS_CHAIN, pu, &[self.var, base])
        };
        let var = self.var;
        let mut load = |c: &mut Ctx, ty, transpose: bool, pair: [u32; 2]| {
            let key: Vec<_> = vec![ty, pair[0], pair[1], 7];
            if let Some(&v) = self.cache.get(&key) {
                return v;
            }
            c.stage_barrier();
            for (off, v) in [(0, pair[0]), (64, pair[1]), (4, z), (68, z)] {
                let ix = add(c, ab, off);
                let p = c.m.emit(op::ACCESS_CHAIN, pu, &[var, ix]);
                c.m.emit_void(op::STORE, &[p, v]);
            }
            c.stage_barrier();
            let layout = c.m.c_u32(u32::from(transpose));
            let stride = c.m.c_u32(8);
            let val = c.m.emit(LOAD, ty, &[start, layout, stride, NON_PRIVATE]);
            self.cache.insert(key, val);
            val
        };
        let ma = load(c, ta, false, [words[0], words[1]]);
        let mb = load(c, tb, true, [words[2], words[3]]);
        let aa = load(c, ta, false, [abs[0], abs[1]]);
        let ba = load(c, tb, true, [abs[2], abs[3]]);
        // The accumulator is exactly halves: widening it is exact. Kept
        // from folding with the narrowing that made it.
        let dw = c.m.emit(op::F_CONVERT, tw, &[m16]);
        c.m.deco(dw, NO_CONTRACTION, &[]);
        let d = c.m.emit(op::COOPERATIVE_MATRIX_MUL_ADD, tw, &[ma, mb, dw]);
        let zero = c.m.c_null(f);
        let zm = c.m.emit(op::COMPOSITE_CONSTRUCT, tw, &[zero]);
        let sm = c.m.emit(op::COOPERATIVE_MATRIX_MUL_ADD, tw, &[aa, ba, zm]);
        let bound = c.m.c_f32(BOUND);
        // The staging tile occupies the first 256 words. With batched
        // correction the lane-striped records are disjoint, and only this
        // lane can read them. Spill at production, not after the vote.
        let slot = {
            let (_, lane) = c.stage_warp_lane();
            let base = mul(c, w, self.stride);
            let at = add(
                c,
                base,
                (128 * self.maxp as u32).max(256) + 256 * self.pending.len() as u32,
            );
            c.m.emit(op::I_ADD, u, &[at, lane])
        };
        // HMMA returns +0 even when a negative sum underflows to zero.
        // Adding +0 to the half matrix is not sufficient: RADV can fold
        // the add through the conversion. Observe each rounded half's bits.
        let hx = c.m.emit(op::F_CONVERT, th, &[d]);
        c.m.deco(hx, NO_CONTRACTION, &[]);
        let vh = c.m.t_vec(h, 2);
        let hz = c.m.c_f16(0);
        let negzero = c.m.c_u32(0x8000);
        let mut fast = hx;
        for j in 0..8 {
            let x = c.m.emit(op::COMPOSITE_EXTRACT, h, &[hx, j]);
            let pair = c.m.emit(op::COMPOSITE_CONSTRUCT, vh, &[x, hz]);
            let bits = c.m.emit(op::BITCAST, u, &[pair]);
            let clear = c.m.emit(op::I_EQUAL, bt, &[bits, negzero]);
            let value = c.select(h, clear, hz, x);
            fast = c.m.emit(COMPOSITE_INSERT, th, &[value, fast, j]);
        }
        let mut unsafe_mask = z;
        for j in 0..8u32 {
            let x = c.m.emit(op::COMPOSITE_EXTRACT, f, &[d, j]);
            let s = c.m.emit(op::COMPOSITE_EXTRACT, f, &[sm, j]);
            let cj = c.m.emit(op::COMPOSITE_EXTRACT, f, &[dw, j]);
            let ca = c.ext(f, glsl::F_ABS, &[cj]);
            let tot = c.m.emit(op::F_ADD, f, &[s, ca]);
            let e = c.m.emit(op::F_MUL, f, &[tot, bound]);
            let lo = c.m.emit(op::F_SUB, f, &[x, e]);
            let hi = c.m.emit(op::F_ADD, f, &[x, e]);
            let hl = c.m.emit(op::F_CONVERT, h, &[lo]);
            let hh = c.m.emit(op::F_CONVERT, h, &[hi]);
            // Equal halves (zeros of either sign included, NaN never):
            // every value in [lo, hi] rounds the same, a zero to +0 below.
            let safe = c.m.emit(F_ORD_EQUAL, bt, &[hl, hh]);
            {
                let vh = c.m.t_vec(h, 2);
                let hz = c.m.c_f16(0);
                let acc = c.m.emit(op::COMPOSITE_EXTRACT, h, &[m16, j]);
                // Safe slots are the final half; unsafe ones carry the
                // accumulator until the redo replaces it in place.
                let rounded = c.m.emit(op::COMPOSITE_EXTRACT, h, &[fast, j]);
                let low = c.select(h, safe, rounded, acc);
                let v = c.m.emit(op::COMPOSITE_CONSTRUCT, vh, &[low, hz]);
                let cb = c.m.emit(op::BITCAST, u, &[v]);
                let nan = c.m.emit(op::IS_NAN, bt, &[x]);
                let bits = c.m.emit(op::BITCAST, u, &[x]);
                let top = c.mk(op::BITWISE_AND, bits, 0xffff_0000);
                let qnan = c.m.c_u32(0x7fc0_0000);
                let tag = c.select(u, nan, qnan, top);
                let packed = c.m.emit(op::BITWISE_OR, u, &[tag, cb]);
                let at = add(c, slot, j * 32);
                let p = c.m.emit(op::ACCESS_CHAIN, pu, &[self.var, at]);
                c.m.emit_void(op::STORE, &[p, packed]);
            }
            let bitj = c.m.c_u32(1 << j);
            let set = c.select(u, safe, z, bitj);
            unsafe_mask = c.m.emit(op::BITWISE_OR, u, &[unsafe_mask, set]);
        }
        self.pending.push(Pending {
            slot,
            words: *words,
            m16,
            d,
            mask: unsafe_mask,
            fast,
            tail: None,
        });
        fast
    }

    /// Redoes the marked components of the pending steps: one subgroup vote
    /// and one loop over every (step, component) pair any lane marked. The
    /// steps' results take their fixed values and their deferred writebacks
    /// run. Called before anything reads a pending result or leaves the
    /// block, and every `self.maxp` steps.
    fn flush(&mut self, c: &mut Ctx) {
        if self.pending.is_empty() {
            return;
        }
        let ex = self.ex.expect("exact mode");
        let pend = std::mem::take(&mut self.pending);
        let u = c.u32t();
        let f = c.m.t_f32();
        let h = c.m.t_f16();
        let vh = c.m.t_vec(h, 2);
        let v4u = c.m.t_vec(u, 4);
        let bt = c.boolt();
        let z = c.m.c_u32(0);
        let th = c.m.t_coop_matrix(h, 16, 16, USE_ACCUMULATOR);
        let pu = c.m.t_ptr(WG, u);
        // A lone tail in a batched block can use registers. Unbatched
        // blocks use the tile even for a single step to limit live ranges.
        let single = self.maxp > 1 && pend.len() == 1;
        let v4f = c.m.t_vec(f, 4);
        let mut regs_c = Vec::new();
        let mut regs_x = Vec::new();
        let mut any_mask = z;
        for st in &pend {
            any_mask = c.m.emit(op::BITWISE_OR, u, &[any_mask, st.mask]);
        }
        let any_lane = c.m.emit(op::I_NOT_EQUAL, bt, &[any_mask, z]);
        let any = c.vote(335, any_lane);
        let pred = self.label;
        let then = c.m.id();
        let merge = c.m.id();
        c.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
        c.m.emit_void(op::BRANCH_CONDITIONAL, &[any, then, merge]);
        c.m.emit_void(op::LABEL, &[then]);
        let (w, l) = c.stage_warp_lane();
        let k2 = c.m.c_u32(2);
        let k3 = c.m.c_u32(3);
        let g = c.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[l, k2]);
        let q = c.m.emit(op::BITWISE_AND, u, &[l, k3]);
        // Guest words of step s: A row r word k at 128 s + 4r + k, B column
        // n word k at 128 s + 64 + 4n + k; 128 * maxp words per warp.
        let wb = mul(c, w, self.stride);
        let slot = if single {
            z
        } else {
            let start = add(c, wb, (128 * self.maxp as u32).max(256));
            c.m.emit(op::I_ADD, u, &[start, l])
        };
        let r4 = mul(c, g, 4);
        let gq = c.m.emit(op::I_ADD, u, &[r4, q]);
        c.stage_barrier();
        let hzv = c.m.c_f16(0);
        let mut lo = z;
        let mut hi = z;
        for (si, st) in pend.iter().enumerate() {
            for (k, &word) in st.words.iter().enumerate() {
                let o = add(c, gq, 128 * si as u32 + [0, 32, 64, 96][k]);
                let at = c.m.emit(op::I_ADD, u, &[wb, o]);
                let p = c.m.emit(op::ACCESS_CHAIN, pu, &[ex, at]);
                c.m.emit_void(op::STORE, &[p, word]);
            }
            if single {
                for j in 0..8u32 {
                    let cj = c.m.emit(op::COMPOSITE_EXTRACT, h, &[st.m16, j]);
                    let v = c.m.emit(op::COMPOSITE_CONSTRUCT, vh, &[cj, hzv]);
                    let cb = c.m.emit(op::BITCAST, u, &[v]);
                    let x = c.m.emit(op::COMPOSITE_EXTRACT, f, &[st.d, j]);
                    regs_c.push(cb);
                    regs_x.push(x);
                }
            }
            let sh = c.m.c_u32(8 * (si as u32 % 4));
            let part = c.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[st.mask, sh]);
            if si < 4 {
                lo = c.m.emit(op::BITWISE_OR, u, &[lo, part]);
            } else {
                hi = c.m.emit(op::BITWISE_OR, u, &[hi, part]);
            }
        }
        c.stage_barrier();
        let idx = self.idx.clone();
        let vec4 = |c: &mut Ctx, t, xs: &[u32]| c.m.emit(op::COMPOSITE_CONSTRUCT, t, xs);
        let iv = [vec4(c, v4u, &idx[..4]), vec4(c, v4u, &idx[4..])];
        let (cv, xv) = if single {
            (
                [vec4(c, v4u, &regs_c[..4]), vec4(c, v4u, &regs_c[4..])],
                [vec4(c, v4f, &regs_x[..4]), vec4(c, v4f, &regs_x[4..])],
            )
        } else {
            ([0; 2], [0; 2])
        };
        let zv = c.m.c_null(v4u);
        let head = c.m.id();
        let check = c.m.id();
        let body = c.m.id();
        let cont = c.m.id();
        let done = c.m.id();
        c.m.emit_void(op::BRANCH, &[head]);
        c.m.emit_void(op::LABEL, &[head]);
        let (ml, mh, ml2, mh2) = (c.m.id(), c.m.id(), c.m.id(), c.m.id());
        c.m.emit_void(op::PHI, &[u, ml, lo, then, ml2, cont]);
        c.m.emit_void(op::PHI, &[u, mh, hi, then, mh2, cont]);
        self.phis.insert(ml);
        self.phis.insert(mh);
        let (r0, r1, n0, n1) = (c.m.id(), c.m.id(), c.m.id(), c.m.id());
        if single {
            c.m.emit_void(op::PHI, &[v4u, r0, zv, then, n0, cont]);
            c.m.emit_void(op::PHI, &[v4u, r1, zv, then, n1, cont]);
            self.phis.insert(r0);
            self.phis.insert(r1);
        }
        c.m.emit_void(op::LOOP_MERGE, &[done, cont, 0]);
        c.m.emit_void(op::BRANCH, &[check]);
        c.m.emit_void(op::LABEL, &[check]);
        let both = c.m.emit(op::BITWISE_OR, u, &[ml, mh]);
        let more = c.m.emit(op::I_NOT_EQUAL, bt, &[both, z]);
        c.m.emit_void(op::BRANCH_CONDITIONAL, &[more, body, done]);
        c.m.emit_void(op::LABEL, &[body]);
        let use_lo = c.m.emit(op::I_NOT_EQUAL, bt, &[ml, z]);
        let mv = c.select(u, use_lo, ml, mh);
        let b = c.ext(u, glsl::FIND_I_LSB, &[mv]);
        let k32 = c.m.c_u32(32);
        let off = c.select(u, use_lo, z, k32);
        let jj = c.m.emit(op::I_ADD, u, &[b, off]);
        let st = c.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[jj, k3]);
        let k7 = c.m.c_u32(7);
        let comp = c.m.emit(op::BITWISE_AND, u, &[jj, k7]);
        let hi4 = c.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[comp, k2]);
        let upper = c.m.emit(op::I_NOT_EQUAL, bt, &[hi4, z]);
        let lane4 = c.m.emit(op::BITWISE_AND, u, &[comp, k3]);
        let ivs = c.select(v4u, upper, iv[1], iv[0]);
        let ei = c.m.emit(VECTOR_EXTRACT_DYNAMIC, u, &[ivs, lane4]);
        let (cb, xj) = if single {
            let cvs = c.select(v4u, upper, cv[1], cv[0]);
            let xvs = c.select(v4f, upper, xv[1], xv[0]);
            (
                c.m.emit(VECTOR_EXTRACT_DYNAMIC, u, &[cvs, lane4]),
                c.m.emit(VECTOR_EXTRACT_DYNAMIC, f, &[xvs, lane4]),
            )
        } else {
            let at = mul(c, jj, 32);
            let at = c.m.emit(op::I_ADD, u, &[slot, at]);
            let p = c.m.emit(op::ACCESS_CHAIN, pu, &[ex, at]);
            let cb = c.m.emit(op::LOAD, u, &[p]);
            let tag = c.mk(op::BITWISE_AND, cb, 0xffff_0000);
            (cb, c.m.emit(op::BITCAST, f, &[tag]))
        };
        let s128 = mul(c, st, 128);
        let wbs = c.m.emit(op::I_ADD, u, &[wb, s128]);
        let k4 = c.m.c_u32(4);
        let k15 = c.m.c_u32(15);
        let r = c.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[ei, k4]);
        let col = c.m.emit(op::BITWISE_AND, u, &[ei, k15]);
        let ar = mul(c, r, 4);
        let ar = c.m.emit(op::I_ADD, u, &[wbs, ar]);
        let bc = mul(c, col, 4);
        let bc = add(c, bc, 64);
        let bc = c.m.emit(op::I_ADD, u, &[wbs, bc]);
        let mut aw = Vec::new();
        let mut bw = Vec::new();
        for (base, out) in [(ar, &mut aw), (bc, &mut bw)] {
            for k in 0..4 {
                let at = add(c, base, k);
                let p = c.m.emit(op::ACCESS_CHAIN, pu, &[ex, at]);
                out.push(c.m.emit(op::LOAD, u, &[p]));
            }
        }
        // Finite inputs give a finite WMMA sum and take the exact step;
        // otherwise the guest's result is the WMMA's: its infinity, or the
        // NaN 0x7fff.
        let fin_r = c.dot8_float_body(cb, &aw, &bw, false);
        let hxj = c.m.emit(op::F_CONVERT, h, &[xj]);
        let xb = c.m.emit(op::COMPOSITE_CONSTRUCT, vh, &[hxj, hzv]);
        let xb = c.m.emit(op::BITCAST, u, &[xb]);
        let isn = c.m.emit(op::IS_NAN, bt, &[xj]);
        let isi = c.m.emit(op::IS_INF, bt, &[xj]);
        let qnan = c.m.c_u32(0x7fff);
        let special = c.select(u, isn, qnan, xb);
        let rb = c.select(u, isi, special, fin_r);
        let rb = c.select(u, isn, qnan, rb);
        let (nr0, nr1) = if single {
            let i0 = c.m.emit(VECTOR_INSERT_DYNAMIC, v4u, &[r0, rb, lane4]);
            let i1 = c.m.emit(VECTOR_INSERT_DYNAMIC, v4u, &[r1, rb, lane4]);
            (c.select(v4u, upper, r0, i0), c.select(v4u, upper, i1, r1))
        } else {
            let at = mul(c, jj, 32);
            let at = c.m.emit(op::I_ADD, u, &[slot, at]);
            let p = c.m.emit(op::ACCESS_CHAIN, pu, &[ex, at]);
            c.m.emit_void(op::STORE, &[p, rb]);
            (0, 0)
        };
        let k1 = c.m.c_u32(1);
        let bit = c.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[k1, b]);
        let xl = c.m.emit(op::BITWISE_XOR, u, &[ml, bit]);
        let xh = c.m.emit(op::BITWISE_XOR, u, &[mh, bit]);
        let nl = c.select(u, use_lo, xl, ml);
        let nh = c.select(u, use_lo, mh, xh);
        c.m.emit_void(op::BRANCH, &[cont]);
        c.m.emit_void(op::LABEL, &[cont]);
        c.m.emit_void(COPY_OBJECT, &[u, ml2, nl]);
        c.m.emit_void(COPY_OBJECT, &[u, mh2, nh]);
        if single {
            c.m.emit_void(COPY_OBJECT, &[v4u, n0, nr0]);
            c.m.emit_void(COPY_OBJECT, &[v4u, n1, nr1]);
        }
        c.m.emit_void(op::BRANCH, &[head]);
        c.m.emit_void(op::LABEL, &[done]);
        let mut fixed = pend[0].fast;
        if single {
            for j in 0..8u32 {
                let bitj = c.m.c_u32(1 << j);
                let has = c.m.emit(op::BITWISE_AND, u, &[pend[0].mask, bitj]);
                let go = c.m.emit(op::I_NOT_EQUAL, bt, &[has, z]);
                let rv = if j < 4 { r0 } else { r1 };
                let rb = c.m.emit(op::COMPOSITE_EXTRACT, u, &[rv, j % 4]);
                let v = c.m.emit(op::BITCAST, vh, &[rb]);
                let sx = c.m.emit(op::COMPOSITE_EXTRACT, h, &[v, 0]);
                let fx = c.m.emit(op::COMPOSITE_EXTRACT, h, &[pend[0].fast, j]);
                let x = c.select(h, go, sx, fx);
                fixed = c.m.emit(COMPOSITE_INSERT, th, &[x, fixed, j]);
            }
        }
        c.m.emit_void(op::BRANCH, &[merge]);
        c.m.emit_void(op::LABEL, &[merge]);
        self.label = merge;
        let outs: Vec<u32> = if single {
            vec![c.m.emit(op::PHI, th, &[pend[0].fast, pred, fixed, done])]
        } else {
            pend.iter()
                .map(|st| {
                    let mut out = c.m.emit(op::COMPOSITE_CONSTRUCT, th, &[hzv]);
                    for j in 0..8u32 {
                        let at = add(c, st.slot, 32 * j);
                        let p = c.m.emit(op::ACCESS_CHAIN, pu, &[ex, at]);
                        let rb = c.m.emit(op::LOAD, u, &[p]);
                        let pair = c.m.emit(op::BITCAST, vh, &[rb]);
                        let x = c.m.emit(op::COMPOSITE_EXTRACT, h, &[pair, 0]);
                        out = c.m.emit(COMPOSITE_INSERT, th, &[x, out, j]);
                    }
                    out
                })
                .collect()
        };
        for (st, out) in pend.iter().zip(outs) {
            if single {
                self.phis.insert(out);
            }
            self.fixmap.insert(st.fast, out);
            for v in self.cache.values_mut() {
                if *v == st.fast {
                    *v = out;
                }
            }
            if let Some(t) = &st.tail {
                let stride = c.m.c_u32(8);
                c.stage_barrier();
                c.m.emit_void(STORE, &[t.start, out, z, stride, NON_PRIVATE]);
                c.stage_barrier();
                for (&o, &off) in t.dst.iter().zip(&t.offsets) {
                    let ix = add(c, t.cd, off);
                    let p = c.m.emit(op::ACCESS_CHAIN, pu, &[self.var, ix]);
                    c.m.emit_void(op::LOAD, &[u, o, p]);
                }
            }
        }
        self.pending_dst.clear();
    }
}
#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn batch_only_blocks_above_the_register_redo_limit() {
        let tile = [u32::from(TILE)];
        let label = [u32::from(op::LABEL)];
        let mut rows = vec![tile.as_slice(); 1984];
        assert_eq!(block_batch_size(&rows), 1);
        rows.push(&label);
        rows.extend(std::iter::repeat_n(tile.as_slice(), 1984));
        assert_eq!(block_batch_size(&rows), 1);
        rows.extend(std::iter::repeat_n(tile.as_slice(), 896));
        assert_eq!(block_batch_size(&rows), 8);
    }
}
