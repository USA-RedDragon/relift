//! Stage inputs and outputs: ALD, AST, IPA and the fragment outputs the
//! SPH names.
//!
//! Attribute addresses follow the SM70+ attribute map (Mesa NAK's
//! `nak_attr`, MIT): `a[0x80 + 16 n]` is generic location `n`, `a[0x70]`
//! the position (FragCoord in a fragment shader), `a[0x60]`, `a[0x64]`,
//! `a[0x68]` and `a[0x6c]` the primitive id, layer, viewport index and point
//! size, `a[0x2c0 + 4 n]` clip distance `n`, `a[0x2e0]` the point coordinate,
//! `a[0x2f8]` and `a[0x2fc]` the instance and vertex ids, `a[0x300 + 16 t]`
//! fixed-function texture coordinate `t` (location 32 + `t`), `a[0x3fc]`
//! front facing (all ones when true). `a[0x5c]` is the
//! SM86 variable-rate shading table index; a store to it only lowers the
//! shading rate, so it is dropped and every fragment is shaded.
//!
//! A fragment input's interpolation comes from the SPH input map (two bits
//! per component from bit 192: constant, perspective or screen linear). On
//! SM70+ IPA of a perspective attribute gives the value divided by the
//! clip-space w, and the program multiplies by the reciprocal of `a[0x7c]`
//! (FragCoord.w) itself; the translation reads the perspective-correct value
//! and multiplies FragCoord.w back in. CENTROID decorates the input, or uses
//! InterpolateAtCentroid when the program also reads it at the center.
//!
//! ALD and AST in the vertex and fragment stages name one vertex, so the
//! vertex register they may carry is ignored; the tessellation and
//! geometry stages are in [`vtg`].
//!
//! The instance id `a[0x2f8]` counts from 0 in each draw, without the base
//! instance, and the vertex id `a[0x2fc]` includes the base vertex: NVK
//! (Mesa, MIT) programs SET_GLOBAL_BASE_VERTEX_INDEX and
//! SET_GLOBAL_BASE_INSTANCE_INDEX with the draw's bases, reads Vulkan's
//! VertexIndex as the vertex id and builds InstanceIndex as the instance id
//! plus the base instance (NAK sets neither `vertex_id_zero_based` nor
//! `instance_id_includes_base_index`). So the instance id is InstanceIndex
//! minus BaseInstance (DrawParameters: the device needs
//! shaderDrawParameters) and the vertex id is VertexIndex.
//!
//! Fragment outputs (SPH word 18, four bits per render target) leave in
//! registers from R0: four per target that has any component, then the
//! sample mask and depth when SPH word 19 bit 0 or bit 1 asks for either.
//! The registers hold the bits the target's format takes: floats for float
//! and normalized formats, integers for integer formats. A Vulkan fragment
//! output must have the numeric type of its attachment, so each target's
//! output is a vector of the kind `Options::color_kinds` names for it

use super::mem::tuple_reg;
use super::{INPUT, Interp, Kind, OUTPUT, Res, bad};
use crate::program::Stage;
use crate::spirv::{glsl, op};
use crate::{Inst, Operand};
use std::collections::BTreeMap;

use super::Ctx;

pub mod gscomp;
pub(crate) mod mesh;
pub mod poscap;
pub(crate) mod vtg;
pub mod xfb;

const B_POSITION: u32 = 0;
const B_POINT_SIZE: u32 = 1;
const B_CLIP_DISTANCE: u32 = 3;
const B_PRIMITIVE_ID: u32 = 7;
const B_LAYER: u32 = 9;
const B_VIEWPORT_INDEX: u32 = 10;
const B_FRAG_COORD: u32 = 15;
const B_POINT_COORD: u32 = 16;
const B_FRONT_FACING: u32 = 17;
const B_SAMPLE_MASK: u32 = 20;
const B_FRAG_DEPTH: u32 = 22;
const B_VERTEX_INDEX: u32 = 42;
const B_INSTANCE_INDEX: u32 = 43;
const B_BASE_INSTANCE: u32 = 4425;

/// Location of the first fixed-function texture coordinate, after the 32
/// generic attributes; its SPH input map starts at bit 480.
const TEXCOORD_LOCATION: u32 = 32;

const CAP_GEOMETRY: u32 = 2;
const CAP_CLIP_DISTANCE: u32 = 32;
const CAP_INTERPOLATION_FUNCTION: u32 = 52;
const CAP_MULTI_VIEWPORT: u32 = 57;
const CAP_MESH_SHADING: u32 = 5283;
const DECO_PER_PRIMITIVE: u32 = 5271;
const CAP_VIEWPORT_INDEX_LAYER: u32 = 5254;
const CAP_DEMOTE: u32 = 5379;
const CAP_DRAW_PARAMETERS: u32 = 4427;
const OP_DEMOTE: u16 = 5380;
const PUSH_CONSTANT: u32 = 9;

/// Specialization constant id of the fragment alpha test's compare function
/// (an `NVNalphaFunc`, 1 never to 8 always; 8 when unset, which compiles the
/// test away). The runtime sets it from the bound color state.
pub const ALPHA_FUNC_SPEC: u32 = 0x400;

/// Specialization constant id of a fragment program's alpha to coverage:
/// the draw's samples (2, 4, 8 or 16), plus 0x100 with NVN's dither (the
/// default), 0 when it is off, which compiles the mask away. The runtime sets
/// it where the host's own alpha to coverage does not match (every host but
/// NVIDIA's with the dither, and NVIDIA's without it or at 16 samples).
pub const A2C_SPEC: u32 = 0x401;

/// The [`A2C_SPEC`] value of a draw without alpha to coverage: the program
/// stores every sample's bit to `gl_SampleMask`, so the coverage is the
/// rasterizer's own. Vulkan leaves the mask undefined in
/// an invocation that declares it and does not store it, and RADV then drops
/// every sample of some programs.
pub const A2C_FULL: u32 = 0xffff_ffff;

/// SPIR-V's Private storage class.
const PRIVATE: u32 = 6;

/// Private-array key of the alpha to coverage tables in `Ctx::builtins`.
const A2C_TABLE_KEY: u32 = 0x5a2c_0000;

/// Byte offset in the fixed-state push constant block of the point size a
/// vertex program that does not write one gets.
pub const PUSH_POINT_SIZE: u32 = 0;

/// Byte offset in the fixed-state push constant block of the alpha test's
/// reference value.
pub const PUSH_ALPHA_REF: u32 = 4;

/// Byte offset in the fixed-state push constant block of the mask of
/// vertex attributes (bit `location`) the runtime binds with an unsigned
/// scaled format: the input holds the integer as a float, which the
/// program turns back into the integer's bits.
pub const PUSH_SCALED_UNSIGNED: u32 = 8;

/// Byte offset in the fixed-state push constant block of the mask of
/// vertex attributes bound with a signed scaled format, as
/// [`PUSH_SCALED_UNSIGNED`].
pub const PUSH_SCALED_SIGNED: u32 = 12;

/// Byte offset in the fixed-state push constant block of the 64-bit device
/// address of the written-page bitmap, on a host that mirrors guest memory
/// ([`HostProfile::mirror_writes`](super::HostProfile::mirror_writes)):
/// every store or atomic through a global address sets the bit of its
/// 4 KiB page, page number modulo [`WRITTEN_PAGE_BITS`], in the bitmap's
/// 32-bit words, so the runtime copies back only those pages.
pub const PUSH_WRITTEN_PAGES: u32 = 16;

/// Byte offset in the fixed-state push constant block of the 64-bit device
/// address of the first tasks of an indirect mesh draw's records, one u32
/// per draw in `DrawIndex` order, or 0 for a direct draw (see
/// [`super::Interface::first_task_array`]).
pub const PUSH_FIRST_TASKS: u32 = 32;

/// Byte offset in a compute program's fixed-state push constant block, on
/// a host that mirrors guest memory, of the 64-bit device address of the
/// written-word mask: a store or atomic of whole words through a compute
/// base sets, for each word it writes inside the window at
/// [`PUSH_WORD_WINDOW`], bit `w % 32` of 32-bit mask word `w / 32`, where
/// `w` is the word's offset from the window's start over 4. The runtime
/// then copies back over the dispatch's bytes only the words the program
/// wrote. It follows a geometry program's words ([`gscomp::PUSH_GS_OUT`]),
/// whose members a compute program's block declares unused before it.
pub const PUSH_WORD_MASK: u32 = 64;

/// Byte offset of the written-word mask's window: the low word of the
/// window's first guest GPU address, then its size in bytes (0: no window,
/// nothing is marked).
pub const PUSH_WORD_WINDOW: u32 = 72;

/// Bits of the written-page bitmap (a power of two).
pub const WRITTEN_PAGE_BITS: u32 = 1 << 20;

