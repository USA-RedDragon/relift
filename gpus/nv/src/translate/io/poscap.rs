//! Position capture: a vertex program's variant for per-object motion
//! ([`Options::pos_capture`](super::super::Options::pos_capture)).
//!
//! The runtime draws a vertex program it already translated a second time,
//! with rasterizer discard, to learn where each vertex was: once with this
//! frame's inputs and once with the frame before's. The variant runs the
//! program's own code, so the positions are the ones the normal translation
//! gives for the same inputs, bit for bit, on any game. It never changes
//! what the game sees:
//!
//! - Every store to `a[0x70..0x80]` (the clip-space position) also stores the
//!   word to the vertex's record in a relift-owned scratch buffer, and the
//!   record starts at (0, 0, 0, 1) as the position does. Other outputs are
//!   kept as the program writes them (nothing reads them: the draw has no
//!   fragment stage).
//! - Every guest memory store goes to the scratch buffer's sink
//!   ([`SINK`]) instead, so no store reaches guest memory, no page is
//!   marked written and the interface records no global store.
//! - A program whose position could differ from the normal program's for
//!   the same inputs gets no variant (translation fails, the runtime keeps
//!   camera motion for its draws): one with an atomic (its result would
//!   come from the sink; `RED` is refused too, since a 64-bit one is a
//!   compare-and-swap loop), a surface store or atomic, or a global store
//!   together with a global load (the load might read the dropped store).
//! - Constant banks are the normal program's descriptors (set and binding
//!   of [`cbuf_binding`](super::super::cbuf_binding)): the runtime binds
//!   the frame before's copies there. Storage reached through a slot's
//!   descriptor likewise (the runtime binds the old copy in the slot).
//! - Global reads through an address go through the remap table in the
//!   scratch header: an address inside entry `k`'s source range reads the
//!   same offset of its destination (the runtime's copy of that range from
//!   the frame before); others read guest memory as the program does.
//!
//! The scratch buffer's device address is in the fixed-state push
//! constants at [`PUSH_XFB_SCRATCH`](super::xfb::PUSH_XFB_SCRATCH) (the
//! memory path's member: a vertex program has no capture of its own then).
//! Its layout, in bytes, 64-byte aligned:
//!
//! | at | what |
//! |----|------|
//! | 0 | [`SINK`]: 64 bytes the dropped stores write |
//! | 64 | [`FIRST`]: the vertex index of record 0 (the draw's first vertex, or base vertex for an indexed draw) |
//! | 68 | [`PER_INSTANCE`]: records per instance |
//! | 72 | [`REMAPS`]: remap entries in use (at most [`MAX_REMAPS`]) |
//! | 76 | [`CAPACITY`]: records the buffer holds; a vertex past them stores nothing |
//! | 128 | [`REMAP_TABLE`]: per entry 8 words: source address (lo, hi), size (lo, hi), destination address (lo, hi), 2 unused |
//! | 4096 | [`RECORDS`]: per vertex `(instance - base instance) * per instance + (vertex index - first)`, its clip position as 4 floats |

use super::super::Ctx;
use super::super::{Res, bad};
use crate::Inst;
use crate::Operand;
use crate::spirv::op;

/// Byte offset of the sink the dropped stores write (64 bytes).
pub const SINK: u32 = 0;
/// Byte offset of the vertex index of record 0.
pub const FIRST: u32 = 64;
/// Byte offset of the records per instance.
pub const PER_INSTANCE: u32 = 68;
/// Byte offset of the count of remap entries in use.
pub const REMAPS: u32 = 72;
/// Byte offset of the count of records the buffer holds.
pub const CAPACITY: u32 = 76;
/// Byte offset of the remap table.
pub const REMAP_TABLE: u32 = 128;
/// Bytes per remap entry.
pub const REMAP_BYTES: u32 = 32;
/// The most remap entries the table holds.
pub const MAX_REMAPS: u32 = (RECORDS - REMAP_TABLE) / REMAP_BYTES;
/// Byte offset of the records.
pub const RECORDS: u32 = 4096;
/// Bytes per record.
pub const RECORD_BYTES: u32 = 16;

