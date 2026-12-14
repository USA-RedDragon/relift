//! Geometry programs as compute shaders, for a host without geometry
//! shaders (MoltenVK) or by [`Options::gs_compute`](super::super::Options).
//!
//! One invocation is one (input primitive, invocation id) pair of the
//! hardware's geometry stage: the global invocation index `g` is
//! `primitive * invocations + invocation`, the dispatch covers
//! `PUSH_GS_COUNT` of them and the rest return at once.
//!
//! The stage's inputs come from memory instead of the previous stage. A
//! vertex pass runs the vertex program as a vertex shader with the
//! rasterizer discarding and stores every attribute it writes to a record of
//! [`RECORD_BYTES`] bytes per vertex at the attribute's byte address
//! (`io::vtg::vertex_stash`); the table at `PUSH_GS_TABLE` names, for each
//! input primitive vertex (`primitive * vertices + k`), the record of the
//! vertex it takes (the runtime builds it from the draw's index data and
//! primitive mode). An attribute read of a vertex (`ALD` with a vertex
//! operand) loads that record's word, so the program sees the values the
//! vertex program wrote. Outputs the program writes are private variables
//! and are never rasterized: `OUT.EMIT` stores the capture words to a
//! record as the memory path does, and the runtime packs them after the
//! dispatch.

use super::super::{Ctx, HostProfile, INPUT, OUTPUT};
use crate::program::Stage;
use crate::spirv::op;

/// Bytes of one vertex's record in the vertex pass's output: the attribute
/// address space of the hardware's stage buffer.
pub const RECORD_BYTES: u32 = 0x400;
/// Byte offset in the fixed-state push constant block of the 64-bit device
/// address of the vertex pass's records.
pub const PUSH_GS_RECORDS: u32 = 32;
/// Byte offset of the 64-bit device address of the primitive vertex table.
pub const PUSH_GS_TABLE: u32 = 40;
/// Byte offset of the number of invocations the dispatch covers.
pub const PUSH_GS_COUNT: u32 = 48;
/// Byte offset of the 64-bit device address of the rasterized output rows.
pub const PUSH_GS_OUT: u32 = 56;
/// Invocations per workgroup.
pub const LOCAL_SIZE: u32 = 64;

const B_GLOBAL_INVOCATION_ID: u32 = 28;
const MEMBER_RECORDS: u32 = 6;
const MEMBER_TABLE: u32 = 7;
const MEMBER_COUNT: u32 = 8;
const MEMBER_OUT: u32 = 9;
const CAP_GEOMETRY: u32 = 2;
const CAP_GEOMETRY_STREAMS: u32 = 54;
const STORAGE_OUTPUT: u32 = OUTPUT;
const STORAGE_PRIVATE: u32 = 6;
const DECO_BUILTIN: u32 = 11;
const DECO_LOCATION: u32 = 30;
const OP_TYPE_POINTER: u16 = 32;
const OP_VARIABLE: u16 = 59;
const OP_DECORATE: u16 = 71;

impl Ctx {
    /// The global invocation index.
    fn gs_global_index(&mut self) -> u32 {
        let u = self.u32t();
        let v3 = self.m.t_vec(u, 3);
        let var = self.builtin(B_GLOBAL_INVOCATION_ID, INPUT, v3);
        self.iface.builtins.insert(B_GLOBAL_INVOCATION_ID);
        let w = self.m.emit(op::LOAD, v3, &[var]);
        self.m.emit(op::COMPOSITE_EXTRACT, u, &[w, 0])
    }

    /// The (primitive id, invocation id) of the running invocation.
    pub(crate) fn gs_ids(&mut self) -> (u32, u32) {
        let g = self.gs_global_index();
        let u = self.u32t();
        let n = self.sph().threads_per_input_primitive().max(1);
        let k = self.m.c_u32(n);
        let prim = self.m.emit(op::U_DIV, u, &[g, k]);
        let inv = self.m.emit(op::U_MOD, u, &[g, k]);
        (prim, inv)
    }