pub const VERTEX_PULL_SPEC: u32 = 0x460;
pub const PUSH_VERTEX_RANGES: u32 = 80;
pub const VERTEX_PULL_SLOTS: u32 = 3;

/// What the stage I/O needs to know about the whole program.
#[derive(Default)]
pub(crate) struct State {
    /// The program has a store to the point size attribute.
    writes_point_size: bool,
    sample_mask_input: Option<u32>,
    pixld_count: Option<u32>,
    /// The fixed-state push constant block variable, once declared.
    push_block: Option<u32>,
    pub(crate) pull_specs: BTreeMap<u32, u32>,
    pull_member: u32,
    /// Per fragment input location: (read at the center, read at the
    /// centroid).
    sites: BTreeMap<u32, (bool, bool)>,
    centroid: BTreeMap<u32, bool>,
    /// Numeric kind of each render target's format (Options::color_kinds).
    pub(crate) color_kinds: BTreeMap<u32, Kind>,
    pub vtg: vtg::State,
    pub mesh: mesh::State,
    pub xfb: xfb::State,
    pub gs: gscomp::State,
}

/// Records how each fragment input is sampled before any code is emitted.
pub(crate) fn prescan(c: &mut Ctx, insts: &[Inst]) {
    c.io.writes_point_size = insts.iter().any(|i| {
        i.mnemonic == "AST"
            && matches!(
                i.ops.first(),
                Some(Operand::Attr {
                    offset: 0x6c,
                    patch: false,
                    ..
                })
            )
    });
    for i in insts.iter().filter(|i| i.mnemonic == "IPA") {
        let offset = match i.ops.get(1) {
            Some(Operand::Attr {
                index: None,
                offset,
                ..
            }) => offset,
            Some(Operand::Attr { index: Some(_), .. }) => {
                let centroid = i.has("CENTROID");
                for loc in 0..32 {
                    if (0..4).any(|comp| c.imap(loc, comp) != 0) {
                        let e = c.io.sites.entry(loc).or_default();
                        if centroid {
                            e.1 = true;
                        } else {
                            e.0 = true;
                        }
                    }
                }
                continue;
            }
            _ => continue,
        };
        if !(0x80..0x280).contains(offset) && !(0x300..0x3a0).contains(offset) {
            continue;
        }
        let e = c.io.sites.entry(location(*offset)).or_default();
        if i.has("CENTROID") {
            e.1 = true;
        } else {
            e.0 = true;
        }
    }
}

/// Input decorations and execution modes, once the body is emitted.
pub(crate) fn finish(c: &mut Ctx, main: u32) {
    let inputs: Vec<(u32, u32)> = c.inputs.iter().map(|(l, v)| (*l, *v)).collect();
    for (loc, var) in inputs {
        let interp = c.iface.inputs.get(&loc).copied().flatten();
        match interp {
            Some(Interp::Flat) => c.m.deco(var, 14, &[]),
            Some(Interp::Linear) => c.m.deco(var, 13, &[]),
            _ => {}
        }
        if c.stage == Stage::Fragment
            && interp != Some(Interp::Flat)
            && c.io.centroid.get(&loc) == Some(&true)
        {
            c.m.deco(var, 16, &[]);
        }
    }
    if c.stage == Stage::Fragment && c.iface.writes_depth {
        crate::spirv::inst(&mut c.m.modes, op::EXECUTION_MODE, &[main, 12]);
    }
}

pub(crate) fn inst(c: &mut Ctx, i: &Inst) -> Option<Res<()>> {
    Some(match i.mnemonic {
        "ALD" if vtg::is_vtg(c.stage) => vtg::ald(c, i),
        "AST" if vtg::is_vtg(c.stage) => vtg::ast(c, i),
        "ALD" => ald(c, i),
        "AST" => ast(c, i),
        "IPA" => ipa(c, i),
        "PIXLD" => pixel_input(c, i),
        "KILL" => kill(c, i),
        "ISBERD" if c.stage.is_mesh_pipeline() => mesh::isberd(c, i),
        "ISBEWR" if c.stage.is_mesh_pipeline() => mesh::isbewr(c, i),
        "ISBERD" => vtg::isberd(c, i),
        "ISBEWR" => bad(format!("stage buffer {}", i.mnemonic)),
        "OUT" => vtg::out(c, i),
        "LEPC" => vtg::lepc(c, i),
        "CSMTEST" => csmtest(c, i),
        _ => return None,
    })
}

fn pixel_offset(c: &mut Ctx, count: u32, index: u32) -> u32 {
    const LOCATIONS: &[&[(i32, i32)]] = &[
        &[(4, 4), (-4, -4)],
        &[(-2, -6), (6, -2), (-6, 2), (2, 6)],
        &[
            (1, -3),
            (-1, 3),
            (5, 1),
            (-3, -5),
            (-5, 5),
            (-7, -1),
            (3, 7),
            (7, -7),
        ],
        &[
            (1, 1),
            (-1, -3),
            (-3, 2),
            (4, -1),
            (-5, -2),
            (2, 5),
            (5, 3),
            (3, -5),
            (-2, 6),
            (0, -7),
            (-4, -6),
            (-6, 4),
            (-8, 0),
            (7, -4),
            (6, 7),
            (-7, -8),
        ],
    ];
    let u = c.u32t();
    let zero = c.m.c_u32(0);
    let mut offset = zero;
    for locations in LOCATIONS {
        let mut selected = zero;
        for (n, &(x, y)) in locations.iter().enumerate() {
            let packed = ((x as u32 & 255) << 8) | ((y as u32) << 24);
            let value = c.m.c_u32(packed);
            let at = c.cmp_k(op::I_EQUAL, index, n as u32);
            selected = c.select(u, at, value, selected);
        }
        let active = c.cmp_k(op::I_EQUAL, count, locations.len() as u32);
        offset = c.select(u, active, selected, offset);
    }
    offset
}

fn pixel_input(c: &mut Ctx, i: &Inst) -> Res<()> {
    if c.stage != Stage::Fragment {
        return bad("PIXLD outside a fragment shader");
    }
    let [dst, pdst, base, displacement] = i.ops.as_slice() else {
        return bad(format!("PIXLD operands {i}"));
    };
    let u = c.u32t();
    let address = |c: &mut Ctx| -> Res<u32> {
        let a = c.raw(base)?.0;
        let b = c.raw(displacement)?.0;
        Ok(c.m.emit(op::I_ADD, u, &[a, b]))
    };
    let samples = |c: &mut Ctx| {
        *c.io
            .pixld_count
            .get_or_insert_with(|| c.m.spec_u32(1, 0x403))
    };
    let value = if i.has("MSCOUNT") {
        samples(c)
    } else if i.has("OFFSET") {
        let index = address(c)?;
        let count = samples(c);
        pixel_offset(c, count, index)
    } else if i.has("MY_INDEX") {
        c.cap(35);
        let slot = c.int_slot(18, INPUT);
        c.load_slot(&slot)
    } else {
        let int = c.m.t_i32();
        let var = *c.io.sample_mask_input.get_or_insert_with(|| {
            let arr = c.m.t_array(int, 1);
            let ptr = c.m.t_ptr(INPUT, arr);
            let v = c.m.global(ptr, INPUT);
            c.m.deco(v, 11, &[B_SAMPLE_MASK]);
            c.m.deco(v, 14, &[]);
            c.globals.push(v);
            c.iface.builtins.insert(B_SAMPLE_MASK);
            v
        });
        let ptr = c.m.t_ptr(INPUT, int);
        let zero = c.m.c_u32(0);
        let slot = Slot::Int(c.m.emit(op::ACCESS_CHAIN, ptr, &[var, zero]));
        let value = c.load_slot(&slot);
        if i.has("COVMASK") {
            value
        } else if i.has("CENTROID_OFFSET") {
            let count = samples(c);
            let first = c.ext(u, glsl::FIND_I_LSB, &[value]);
            let offset = pixel_offset(c, count, first);
            let one = c.m.c_u32(1);
            let limit = c.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[one, count]);
            let full_mask = c.m.emit(op::I_SUB, u, &[limit, one]);
            let b = c.boolt();
            let full = c.m.emit(op::I_EQUAL, b, &[value, full_mask]);
            c.select(u, full, zero, offset)
        } else if i.has("COVERED") {
            let index = address(c)?;
            let shift = c.and_k(index, 31);
            let word = c.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[value, shift]);
            let bit = c.and_k(word, 1);
            let valid = c.cmp_k(op::U_LESS_THAN, index, 32);
            c.select(u, valid, bit, zero)
        } else {
            return bad(format!("PIXLD mode {i}"));
        }
    };
    let result = c.cmp_k(op::I_NOT_EQUAL, value, 0);
    c.store_pdst(pdst, result)?;
    c.store_dst(dst, value)
}

