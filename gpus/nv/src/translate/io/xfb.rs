//! Transform feedback: the outputs a program captures, as SPIR-V `Xfb`
//! decorations ([`Options::xfb`](super::super::Options::xfb)).
//!
//! The NVN2 driver programs the capture from the program's GLSLC header
//! (SDK 22 driver, 0x619a84): per buffer `i`,
//! SET_STREAM_OUT_CONTROL_STREAM(i) is the stream,
//! SET_STREAM_OUT_CONTROL_COMPONENT_COUNT(i) the stride in words and
//! SET_STREAM_OUT_CONTROL_STRIDE(i) the stride in bytes, and
//! SET_STREAM_OUT_LAYOUT_SELECT(i, *) one byte per word of a captured
//! vertex: the attribute index (the attribute's byte address over 4) whose
//! value the word takes, 0xff for a word left as it is. [`Layout::from_glslc`]
//! builds those bytes as the driver does.
//!
//! The translation keeps every output as the program writes it, so the
//! next stage's interface does not change, and adds one capture-only
//! output per run of captured words (at most four, consecutive in the
//! buffer, none skipped): a float or vector at a location of its own after
//! the program's, decorated with `XfbBuffer`, `XfbStride` and the run's
//! byte `Offset` (and `Stream` past stream 0). Every store to a captured
//! attribute also stores the value to its capture words, so a vertex the
//! stage emits carries them with the same bits.
//!
//! A host without `VK_EXT_transform_feedback`
//! ([`HostProfile::transform_feedback`](super::super::HostProfile)) gets
//! the memory path instead, for a geometry program with a point list
//! output (the form of every capturing program found): the capture words
//! are private variables, and each `OUT.EMIT` to a captured stream stores
//! them to a record in a scratch buffer whose device address the fixed-state
//! push constants hold at [`PUSH_XFB_SCRATCH`]. The record of the k-th
//! vertex an invocation emits is slot (primitive id * invocations +
//! invocation id) * max output vertices + k, so the slots are in the order
//! the hardware streams the vertices out; per buffer it holds the stride's
//! words then a word set to 1. After the draw the runtime walks the slots in
//! order and writes each one's captured words to the buffer at its write
//! pointer, as the hardware would ([`Interface::xfb_memory`]).

use std::collections::BTreeMap;

/// Byte offset in the fixed-state push constant block of the 64-bit device
/// address of the memory path's scratch records.
pub const PUSH_XFB_SCRATCH: u32 = 24;
const PRIVATE: u32 = 6;
const B_PRIMITIVE_ID: u32 = 7;
const B_INVOCATION_ID: u32 = 8;

use super::super::Ctx;
use super::OUTPUT;
use crate::program::Stage;
use crate::spirv::op;

const DECO_LOCATION: u32 = 30;
const DECO_STREAM: u32 = 29;
const DECO_OFFSET: u32 = 35;
const DECO_XFB_BUFFER: u32 = 36;
const DECO_XFB_STRIDE: u32 = 37;
const CAP_TRANSFORM_FEEDBACK: u32 = 53;
const CAP_GEOMETRY_STREAMS: u32 = 54;
const MODE_XFB: u32 = 11;
/// A layout select byte for a word the capture leaves as it is.
pub const SKIP: u8 = 0xff;

/// The driver's attribute index of each GLSLC attribute code, from -2 on
/// (SDK 22 driver, the table at 0xbdb290: the low byte of a 16-bit entry
/// per code; codes -2 and -1 read the bytes before it, and codes past 63
/// the bytes after it, as the driver does). Codes -6 to -3 skip their
/// components. Read with `runtime/tools/nvn2/xfblayout.py table`.
const ATTR_INDEX: [u8; 130] = [
    0xf8, 0x00, 0x1c, 0xa0, 0xa4, 0xa8, 0xac, 0xba, 0x1b, 0xc0, 0xc4, 0xc8, 0xcc, 0xd0, 0xd4, 0xd8,
    0xdc, 0xe0, 0xe4, 0xb0, 0xb1, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xbf, 0x1a, 0x19, 0xe8, 0xff,
    0x18, 0xff, 0x20, 0x24, 0x28, 0x2c, 0x30, 0x34, 0x38, 0x3c, 0x40, 0x44, 0x48, 0x4c, 0x50, 0x54,
    0x58, 0x5c, 0x60, 0x64, 0x68, 0x6c, 0x70, 0x74, 0x78, 0x7c, 0x80, 0x84, 0x88, 0x8c, 0x90, 0x94,
    0x98, 0x9c, 0x4c, 0x00, 0x4c, 0x00, 0x0c, 0x00, 0x8c, 0x00, 0xcc, 0x00, 0x01, 0x00, 0x05, 0x00,
    0x04, 0x00, 0x02, 0x00, 0x03, 0x00, 0x14, 0x01, 0x01, 0x00, 0x17, 0x00, 0x19, 0x01, 0x06, 0x00,
    0x06, 0x80, 0x06, 0x80, 0x06, 0x80, 0x06, 0x80, 0x06, 0x80, 0x06, 0x80, 0x06, 0x80, 0x06, 0x80,
    0x06, 0x80, 0x06, 0x80, 0x06, 0x80, 0x06, 0x80, 0x06, 0x00, 0x06, 0x80, 0x06, 0x00, 0x06, 0x00,
    0x06, 0x00,
];