    fn gs_push_pair(&mut self, member: u32) -> u32 {
        let var = self.push_block();
        let u = self.u32t();
        let v2 = self.m.t_vec(u, 2);
        let p = self.m.t_ptr(super::PUSH_CONSTANT, v2);
        let i = self.m.c_u32(member);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, i]);
        let w = self.m.emit(op::LOAD, v2, &[ptr]);
        let lo = self.m.emit(op::COMPOSITE_EXTRACT, u, &[w, 0]);
        let hi = self.m.emit(op::COMPOSITE_EXTRACT, u, &[w, 1]);
        self.addr_pair(lo, hi)
    }

    /// The register bits of attribute word `off` of input vertex `idx` of
    /// the running invocation's primitive, read from the vertex pass's
    /// records.
    pub(crate) fn gs_read_input(&mut self, off: u32, idx: u32) -> u32 {
        let u = self.u32t();
        let (prim, _) = self.gs_ids();
        let n = self.io.vtg.pipe.gs_input.vertices();
        let kn = self.m.c_u32(n);
        let at = self.m.emit(op::I_MUL, u, &[prim, kn]);
        let at = self.m.emit(op::I_ADD, u, &[at, idx]);
        let four = self.m.c_u32(4);
        let at = self.m.emit(op::I_MUL, u, &[at, four]);
        let table = self.gs_push_pair(MEMBER_TABLE);
        let at = self.addr_zext(at);
        let at = self.addr_add(table, at);
        let p = self.global_ptr(at, u);
        let slot = self.m.emit(op::LOAD, u, &[p, 2, 4]);
        let base = self.gs_push_pair(MEMBER_RECORDS);
        let at = self.record_at(base, slot);
        let at = self.addr_add_const(at, u64::from(off));
        let p = self.global_ptr(at, u);
        self.m.emit(op::LOAD, u, &[p, 2, 4])
    }

    /// Ends the invocations past the dispatch's count.
    pub(crate) fn gs_prologue(&mut self) {
        if !self.gs_compute {
            return;
        }
        let g = self.gs_global_index();
        let var = self.push_block();
        let u = self.u32t();
        let p = self.m.t_ptr(super::PUSH_CONSTANT, u);
        let i = self.m.c_u32(MEMBER_COUNT);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, i]);
        let count = self.m.emit(op::LOAD, u, &[ptr]);
        let b = self.boolt();
        let ok = self.m.emit(op::U_LESS_THAN, b, &[g, count]);
        let (go, stop) = (self.m.id(), self.m.id());
        self.m.emit_void(op::SELECTION_MERGE, &[go, 0]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[ok, go, stop]);
        self.m.emit_void(op::LABEL, &[stop]);
        self.m.emit_void(op::RETURN, &[]);
        self.m.emit_void(op::LABEL, &[go]);
    }
}

/// Makes the module a compute shader's: the stage's outputs become private
/// variables, and the geometry capabilities go.
pub(crate) fn lower(c: &mut Ctx) {
    c.caps.remove(&CAP_GEOMETRY);
    c.caps.remove(&CAP_GEOMETRY_STREAMS);
    let mut vars = Vec::new();
    let mut at = 0;
    while at < c.m.types.len() {
        let w = c.m.types[at];
        let (len, opc) = ((w >> 16) as usize, (w & 0xffff) as u16);
        if opc == OP_TYPE_POINTER && c.m.types[at + 2] == STORAGE_OUTPUT {
            c.m.types[at + 2] = STORAGE_PRIVATE;
        }
        if opc == OP_VARIABLE && c.m.types[at + 3] == STORAGE_OUTPUT {
            c.m.types[at + 3] = STORAGE_PRIVATE;
            vars.push(c.m.types[at + 2]);
        }
        at += len.max(1);
    }
    let mut kept = Vec::with_capacity(c.m.decos.len());
    let mut at = 0;
    while at < c.m.decos.len() {
        let w = c.m.decos[at];
        let (len, opc) = ((w >> 16) as usize, (w & 0xffff) as u16);
        let drop = opc == OP_DECORATE
            && vars.contains(&c.m.decos[at + 1])
            && matches!(c.m.decos[at + 2], DECO_BUILTIN | DECO_LOCATION);
        if !drop {
            kept.extend_from_slice(&c.m.decos[at..at + len]);
        }
        at += len.max(1);
    }
    c.m.decos = kept;
}