/// CSMTEST: the NVIDIA desktop driver's capturing vertex programs record a
/// clip-space mask from compares of the position (the R and A modes) and
/// then exit before writing the position when the test says the vertex is
/// trivially rejected, after the captured outputs are written. The
/// hardware's mask is not modeled: the trivial-reject tests read as false,
/// so the program always writes its position, which only clipping then
/// drops (an inference from the program shape, no capture separates them);
/// F and T read as their constants, and the trivial-accept and mixed tests,
/// or a second destination, stop the translation.
fn csmtest(c: &mut Ctx, i: &Inst) -> Res<()> {
    let [mode, test, bop] = i.mods.as_slice() else {
        return bad("CSMTEST form");
    };
    if !matches!(*mode, "R" | "A" | "RA") {
        return bad(format!("CSMTEST mode {mode}"));
    }
    let value = match *test {
        "F" | "CSM_TR" | "FCSM_TR" => false,
        "T" => true,
        t => return bad(format!("CSMTEST test {t}")),
    };
    let [p, q, Operand::Hex(_), src] = i.ops.as_slice() else {
        return bad("CSMTEST form");
    };
    if !matches!(q, Operand::Pred(7, false)) {
        return bad(format!("CSMTEST second destination {q}"));
    }
    if matches!(p, Operand::Pred(7, false)) {
        return Ok(());
    }
    let k = c.m.c_bool(value);
    let s = c.pred_operand(src)?;
    let r = c.bool_op(bop, k, s)?;
    c.store_pdst(p, r)
}

/// Where one 32-bit attribute word lives.
enum Slot {
    /// A float component: pointer, generic location if any.
    Float(u32, Option<u32>),
    /// An integer built-in: pointer and its signed type.
    Int(u32),
    /// The instance id: pointers to InstanceIndex and BaseInstance.
    InstanceId(u32, u32),
    /// A boolean built-in: true reads as all ones.
    Bool(u32),
    /// A store the translation drops.
    Drop,
}

impl Ctx {
    fn input_var(&mut self, loc: u32) -> u32 {
        if let Some(&v) = self.inputs.get(&loc) {
            return v;
        }
        let f = self.f32t();
        let v4 = self.m.t_vec(f, 4);
        let p = self.m.t_ptr(INPUT, v4);
        let var = self.m.global(p, INPUT);
        self.m.deco(var, 30, &[loc]);
        let per_primitive = self.io.vtg.pipe.mesh.fragment_per_primitive;
        if self.stage == Stage::Fragment && loc < 64 && per_primitive & (1 << loc) != 0 {
            self.m.deco(var, DECO_PER_PRIMITIVE, &[]);
            self.cap(CAP_MESH_SHADING);
            self.exts.insert("SPV_EXT_mesh_shader");
        }
        self.inputs.insert(loc, var);
        var
    }

    /// A flat integer fragment input at generic location `loc`.
    fn flat_int_input(&mut self, loc: u32) -> u32 {
        let i = self.m.t_i32();
        let p = self.m.t_ptr(INPUT, i);
        let var = self.m.global(p, INPUT);
        self.m.deco(var, 30, &[loc]);
        self.m.deco(var, 14, &[]);
        self.globals.push(var);
        var
    }

    fn output_var(&mut self, loc: u32) -> u32 {
        if let Some(&v) = self.outputs.get(&loc) {
            return v;
        }
        let f = self.f32t();
        let v4 = self.m.t_vec(f, 4);
        let p = self.m.t_ptr(OUTPUT, v4);
        let var = self.m.global(p, OUTPUT);
        self.m.deco(var, 30, &[loc]);
        self.outputs.insert(loc, var);
        self.iface.outputs.insert(loc);
        var
    }

    fn vec_builtin(&mut self, b: u32, class: u32, n: u32) -> u32 {
        let f = self.f32t();
        let t = self.m.t_vec(f, n);
        self.plain_builtin(b, class, t)
    }

    /// A built-in without the Flat decoration [`Ctx::builtin`] gives
    /// non-float fragment inputs.
    fn plain_builtin(&mut self, b: u32, class: u32, t: u32) -> u32 {
        if let Some(&v) = self.builtins.get(&b) {
            return v;
        }
        let p = self.m.t_ptr(class, t);
        let var = self.m.global(p, class);
        self.m.deco(var, 11, &[b]);
        self.builtins.insert(b, var);
        self.globals.push(var);
        self.iface.builtins.insert(b);
        var
    }

    fn scalar_builtin(&mut self, b: u32, class: u32, int: bool) -> u32 {
        let t = if int { self.m.t_i32() } else { self.f32t() };
        self.iface.builtins.insert(b);
        self.builtin(b, class, t)
    }

    pub(crate) fn component_ptr(&mut self, var: u32, class: u32, c: u32) -> u32 {
        let f = self.f32t();
        let p = self.m.t_ptr(class, f);
        let ci = self.m.c_u32(c);
        self.m.emit(op::ACCESS_CHAIN, p, &[var, ci])
    }

    fn int_slot(&mut self, b: u32, class: u32) -> Slot {
        Slot::Int(self.scalar_builtin(b, class, true))
    }

    fn clip_distance(&mut self, n: u32) -> Res<Slot> {
        let count = 32 - (self.sph_words[18] & 0xff).leading_zeros();
        if n >= count {
            return bad(format!("clip distance {n} outside the SPH"));
        }
        self.cap(CAP_CLIP_DISTANCE);
        self.iface.clip_distances = count;
        self.iface.builtins.insert(B_CLIP_DISTANCE);
        let f = self.f32t();
        let arr = self.m.t_array(f, count);
        let var = self.builtin(B_CLIP_DISTANCE, OUTPUT, arr);
        Ok(Slot::Float(self.component_ptr(var, OUTPUT, n), None))
    }

    fn input_slot(&mut self, off: u32) -> Res<Slot> {
        let frag = self.stage == Stage::Fragment;
        Ok(match off {
            0x60 if frag => match self.io.vtg.pipe.mesh.primitive_id_location {
                Some(loc) => Slot::Int(self.flat_int_input(loc)),
                None => {
                    self.cap(CAP_GEOMETRY);
                    self.int_slot(B_PRIMITIVE_ID, INPUT)
                }
            },
            0x64 if frag => {
                self.cap(CAP_GEOMETRY);
                self.int_slot(B_LAYER, INPUT)
            }
            0x68 if frag => {
                self.cap(CAP_MULTI_VIEWPORT);
                self.int_slot(B_VIEWPORT_INDEX, INPUT)
            }
            0x70..0x80 if frag => {
                let v = self.vec_builtin(B_FRAG_COORD, INPUT, 4);
                Slot::Float(self.component_ptr(v, INPUT, (off - 0x70) / 4), None)
            }
            0x2e0 | 0x2e4 if frag => {
                let v = self.vec_builtin(B_POINT_COORD, INPUT, 2);
                Slot::Float(self.component_ptr(v, INPUT, (off - 0x2e0) / 4), None)
            }
            0x3fc if frag => {
                let b = self.boolt();
                Slot::Bool(self.plain_builtin(B_FRONT_FACING, INPUT, b))
            }
            0x2f8 if self.stage == Stage::Vertex => {
                self.cap(CAP_DRAW_PARAMETERS);
                let index = self.scalar_builtin(B_INSTANCE_INDEX, INPUT, true);
                let base = self.scalar_builtin(B_BASE_INSTANCE, INPUT, true);
                Slot::InstanceId(index, base)
            }
            0x2fc if self.stage == Stage::Vertex => self.int_slot(B_VERTEX_INDEX, INPUT),
            0x80..0x280 | 0x300..0x3a0 => {
                let loc = location(off);
                let v = self.input_var(loc);
                Slot::Float(self.component_ptr(v, INPUT, (off % 16) / 4), Some(loc))
            }
            _ => return bad(format!("attribute {off:#x}")),
        })
    }

    fn output_slot(&mut self, off: u32) -> Res<Slot> {
        if self.stage == Stage::Fragment {
            return bad(format!("attribute store {off:#x} in a fragment shader"));
        }
        Ok(match off {
            0x5c => Slot::Drop,
            0x60 if self.stage == Stage::Geometry => Slot::Int(self.gs_primitive_out()),
            0x64 if self.stage == Stage::Geometry => {
                self.cap(CAP_GEOMETRY);
                self.int_slot(B_LAYER, OUTPUT)
            }
            0x68 if self.stage == Stage::Geometry => {
                self.cap(CAP_MULTI_VIEWPORT);
                self.int_slot(B_VIEWPORT_INDEX, OUTPUT)
            }
            0x64 | 0x68 => {
                self.cap(CAP_VIEWPORT_INDEX_LAYER);
                self.exts.insert("SPV_EXT_shader_viewport_index_layer");
                let b = if off == 0x64 {
                    B_LAYER
                } else {
                    B_VIEWPORT_INDEX
                };
                self.int_slot(b, OUTPUT)
            }
            0x6c => Slot::Float(self.scalar_builtin(B_POINT_SIZE, OUTPUT, false), None),
            0x70..0x80 => {
                let v = self.vec_builtin(B_POSITION, OUTPUT, 4);
                Slot::Float(self.component_ptr(v, OUTPUT, (off - 0x70) / 4), None)
            }
            0x80..0x280 | 0x300..0x3a0 => {
                let loc = location(off);
                let v = self.output_var(loc);
                Slot::Float(self.component_ptr(v, OUTPUT, (off % 16) / 4), Some(loc))
            }
            0x2c0..0x2e0 => self.clip_distance((off - 0x2c0) / 4)?,
            _ => return bad(format!("attribute {off:#x}")),
        })
    }