const RZ: u8 = 255;

fn is_global_store(m: &str) -> bool {
    matches!(m, "STG" | "ST")
}

fn is_global_load(m: &str) -> bool {
    matches!(m, "LDG" | "LD" | "LDGSTS")
}

/// Why a program gets no position capture variant, if it gets none (see
/// the module documentation).
#[must_use]
pub fn refusal(insts: &[Inst]) -> Option<String> {
    let mut store = None;
    let mut load = None;
    for (k, i) in insts.iter().enumerate() {
        let m = i.mnemonic;
        match m {
            "ATOM" | "ATOMG" | "RED" => {
                let result = !matches!(i.ops.first(), Some(Operand::Reg(RZ, _)));
                return Some(format!(
                    "{m} at {:#x}{}: its value would come from the sink",
                    16 * k,
                    if result {
                        ""
                    } else {
                        " (no result; may be a CAS loop)"
                    }
                ));
            }
            "SUST" | "SURED" | "SUATOM" => {
                return Some(format!("{m} at {:#x}: a surface write", 16 * k));
            }
            _ => {}
        }
        if is_global_store(m) {
            store.get_or_insert(k);
        }
        if is_global_load(m) {
            load.get_or_insert(k);
        }
    }
    match (store, load) {
        (Some(s), Some(l)) => Some(format!(
            "a global store at {:#x} and a global load at {:#x}: the load might read the dropped store",
            16 * s,
            16 * l
        )),
        _ => None,
    }
}

/// Refuses, before translating, a program the variant cannot capture
/// exactly.
pub(crate) fn prescan(c: &mut Ctx, insts: &[Inst]) -> Res<()> {
    if !c.pos_capture {
        return Ok(());
    }
    if !c.host.bda {
        return bad("position capture without buffer device addresses");
    }
    if c.vs_stash || c.io.xfb.layout.is_some() && c.host.transform_feedback {
        return bad("position capture of a capturing or stashing program");
    }
    if let Some(why) = refusal(insts) {
        return bad(format!("position capture: {why}"));
    }
    c.iface.pos_capture = true;
    Ok(())
}

impl Ctx {
    /// The scratch buffer's address plus `k`.
    fn poscap_at(&mut self, k: u32) -> u32 {
        let (lo, hi) = self.push_xfb_scratch();
        let base = self.addr_pair(lo, hi);
        self.addr_add_const(base, u64::from(k))
    }

    /// A pointer to `ty` at scratch byte `k`, past any slot route.
    fn poscap_ptr(&mut self, k: u32, ty: u32) -> u32 {
        let at = self.poscap_at(k);
        self.poscap_ptr_at(at, ty)
    }

    fn poscap_ptr_at(&mut self, at: u32, ty: u32) -> u32 {
        let route = self.route.take();
        let p = self.global_ptr(at, ty);
        self.route = route;
        p
    }

    fn poscap_word(&mut self, k: u32) -> u32 {
        let u = self.u32t();
        let p = self.poscap_ptr(k, u);
        self.m.emit(op::LOAD, u, &[p, 2, 4])
    }

    /// Where a dropped store of `ty` writes: the sink.
    pub(crate) fn poscap_sink(&mut self, ty: u32) -> u32 {
        self.poscap_ptr(SINK, ty)
    }

    /// The vertex's record index and whether the buffer holds it.
    fn poscap_record(&mut self) -> (u32, u32) {
        let u = self.u32t();
        let b = self.boolt();
        let vs = self.input_slot(0x2fc).expect("the vertex index");
        let vi = self.load_slot(&vs);
        let is = self.input_slot(0x2f8).expect("the instance index");
        let ii = self.load_slot(&is);
        let first = self.poscap_word(FIRST);
        let per = self.poscap_word(PER_INSTANCE);
        let cap = self.poscap_word(CAPACITY);
        let v = self.m.emit(op::I_SUB, u, &[vi, first]);
        let r = self.m.emit(op::I_MUL, u, &[ii, per]);
        let r = self.m.emit(op::I_ADD, u, &[r, v]);
        let fits = self.m.emit(op::U_LESS_THAN, b, &[r, cap]);
        (r, fits)
    }