const B_POSITION: u32 = 0;
const B_POINT_SIZE: u32 = 1;
const B_CLIP_DISTANCE: u32 = 3;
const B_LAYER: u32 = 9;
const B_VERTEX_INDEX: u32 = 42;
const CAP_CLIP_DISTANCE: u32 = 32;
const CAP_VIEWPORT_INDEX_LAYER: u32 = 5254;

/// What the rasterized output rows of a geometry program as a compute
/// shader look like (`Interface::gs_compute`).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct GsOut {
    /// Words of one row.
    pub row_words: u32,
    /// Vertices an invocation may emit.
    pub max_vertices: u32,
    /// Invocations per input primitive.
    pub invocations: u32,
    /// The output topology: 1 point list, 6 line strip, 7 triangle strip.
    pub topology: u32,
    /// The program's SPH.
    pub sph: [u32; 32],
}

/// A per-vertex output of a geometry program, a word of its rows.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Comp {
    PointSize,
    /// Position component 0 to 3.
    Position(u32),
    /// Generic location and component.
    Generic(u32, u32),
    /// Clip distance `n`.
    Clip(u32),
    Layer,
    ViewportIndex,
}

impl Comp {
    /// The attribute byte address the program stores it at.
    fn address(self) -> u32 {
        match self {
            Comp::PointSize => 0x6c,
            Comp::Position(s) => 0x70 + 4 * s,
            Comp::Generic(l, s) if l < 32 => 0x80 + 16 * l + 4 * s,
            Comp::Generic(l, s) => 0x300 + 16 * (l - 32) + 4 * s,
            Comp::Clip(n) => 0x2c0 + 4 * n,
            Comp::Layer => 0x64,
            Comp::ViewportIndex => 0x68,
        }
    }
}

/// The per-vertex outputs of a geometry program, in the order of its rows:
/// every word its SPH output map names (words 13 to 18, bit `b` for the
/// attribute at `0x40 + 4 b`) that the rasterizer reads. Includes the
/// viewport index selected by the guest.
///
/// # Errors
///
/// An output the rows cannot hold.
pub fn components(sph: &[u32; 32]) -> super::Res<Vec<Comp>> {
    let mut out = Vec::new();
    for b in 0..192u32 {
        if (sph[13 + (b / 32) as usize] >> (b % 32)) & 1 == 0 {
            continue;
        }
        let a = 0x40 + 4 * b;
        out.push(match a {
            0x40..=0x60 => continue,
            0x64 => Comp::Layer,
            0x68 => Comp::ViewportIndex,
            0x6c => Comp::PointSize,
            0x70..0x80 => Comp::Position((a - 0x70) / 4),
            0x80..0x280 => Comp::Generic((a - 0x80) / 16, (a % 16) / 4),
            0x2c0..0x2e0 => Comp::Clip((a - 0x2c0) / 4),
            0x300..0x3a0 => Comp::Generic(32 + (a - 0x300) / 16, (a % 16) / 4),
            _ => return super::bad(format!("geometry output {a:#x} as a compute shader")),
        });
    }
    Ok(out)
}

#[test]
fn geometry_rows_preserve_viewport_index() {
    let mut sph = [0; 32];
    sph[13] = 1 << 10;
    let row = components(&sph).expect("viewport index output");
    assert_eq!(row[0].address(), 0x68);
}

/// The rows of a geometry program's output.
///
/// # Errors
///
/// As [`components`].
pub fn out_layout(sph: &[u32; 32]) -> super::Res<GsOut> {
    let s = crate::program::Sph { words: *sph };
    Ok(GsOut {
        row_words: 1 + components(sph)?.len() as u32,
        max_vertices: s.max_output_vertices().max(1),
        invocations: s.threads_per_input_primitive().max(1),
        topology: s.output_topology(),
        sph: *sph,
    })
}

/// Vertices of the primitive an output topology builds: 1, 2 or 3.
fn corners(topology: u32) -> u32 {
    match topology {
        6 => 2,
        7 => 3,
        _ => 1,
    }
}

/// The counters of the emission: vertices emitted so far and the position
/// of the next one in its strip.
#[derive(Default)]
pub(crate) struct State {
    counters: Option<(u32, u32)>,
}