    /// The value of a slot as the 32 bits a register holds.
    fn load_slot(&mut self, s: &Slot) -> u32 {
        match *s {
            Slot::Float(p, _) => {
                let f = self.f32t();
                let v = self.m.emit(op::LOAD, f, &[p]);
                self.as_bits(v)
            }
            Slot::Int(p) => {
                let i = self.m.t_i32();
                let v = self.m.emit(op::LOAD, i, &[p]);
                let u = self.u32t();
                self.m.emit(op::BITCAST, u, &[v])
            }
            Slot::InstanceId(index, base) => {
                let i = self.m.t_i32();
                let index = self.m.emit(op::LOAD, i, &[index]);
                let base = self.m.emit(op::LOAD, i, &[base]);
                let v = self.m.emit(op::I_SUB, i, &[index, base]);
                let u = self.u32t();
                self.m.emit(op::BITCAST, u, &[v])
            }
            Slot::Bool(p) => {
                let b = self.boolt();
                let v = self.m.emit(op::LOAD, b, &[p]);
                self.bool_to_u32(v, u32::MAX)
            }
            Slot::Drop => self.m.c_u32(0),
        }
    }

    fn store_slot(&mut self, s: &Slot, bits: u32) {
        match *s {
            Slot::Float(p, _) => {
                let v = self.as_float(bits);
                self.m.emit_void(op::STORE, &[p, v]);
            }
            Slot::Int(p) => {
                let i = self.m.t_i32();
                let v = self.m.emit(op::BITCAST, i, &[bits]);
                self.m.emit_void(op::STORE, &[p, v]);
            }
            Slot::InstanceId(..) | Slot::Bool(_) | Slot::Drop => {}
        }
    }

    /// The SPH input map mode of component `comp` of fragment location
    /// `loc`: 0 unused, 1 constant, 2 perspective, 3 screen linear.
    fn imap(&self, loc: u32, comp: u32) -> u32 {
        let (word, n) = match loc.checked_sub(TEXCOORD_LOCATION) {
            Some(t) => (15, t),
            None => (6, loc),
        };
        let w = self.sph_words[(word + n / 4) as usize];
        (w >> (8 * (n % 4) + 2 * comp)) & 3
    }

    fn location_interp(&mut self, loc: u32, constant: bool) -> Res<Interp> {
        if let Some(Some(m)) = self.iface.inputs.get(&loc) {
            let m = *m;
            if constant && m != Interp::Flat {
                return bad("IPA.CONSTANT of an interpolated attribute");
            }
            return Ok(m);
        }
        let mut modes: Vec<u32> = (0..4)
            .map(|k| self.imap(loc, k))
            .filter(|m| *m != 0)
            .collect();
        modes.sort_unstable();
        modes.dedup();
        let m = match modes.as_slice() {
            [] if constant => Interp::Flat,
            [] => Interp::Perspective,
            [1] => Interp::Flat,
            [2] => Interp::Perspective,
            [3] => Interp::Linear,
            _ => return bad("mixed interpolation in one attribute"),
        };
        if constant && m != Interp::Flat {
            return bad("IPA.CONSTANT of an interpolated attribute");
        }
        self.iface.inputs.insert(loc, Some(m));
        Ok(m)
    }

    pub(crate) fn fragment_outputs(&mut self, targets: u32) {
        let mut reg = 0u8;
        for t in 0..8 {
            let mask = (targets >> (4 * t)) & 0xf;
            if mask == 0 {
                continue;
            }
            let kind = self.io.color_kinds.get(&t).copied().unwrap_or(Kind::Float);
            let elem = match kind {
                Kind::Float => self.f32t(),
                Kind::Sint => self.m.t_i32(),
                Kind::Uint => self.u32t(),
            };
            let var = match self.colors.get(&t) {
                Some(&v) => v,
                None => {
                    let v4 = self.m.t_vec(elem, 4);
                    let p = self.m.t_ptr(OUTPUT, v4);
                    let var = self.m.global(p, OUTPUT);
                    self.m.deco(var, 30, &[t]);
                    self.colors.insert(t, var);
                    self.iface.color_targets.insert(t);
                    var
                }
            };
            for c in 0..4 {
                let v = if mask & (1 << c) == 0 {
                    let default = self.m.c_u32(u32::from(c == 3));
                    match kind {
                        Kind::Uint => default,
                        Kind::Sint => self.m.emit(op::BITCAST, elem, &[default]),
                        Kind::Float => self.m.c_f32(if c == 3 { 0x3f80_0000 } else { 0 }),
                    }
                } else {
                    let u = self.load_reg(reg + c as u8);
                    match kind {
                        Kind::Uint => u,
                        _ => self.m.emit(op::BITCAST, elem, &[u]),
                    }
                };
                let pt = self.m.t_ptr(OUTPUT, elem);
                let ci = self.m.c_u32(c);
                let ptr = self.m.emit(op::ACCESS_CHAIN, pt, &[var, ci]);
                self.m.emit_void(op::STORE, &[ptr, v]);
            }
            reg += 4;
        }
        let flags = self.sph_words[19];
        if flags & 3 == 0 {
            return;
        }
        if flags & 1 != 0 {
            self.iface.writes_sample_mask = true;
            self.iface.builtins.insert(B_SAMPLE_MASK);
            let i = self.m.t_i32();
            let arr = self.m.t_array(i, 1);
            let var = self.builtin(B_SAMPLE_MASK, OUTPUT, arr);
            let pi = self.m.t_ptr(OUTPUT, i);
            let zero = self.m.c_u32(0);
            let p = self.m.emit(op::ACCESS_CHAIN, pi, &[var, zero]);
            let u = self.load_reg(reg);
            let v = self.m.emit(op::BITCAST, i, &[u]);
            self.m.emit_void(op::STORE, &[p, v]);
        }
        if flags & 2 != 0 {
            self.iface.writes_depth = true;
            let var = self.scalar_builtin(B_FRAG_DEPTH, OUTPUT, false);
            let u = self.load_reg(reg + 1);
            let v = self.as_float(u);
            self.m.emit_void(op::STORE, &[var, v]);
        }
    }
}

impl Ctx {
    /// The fixed-state push constant block (`{ float point_size; float
    /// alpha_ref; }`, and on a host that mirrors guest memory `uvec2
    /// written_pages` after them; the host's pipelines give it to every
    /// stage that reads it), declared the first time.
    fn push_block(&mut self) -> u32 {
        if let Some(v) = self.io.push_block {
            return v;
        }
        let f = self.f32t();
        let u = self.u32t();
        let gs = self.gs_compute || self.vs_stash;
        let xfb = self.xfb_memory() || gs || self.pos_capture;
        let v2 = self.m.t_vec(u, 2);
        let first_tasks = self.io.mesh.first_tasks();
        let word_mask = self.word_mask_on();
        // A geometry program as compute is never a mesh program: their
        // push words from offset 32 do not meet. The written-word mask
        // (compute programs only) follows the geometry words, at offset 64.
        let mut members = vec![f, f, u, u];
        if gs || word_mask {
            members.extend([v2, v2, v2, v2, u, v2]);
            if word_mask {
                members.extend([v2, v2]);
            }
        } else if first_tasks {
            members.extend([v2, v2, v2]);
        } else if xfb {
            members.extend([v2, v2]);
        } else if self.host.mirror_writes {
            members.push(v2);
        }
        if self.vertex_pulls() {
            self.io.pull_member = members.len() as u32;
            let v4 = self.m.t_vec(u, 4);
            let arr = self.m.t_array(v4, VERTEX_PULL_SLOTS);
            self.m.deco(arr, 6, &[16]);
            members.extend([v4, arr]);
        }
        let st = self.m.t_struct_unique(&members);
        self.m.deco(st, 2, &[]);
        self.m.member_deco(st, 0, 35, &[PUSH_POINT_SIZE]);
        self.m.member_deco(st, 1, 35, &[PUSH_ALPHA_REF]);
        self.m.member_deco(st, 2, 35, &[PUSH_SCALED_UNSIGNED]);
        self.m.member_deco(st, 3, 35, &[PUSH_SCALED_SIGNED]);
        if self.host.mirror_writes || xfb || first_tasks || word_mask {
            self.m.member_deco(st, 4, 35, &[PUSH_WRITTEN_PAGES]);
        }
        if xfb || first_tasks || word_mask {
            self.m.member_deco(st, 5, 35, &[xfb::PUSH_XFB_SCRATCH]);
        }
        if gs || word_mask {
            self.m.member_deco(st, 6, 35, &[gscomp::PUSH_GS_RECORDS]);
            self.m.member_deco(st, 7, 35, &[gscomp::PUSH_GS_TABLE]);
            self.m.member_deco(st, 8, 35, &[gscomp::PUSH_GS_COUNT]);
            self.m.member_deco(st, 9, 35, &[gscomp::PUSH_GS_OUT]);
        } else if first_tasks {
            self.m.member_deco(st, 6, 35, &[PUSH_FIRST_TASKS]);
        }
        if word_mask {
            self.m.member_deco(st, 10, 35, &[PUSH_WORD_MASK]);
            self.m.member_deco(st, 11, 35, &[PUSH_WORD_WINDOW]);
        }
        if self.vertex_pulls() {
            self.m.member_deco(st, self.io.pull_member, 35, &[64]);
            self.m
                .member_deco(st, self.io.pull_member + 1, 35, &[PUSH_VERTEX_RANGES]);
        }
        let p = self.m.t_ptr(PUSH_CONSTANT, st);
        let var = self.m.global(p, PUSH_CONSTANT);
        self.globals.push(var);
        self.io.push_block = Some(var);
        var
    }