/// What the runtime needs to finish a memory path capture: the bytes of
/// one record, the records of one input primitive, and each buffer's
/// select bytes (a word whose byte is [`SKIP`], or past the list, is not
/// written).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct XfbMemory {
    pub record_bytes: u32,
    pub slots_per_primitive: u32,
    pub select: Vec<Vec<u8>>,
    /// The geometry output topology the vertices form: 1 point list, 6
    /// line strip, 7 triangle strip. A record's last word holds the
    /// vertex's position in its strip plus one (1 for every point).
    pub topology: u32,
}

/// One transform feedback buffer as the hardware is programmed for it.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Buffer {
    /// Bytes per captured vertex.
    pub stride: u32,
    /// The vertex stream captured (geometry programs; 0 otherwise).
    pub stream: u32,
    /// Per word of a captured vertex, its attribute index or [`SKIP`]; a
    /// word past the list is skipped.
    pub select: Vec<u8>,
}

/// What a program captures: up to four buffers.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Layout {
    pub buffers: Vec<Buffer>,
}

/// One buffer of a GLSLC transform feedback section, as the scan records
/// it (`relift_switch_shaders::xfb`).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct GlslcBuffer {
    pub stride: u16,
    pub stream: u8,
    pub attr: Vec<i8>,
    pub first: Vec<u8>,
    pub ncomp: Vec<u8>,
}

/// Where an NVN1 (Switch 1) GLSLC control section keeps its transform
/// feedback layout: per buffer (at most four) 32 entries of `i32` attribute
/// codes, first components and component counts in three tables, then the
/// buffers' `u16` strides, `u8` streams and `u8` entry counts, then the
/// buffer count. The codes are NVN2's (generic attribute n is 0x20 + n).
/// INFERRED from Pokémon Scarlet's 28 capturing programs, not from the
/// driver: in every one the words the entries name are exactly words the
/// vertex program stores and each buffer's components fill its stride.
const NVN1_XFB_ATTR: usize = 0xdc;
const NVN1_XFB_FIRST: usize = 0x2dc;
const NVN1_XFB_NCOMP: usize = 0x4dc;
const NVN1_XFB_STRIDE: usize = 0x6dc;
const NVN1_XFB_STREAM: usize = 0x6e4;
const NVN1_XFB_ENTRIES: usize = 0x6e8;
const NVN1_XFB_BUFFERS: usize = 0x6ec;
const NVN1_XFB_TABLE: usize = 0x80;
const NVN1_CONTROL_MAGIC: u32 = 0x9876_1234;

