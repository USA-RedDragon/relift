//! Geometry programs as compute shaders, for a host without geometry
//! shaders (MoltenVK) or by [`Options::gs_compute`](super::super::Options).
//!
//! Only a capturing program with a point list output runs this way (the
//! memory path of [`xfb`](super::xfb), which every capturing program found
//! is). One invocation is one (input primitive, invocation id) pair of the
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

use super::super::{Ctx, INPUT, OUTPUT};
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
/// Invocations per workgroup.
pub const LOCAL_SIZE: u32 = 64;

const B_GLOBAL_INVOCATION_ID: u32 = 28;
const MEMBER_RECORDS: u32 = 6;
const MEMBER_TABLE: u32 = 7;
const MEMBER_COUNT: u32 = 8;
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
        let rec = self.m.c_u32(RECORD_BYTES);
        let byte = self.m.emit(op::I_MUL, u, &[slot, rec]);
        let base = self.gs_push_pair(MEMBER_RECORDS);
        let byte = self.addr_zext(byte);
        let at = self.addr_add(base, byte);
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