impl Ctx {
    /// The address of record `idx` of the buffer at `base`: `base + idx *
    /// RECORD_BYTES` modulo 2^64.
    pub(crate) fn record_at(&mut self, base: u32, idx: u32) -> u32 {
        let u = self.u32t();
        let ten = self.m.c_u32(RECORD_BYTES.trailing_zeros());
        let lo = self.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[idx, ten]);
        let sh = self.m.c_u32(32 - RECORD_BYTES.trailing_zeros());
        let hi = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[idx, sh]);
        let off = self.addr_pair(lo, hi);
        self.addr_add(base, off)
    }

    fn gs_counters(&mut self) -> (u32, u32) {
        if let Some(c) = self.io.gs.counters {
            return c;
        }
        let u = self.u32t();
        let p = self.m.t_ptr(STORAGE_PRIVATE, u);
        let zero = self.m.c_u32(0);
        let var = |c: &mut Ctx| {
            let v = c.m.id();
            crate::spirv::inst(&mut c.m.types, op::VARIABLE, &[p, v, STORAGE_PRIVATE, zero]);
            c.globals.push(v);
            v
        };
        let n = var(self);
        let pos = var(self);
        self.io.gs.counters = Some((n, pos));
        (n, pos)
    }

    /// The position the next vertex of stream 0 takes in its strip.
    pub(crate) fn gs_strip_position(&mut self) -> u32 {
        let (_, pos) = self.gs_counters();
        let u = self.u32t();
        self.m.emit(op::LOAD, u, &[pos])
    }

    /// `OUT.EMIT` to stream 0: stores the vertex's row, and counts it.
    pub(crate) fn gs_emit(&mut self) -> super::Res<()> {
        let sph = self.sph_words;
        let comps = components(&sph)?;
        let (nv, pv) = self.gs_counters();
        let u = self.u32t();
        let b = self.boolt();
        let n = self.m.emit(op::LOAD, u, &[nv]);
        let pos = self.m.emit(op::LOAD, u, &[pv]);
        let s = self.sph();
        let max = self.m.c_u32(s.max_output_vertices().max(1));
        let inv_n = self.m.c_u32(s.threads_per_input_primitive().max(1));
        let (prim, inv) = self.gs_ids();
        let a = self.m.emit(op::I_MUL, u, &[prim, inv_n]);
        let a = self.m.emit(op::I_ADD, u, &[a, inv]);
        let a = self.m.emit(op::I_MUL, u, &[a, max]);
        let slot = self.m.emit(op::I_ADD, u, &[a, n]);
        let room = self.m.emit(op::U_LESS_THAN, b, &[n, max]);
        let row = self.m.c_u32(4 * (1 + comps.len() as u32));
        let mut failed = None;
        self.if_then(room, |c| {
            let off = c.m.emit(op::I_MUL, u, &[slot, row]);
            let base = c.gs_push_pair(MEMBER_OUT);
            let off = c.addr_zext(off);
            let at = c.addr_add(base, off);
            let one = c.m.c_u32(1);
            let flag = c.m.emit(op::I_ADD, u, &[pos, one]);
            let p = c.global_ptr_w(at, u);
            c.m.emit_void(op::STORE, &[p, flag, 2, 4]);
            for (k, comp) in comps.iter().enumerate() {
                let slot = match c.output_slot(comp.address()) {
                    Ok(s) => s,
                    Err(e) => {
                        failed = Some(e);
                        return;
                    }
                };
                let bits = c.load_slot(&slot);
                let at_w = c.addr_add_const(at, 4 * (1 + k as u64));
                let p = c.global_ptr_w(at_w, u);
                c.m.emit_void(op::STORE, &[p, bits, 2, 4]);
            }
            let n1 = c.m.emit(op::I_ADD, u, &[n, one]);
            c.m.emit_void(op::STORE, &[nv, n1]);
        });
        if let Some(e) = failed {
            return Err(e);
        }
        let one = self.m.c_u32(1);
        let p1 = self.m.emit(op::I_ADD, u, &[pos, one]);
        self.m.emit_void(op::STORE, &[pv, p1]);
        Ok(())
    }

    /// `OUT.CUT` of stream 0: the next vertex starts a strip.
    pub(crate) fn gs_cut(&mut self) {
        let (_, pv) = self.gs_counters();
        let zero = self.m.c_u32(0);
        self.m.emit_void(op::STORE, &[pv, zero]);
    }

    /// A vertex program's store of the attribute word at byte address
    /// `off`, for the geometry program after it: to the vertex's record, at
    /// the same address.
    pub(crate) fn stash_store(&mut self, off: u32, bits: u32) {
        if !self.vs_stash {
            return;
        }
        let u = self.u32t();
        let slot = self.int_slot(B_VERTEX_INDEX, INPUT);
        let vi = self.load_slot(&slot);
        let first = self.push_u32(MEMBER_COUNT);
        let vi = self.m.emit(op::I_SUB, u, &[vi, first]);
        let base = self.gs_push_pair(MEMBER_RECORDS);
        let at = self.record_at(base, vi);
        let at = self.addr_add_const(at, u64::from(off));
        let p = self.global_ptr_w(at, u);
        self.m.emit_void(op::STORE, &[p, bits, 2, 4]);
    }
}