impl GlslcBuffer {
    /// The transform feedback buffers of NVN1 control section `ctl` (its
    /// bytes from the magic on), none when it captures nothing or a field
    /// is out of range (see the `NVN1_XFB_*` layout).
    #[must_use]
    pub fn from_nvn1_control(ctl: &[u8]) -> Option<Vec<GlslcBuffer>> {
        let u32_at = |at: usize| -> Option<u32> {
            Some(u32::from_le_bytes(ctl.get(at..at + 4)?.try_into().ok()?))
        };
        if u32_at(0)? != NVN1_CONTROL_MAGIC {
            return None;
        }
        let n = *ctl.get(NVN1_XFB_BUFFERS)? as usize;
        if n == 0 || n > 4 {
            return None;
        }
        let mut out = Vec::with_capacity(n);
        for i in 0..n {
            let count = *ctl.get(NVN1_XFB_ENTRIES + i)? as usize;
            if count > NVN1_XFB_TABLE / 4 {
                return None;
            }
            let mut b = GlslcBuffer {
                stride: u16::from_le_bytes(
                    ctl.get(NVN1_XFB_STRIDE + 2 * i..NVN1_XFB_STRIDE + 2 * i + 2)?
                        .try_into()
                        .ok()?,
                ),
                stream: *ctl.get(NVN1_XFB_STREAM + i)?,
                ..GlslcBuffer::default()
            };
            for e in 0..count {
                let at = NVN1_XFB_TABLE * i + 4 * e;
                b.attr
                    .push(i8::try_from(u32_at(NVN1_XFB_ATTR + at)? as i32).ok()?);
                b.first
                    .push(u8::try_from(u32_at(NVN1_XFB_FIRST + at)?).ok()?);
                b.ncomp
                    .push(u8::try_from(u32_at(NVN1_XFB_NCOMP + at)?).ok()?);
            }
            out.push(b);
        }
        Some(out)
    }
}

impl Layout {
    /// The layout the driver programs for a GLSLC section: with `raw` the
    /// attribute bytes are the select bytes, else each entry gives one byte
    /// per component from its first, its code's attribute index plus the
    /// component ([`SKIP`] for codes -6 to -3).
    #[must_use]
    pub fn from_glslc(raw: bool, buffers: &[GlslcBuffer]) -> Layout {
        let buffers = buffers
            .iter()
            .map(|b| {
                let mut select = Vec::new();
                for (j, &a) in b.attr.iter().enumerate() {
                    if raw {
                        select.push(a as u8);
                        continue;
                    }
                    let c0 = b.first.get(j).copied().unwrap_or(0);
                    let end = c0.wrapping_add(b.ncomp.get(j).copied().unwrap_or(0));
                    let mut c = c0;
                    while c < end {
                        select.push(if (i32::from(a) + 6) as u32 >= 4 {
                            ATTR_INDEX[(i32::from(a) + 2) as usize].wrapping_add(c)
                        } else {
                            SKIP
                        });
                        c = c.wrapping_add(1);
                    }
                }
                Buffer {
                    stride: u32::from(b.stride),
                    stream: u32::from(b.stream),
                    select,
                }
            })
            .collect();
        Layout { buffers }
    }

    /// The captured words: (buffer, first word, attribute indices) per run
    /// of at most four consecutive captured words.
    #[must_use]
    pub fn runs(&self) -> Vec<(u32, u32, Vec<u8>)> {
        let mut out = Vec::new();
        for (i, b) in self.buffers.iter().enumerate() {
            let words = (b.stride / 4) as usize;
            let mut cur: Option<(u32, Vec<u8>)> = None;
            for w in 0..words {
                match b.select.get(w).copied().filter(|&s| s != SKIP) {
                    Some(s) => match &mut cur {
                        Some((_, run)) if run.len() < 4 => run.push(s),
                        _ => {
                            if let Some((at, run)) = cur.take() {
                                out.push((i as u32, at, run));
                            }
                            cur = Some((w as u32, vec![s]));
                        }
                    },
                    None => {
                        if let Some((at, run)) = cur.take() {
                            out.push((i as u32, at, run));
                        }
                    }
                }
            }
            if let Some((at, run)) = cur {
                out.push((i as u32, at, run));
            }
        }
        out
    }
}

/// The capture outputs of the program being translated.
#[derive(Default)]
pub(crate) struct State {
    pub layout: Option<Layout>,
    /// Per attribute index, the capture words it feeds: (variable,
    /// component or none for a scalar).
    words: BTreeMap<u8, Vec<(u32, Option<u32>)>>,
    /// The capture variables, with their buffer, word and width.
    vars: Vec<(u32, u32, u32, u32)>,
    declared: bool,
    /// The memory path's count of vertices this invocation emitted.
    emitted: Option<u32>,
}

/// The memory path's record of one emitted vertex: per buffer, its words
/// then a word set to 1; and the byte offset of each buffer's part.
pub fn record_layout(l: &Layout) -> (u32, Vec<u32>) {
    let mut at = Vec::new();
    let mut n = 0;
    for b in &l.buffers {
        at.push(n);
        n += b.stride + 4;
    }
    (n, at)
}

