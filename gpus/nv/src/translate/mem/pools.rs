//! The pool table: every guest memory pool the runtime imported, as one
//! descriptor array of storage buffers and a sorted table of their
//! address ranges.
//!
//! A global access no route proves and no storage buffer slot holds
//! searches the table at run time (see `Ctx::global_op`), as the other
//! recompilers search their bound buffers: the runtime binds, at set
//! [`POOL_SET`] binding [`POOL_ARRAY_BINDING`], one storage buffer per
//! piece of a pool (a pool past the device's storage buffer range is cut
//! into pieces), and at binding [`POOL_TABLE_BINDING`] a buffer of words:
//! word 0 the number of pieces, then from word 4 four words a piece, the
//! low and high words of the GPU address its descriptor starts at and its
//! size and stable descriptor slot, sorted by address, then an
//! index of the address space by region and chunk (see
//! [`POOL_REGION_SHIFT`]). The search finds the last piece that starts at
//! or below the address: the index gives the count of pieces starting at
//! or below the address's chunk or region, and the pieces starting between
//! there and the address are counted on, so an access costs a few loads
//! whatever the number of pieces. The access goes through that piece when
//! the address lies inside it. An address in no piece, which faults on the
//! console, keeps the buffer device address. Graphics programs search the
//! table where they miss the slots; compute programs keep the buffer
//! device address.

use super::super::{Ctx, Stage, op};

const STORAGE_BUFFER: u32 = 12;
const DECO_BLOCK: u32 = 2;
const DECO_ARRAY_STRIDE: u32 = 6;
const DECO_NON_WRITABLE: u32 = 24;
const DECO_ALIASED: u32 = 20;
const DECO_BINDING: u32 = 33;
const DECO_SET: u32 = 34;
const DECO_OFFSET: u32 = 35;
const DECO_NON_UNIFORM: u32 = 5300;
const CAP_RUNTIME_DESCRIPTOR_ARRAY: u32 = 5302;
const FUNCTION_INLINE: u32 = 1;
const FUNCTION_DONT_INLINE: u32 = 2;
const VIEW_KEY: u32 = 0x6_0000;
const TABLE_KEY: u32 = 0x6_ffff;

/// The descriptor set of the pool table.
pub const POOL_SET: u32 = 4;
/// The binding of set [`POOL_SET`] that holds the pool pieces' storage
/// buffers.
pub const POOL_ARRAY_BINDING: u32 = 0;
/// The binding of set [`POOL_SET`] that holds the sorted table of the
/// pieces' ranges.
pub const POOL_TABLE_BINDING: u32 = 1;
/// The table holds at most `1 << POOL_SEARCH_STEPS` pieces.
pub const POOL_SEARCH_STEPS: u32 = 16;
/// The index after the pieces, three levels: table word 2 is the word the
/// top level starts at, one word for each `1 << POOL_TOP_SHIFT` bytes of
/// the first [`POOL_TOP_BITS`] + [`POOL_TOP_SHIFT`] bits of address; a
/// word is the pieces starting at or below its unit's first byte, or, with
/// bit 31 set, the word a block of the next level starts at: one word per
/// `1 << POOL_REGION_SHIFT` bytes of the unit, then likewise one per
/// `1 << POOL_CHUNK_SHIFT`. Word 3 is the pieces at or below an address
/// past the top level (all of them).
pub const POOL_TOP_SHIFT: u32 = 30;
/// See [`POOL_TOP_SHIFT`]: the top level covers 43 bits.
pub const POOL_TOP_BITS: u32 = 13;
/// See [`POOL_TOP_SHIFT`].
pub const POOL_REGION_SHIFT: u32 = 21;
/// See [`POOL_REGION_SHIFT`].
pub const POOL_CHUNK_SHIFT: u32 = 16;
/// The first word of the pieces in the table.
pub const POOL_TABLE_FIRST: u32 = 4;
/// Words of the table per piece.
pub const POOL_TABLE_STRIDE: u32 = 4;
/// Words kept for the index after the pieces (word 2 is where it starts).
pub const POOL_INDEX_WORDS: u32 = 1 << 18;
/// The page table after the index (from word 2's value plus
/// [`POOL_INDEX_WORDS`]), a cache of the full-width search. A graphics
/// access searches the piece array only on a page miss. A
/// directory word per `1 << POOL_TOP_SHIFT` bytes of the 43-bit space
/// names the word the unit's block of entries starts at, or
/// [`POOL_PAGE_DIR_MISS`]; after the directory one all-zero entry answers
/// no piece (unpieced units and addresses past the 43 bits). A block holds
/// one entry of [`POOL_ENTRY_WORDS`] words per `1 << POOL_PAGE_SHIFT`
/// bytes. An entry for the bytes `[s, s + (1 << S))` in which at most one
/// piece start lies past `s` gives the search's answer for every byte `s +
/// i`: words 0-2 for `i` below the split (word 6), the descriptor slot of
/// the piece the search finds, that descriptor's byte at `s` (wrapping) and
/// the `i` its hits end at; words 3-5 the same for `i` at or past the
/// split. An entry with two or more starts past `s` names in word 7 the
/// first of its `1 << POOL_FAN_BITS` children, the entries of its
/// `1 << (S - POOL_FAN_BITS)`-byte parts (word 7 is 0 otherwise).
pub const POOL_PAGE_SHIFT: u32 = 16;
/// A directory word: no block is cached for the unit.
pub const POOL_PAGE_DIR_MISS: u32 = 1;
/// Words of a page table entry (see [`POOL_PAGE_SHIFT`]).
pub const POOL_ENTRY_WORDS: u32 = 8;
/// Children of an entry that splits (see [`POOL_PAGE_SHIFT`]): log2.
pub const POOL_FAN_BITS: u32 = 4;