    fn push_u32(&mut self, member: u32) -> u32 {
        let var = self.push_block();
        let u = self.u32t();
        let p = self.m.t_ptr(PUSH_CONSTANT, u);
        let i = self.m.c_u32(member);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, i]);
        self.m.emit(op::LOAD, u, &[ptr])
    }

    /// The register bits of component value `v` (a float) of vertex input
    /// `loc`: the float's own bits, or, when the runtime bound the
    /// attribute with a scaled format (an integer format the program's
    /// float input cannot take), the integer it holds.
    fn vertex_input_bits(&mut self, v: u32, loc: u32) -> u32 {
        let u = self.u32t();
        let i = self.m.t_i32();
        let b = self.boolt();
        let plain = self.as_bits(v);
        if loc >= 32 {
            return plain;
        }
        let bit = self.m.c_u32(1 << loc);
        let zero = self.m.c_u32(0);
        let um = self.push_u32(2);
        let sm = self.push_u32(3);
        let ub = self.m.emit(op::BITWISE_AND, u, &[um, bit]);
        let sb = self.m.emit(op::BITWISE_AND, u, &[sm, bit]);
        let is_u = self.m.emit(op::I_NOT_EQUAL, b, &[ub, zero]);
        let is_s = self.m.emit(op::I_NOT_EQUAL, b, &[sb, zero]);
        let as_u = self.m.emit(op::CONVERT_F_TO_U, u, &[v]);
        let as_i = self.m.emit(op::CONVERT_F_TO_S, i, &[v]);
        let as_s = self.m.emit(op::BITCAST, u, &[as_i]);
        let r = self.m.emit(op::SELECT, u, &[is_s, as_s, plain]);
        self.m.emit(op::SELECT, u, &[is_u, as_u, r])
    }

    fn vertex_pulls(&self) -> bool {
        self.stage == Stage::Vertex && self.host.bda && !self.vs_stash
    }

    fn vertex_pull_word(&mut self, input: u32, loc: u32, component: u32) -> u32 {
        let f = self.f32t();
        let u = self.u32t();
        let b = self.boolt();
        let spec = *self
            .io
            .pull_specs
            .entry(loc)
            .or_insert_with(|| self.m.spec_u32(0, VERTEX_PULL_SPEC + loc));
        let active = self.cmp_k(op::I_NOT_EQUAL, spec, 0);
        let fixed = self.m.id();
        let checked = self.m.id();
        let load = self.m.id();
        let checked_end = self.m.id();
        let end = self.m.id();
        self.m.emit_void(op::SELECTION_MERGE, &[end, 0]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[active, checked, fixed]);
        self.m.emit_void(op::LABEL, &[fixed]);
        let value = self.m.emit(op::LOAD, f, &[input]);
        let fixed_word = self.vertex_input_bits(value, loc);
        self.m.emit_void(op::BRANCH, &[end]);
        self.m.emit_void(op::LABEL, &[checked]);

        let count = self.and_k(spec, 7);
        let log = self.sh(op::SHIFT_RIGHT_LOGICAL, spec, 3);
        let log = self.and_k(log, 3);
        let sign = self.and_k(spec, 1 << 5);
        let signed = self.cmp_k(op::I_NOT_EQUAL, sign, 0);
        let slot = self.sh(op::SHIFT_RIGHT_LOGICAL, spec, 7);
        let slot = self.and_k(slot, 3);
        let valid_slot = self.cmp_k(op::U_LESS_THAN, slot, VERTEX_PULL_SLOTS);
        let zero = self.m.c_u32(0);
        let slot = self.m.emit(op::SELECT, u, &[valid_slot, slot, zero]);
        let packed = self.and_k(spec, 1 << 9);
        let packed = self.cmp_k(op::I_NOT_EQUAL, packed, 0);
        let offset = self.sh(op::SHIFT_RIGHT_LOGICAL, spec, 16);
        let vi = self.scalar_builtin(B_VERTEX_INDEX, INPUT, true);
        let ii = self.scalar_builtin(B_INSTANCE_INDEX, INPUT, true);
        let i = self.m.t_i32();
        let vertex = self.m.emit(op::LOAD, i, &[vi]);
        let inst = self.m.emit(op::LOAD, i, &[ii]);
        let block = self.push_block();
        let rates = self.m.c_u32(self.io.pull_member);
        let scalar = self.m.t_ptr(PUSH_CONSTANT, u);
        let div_ptr = self.m.emit(op::ACCESS_CHAIN, scalar, &[block, rates, slot]);
        let rate = self.m.emit(op::LOAD, u, &[div_ptr]);
        let three = self.m.c_u32(3);
        let base_ptr = self
            .m
            .emit(op::ACCESS_CHAIN, scalar, &[block, rates, three]);
        let base_instance = self.m.emit(op::LOAD, u, &[base_ptr]);
        let instance = self.cmp_k(op::I_NOT_EQUAL, rate, 0);
        let one = self.m.c_u32(1);
        let safe_rate = self.m.emit(op::SELECT, u, &[instance, rate, one]);
        let inst = self.m.emit(op::BITCAST, u, &[inst]);
        let relative = self.ib(op::I_SUB, inst, base_instance);
        let element = self.ib(op::U_DIV, relative, safe_rate);
        let element = self.ib(op::I_ADD, base_instance, element);
        let vid = self.m.emit(op::BITCAST, u, &[vertex]);
        let index = self.m.emit(op::SELECT, u, &[instance, element, vid]);
        let izero = self.m.c_i32(0);
        let vertex_ok = self.m.emit(op::S_GREATER_THAN_EQUAL, b, &[vertex, izero]);
        let index_ok = self.m.emit(op::LOGICAL_OR, b, &[instance, vertex_ok]);
        let v4 = self.m.t_vec(u, 4);
        let p = self.m.t_ptr(PUSH_CONSTANT, v4);
        let member = self.m.c_u32(self.io.pull_member + 1);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[block, member, slot]);
        let stream = self.m.emit(op::LOAD, v4, &[ptr]);
        let lo = self.m.emit(op::COMPOSITE_EXTRACT, u, &[stream, 0]);
        let hi = self.m.emit(op::COMPOSITE_EXTRACT, u, &[stream, 1]);
        let stride = self.m.emit(op::COMPOSITE_EXTRACT, u, &[stream, 2]);
        let length = self.m.emit(op::COMPOSITE_EXTRACT, u, &[stream, 3]);

        let bytes = self.ib(op::SHIFT_LEFT_LOGICAL, one, log);
        let attr_bytes = self.ib(op::SHIFT_LEFT_LOGICAL, count, log);
        let attr_bytes = self.m.emit(op::SELECT, u, &[packed, bytes, attr_bytes]);
        let attr_end = self.ib(op::I_ADD, offset, attr_bytes);
        let attr_ok = self.m.emit(op::U_LESS_THAN_EQUAL, b, &[attr_end, length]);
        let left = self.ib(op::I_SUB, length, attr_end);
        let no_stride = self.cmp_k(op::I_EQUAL, stride, 0);
        let divisor = self.m.emit(op::SELECT, u, &[no_stride, one, stride]);
        let limit = self.ib(op::U_DIV, left, divisor);
        let in_range = self.m.emit(op::U_LESS_THAN_EQUAL, b, &[index, limit]);
        let in_range = self.m.emit(op::LOGICAL_OR, b, &[no_stride, in_range]);
        let comp = self.m.c_u32(component);
        let present = self.m.emit(op::U_LESS_THAN, b, &[comp, count]);
        let can_read = [valid_slot, index_ok, attr_ok, in_range]
            .into_iter()
            .fold(present, |v, p| self.m.emit(op::LOGICAL_AND, b, &[v, p]));
        let default = self.m.c_u32(u32::from(component == 3));
        self.m.emit_void(op::SELECTION_MERGE, &[checked_end, 0]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[can_read, load, checked_end]);
        self.m.emit_void(op::LABEL, &[load]);
        let start = self.ib(op::I_MUL, index, stride);
        let start = self.ib(op::I_ADD, start, offset);
        let step = self.ib(op::SHIFT_LEFT_LOGICAL, comp, log);
        let step = self.m.emit(op::SELECT, u, &[packed, zero, step]);
        let at = self.ib(op::I_ADD, start, step);
        let within = self.and_k(at, 3);
        let aligned = self.and_k(at, !3);
        let last = self.ib(op::I_ADD, within, bytes);
        let split = self.cmp_k(op::U_GREATER_THAN, last, 4);
        let four = self.m.c_u32(4);
        let step = self.m.emit(op::SELECT, u, &[split, four, zero]);
        let next = self.ib(op::I_ADD, aligned, step);
        let base = self.addr_pair(lo, hi);
        let word0 = self.vertex_range_word(base, aligned);
        let word1 = self.vertex_range_word(base, next);
        let shift = self.sh(op::SHIFT_LEFT_LOGICAL, within, 3);
        let low = self.ib(op::SHIFT_RIGHT_LOGICAL, word0, shift);
        let roll = self.ib(op::I_SUB, zero, shift);
        let roll = self.and_k(roll, 31);
        let high = self.ib(op::SHIFT_LEFT_LOGICAL, word1, roll);
        let high = self.m.emit(op::SELECT, u, &[split, high, zero]);
        let word = self.ib(op::BITWISE_OR, low, high);
        let bits = self.sh(op::SHIFT_LEFT_LOGICAL, bytes, 3);
        let sx = self.m.emit(op::BIT_FIELD_S_EXTRACT, u, &[word, zero, bits]);
        let zx = self.m.emit(op::BIT_FIELD_U_EXTRACT, u, &[word, zero, bits]);
        let unpacked = self.m.emit(op::SELECT, u, &[signed, sx, zx]);
        let packed_shift = self.m.c_u32(10 * component);
        let packed_bits = self.m.c_u32(if component == 3 { 2 } else { 10 });
        let packed_word = self.m.emit(
            op::BIT_FIELD_U_EXTRACT,
            u,
            &[word, packed_shift, packed_bits],
        );
        let unpacked = self.m.emit(op::SELECT, u, &[packed, packed_word, unpacked]);
        self.m.emit_void(op::BRANCH, &[checked_end]);
        self.m.emit_void(op::LABEL, &[checked_end]);
        let fetched = self.m.emit(op::PHI, u, &[unpacked, load, default, checked]);
        self.m.emit_void(op::BRANCH, &[end]);
        self.m.emit_void(op::LABEL, &[end]);
        self.m
            .emit(op::PHI, u, &[fixed_word, fixed, fetched, checked_end])
    }

    fn vertex_range_word(&mut self, base: u32, at: u32) -> u32 {
        let u = self.u32t();
        let rel = self.addr_zext(at);
        let addr = self.addr_add(base, rel);
        let p = self.m.t_ptr(super::PHYSICAL_STORAGE_BUFFER, u);
        let op = if self.host.int64 {
            op::CONVERT_U_TO_PTR
        } else {
            op::BITCAST
        };
        let ptr = self.m.emit(op, p, &[addr]);
        self.m.emit(op::LOAD, u, &[ptr, 2, 4])
    }

    /// The (low, high) words of the written-page bitmap's address.
    pub(crate) fn push_written_pages(&mut self) -> (u32, u32) {
        let var = self.push_block();
        let u = self.u32t();
        let v2 = self.m.t_vec(u, 2);
        let p = self.m.t_ptr(PUSH_CONSTANT, v2);
        let i = self.m.c_u32(4);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, i]);
        let w = self.m.emit(op::LOAD, v2, &[ptr]);
        let lo = self.m.emit(op::COMPOSITE_EXTRACT, u, &[w, 0]);
        let hi = self.m.emit(op::COMPOSITE_EXTRACT, u, &[w, 1]);
        (lo, hi)
    }

    /// Whether the program's push constant block holds the written-word
    /// mask's address and window: a compute program on a host that mirrors
    /// guest memory and has buffer device addresses.
    pub(crate) fn word_mask_on(&self) -> bool {
        !self.no_word_window
            && self.stage == super::Stage::Compute
            && self.host.mirror_writes
            && self.host.bda
    }

    /// The (low, high) words of the written-word mask's address and the
    /// window's (low address word, size) (see [`PUSH_WORD_MASK`]).
    pub(crate) fn push_word_mask(&mut self) -> (u32, u32, u32, u32) {
        let var = self.push_block();
        let u = self.u32t();
        let v2 = self.m.t_vec(u, 2);
        let p = self.m.t_ptr(PUSH_CONSTANT, v2);
        let mut words = [0u32; 4];
        for (k, member) in [10u32, 11].into_iter().enumerate() {
            let i = self.m.c_u32(member);
            let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, i]);
            let w = self.m.emit(op::LOAD, v2, &[ptr]);
            words[2 * k] = self.m.emit(op::COMPOSITE_EXTRACT, u, &[w, 0]);
            words[2 * k + 1] = self.m.emit(op::COMPOSITE_EXTRACT, u, &[w, 1]);
        }
        (words[0], words[1], words[2], words[3])
    }

    /// The (low, high) words of the address of an indirect mesh draw's
    /// first tasks (see [`PUSH_FIRST_TASKS`]).
    pub(crate) fn push_first_tasks(&mut self) -> (u32, u32) {
        let var = self.push_block();
        let u = self.u32t();
        let v2 = self.m.t_vec(u, 2);
        let p = self.m.t_ptr(PUSH_CONSTANT, v2);
        let i = self.m.c_u32(6);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, i]);
        let w = self.m.emit(op::LOAD, v2, &[ptr]);
        let lo = self.m.emit(op::COMPOSITE_EXTRACT, u, &[w, 0]);
        let hi = self.m.emit(op::COMPOSITE_EXTRACT, u, &[w, 1]);
        (lo, hi)
    }

    /// The (low, high) words of the memory path's scratch address.
    pub(crate) fn push_xfb_scratch(&mut self) -> (u32, u32) {
        let var = self.push_block();
        let u = self.u32t();
        let v2 = self.m.t_vec(u, 2);
        let p = self.m.t_ptr(PUSH_CONSTANT, v2);
        let i = self.m.c_u32(5);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, i]);
        let w = self.m.emit(op::LOAD, v2, &[ptr]);
        let lo = self.m.emit(op::COMPOSITE_EXTRACT, u, &[w, 0]);
        let hi = self.m.emit(op::COMPOSITE_EXTRACT, u, &[w, 1]);
        (lo, hi)
    }

    fn push_float(&mut self, member: u32) -> u32 {
        let var = self.push_block();
        let f = self.f32t();
        let p = self.m.t_ptr(PUSH_CONSTANT, f);
        let i = self.m.c_u32(member);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, i]);
        self.m.emit(op::LOAD, f, &[ptr])
    }

    /// What a vertex program that writes no point size gets as one: the
    /// size the command buffer set (nvnCommandBufferSetPointSize), from the
    /// push constants.
    pub(crate) fn fixed_point_size(&mut self) {
        if self.stage != Stage::Vertex || self.io.writes_point_size {
            return;
        }
        let size = self.push_float(0);
        let var = self.scalar_builtin(B_POINT_SIZE, OUTPUT, false);
        self.m.emit_void(op::STORE, &[var, size]);
    }

    /// Alpha to coverage as the console GPU computes it (the measured tables
    /// of [`super::a2c`]), for a draw the host's own does not match: the coverage
    /// mask of render target 0's alpha for the draw's samples and dither
    /// ([`A2C_SPEC`]) is ANDed into the sample mask the program writes (all
    /// samples when it writes none). With the constant 0 the mask is all
    /// ones, which the host driver folds away.
    pub(crate) fn alpha_to_coverage(&mut self, targets: u32) {
        use super::a2c::{MASKS, ROWS, THRESHOLDS};
        if targets & 0x8 == 0 {
            return;
        }
        let u = self.u32t();
        let f = self.f32t();
        let b = self.boolt();
        let alpha = {
            let r = self.load_reg(3);
            self.as_float(r)
        };
        let spec = self.m.spec_u32(0, A2C_SPEC);
        let zero = self.m.c_u32(0);
        let is: Vec<u32> = ROWS
            .iter()
            .map(|r| {
                let k = self.m.c_u32(r.samples | if r.dither { 0x100 } else { 0 });
                self.m.spec_op(b, op::I_EQUAL, &[spec, k])
            })
            .collect();
        // A spec constant of the rows' values (0 for no row).
        let pick = |c: &mut Ctx, v: &dyn Fn(&super::a2c::A2cRow) -> u32| {
            let mut x = c.m.c_u32(0);
            for (k, r) in ROWS.iter().enumerate().rev() {
                let vk = c.m.c_u32(v(r));
                x = c.m.spec_op(u, op::SELECT, &[is[k], vk, x]);
            }
            x
        };
        let tbase = pick(self, &|r| r.thresholds);
        let levels = pick(self, &|r| r.levels);
        let mbase = pick(self, &|r| r.masks);
        let tvar = self.a2c_table(1, &THRESHOLDS.map(|k| (k as f32 / 4096.0).to_bits()), f);
        let mvar = self.a2c_table(2, &MASKS, u);
        let pf = self.m.t_ptr(PRIVATE, f);
        let pu = self.m.t_ptr(PRIVATE, u);
        let one = self.m.c_u32(1);
        let last = self.m.c_u32(THRESHOLDS.len() as u32 - 1);
        // (an index past the table only for steps past the row's levels, which `inside` drops)
        let mut level = zero;
        let most = ROWS.iter().map(|r| r.levels).max().unwrap_or(0);
        for i in 0..most {
            let ic = self.m.c_u32(i);
            let at = self.m.spec_op(u, op::I_ADD, &[tbase, ic]);
            let fits = self.m.spec_op(b, op::U_LESS_THAN, &[at, last]);
            let at_ok = self.m.spec_op(u, op::SELECT, &[fits, at, last]);
            let ptr = self.m.emit(op::ACCESS_CHAIN, pf, &[tvar, at_ok]);
            let t = self.m.emit(op::LOAD, f, &[ptr]);
            let ge = self.m.emit(op::F_ORD_GREATER_THAN_EQUAL, b, &[alpha, t]);
            let inside = self.m.spec_op(b, op::U_LESS_THAN, &[ic, levels]);
            let both = self.m.emit(op::LOGICAL_AND, b, &[ge, inside]);
            let add = self.m.emit(op::SELECT, u, &[both, one, zero]);
            level = self.m.emit(op::I_ADD, u, &[level, add]);
        }
        let fc = self.vec_builtin(B_FRAG_COORD, INPUT, 4);
        let mut bit = [0u32; 2];
        for (k, out) in bit.iter_mut().enumerate() {
            let p = self.component_ptr(fc, INPUT, k as u32);
            let v = self.m.emit(op::LOAD, f, &[p]);
            let w = self.m.emit(op::CONVERT_F_TO_U, u, &[v]);
            *out = self.m.emit(op::BITWISE_AND, u, &[w, one]);
        }
        let two = self.m.c_u32(2);
        let y2 = self.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[bit[1], one]);
        let pix = self.m.emit(op::BITWISE_OR, u, &[y2, bit[0]]);
        let l4 = self.m.emit(op::SHIFT_LEFT_LOGICAL, u, &[level, two]);
        let off = self.m.emit(op::I_ADD, u, &[l4, pix]);
        let at = self.m.emit(op::I_ADD, u, &[mbase, off]);
        let ptr = self.m.emit(op::ACCESS_CHAIN, pu, &[mvar, at]);
        let mask = self.m.emit(op::LOAD, u, &[ptr]);
        let all = self.m.c_u32(u32::MAX);
        let full_k = self.m.c_u32(A2C_FULL);
        let full = self.m.spec_op(b, op::I_EQUAL, &[spec, full_k]);
        let mask = self.m.emit(op::SELECT, u, &[full, all, mask]);
        let i = self.m.t_i32();
        let arr = self.m.t_array(i, 1);
        let var = self.builtin(B_SAMPLE_MASK, OUTPUT, arr);
        let pi = self.m.t_ptr(OUTPUT, i);
        let p = self.m.emit(op::ACCESS_CHAIN, pi, &[var, zero]);
        // only this exit's own store (fragment_outputs, from the header) is on its path; another exit's is not
        let prev_written = self.sph_words[19] & 1 != 0;
        self.iface.builtins.insert(B_SAMPLE_MASK);
        // The mask is stored only for a draw that sets `A2C_SPEC`, in a
        // branch on the constant the host driver folds away: a draw whose
        // host alpha to coverage is the console's leaves the mask alone.
        let none = self.m.spec_op(b, op::I_EQUAL, &[spec, zero]);
        let then = self.m.id();
        let merge = self.m.id();
        self.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[none, merge, then]);
        self.m.emit_void(op::LABEL, &[then]);
        let prev = if prev_written {
            let v = self.m.emit(op::LOAD, i, &[p]);
            self.m.emit(op::BITCAST, u, &[v])
        } else {
            all
        };
        let both = self.m.emit(op::BITWISE_AND, u, &[prev, mask]);
        let v = self.m.emit(op::BITCAST, i, &[both]);
        self.m.emit_void(op::STORE, &[p, v]);
        self.m.emit_void(op::BRANCH, &[merge]);
        self.m.emit_void(op::LABEL, &[merge]);
        self.iface.writes_sample_mask = true;
    }

    /// A private array of `words` (of type `t`, given as bits), made once
    /// per program for table `which`.
    fn a2c_table(&mut self, which: u32, words: &[u32], t: u32) -> u32 {
        let key = A2C_TABLE_KEY + which;
        if let Some(&v) = self.builtins.get(&key) {
            return v;
        }
        let f = self.f32t();
        let parts: Vec<u32> = words
            .iter()
            .map(|&w| {
                if t == f {
                    self.m.c_f32(w)
                } else {
                    self.m.c_u32(w)
                }
            })
            .collect();
        let arr = self.m.t_array(t, words.len() as u32);
        let init = self.m.c_composite(arr, &parts);
        let p = self.m.t_ptr(PRIVATE, arr);
        let var = self.m.id();
        crate::spirv::inst(&mut self.m.types, op::VARIABLE, &[p, var, PRIVATE, init]);
        self.builtins.insert(key, var);
        self.globals.push(var);
        var
    }

    /// The fixed-function alpha test: the invocation is discarded when its
    /// alpha (render target 0) fails the compare function against the
    /// reference value, demoted like a `KILL`. The function is
    /// [`ALPHA_FUNC_SPEC`], always when unset, which the host driver folds
    /// away when it makes the pipeline.
    pub(crate) fn alpha_test(&mut self, targets: u32) {
        if targets & 0xf == 0 || targets & 0x8 == 0 {
            return;
        }
        let u = self.load_reg(3);
        let alpha = self.as_float(u);
        let reference = self.push_float(1);
        let func = self.m.spec_u32(8, ALPHA_FUNC_SPEC);
        let b = self.boolt();
        let cmps = [
            self.m.emit(op::F_ORD_LESS_THAN, b, &[alpha, reference]),
            self.m.emit(op::F_ORD_EQUAL, b, &[alpha, reference]),
            self.m
                .emit(op::F_ORD_LESS_THAN_EQUAL, b, &[alpha, reference]),
            self.m.emit(op::F_ORD_GREATER_THAN, b, &[alpha, reference]),
            self.m.emit(op::F_UNORD_NOT_EQUAL, b, &[alpha, reference]),
            self.m
                .emit(op::F_ORD_GREATER_THAN_EQUAL, b, &[alpha, reference]),
        ];
        let mut pass = self.m.c_bool(true);
        for f in (1..=7u32).rev() {
            let fc = self.m.c_u32(f);
            let is = self.m.emit(op::I_EQUAL, b, &[func, fc]);
            let v = if f == 1 {
                self.m.c_bool(false)
            } else {
                cmps[(f - 2) as usize]
            };
            pass = self.m.emit(op::SELECT, b, &[is, v, pass]);
        }
        let fail = self.m.emit(op::LOGICAL_NOT, b, &[pass]);
        self.cap(CAP_DEMOTE);
        self.exts.insert("SPV_EXT_demote_to_helper_invocation");
        self.iface.kills = true;
        let then = self.m.id();
        let merge = self.m.id();
        self.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[fail, then, merge]);
        self.m.emit_void(op::LABEL, &[then]);
        self.m.emit_void(OP_DEMOTE, &[]);
        self.m.emit_void(op::BRANCH, &[merge]);
        self.m.emit_void(op::LABEL, &[merge]);
    }
}