/// Whether the stage can be the last before the rasterizer.
fn captures(s: Stage) -> bool {
    matches!(s, Stage::Vertex | Stage::TessEval | Stage::Geometry)
}

impl Ctx {
    /// Whether the program captures through the memory path.
    pub(crate) fn xfb_memory(&self) -> bool {
        self.io.xfb.layout.is_some()
            && (!self.host.transform_feedback || self.gs_compute)
            && self.stage == Stage::Geometry
            && (self.sph().output_topology() == 1 || self.gs_compute)
    }

    fn xfb_declare(&mut self) {
        if self.io.xfb.declared {
            return;
        }
        self.io.xfb.declared = true;
        let Some(layout) = self.io.xfb.layout.clone() else {
            return;
        };
        if !captures(self.stage) || (!self.host.transform_feedback && !self.xfb_memory()) {
            return;
        }
        let class = if self.xfb_memory() { PRIVATE } else { OUTPUT };
        let f = self.f32t();
        for (buf, word, run) in layout.runs() {
            let n = run.len() as u32;
            let t = if n == 1 { f } else { self.m.t_vec(f, n) };
            let p = self.m.t_ptr(class, t);
            let var = self.m.global(p, class);
            self.globals.push(var);
            for (k, &a) in run.iter().enumerate() {
                let comp = (n > 1).then_some(k as u32);
                self.io.xfb.words.entry(a).or_default().push((var, comp));
            }
            self.io.xfb.vars.push((var, buf, word, n));
        }
    }

    /// Stores `bits` to the capture words of the attribute at byte address
    /// `off`, when the program captures it.
    pub(crate) fn xfb_store(&mut self, off: u32, bits: u32) {
        self.xfb_declare();
        let Some(words) = u8::try_from(off / 4)
            .ok()
            .and_then(|a| self.io.xfb.words.get(&a))
            .cloned()
        else {
            return;
        };
        let v = self.as_float(bits);
        let f = self.f32t();
        let class = if self.xfb_memory() { PRIVATE } else { OUTPUT };
        let pf = self.m.t_ptr(class, f);
        for (var, comp) in words {
            let p = match comp {
                Some(c) => {
                    let k = self.m.c_u32(c);
                    self.m.emit(op::ACCESS_CHAIN, pf, &[var, k])
                }
                None => var,
            };
            self.m.emit_void(op::STORE, &[p, v]);
        }
    }
}

