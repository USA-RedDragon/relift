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
//! size, sorted by address, piece `k` element `k` of the array, then an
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
/// [`POOL_INDEX_WORDS`]): a directory of one word per
/// `1 << POOL_TOP_SHIFT` bytes of the 43-bit space ([`POOL_PAGE_DIR_SLOW`],
/// [`POOL_PAGE_DIR_MISS`] or the word a block starts at), each block two
/// words per `1 << POOL_PAGE_SHIFT`-byte page of its unit: the descriptor
/// slot (table word 3) of the piece that holds the whole page (or a flag, [`POOL_PAGE_SLOW`],
/// [`POOL_PAGE_MISS`]) and the byte of that descriptor the page starts at.
/// A page entry gives the search's own answer for every address in the
/// page; a page where the answer differs within it, or a unit without a
/// block, is marked slow and searched as before.
pub const POOL_PAGE_SHIFT: u32 = 16;
/// A directory word: the unit has no block, search it.
pub const POOL_PAGE_DIR_SLOW: u32 = 0;
/// A directory word: no piece holds any byte of the unit.
pub const POOL_PAGE_DIR_MISS: u32 = 1;
/// A page entry flag: search the page's addresses.
pub const POOL_PAGE_SLOW: u32 = 1 << 31;
/// A page entry flag: no piece holds any byte of the page.
pub const POOL_PAGE_MISS: u32 = 1 << 30;
/// A page entry flag: the page is split into `1 << POOL_SUB_SHIFT`-byte
/// sub-pages of [`POOL_SUB_WORDS`] words from the entry's second word:
/// the piece the search finds below the sub-page's split, its
/// descriptor's byte at the sub-page's first byte and the sub-page byte its
/// hits end at, then the same three for the piece starting at the split,
/// then the split. A piece word with [`POOL_PAGE_SLOW`] is searched.
pub const POOL_PAGE_SUB: u32 = 1 << 29;
/// See [`POOL_PAGE_SUB`].
pub const POOL_SUB_SHIFT: u32 = 12;
/// See [`POOL_PAGE_SUB`].
pub const POOL_SUB_WORDS: u32 = 8;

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
        let u = self.u32t();
        let b = self.boolt();
        let (lo, hi) = self.addr_words(addr);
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
    /// [`POOL_PAGE_SHIFT`]): whether a piece's descriptor holds the
    /// address's whole page, whether no piece holds any of it, that piece
    /// and the address's byte in its descriptor. Two table words in
    /// order (the unit's directory word, then the page's two words), where
    /// the search reads its index and counts on through the pieces.
    pub(crate) fn pool_page(&mut self, addr: u32) -> (u32, u32, u32, u32) {
        let u = self.u32t();
        let b = self.boolt();
        let (lo, hi) = self.addr_words(addr);
        let table = self.pool_table();
        let z = self.m.c_u32(0);
        let one = self.m.c_u32(1);
        let k2 = self.m.c_u32(2);
        let first = self.table_word(table, k2);
        let has_index = self.m.emit(op::I_NOT_EQUAL, b, &[first, z]);
        let top = self.m.c_u32(1 << (POOL_TOP_BITS + POOL_TOP_SHIFT - 32));
        let in_top = self.m.emit(op::U_LESS_THAN, b, &[hi, top]);
        let in_top = self.m.emit(op::LOGICAL_AND, b, &[in_top, has_index]);
        let s1 = self.m.c_u32(POOL_TOP_SHIFT);
        let s1h = self.m.c_u32(32 - POOL_TOP_SHIFT);
        let glo = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[lo, s1]);
        let ghi = self.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[hi, s1h]);
        let g = self.m.emit(op::BITWISE_OR, u, &[ghi, glo]);
        let iw = self.m.c_u32(POOL_INDEX_WORDS);
        let dir = self.m.emit(op::I_ADD, u, &[first, iw]);
        let at = self.m.emit(op::I_ADD, u, &[dir, g]);
        let at = self.select(u, in_top, at, z);
        let d = self.table_word(table, at);
        let slow_d = self.m.c_u32(POOL_PAGE_DIR_SLOW);
        let d = self.select(u, in_top, d, slow_d);
        let miss_d = self.m.c_u32(POOL_PAGE_DIR_MISS);
        let unit_miss = self.m.emit(op::I_EQUAL, b, &[d, miss_d]);
        let block = self.m.emit(op::U_GREATER_THAN, b, &[d, miss_d]);
        let ps = self.m.c_u32(POOL_PAGE_SHIFT);
        let pm = self.m.c_u32((1 << (POOL_TOP_SHIFT - POOL_PAGE_SHIFT)) - 1);
        let pg = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[lo, ps]);
        let pg = self.m.emit(op::BITWISE_AND, u, &[pg, pm]);
        let pg = self.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[pg, one]);
        let e = self.m.emit(op::I_ADD, u, &[d, pg]);
        let e = self.select(u, block, e, z);
        let x = self.table_word(table, e);
        let e1 = self.m.emit(op::I_ADD, u, &[e, one]);
        let y = self.table_word(table, e1);
        // a split page: the sub-page's half the address lies in
        let sf = self.m.c_u32(POOL_PAGE_SUB);
        let is_sub = self.m.emit(op::BITWISE_AND, u, &[x, sf]);
        let is_sub = self.m.emit(op::I_NOT_EQUAL, b, &[is_sub, z]);
        let is_sub = self.m.emit(op::LOGICAL_AND, b, &[block, is_sub]);
        let ss = self.m.c_u32(POOL_SUB_SHIFT);
        let sm = self.m.c_u32((1 << (POOL_PAGE_SHIFT - POOL_SUB_SHIFT)) - 1);
        let q = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[lo, ss]);
        let q = self.m.emit(op::BITWISE_AND, u, &[q, sm]);
        let sw = self.m.c_u32(POOL_SUB_WORDS);
        let q = self.m.emit(op::I_MUL, u, &[q, sw]);
        let sat = self.m.emit(op::I_ADD, u, &[y, q]);
        let sat = self.select(u, is_sub, sat, z);
        let k6 = self.m.c_u32(6);
        let at6 = self.m.emit(op::I_ADD, u, &[sat, k6]);
        let split = self.table_word(table, at6);
        let sl = self.m.c_u32((1 << POOL_SUB_SHIFT) - 1);
        let insub = self.m.emit(op::BITWISE_AND, u, &[lo, sl]);
        let upper = self.m.emit(op::U_GREATER_THAN_EQUAL, b, &[insub, split]);
        let k3 = self.m.c_u32(3);
        let half = self.select(u, upper, k3, z);
        let h0 = self.m.emit(op::I_ADD, u, &[sat, half]);
        let sp = self.table_word(table, h0);
        let h1 = self.m.emit(op::I_ADD, u, &[h0, one]);
        let sy = self.table_word(table, h1);
        let h2 = self.m.emit(op::I_ADD, u, &[h1, one]);
        let send = self.table_word(table, h2);
        let slowf = self.m.c_u32(POOL_PAGE_SLOW);
        let sslow = self.m.emit(op::BITWISE_AND, u, &[sp, slowf]);
        let sslow = self.m.emit(op::I_NOT_EQUAL, b, &[sslow, z]);
        let sin = self.m.emit(op::U_LESS_THAN, b, &[insub, send]);
        let not_slow = self.m.emit(op::LOGICAL_NOT, b, &[sslow]);
        let shit = self.m.emit(op::LOGICAL_AND, b, &[not_slow, sin]);
        let shit = self.m.emit(op::LOGICAL_AND, b, &[is_sub, shit]);
        let smiss = self.m.emit(op::LOGICAL_NOT, b, &[sin]);
        let smiss = self.m.emit(op::LOGICAL_AND, b, &[not_slow, smiss]);
        let smiss = self.m.emit(op::LOGICAL_AND, b, &[is_sub, smiss]);
        let flags = self
            .m
            .c_u32(POOL_PAGE_SLOW | POOL_PAGE_MISS | POOL_PAGE_SUB);
        let fl = self.m.emit(op::BITWISE_AND, u, &[x, flags]);
        let plain = self.m.emit(op::I_EQUAL, b, &[fl, z]);
        let whole = self.m.emit(op::LOGICAL_AND, b, &[block, plain]);
        let fast = self.m.emit(op::LOGICAL_OR, b, &[whole, shit]);
        let mf = self.m.c_u32(POOL_PAGE_MISS);
        let pmiss = self.m.emit(op::BITWISE_AND, u, &[x, mf]);
        let pmiss = self.m.emit(op::I_NOT_EQUAL, b, &[pmiss, z]);
        let pmiss = self.m.emit(op::LOGICAL_AND, b, &[block, pmiss]);
        let miss = self.m.emit(op::LOGICAL_OR, b, &[unit_miss, pmiss]);
        let miss = self.m.emit(op::LOGICAL_OR, b, &[miss, smiss]);
        let piece = self.select(u, is_sub, sp, x);
        let idx = self.select(u, fast, piece, z);
        let low = self.m.c_u32((1 << POOL_PAGE_SHIFT) - 1);
        let inpage = self.m.emit(op::BITWISE_AND, u, &[lo, low]);
        let off = self.m.emit(op::I_ADD, u, &[y, inpage]);
        let soff = self.m.emit(op::I_ADD, u, &[sy, insub]);
        let off = self.select(u, is_sub, soff, off);
        (fast, miss, idx, off)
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

    /// A pointer to `ty` at `addr` through pool piece `idx` (its descriptor
    /// is the one its table word 3 names), whose descriptor starts at the address with low word `base_lo`; `None` for
    /// a type whose size is not a power of two.
    pub(crate) fn pool_ptr(&mut self, idx: u32, base_lo: u32, addr: u32, ty: u32) -> Option<u32> {
        let bytes = self.access_bytes(ty);
        if !bytes.is_power_of_two() {
            return None;
        }
        let u = self.u32t();
        let lo = self.addr_low(addr);
        let off = self.m.emit(op::I_SUB, u, &[lo, base_lo]);
        let table = self.pool_table();
        let slot = self.piece_word(table, idx, 3);
        self.pool_ptr_at(slot, off, ty)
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