/// Puts the vertex outside the clip volume, so its primitive draws nothing.
fn culled_position(c: &mut Ctx) {
    let f = c.f32t();
    let v4 = c.m.t_vec(f, 4);
    let var = c.builtin(B_POSITION, OUTPUT, v4);
    c.iface.builtins.insert(B_POSITION);
    let two = c.m.c_f32(0x4000_0000);
    let onef = c.m.c_f32(0x3f80_0000);
    let out =
        c.m.emit(op::COMPOSITE_CONSTRUCT, v4, &[two, two, two, onef]);
    c.m.emit_void(op::STORE, &[var, out]);
}

/// The vertex program of the draw of a geometry program's rasterized
/// output (see the module documentation), for a program with SPH `sph`:
/// no vertex input, `slots * corners` vertices from vertex 0, the rows at
/// `PUSH_GS_OUT`, and the outputs the SPH names.
///
/// # Errors
///
/// An output the rows cannot hold.
pub fn pass_vertex(sph: &[u32; 32], host: &HostProfile) -> super::Res<Vec<u32>> {
    let comps = components(sph)?;
    let layout = out_layout(sph)?;
    let n = corners(layout.topology);
    let mut c = Ctx::bare_for(Stage::Vertex, host);
    c.gs_compute = true;
    let u = c.u32t();
    let f = c.f32t();
    let bt = c.boolt();
    let (main, _) = c.helper_begin(0);
    let i32t = c.m.t_i32();
    let ivp = c.builtin(B_VERTEX_INDEX, INPUT, i32t);
    let iv = c.m.emit(op::LOAD, i32t, &[ivp]);
    let iv = c.m.emit(op::BITCAST, u, &[iv]);
    let kn = c.m.c_u32(n);
    let slot = c.m.emit(op::U_DIV, u, &[iv, kn]);
    let corner = c.m.emit(op::U_MOD, u, &[iv, kn]);
    let rowb = c.m.c_u32(4 * layout.row_words);
    let base = c.gs_push_pair(MEMBER_OUT);
    let off = c.m.emit(op::I_MUL, u, &[slot, rowb]);
    let off = c.addr_zext(off);
    let at0 = c.addr_add(base, off);
    let p = c.global_ptr(at0, u);
    let w0 = c.m.emit(op::LOAD, u, &[p, 2, 4]);
    let need = c.m.c_u32(n);
    let valid = c.m.emit(op::U_GREATER_THAN_EQUAL, bt, &[w0, need]);
    let one = c.m.c_u32(1);
    let src = match n {
        1 => slot,
        2 => {
            let s = c.m.emit(op::I_SUB, u, &[slot, one]);
            c.m.emit(op::I_ADD, u, &[s, corner])
        }
        _ => {
            let two = c.m.c_u32(2);
            let s2 = c.m.emit(op::I_SUB, u, &[slot, two]);
            let even = c.m.emit(op::I_ADD, u, &[s2, corner]);
            let s1 = c.m.emit(op::I_SUB, u, &[slot, one]);
            let three = c.m.c_u32(3);
            let q = c.m.emit(op::I_SUB, u, &[w0, three]);
            let bit = c.m.emit(op::BITWISE_AND, u, &[q, one]);
            let zero = c.m.c_u32(0);
            let odd = c.m.emit(op::I_NOT_EQUAL, bt, &[bit, zero]);
            let is0 = c.m.emit(op::I_EQUAL, bt, &[corner, zero]);
            let is1 = c.m.emit(op::I_EQUAL, bt, &[corner, one]);
            let swapped = c.m.emit(op::SELECT, u, &[is1, slot, s1]);
            let swapped = c.m.emit(op::SELECT, u, &[is0, s2, swapped]);
            c.m.emit(op::SELECT, u, &[odd, swapped, even])
        }
    };
    let (body, dead, merge) = (c.m.id(), c.m.id(), c.m.id());
    c.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
    c.m.emit_void(op::BRANCH_CONDITIONAL, &[valid, body, dead]);
    c.m.emit_void(op::LABEL, &[body]);
    let off = c.m.emit(op::I_MUL, u, &[src, rowb]);
    let off = c.addr_zext(off);
    let row = c.addr_add(base, off);
    let v4 = c.m.t_vec(f, 4);
    let clip_count = 32 - (sph[18] & 0xff).leading_zeros();
    for (k, comp) in comps.iter().enumerate() {
        let at = c.addr_add_const(row, 4 * (1 + k as u64));
        let p = c.global_ptr(at, u);
        let bits = c.m.emit(op::LOAD, u, &[p, 2, 4]);
        let val = c.m.emit(op::BITCAST, f, &[bits]);
        let pf = c.m.t_ptr(OUTPUT, f);
        let target = match *comp {
            Comp::PointSize => {
                let var = c.builtin(B_POINT_SIZE, OUTPUT, f);
                c.iface.builtins.insert(B_POINT_SIZE);
                var
            }
            Comp::Position(s) => {
                let var = c.builtin(B_POSITION, OUTPUT, v4);
                c.iface.builtins.insert(B_POSITION);
                let s = c.m.c_u32(s);
                c.m.emit(op::ACCESS_CHAIN, pf, &[var, s])
            }
            Comp::Clip(i) => {
                c.cap(CAP_CLIP_DISTANCE);
                let arr = c.m.t_array(f, clip_count);
                let var = c.builtin(B_CLIP_DISTANCE, OUTPUT, arr);
                c.iface.builtins.insert(B_CLIP_DISTANCE);
                c.iface.clip_distances = clip_count;
                let s = c.m.c_u32(i);
                c.m.emit(op::ACCESS_CHAIN, pf, &[var, s])
            }
            Comp::Generic(loc, s) => {
                let var = match c.outputs.get(&loc) {
                    Some(&v) => v,
                    None => {
                        let p4 = c.m.t_ptr(OUTPUT, v4);
                        let var = c.m.global(p4, OUTPUT);
                        c.m.deco(var, 30, &[loc]);
                        c.outputs.insert(loc, var);
                        c.iface.outputs.insert(loc);
                        var
                    }
                };
                let s = c.m.c_u32(s);
                c.m.emit(op::ACCESS_CHAIN, pf, &[var, s])
            }
            Comp::Layer | Comp::ViewportIndex => {
                c.cap(CAP_VIEWPORT_INDEX_LAYER);
                c.exts.insert("SPV_EXT_shader_viewport_index_layer");
                let builtin = if matches!(comp, Comp::ViewportIndex) {
                    c.cap(super::CAP_MULTI_VIEWPORT);
                    super::B_VIEWPORT_INDEX
                } else {
                    B_LAYER
                };
                let var = c.builtin(builtin, OUTPUT, i32t);
                c.iface.builtins.insert(builtin);
                let iv = c.m.emit(op::BITCAST, i32t, &[bits]);
                c.m.emit_void(op::STORE, &[var, iv]);
                continue;
            }
        };
        c.m.emit_void(op::STORE, &[target, val]);
    }
    c.m.emit_void(op::BRANCH, &[merge]);
    c.m.emit_void(op::LABEL, &[dead]);
    culled_position(&mut c);
    c.m.emit_void(op::BRANCH, &[merge]);
    c.m.emit_void(op::LABEL, &[merge]);
    c.m.emit_void(op::RETURN, &[]);
    c.m.emit_void(op::FUNCTION_END, &[]);
    Ok(c.helper_finish(main, 0, &[]))
}