/// The interface location of generic attribute `a[0x80 + 16 n]` (`n`) or
/// fixed-function texture coordinate `a[0x300 + 16 t]` (32 + `t`).
fn location(off: u32) -> u32 {
    if off >= 0x300 {
        TEXCOORD_LOCATION + (off - 0x300) / 16
    } else {
        (off - 0x80) / 16
    }
}

fn attr_operand(o: &Operand) -> Res<u32> {
    match o {
        Operand::Attr {
            index: None,
            offset,
            patch: false,
        } => Ok(*offset),
        o => bad(format!("attribute operand {o}")),
    }
}

fn width(i: &Inst) -> u32 {
    if i.has("64") {
        2
    } else if i.has("96") {
        3
    } else if i.has("128") {
        4
    } else {
        1
    }
}

fn ald(c: &mut Ctx, i: &Inst) -> Res<()> {
    Ctx::mods_ok(i, &["64", "96", "128"])?;
    if !(2..=3).contains(&i.ops.len()) {
        return bad(format!("ALD form {i}"));
    }
    let d = Ctx::dst_reg(&i.ops[0])?;
    let off = attr_operand(&i.ops[1])?;
    for k in 0..width(i) {
        let s = c.input_slot(off + 4 * k)?;
        if let Slot::Float(_, Some(loc)) = s {
            c.iface.inputs.entry(loc).or_insert(None);
        }
        let u = match s {
            Slot::Float(p, Some(loc)) if loc < 32 && c.vertex_pulls() => {
                c.vertex_pull_word(p, loc, ((off + 4 * k) % 16) / 4)
            }
            Slot::Float(p, Some(loc)) if c.stage == Stage::Vertex => {
                let f = c.f32t();
                let v = c.m.emit(op::LOAD, f, &[p]);
                c.vertex_input_bits(v, loc)
            }
            _ => c.load_slot(&s),
        };
        c.store_reg(tuple_reg(d, k)?, u);
    }
    Ok(())
}