impl Ctx {
    /// The memory path at an `OUT.EMIT` to `stream`: stores the capture
    /// words of the buffers of that stream to the vertex's record.
    pub(crate) fn xfb_emit(&mut self, stream: u32) {
        self.xfb_declare();
        if !self.xfb_memory() || self.io.xfb.vars.is_empty() {
            return;
        }
        let layout = self.io.xfb.layout.clone().unwrap_or_default();
        let (rec, at) = record_layout(&layout);
        let u = self.u32t();
        let emitted = match self.io.xfb.emitted {
            Some(v) => v,
            None => {
                let p = self.m.t_ptr(PRIVATE, u);
                let zero = self.m.c_u32(0);
                let v = self.m.id();
                crate::spirv::inst(&mut self.m.types, op::VARIABLE, &[p, v, PRIVATE, zero]);
                self.globals.push(v);
                self.io.xfb.emitted = Some(v);
                v
            }
        };
        let sph = self.sph();
        let inv_n = sph.threads_per_input_primitive().max(1);
        let max = sph.max_output_vertices().max(1);
        let prim = self.i32_in(B_PRIMITIVE_ID);
        let inv = self.i32_in(B_INVOCATION_ID);
        let k_inv = self.m.c_u32(inv_n);
        let k_max = self.m.c_u32(max);
        let a = self.m.emit(op::I_MUL, u, &[prim, k_inv]);
        let a = self.m.emit(op::I_ADD, u, &[a, inv]);
        let a = self.m.emit(op::I_MUL, u, &[a, k_max]);
        let n = self.m.emit(op::LOAD, u, &[emitted]);
        let b = self.boolt();
        let room = self.m.emit(op::U_LESS_THAN, b, &[n, k_max]);
        let (go, merge) = (self.m.id(), self.m.id());
        self.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[room, go, merge]);
        self.m.emit_void(op::LABEL, &[go]);
        let slot = self.m.emit(op::I_ADD, u, &[a, n]);
        let k_rec = self.m.c_u32(rec);
        let off = self.m.emit(op::I_MUL, u, &[slot, k_rec]);
        let (lo, hi) = self.push_xfb_scratch();
        let base = self.addr_pair(lo, hi);
        let off = self.addr_zext(off);
        let rec_at = self.addr_add(base, off);
        let f = self.f32t();
        let one = self.m.c_u32(1);
        let valid = if self.gs_compute && stream == 0 {
            let pos = self.gs_strip_position();
            self.m.emit(op::I_ADD, u, &[pos, one])
        } else {
            one
        };
        for (var, buf, word, width) in self.io.xfb.vars.clone() {
            if layout.buffers[buf as usize].stream != stream {
                continue;
            }
            for k in 0..width {
                let v = if width == 1 {
                    self.m.emit(op::LOAD, f, &[var])
                } else {
                    let pf = self.m.t_ptr(PRIVATE, f);
                    let kc = self.m.c_u32(k);
                    let p = self.m.emit(op::ACCESS_CHAIN, pf, &[var, kc]);
                    self.m.emit(op::LOAD, f, &[p])
                };
                let bits = self.as_bits(v);
                let at_w =
                    self.addr_add_const(rec_at, u64::from(at[buf as usize] + 4 * (word + k)));
                let p = self.global_ptr_w(at_w, u);
                self.m.emit_void(op::STORE, &[p, bits, 2, 4]);
            }
        }
        for (b, buf) in layout.buffers.iter().enumerate() {
            if buf.stream == stream {
                let at_v = self.addr_add_const(rec_at, u64::from(at[b] + buf.stride));
                let p = self.global_ptr_w(at_v, u);
                self.m.emit_void(op::STORE, &[p, valid, 2, 4]);
            }
        }
        let n1 = self.m.emit(op::I_ADD, u, &[n, one]);
        self.m.emit_void(op::STORE, &[emitted, n1]);
        self.m.emit_void(op::BRANCH, &[merge]);
        self.m.emit_void(op::LABEL, &[merge]);
    }
}

/// The values a vertex program's capture words start with, as its generic
/// outputs do (0, 0, 0, 1): (variable, constant) per capture variable.
pub(crate) fn vertex_defaults(c: &mut Ctx) -> Vec<(u32, u32)> {
    c.xfb_declare();
    let layout = c.io.xfb.layout.clone().unwrap_or_default();
    let runs = layout.runs();
    let vars = c.io.xfb.vars.clone();
    let (zero, one) = (c.m.c_f32(0), c.m.c_f32(0x3f80_0000));
    let f = c.f32t();
    let mut out = Vec::new();
    for ((var, _, _, n), (_, _, run)) in vars.into_iter().zip(runs) {
        let parts: Vec<u32> = run
            .iter()
            .map(|&a| {
                if is_generic(a) && a % 4 == 3 {
                    one
                } else {
                    zero
                }
            })
            .collect();
        let value = if n == 1 {
            parts[0]
        } else {
            let t = c.m.t_vec(f, n);
            c.m.c_composite(t, &parts)
        };
        out.push((var, value));
    }
    out
}

/// Whether attribute index `a` is a generic or fixed-function texture
/// coordinate output (a vector the translation starts at 0, 0, 0, 1).
fn is_generic(a: u8) -> bool {
    let off = 4 * u32::from(a);
    (0x80..0x280).contains(&off) || (0x300..0x3a0).contains(&off)
}