    /// Stores `vals` (component, bits) to the vertex's record, when it fits.
    fn poscap_put(&mut self, vals: &[(u32, u32)]) {
        let u = self.u32t();
        let (r, fits) = self.poscap_record();
        let (go, merge) = (self.m.id(), self.m.id());
        self.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[fits, go, merge]);
        self.m.emit_void(op::LABEL, &[go]);
        let k = self.m.c_u32(RECORD_BYTES);
        let off = self.m.emit(op::I_MUL, u, &[r, k]);
        let off = self.addr_zext(off);
        let base = self.poscap_at(RECORDS);
        let rec = self.addr_add(base, off);
        for &(comp, bits) in vals {
            let at = self.addr_add_const(rec, u64::from(4 * comp));
            let p = self.poscap_ptr_at(at, u);
            self.m.emit_void(op::STORE, &[p, bits, 2, 4]);
        }
        self.m.emit_void(op::BRANCH, &[merge]);
        self.m.emit_void(op::LABEL, &[merge]);
    }

    /// The record's start, (0, 0, 0, 1) as the position's.
    pub(crate) fn poscap_defaults(&mut self) {
        if !self.pos_capture {
            return;
        }
        let zero = self.m.c_u32(0);
        let one = self.m.c_u32(0x3f80_0000);
        self.poscap_put(&[(0, zero), (1, zero), (2, zero), (3, one)]);
    }

    /// A vertex program's store of `bits` to the attribute word at `off`:
    /// to the record too when it is a position word.
    pub(crate) fn poscap_store(&mut self, off: u32, bits: u32) {
        if !self.pos_capture || !(0x70..0x80).contains(&off) {
            return;
        }
        self.poscap_put(&[((off - 0x70) / 4, bits)]);
    }

    /// `addr` through the remap table: the destination's same offset when
    /// a source range holds it, else `addr`.
    pub(crate) fn poscap_remap(&mut self, addr: u32) -> u32 {
        let u = self.u32t();
        let b = self.boolt();
        let (alo, ahi) = self.addr_words(addr);
        let n0 = self.poscap_word(REMAPS);
        let maxn = self.m.c_u32(MAX_REMAPS);
        let lt = self.m.emit(op::U_LESS_THAN, b, &[n0, maxn]);
        let n = self.m.emit(op::SELECT, u, &[lt, n0, maxn]);
        let (vi, vlo, vhi) = (self.m.id(), self.m.id(), self.m.id());
        self.locals.extend([vi, vlo, vhi]);
        let zero = self.m.c_u32(0);
        let one = self.m.c_u32(1);
        self.m.emit_void(op::STORE, &[vi, zero]);
        self.m.emit_void(op::STORE, &[vlo, alo]);
        self.m.emit_void(op::STORE, &[vhi, ahi]);
        let (header, check, body, cont, merge) = (
            self.m.id(),
            self.m.id(),
            self.m.id(),
            self.m.id(),
            self.m.id(),
        );
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[header]);
        self.m.emit_void(op::LOOP_MERGE, &[merge, cont, 0]);
        self.m.emit_void(op::BRANCH, &[check]);
        self.m.emit_void(op::LABEL, &[check]);
        let i = self.m.emit(op::LOAD, u, &[vi]);
        let more = self.m.emit(op::U_LESS_THAN, b, &[i, n]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[more, body, merge]);
        self.m.emit_void(op::LABEL, &[body]);
        let kb = self.m.c_u32(REMAP_BYTES);
        let eoff = self.m.emit(op::I_MUL, u, &[i, kb]);
        let eoff = self.addr_zext(eoff);
        let table = self.poscap_at(REMAP_TABLE);
        let e = self.addr_add(table, eoff);
        let mut w = [0u32; 6];
        for (k, slot) in w.iter_mut().enumerate() {
            let at = self.addr_add_const(e, 4 * k as u64);
            let p = self.poscap_ptr_at(at, u);
            *slot = self.m.emit(op::LOAD, u, &[p, 2, 4]);
        }
        let [slo, shi, zlo, zhi, dlo, dhi] = w;
        // d = addr - source, modulo 2^64; inside when d < size (unsigned)
        let dl = self.m.emit(op::I_SUB, u, &[alo, slo]);
        let borrow = self.m.emit(op::U_LESS_THAN, b, &[alo, slo]);
        let bw = self.m.emit(op::SELECT, u, &[borrow, one, zero]);
        let dh = self.m.emit(op::I_SUB, u, &[ahi, shi]);
        let dh = self.m.emit(op::I_SUB, u, &[dh, bw]);
        let hlt = self.m.emit(op::U_LESS_THAN, b, &[dh, zhi]);
        let heq = self.m.emit(op::I_EQUAL, b, &[dh, zhi]);
        let llt = self.m.emit(op::U_LESS_THAN, b, &[dl, zlo]);
        let both = self.m.emit(op::LOGICAL_AND, b, &[heq, llt]);
        let inside = self.m.emit(op::LOGICAL_OR, b, &[hlt, both]);
        let d = self.addr_pair(dl, dh);
        let dst = self.addr_pair(dlo, dhi);
        let to = self.addr_add(dst, d);
        let (tlo, thi) = self.addr_words(to);
        let clo = self.m.emit(op::LOAD, u, &[vlo]);
        let chi = self.m.emit(op::LOAD, u, &[vhi]);
        let nlo = self.m.emit(op::SELECT, u, &[inside, tlo, clo]);
        let nhi = self.m.emit(op::SELECT, u, &[inside, thi, chi]);
        self.m.emit_void(op::STORE, &[vlo, nlo]);
        self.m.emit_void(op::STORE, &[vhi, nhi]);
        self.m.emit_void(op::BRANCH, &[cont]);
        self.m.emit_void(op::LABEL, &[cont]);
        let i1 = self.m.emit(op::I_ADD, u, &[i, one]);
        self.m.emit_void(op::STORE, &[vi, i1]);
        self.m.emit_void(op::BRANCH, &[header]);
        self.m.emit_void(op::LABEL, &[merge]);
        let lo = self.m.emit(op::LOAD, u, &[vlo]);
        let hi = self.m.emit(op::LOAD, u, &[vhi]);
        self.addr_pair(lo, hi)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::RegMods;

    fn i(m: &'static str, dst: Option<u8>) -> Inst {
        let mut x = Inst::new(m);
        if let Some(d) = dst {
            x.ops.push(Operand::Reg(d, RegMods::default()));
        }
        x
    }

    #[test]
    fn refusals_name_what_could_read_a_dropped_write() {
        assert_eq!(refusal(&[i("LDG", Some(0)), i("FMUL", Some(1))]), None);
        assert_eq!(refusal(&[i("STG", None)]), None, "a store alone is dropped");
        let r = refusal(&[i("FMUL", Some(0)), i("ATOMG", Some(4))]).unwrap();
        assert!(r.starts_with("ATOMG at 0x10"), "{r}");
        let r = refusal(&[i("RED", Some(RZ))]).unwrap();
        assert!(r.contains("no result"), "{r}");
        assert!(refusal(&[i("SUST", None)]).unwrap().contains("surface"));
        let r = refusal(&[i("LDG", Some(0)), i("STG", None)]).unwrap();
        assert!(
            r.contains("store at 0x10") && r.contains("load at 0x0"),
            "{r}"
        );
    }
}