fn ast(c: &mut Ctx, i: &Inst) -> Res<()> {
    Ctx::mods_ok(i, &["64", "96", "128"])?;
    if !(2..=3).contains(&i.ops.len()) {
        return bad(format!("AST form {i}"));
    }
    let off = attr_operand(&i.ops[0])?;
    let s = Ctx::dst_reg(&i.ops[1])?;
    for k in 0..width(i) {
        let slot = c.output_slot(off + 4 * k)?;
        let u = c.load_reg(tuple_reg(s, k)?);
        c.store_slot(&slot, u);
        c.xfb_store(off + 4 * k, u);
        c.stash_store(off + 4 * k, u);
        c.poscap_store(off + 4 * k, u);
    }
    Ok(())
}

/// IPA of `a[index + offset]`: every generic component the SPH input map
/// names is interpolated with its own input's mode, at the center or (with
/// `.CENTROID`) the centroid as a direct IPA of it is, times FragCoord.w when
/// perspective, and the one the address picks is selected (zero for any
/// other address).
fn ipa_indexed(c: &mut Ctx, i: &Inst, ix: &Operand, offset: u32) -> Res<u32> {
    let index = match ix {
        Operand::Reg(n, m) if !m.neg && !m.abs => c.load_reg(*n),
        Operand::UReg(n, m) if !m.neg && !m.abs => c.load_ureg(*n),
        o => return bad(format!("attribute index {o}")),
    };
    let centroid = i.has("CENTROID");
    let u = c.u32t();
    let o = c.m.c_u32(offset);
    let addr = c.m.emit(op::I_ADD, u, &[index, o]);
    let f = c.f32t();
    let b = c.boolt();
    let mut acc = c.m.c_u32(0);
    let mut w = None;
    for loc in 0..32 {
        if (0..4).all(|comp| c.imap(loc, comp) == 0) {
            continue;
        }
        let mode = c.location_interp(loc, i.has("CONSTANT"))?;
        let var = c.input_var(loc);
        let (center, at_centroid) = c.io.sites.get(&loc).copied().unwrap_or_default();
        if centroid {
            c.io.centroid.insert(loc, at_centroid && !center);
        }
        for comp in 0..4 {
            if c.imap(loc, comp) == 0 {
                continue;
            }
            let p = c.component_ptr(var, INPUT, comp);
            let mut v = if centroid && center && mode != Interp::Flat {
                c.cap(CAP_INTERPOLATION_FUNCTION);
                c.ext(f, glsl::INTERPOLATE_AT_CENTROID, &[p])
            } else {
                c.m.emit(op::LOAD, f, &[p])
            };
            if mode == Interp::Perspective {
                let wv = *w.get_or_insert_with(|| {
                    let fc = c.vec_builtin(B_FRAG_COORD, INPUT, 4);
                    let wp = c.component_ptr(fc, INPUT, 3);
                    c.m.emit(op::LOAD, f, &[wp])
                });
                v = c.m.emit(op::F_MUL, f, &[v, wv]);
            }
            let bits = c.as_bits(v);
            let k = c.m.c_u32(0x80 + 16 * loc + 4 * comp);
            let hit = c.m.emit(op::I_EQUAL, b, &[addr, k]);
            acc = c.m.emit(op::SELECT, u, &[hit, bits, acc]);
        }
    }
    Ok(acc)
}