/// Decorates the capture outputs and enables the capture: their locations
/// follow the program's own outputs.
pub(crate) fn finish(c: &mut Ctx, entry: u32) {
    c.xfb_declare();
    let Some(layout) = c.io.xfb.layout.clone() else {
        return;
    };
    if captures(c.stage) {
        c.iface.xfb = layout
            .buffers
            .iter()
            .map(|b| (b.stride, b.stream))
            .collect();
    }
    if c.xfb_memory() {
        let (rec, _) = record_layout(&layout);
        let sph = c.sph();
        c.iface.xfb_memory = Some(XfbMemory {
            record_bytes: rec,
            slots_per_primitive: sph.threads_per_input_primitive().max(1)
                * sph.max_output_vertices().max(1),
            select: layout.buffers.iter().map(|b| b.select.clone()).collect(),
            topology: sph.output_topology(),
        });
        return;
    }
    if c.io.xfb.vars.is_empty() {
        return;
    }
    let first = c.outputs.keys().next_back().map_or(0, |l| l + 1);
    for (loc, (var, buf, word, _)) in (first..).zip(c.io.xfb.vars.clone()) {
        let b = &layout.buffers[buf as usize];
        c.m.deco(var, DECO_LOCATION, &[loc]);
        c.m.deco(var, DECO_XFB_BUFFER, &[buf]);
        c.m.deco(var, DECO_XFB_STRIDE, &[b.stride]);
        c.m.deco(var, DECO_OFFSET, &[4 * word]);
        if b.stream != 0 && c.stage == Stage::Geometry {
            c.m.deco(var, DECO_STREAM, &[b.stream]);
            c.cap(CAP_GEOMETRY_STREAMS);
        }
    }
    c.cap(CAP_TRANSFORM_FEEDBACK);
    crate::spirv::inst(&mut c.m.modes, op::EXECUTION_MODE, &[entry, MODE_XFB]);
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The control section of Pokémon Scarlet's skinning pre-pass (vertex
    /// program 15acbc0d, recorded), its non-zero layout bytes: three
    /// buffers, generic 0 xyz (12 bytes), generic 1 x and generic 2 x (4
    /// bytes each), the words the program stores (a[0x80] to a[0x88],
    /// a[0x90], a[0xa0]).
    #[test]
    fn nvn1_control_gives_the_programs_buffers() {
        let mut c = vec![0u8; 0x800];
        c[..4].copy_from_slice(&NVN1_CONTROL_MAGIC.to_le_bytes());
        for (at, v) in [
            (0xdc, 0x20),
            (0x15c, 0x21),
            (0x1dc, 0x22),
            (0x4dc, 3),
            (0x55c, 1),
            (0x5dc, 1),
            (0x6dc, 12),
            (0x6de, 4),
            (0x6e0, 4),
            (0x6e8, 1),
            (0x6e9, 1),
            (0x6ea, 1),
            (0x6ec, 3),
        ] {
            c[at] = v;
        }
        let b = GlslcBuffer::from_nvn1_control(&c).expect("a layout");
        assert_eq!(b.len(), 3);
        assert_eq!(
            (b[0].stride, b[0].attr.clone(), b[0].ncomp.clone()),
            (12, vec![0x20], vec![3])
        );
        let l = Layout::from_glslc(false, &b);
        assert_eq!(l.buffers[0].select, vec![0x20, 0x21, 0x22]);
        assert_eq!(l.buffers[1].select, vec![0x24]);
        assert_eq!(l.buffers[2].select, vec![0x28]);
        c[0x6ec] = 0;
        assert_eq!(GlslcBuffer::from_nvn1_control(&c), None);
        c[0x6ec] = 3;
        c[0] = 0;
        assert_eq!(GlslcBuffer::from_nvn1_control(&c), None);
    }

    #[test]
    fn raw_entries_are_the_select_bytes() {
        let l = Layout::from_glslc(
            true,
            &[GlslcBuffer {
                stride: 24,
                stream: 0,
                attr: vec![0x20, 0x21, 0x22, 0x24, 0x28, 0x29],
                first: vec![0; 6],
                ncomp: vec![1; 6],
            }],
        );
        assert_eq!(l.buffers[0].select, [0x20, 0x21, 0x22, 0x24, 0x28, 0x29]);
        assert_eq!(
            l.runs(),
            [
                (0, 0, vec![0x20, 0x21, 0x22, 0x24]),
                (0, 4, vec![0x28, 0x29])
            ]
        );
    }

    #[test]
    fn coded_entries_go_through_the_driver_table() {
        let l = Layout::from_glslc(
            false,
            &[GlslcBuffer {
                stride: 32,
                stream: 1,
                attr: vec![0, -6, 32],
                first: vec![0, 0, 1],
                ncomp: vec![4, 2, 2],
            }],
        );
        assert_eq!(
            l.buffers[0].select,
            [0x1c, 0x1d, 0x1e, 0x1f, SKIP, SKIP, 0x21, 0x22]
        );
        assert_eq!(
            l.runs(),
            [
                (0, 0, vec![0x1c, 0x1d, 0x1e, 0x1f]),
                (0, 6, vec![0x21, 0x22])
            ]
        );
    }
}