impl Ctx {
    fn pool_table(&mut self) -> u32 {
        if let Some(&v) = self.builtins.get(&TABLE_KEY) {
            return v;
        }
        let u = self.u32t();
        let arr = self.m.id();
        crate::spirv::inst(&mut self.m.types, op::TYPE_RUNTIME_ARRAY, &[arr, u]);
        self.m.deco(arr, DECO_ARRAY_STRIDE, &[4]);
        let st = self.m.t_struct_unique(&[arr]);
        self.m.deco(st, DECO_BLOCK, &[]);
        self.m.member_deco(st, 0, DECO_OFFSET, &[0]);
        self.m.member_deco(st, 0, DECO_NON_WRITABLE, &[]);
        let p = self.m.t_ptr(STORAGE_BUFFER, st);
        let var = self.m.global(p, STORAGE_BUFFER);
        self.m.deco(var, DECO_SET, &[POOL_SET]);
        self.m.deco(var, DECO_BINDING, &[POOL_TABLE_BINDING]);
        self.builtins.insert(TABLE_KEY, var);
        self.globals.push(var);
        self.iface.pools = true;
        var
    }

    fn table_word(&mut self, var: u32, at: u32) -> u32 {
        let u = self.u32t();
        let z = self.m.c_u32(0);
        let p = self.m.t_ptr(STORAGE_BUFFER, u);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, z, at]);
        self.m.emit(op::LOAD, u, &[ptr])
    }

    /// The table word of field `f` (0 address low, 1 high, 2 size, 3 its
    /// descriptor's slot in the array) of piece `k`.
    fn piece_word(&mut self, var: u32, k: u32, f: u32) -> u32 {
        let u = self.u32t();
        let stride = self.m.c_u32(POOL_TABLE_STRIDE);
        let first = self.m.c_u32(POOL_TABLE_FIRST + f);
        let at = self.m.emit(op::I_MUL, u, &[k, stride]);
        let at = self.m.emit(op::I_ADD, u, &[at, first]);
        self.table_word(var, at)
    }

    /// The run-time search of the pool table for the 64-bit `addr`:
    /// whether a piece holds it, that piece, and the low word of the
    /// address its descriptor starts at. One function per program, kept a
    /// call (`DontInline`) where NVIDIA's compiler took tens of seconds on
    /// programs with every access's search inlined, and inlined in task and
    /// mesh programs, where NVIDIA's compiler gave a call's result to the
    /// wrong load.
    pub(crate) fn pool_search(&mut self, addr: u32) -> (u32, u32, u32) {
        let (lo, hi) = self.addr_words(addr);
        self.pool_search_words(lo, hi)
    }

    fn pool_search_words(&mut self, lo: u32, hi: u32) -> (u32, u32, u32) {
        let u = self.u32t();
        let b = self.boolt();
        let control = if matches!(self.stage, Stage::Task | Stage::Mesh) {
            FUNCTION_INLINE
        } else {
            FUNCTION_DONT_INLINE
        };
        let table = self.pool_table();
        let r = self.shared_fn::<std::convert::Infallible>(
            "pool_search".to_string(),
            &[lo, hi],
            control,
            |c, p| {
                let (lo, hi) = (p[0], p[1]);
                let z = c.m.c_u32(0);
                let one = c.m.c_u32(1);
                let n = c.table_word(table, z);
                let idx = c.pieces_at_or_below(table, n, lo, hi);
                let any = c.m.emit(op::I_NOT_EQUAL, b, &[idx, z]);
                let e = c.m.emit(op::I_SUB, u, &[idx, one]);
                let e = c.select(u, any, e, z);
                let blo = c.piece_word(table, e, 0);
                let bhi = c.piece_word(table, e, 1);
                let size = c.piece_word(table, e, 2);
                let dlo = c.m.emit(op::I_SUB, u, &[lo, blo]);
                let borrow = c.m.emit(op::U_LESS_THAN, b, &[lo, blo]);
                let bv = c.select(u, borrow, one, z);
                let dhi = c.m.emit(op::I_SUB, u, &[hi, bhi]);
                let dhi = c.m.emit(op::I_SUB, u, &[dhi, bv]);
                let high_ok = c.m.emit(op::I_EQUAL, b, &[dhi, z]);
                let low_ok = c.m.emit(op::U_LESS_THAN, b, &[dlo, size]);
                let inside = c.m.emit(op::LOGICAL_AND, b, &[high_ok, low_ok]);
                let inside = c.m.emit(op::LOGICAL_AND, b, &[inside, any]);
                Ok(c.select(u, inside, idx, z))
            },
        );
        let r = match r {
            Ok(r) => r,
            Err(e) => match e {},
        };
        let z = self.m.c_u32(0);
        let one = self.m.c_u32(1);
        let found = self.m.emit(op::I_NOT_EQUAL, b, &[r, z]);
        let idx = self.m.emit(op::I_SUB, u, &[r, one]);
        let idx = self.select(u, found, idx, z);
        let base = self.piece_word(table, idx, 0);
        (found, idx, base)
    }

    /// The page table's answer for the 64-bit `addr` (see
    /// [`POOL_PAGE_SHIFT`]): whether a piece holds it (the search's hit),
    /// that piece's descriptor slot and the address's byte in it. The
    /// unit's directory word, then one entry per level (all eight words of
    /// an entry are independent loads) until an entry that does not split.
    pub(crate) fn pool_page(&mut self, addr: u32) -> (u32, u32, u32) {
        let (lo, hi) = self.addr_words(addr);
        let (hit, idx, off, _, _) = self.pool_page_walk(lo, hi);
        (hit, idx, off)
    }

    /// [`Self::pool_page`] behind a one-entry cache in `main`'s locals:
    /// the run of addresses the last walk's entry gives one piece for (its
    /// high word, the low word it starts at, its length, the piece's
    /// descriptor slot and the descriptor's byte minus the address). An
    /// address in that run takes the walk's answer from it, exactly: the
    /// run lies inside one entry, whose answer for every byte of the run is
    /// that piece at that byte. Any other address walks and, on a hit,
    /// keeps its run. The cache starts empty (length 0); shared function
    /// bodies walk without it.
    pub(crate) fn pool_page_cached(&mut self, addr: u32) -> (u32, u32, u32) {
        if self.fn_depth > 0 {
            return self.pool_page(addr);
        }
        let u = self.u32t();
        let b = self.boolt();
        let (lo, hi) = self.addr_words(addr);
        let c = match self.page_cache {
            Some(c) => c,
            None => {
                let c = [0; 5].map(|_| {
                    let v = self.m.id();
                    self.locals.push(v);
                    v
                });
                self.page_cache = Some(c);
                c
            }
        };
        let [c_hi, c_lo, c_len, c_slot, c_delta] = c;
        let r = [0; 3].map(|_| {
            let v = self.m.id();
            self.locals.push(v);
            v
        });
        let z = self.m.c_u32(0);
        let one = self.m.c_u32(1);
        let khi = self.m.emit(op::LOAD, u, &[c_hi]);
        let klo = self.m.emit(op::LOAD, u, &[c_lo]);
        let klen = self.m.emit(op::LOAD, u, &[c_len]);
        let d = self.m.emit(op::I_SUB, u, &[lo, klo]);
        let same = self.m.emit(op::I_EQUAL, b, &[hi, khi]);
        let within = self.m.emit(op::U_LESS_THAN, b, &[d, klen]);
        let cached = self.m.emit(op::LOGICAL_AND, b, &[same, within]);
        let take = self.m.id();
        let walk = self.m.id();
        let done = self.m.id();
        self.m.emit_void(op::SELECTION_MERGE, &[done, 0]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[cached, take, walk]);
        self.m.emit_void(op::LABEL, &[take]);
        let slot = self.m.emit(op::LOAD, u, &[c_slot]);
        let delta = self.m.emit(op::LOAD, u, &[c_delta]);
        let off = self.m.emit(op::I_ADD, u, &[lo, delta]);
        self.m.emit_void(op::STORE, &[r[0], one]);
        self.m.emit_void(op::STORE, &[r[1], slot]);
        self.m.emit_void(op::STORE, &[r[2], off]);
        self.m.emit_void(op::BRANCH, &[done]);
        self.m.emit_void(op::LABEL, &[walk]);
        let (hit, idx, off, seg, len) = self.pool_page_walk(lo, hi);
        let hitw = self.select(u, hit, one, z);
        self.m.emit_void(op::STORE, &[r[0], hitw]);
        self.m.emit_void(op::STORE, &[r[1], idx]);
        self.m.emit_void(op::STORE, &[r[2], off]);
        // keep the run on a hit (a miss leaves the cache as it was)
        let delta = self.m.emit(op::I_SUB, u, &[off, lo]);
        for (v, new) in [(c_hi, hi), (c_lo, seg), (c_slot, idx), (c_delta, delta)] {
            let old = self.m.emit(op::LOAD, u, &[v]);
            let w = self.select(u, hit, new, old);
            self.m.emit_void(op::STORE, &[v, w]);
        }
        let w = self.select(u, hit, len, klen);
        self.m.emit_void(op::STORE, &[c_len, w]);
        self.m.emit_void(op::BRANCH, &[done]);
        self.m.emit_void(op::LABEL, &[done]);
        let hitw = self.m.emit(op::LOAD, u, &[r[0]]);
        let hit = self.m.emit(op::I_NOT_EQUAL, b, &[hitw, z]);
        let idx = self.m.emit(op::LOAD, u, &[r[1]]);
        let off = self.m.emit(op::LOAD, u, &[r[2]]);
        (hit, idx, off)
    }

    /// The walk of [`Self::pool_page`] for the address (`lo`, `hi`): also
    /// the low word of the first address of its run (the bytes of the
    /// last entry's half that holds it, up to where its hits end) and the
    /// run's length, meaningful on a hit.
    fn pool_page_walk(&mut self, lo: u32, hi: u32) -> (u32, u32, u32, u32, u32) {
        let u = self.u32t();
        let b = self.boolt();
        let table = self.pool_table();
        let z = self.m.c_u32(0);
        let one = self.m.c_u32(1);
        let k2 = self.m.c_u32(2);
        let first = self.table_word(table, k2);
        let top = self.m.c_u32(1 << (POOL_TOP_BITS + POOL_TOP_SHIFT - 32));
        let in_top = self.m.emit(op::U_LESS_THAN, b, &[hi, top]);
        let s1 = self.m.c_u32(POOL_TOP_SHIFT);
        let s1h = self.m.c_u32(32 - POOL_TOP_SHIFT);
        let glo = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[lo, s1]);
        let ghi = self.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[hi, s1h]);
        let g = self.m.emit(op::BITWISE_OR, u, &[ghi, glo]);
        let g = self.select(u, in_top, g, z);
        let iw = self.m.c_u32(POOL_INDEX_WORDS);
        let dir = self.m.emit(op::I_ADD, u, &[first, iw]);
        let at = self.m.emit(op::I_ADD, u, &[dir, g]);
        let d = self.table_word(table, at);
        let miss_d = self.m.c_u32(POOL_PAGE_DIR_MISS);
        let block = self.m.emit(op::I_NOT_EQUAL, b, &[d, miss_d]);
        let block = self.m.emit(op::LOGICAL_AND, b, &[block, in_top]);
        let units = self.m.c_u32(1 << POOL_TOP_BITS);
        let miss_at = self.m.emit(op::I_ADD, u, &[dir, units]);
        let ps = self.m.c_u32(POOL_PAGE_SHIFT);
        let pm = self.m.c_u32((1 << (POOL_TOP_SHIFT - POOL_PAGE_SHIFT)) - 1);
        let ew = self.m.c_u32(POOL_ENTRY_WORDS.trailing_zeros());
        let pg = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[lo, ps]);
        let pg = self.m.emit(op::BITWISE_AND, u, &[pg, pm]);
        let pg = self.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[pg, ew]);
        let e = self.m.emit(op::I_ADD, u, &[d, pg]);
        let e = self.select(u, block, e, miss_at);
        // the entry walk: `at` the entry, `sh` its level's shift
        let v_at = self.m.id();
        self.locals.push(v_at);
        let v_sh = self.m.id();
        self.locals.push(v_sh);
        let v_hit = self.m.id();
        self.locals.push(v_hit);
        let v_idx = self.m.id();
        self.locals.push(v_idx);
        let v_off = self.m.id();
        self.locals.push(v_off);
        let v_seg = self.m.id();
        self.locals.push(v_seg);
        let v_len = self.m.id();
        self.locals.push(v_len);
        self.m.emit_void(op::STORE, &[v_at, e]);
        self.m.emit_void(op::STORE, &[v_sh, ps]);
        let header = self.m.id();
        let body = self.m.id();
        let cont = self.m.id();
        let merge = self.m.id();
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[header]);
        self.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
        self.m.emit_void(op::BRANCH, &[body]);
        self.m.emit_void(op::LABEL, &[body]);
        let at = self.m.emit(op::LOAD, u, &[v_at]);
        let sh = self.m.emit(op::LOAD, u, &[v_sh]);
        let w: Vec<u32> = (0..POOL_ENTRY_WORDS)
            .map(|k| {
                let kk = self.m.c_u32(k);
                let a = self.m.emit(op::I_ADD, u, &[at, kk]);
                self.table_word(table, a)
            })
            .collect();
        let size = self.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[one, sh]);
        let mask = self.m.emit(op::I_SUB, u, &[size, one]);
        let inside = self.m.emit(op::BITWISE_AND, u, &[lo, mask]);
        let upper = self.m.emit(op::U_GREATER_THAN_EQUAL, b, &[inside, w[6]]);
        let idx = self.select(u, upper, w[3], w[0]);
        let base = self.select(u, upper, w[4], w[1]);
        let end = self.select(u, upper, w[5], w[2]);
        let off = self.m.emit(op::I_ADD, u, &[base, inside]);
        let hit = self.m.emit(op::U_LESS_THAN, b, &[inside, end]);
        let hitw = self.select(u, hit, one, z);
        self.m.emit_void(op::STORE, &[v_hit, hitw]);
        let begin = self.select(u, upper, w[6], z);
        let start = self.m.emit(op::I_SUB, u, &[lo, inside]);
        let seg = self.m.emit(op::I_ADD, u, &[start, begin]);
        let len = self.m.emit(op::I_SUB, u, &[end, begin]);
        self.m.emit_void(op::STORE, &[v_seg, seg]);
        self.m.emit_void(op::STORE, &[v_len, len]);
        self.m.emit_void(op::STORE, &[v_idx, idx]);
        self.m.emit_void(op::STORE, &[v_off, off]);
        let fb = self.m.c_u32(POOL_FAN_BITS);
        let deep = self.m.emit(op::I_NOT_EQUAL, b, &[w[7], z]);
        let can = self.m.emit(op::U_GREATER_THAN_EQUAL, b, &[sh, fb]);
        let deep = self.m.emit(op::LOGICAL_AND, b, &[deep, can]);
        let nsh = self.m.emit(op::I_SUB, u, &[sh, fb]);
        let nsh = self.select(u, deep, nsh, z);
        let fm = self.m.c_u32((1 << POOL_FAN_BITS) - 1);
        let part = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[lo, nsh]);
        let part = self.m.emit(op::BITWISE_AND, u, &[part, fm]);
        let part = self.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[part, ew]);
        let next = self.m.emit(op::I_ADD, u, &[w[7], part]);
        self.m.emit_void(op::STORE, &[v_at, next]);
        self.m.emit_void(op::STORE, &[v_sh, nsh]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[deep, cont, merge]);
        self.m.emit_void(op::LABEL, &[cont]);
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[merge]);
        // High addresses and spills use the full-width piece array. Its
        // sorted index need not be the descriptor slot of the piece.
        let sparse = self.m.id();
        let done = self.m.id();
        let dense = self.m.emit(op::LOAD, u, &[v_hit]);
        let missed = self.m.emit(op::I_EQUAL, b, &[dense, z]);
        self.m.emit_void(op::SELECTION_MERGE, &[done, 0]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[missed, sparse, done]);
        self.m.emit_void(op::LABEL, &[sparse]);
        let (found, piece, base) = self.pool_search_words(lo, hi);
        let slot = self.piece_word(table, piece, 3);
        let offset = self.m.emit(op::I_SUB, u, &[lo, base]);
        let found = self.select(u, found, one, z);
        self.m.emit_void(op::STORE, &[v_hit, found]);
        self.m.emit_void(op::STORE, &[v_idx, slot]);
        self.m.emit_void(op::STORE, &[v_off, offset]);
        // An overlapping piece may truncate this one's run at the next byte.
        self.m.emit_void(op::STORE, &[v_seg, lo]);
        self.m.emit_void(op::STORE, &[v_len, one]);
        self.m.emit_void(op::BRANCH, &[done]);
        self.m.emit_void(op::LABEL, &[done]);
        let hitw = self.m.emit(op::LOAD, u, &[v_hit]);
        let hit = self.m.emit(op::I_NOT_EQUAL, b, &[hitw, z]);
        let idx = self.m.emit(op::LOAD, u, &[v_idx]);
        let off = self.m.emit(op::LOAD, u, &[v_off]);
        let seg = self.m.emit(op::LOAD, u, &[v_seg]);
        let len = self.m.emit(op::LOAD, u, &[v_len]);
        (hit, idx, off, seg, len)
    }

    /// The number of pieces that start at or below the 64-bit address
    /// (`lo`, `hi`), of the `n` in the table: what a binary search of the
    /// sorted starts gives, from the index instead (see
    /// [`POOL_TOP_SHIFT`]): the entry of the address's 1 GiB unit, then of
    /// its 2 MiB unit and its 64 KiB unit where the unit above splits, is
    /// the pieces starting at or below that unit's first byte; the pieces
    /// starting between there and the address are counted on, at most the
    /// pieces that start in the address's last unit. Past 43 bits every
    /// piece is below.
    fn pieces_at_or_below(&mut self, table: u32, n: u32, lo: u32, hi: u32) -> u32 {
        let u = self.u32t();
        let b = self.boolt();
        let z = self.m.c_u32(0);
        let one = self.m.c_u32(1);
        let k2 = self.m.c_u32(2);
        let index = self.table_word(table, k2);
        let k3 = self.m.c_u32(3);
        let past = self.table_word(table, k3);
        let top = self.m.c_u32(1 << (POOL_TOP_BITS + POOL_TOP_SHIFT - 32));
        let in_top = self.m.emit(op::U_LESS_THAN, b, &[hi, top]);
        let s1 = self.m.c_u32(POOL_TOP_SHIFT);
        let s1h = self.m.c_u32(32 - POOL_TOP_SHIFT);
        let glo = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[lo, s1]);
        let ghi = self.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[hi, s1h]);
        let g = self.m.emit(op::BITWISE_OR, u, &[ghi, glo]);
        let at1 = self.m.emit(op::I_ADD, u, &[index, g]);
        let at1 = self.select(u, in_top, at1, z);
        let v1 = self.table_word(table, at1);
        let flag = self.m.c_u32(1 << 31);
        let mask = self.m.c_u32(!(1u32 << 31));
        let f1 = self.m.emit(op::BITWISE_AND, u, &[v1, flag]);
        let p1 = self.m.emit(op::I_NOT_EQUAL, b, &[f1, z]);
        let p1 = self.m.emit(op::LOGICAL_AND, b, &[in_top, p1]);
        let blk1 = self.m.emit(op::BITWISE_AND, u, &[v1, mask]);
        let s2 = self.m.c_u32(POOL_REGION_SHIFT);
        let m2 = self
            .m
            .c_u32((1 << (POOL_TOP_SHIFT - POOL_REGION_SHIFT)) - 1);
        let r = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[lo, s2]);
        let r = self.m.emit(op::BITWISE_AND, u, &[r, m2]);
        let at2 = self.m.emit(op::I_ADD, u, &[blk1, r]);
        let at2 = self.select(u, p1, at2, z);
        let v2 = self.table_word(table, at2);
        let f2 = self.m.emit(op::BITWISE_AND, u, &[v2, flag]);
        let p2 = self.m.emit(op::I_NOT_EQUAL, b, &[f2, z]);
        let p2 = self.m.emit(op::LOGICAL_AND, b, &[p1, p2]);
        let blk2 = self.m.emit(op::BITWISE_AND, u, &[v2, mask]);
        let s3 = self.m.c_u32(POOL_CHUNK_SHIFT);
        let m3 = self
            .m
            .c_u32((1 << (POOL_REGION_SHIFT - POOL_CHUNK_SHIFT)) - 1);
        let c = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[lo, s3]);
        let c = self.m.emit(op::BITWISE_AND, u, &[c, m3]);
        let at3 = self.m.emit(op::I_ADD, u, &[blk2, c]);
        let at3 = self.select(u, p2, at3, z);
        let v3 = self.table_word(table, at3);
        let first = self.select(u, p1, v2, v1);
        let first = self.select(u, p2, v3, first);
        let first = self.select(u, in_top, first, past);
        // count on: while piece `count` starts at or below the address
        let var = self.m.id();
        self.locals.push(var);
        self.m.emit_void(op::STORE, &[var, first]);
        let header = self.m.id();
        let body = self.m.id();
        let cont = self.m.id();
        let merge = self.m.id();
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[header]);
        self.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
        self.m.emit_void(op::BRANCH, &[body]);
        self.m.emit_void(op::LABEL, &[body]);
        let cnt = self.m.emit(op::LOAD, u, &[var]);
        let more = self.m.emit(op::U_LESS_THAN, b, &[cnt, n]);
        let e = self.select(u, more, cnt, z);
        let blo = self.piece_word(table, e, 0);
        let bhi = self.piece_word(table, e, 1);
        let hi_lt = self.m.emit(op::U_LESS_THAN, b, &[bhi, hi]);
        let hi_eq = self.m.emit(op::I_EQUAL, b, &[bhi, hi]);
        let lo_le = self.m.emit(op::U_LESS_THAN_EQUAL, b, &[blo, lo]);
        let eq_le = self.m.emit(op::LOGICAL_AND, b, &[hi_eq, lo_le]);
        let le = self.m.emit(op::LOGICAL_OR, b, &[hi_lt, eq_le]);
        let take = self.m.emit(op::LOGICAL_AND, b, &[more, le]);
        let next = self.m.emit(op::I_ADD, u, &[cnt, one]);
        self.m.emit_void(op::STORE, &[var, next]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[take, cont, merge]);
        self.m.emit_void(op::LABEL, &[cont]);
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[merge]);
        let after = self.m.emit(op::LOAD, u, &[var]);
        // the last pass stored one past the count
        self.m.emit(op::I_SUB, u, &[after, one])
    }

    fn pool_view(&mut self, ty: u32, size: u32) -> u32 {
        let key = VIEW_KEY + ty;
        if let Some(&v) = self.builtins.get(&key) {
            return v;
        }
        self.cap(CAP_RUNTIME_DESCRIPTOR_ARRAY);
        let st = self.view_block(ty, size);
        let arr = self.m.t_runtime_array(st);
        let p = self.m.t_ptr(STORAGE_BUFFER, arr);
        let var = self.m.global(p, STORAGE_BUFFER);
        self.m.deco(var, DECO_SET, &[POOL_SET]);
        self.m.deco(var, DECO_BINDING, &[POOL_ARRAY_BINDING]);
        self.m.deco(var, DECO_ALIASED, &[]);
        self.builtins.insert(key, var);
        self.globals.push(var);
        var
    }

    /// A pointer to `ty` at byte `off` of the pool descriptor `idx` (a
    /// piece's slot in the array, not its place in the sorted table);
    /// `None` for a type whose size is not a power of two.
    pub(crate) fn pool_ptr_at(&mut self, idx: u32, off: u32, ty: u32) -> Option<u32> {
        let bytes = self.access_bytes(ty);
        if !bytes.is_power_of_two() {
            return None;
        }
        let u = self.u32t();
        let sh = self.m.c_u32(bytes.trailing_zeros());
        let elem = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[off, sh]);
        let var = self.pool_view(ty, bytes);
        let z = self.m.c_u32(0);
        let p = self.m.t_ptr(STORAGE_BUFFER, ty);
        self.m.deco(idx, DECO_NON_UNIFORM, &[]);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, idx, z, elem]);
        self.nonuniform_caps();
        self.m.deco(ptr, DECO_NON_UNIFORM, &[]);
        self.read_only.note(ptr);
        self.iface.pools = true;
        Some(ptr)
    }
}