/// KILL demotes the invocation to a helper and execution goes on, as the
/// hardware does (NAK lowers both demote and terminate to it): the quad
/// keeps its derivatives and the outputs and stores of the killed
/// invocation are dropped.
fn kill(c: &mut Ctx, i: &Inst) -> Res<()> {
    if c.stage != Stage::Fragment {
        return bad("KILL outside a fragment shader");
    }
    let mut cond: Option<u32> = None;
    for o in &i.ops {
        let Operand::Pred(n, not) = o else {
            return bad(format!("KILL operand {o}"));
        };
        if *n == 7 && !*not {
            continue;
        }
        let v = c.pred_operand(o)?;
        cond = Some(match cond {
            None => v,
            Some(a) => {
                let b = c.boolt();
                c.m.emit(op::LOGICAL_AND, b, &[a, v])
            }
        });
    }
    c.cap(CAP_DEMOTE);
    c.exts.insert("SPV_EXT_demote_to_helper_invocation");
    c.iface.kills = true;
    let Some(cv) = cond else {
        c.m.emit_void(OP_DEMOTE, &[]);
        return Ok(());
    };
    let then = c.m.id();
    let merge = c.m.id();
    c.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
    c.m.emit_void(op::BRANCH_CONDITIONAL, &[cv, then, merge]);
    c.m.emit_void(op::LABEL, &[then]);
    c.m.emit_void(OP_DEMOTE, &[]);
    c.m.emit_void(op::BRANCH, &[merge]);
    c.m.emit_void(op::LABEL, &[merge]);
    Ok(())
}

fn ipa(c: &mut Ctx, i: &Inst) -> Res<()> {
    if c.stage != Stage::Fragment {
        return bad("IPA outside a fragment shader");
    }
    Ctx::mods_ok(i, &["PASS", "CONSTANT", "CENTROID"])?;
    if i.ops.len() != 2 {
        return bad(format!("IPA form {i}"));
    }
    let d = Ctx::dst_reg(&i.ops[0])?;
    if let Operand::Attr {
        index: Some(ix),
        offset,
        patch: false,
    } = &i.ops[1]
    {
        let v = ipa_indexed(c, i, ix, *offset)?;
        c.store_reg(d, v);
        return Ok(());
    }
    let off = attr_operand(&i.ops[1])?;
    let constant = i.has("CONSTANT");
    let centroid = i.has("CENTROID");
    let s = c.input_slot(off)?;
    let Slot::Float(p, Some(loc)) = s else {
        let u = c.load_slot(&s);
        c.store_reg(d, u);
        return Ok(());
    };
    let mode = c.location_interp(loc, constant)?;
    let f = c.f32t();
    let (center, at_centroid) = c.io.sites.get(&loc).copied().unwrap_or_default();
    let mut v = if centroid && center && mode != Interp::Flat {
        c.cap(CAP_INTERPOLATION_FUNCTION);
        c.ext(f, glsl::INTERPOLATE_AT_CENTROID, &[p])
    } else {
        c.m.emit(op::LOAD, f, &[p])
    };
    c.io.centroid.insert(loc, at_centroid && !center);
    if mode == Interp::Perspective {
        let fc = c.vec_builtin(B_FRAG_COORD, INPUT, 4);
        let wp = c.component_ptr(fc, INPUT, 3);
        let w = c.m.emit(op::LOAD, f, &[wp]);
        v = c.m.emit(op::F_MUL, f, &[v, w]);
    }
    let u = c.as_bits(v);
    c.store_reg(d, u);
    Ok(())
}
