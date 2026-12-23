//! Textures and surfaces: TEX, TLD, TLD4, TMML, TXD, TXQ, SULD, SUST,
//! SUATOM and SURED.
//!
//! # Handles and descriptors
//!
//! An NVN texture handle is a 32-bit word: the texture id (an index into the
//! texture pool) in bits 0..20 and the sampler id (an index into the sampler
//! pool) in bits 20..32. The bound forms read it from a constant bank
//! (`TEX ..., 0x3, 0x4` reads `c[3]` byte `0x10`), the `.B` forms from a
//! register. Both pools are runtime descriptor arrays in descriptor set
//! [`TEXTURE_SET`](super::TEXTURE_SET), indexed by those ids:
//!
//! * binding [`SAMPLER_BINDING`]: the sampler pool (`OpTypeSampler`);
//! * [`texture_binding`]: one sampled-image array per numeric [`Kind`] and
//!   [`Dim`], all indexed by texture id;
//! * [`image_binding`]: one storage-image array per [`ImageKind`] and
//!   [`ImageDim`], indexed by texture id.
//!
//! The runtime mirrors every texture of the guest's pool into each array
//! whose view type it can take (a 2D texture as a 2D and a 2D array view,
//! a six-layer 2D array also as a cube) with a view format of the array's
//! numeric kind from the texture format's compatibility class, so that any
//! array an instruction names holds a valid descriptor. The instruction's
//! dimension field picks the array; TXQ has none and uses the dimension of
//! the other instructions on the same bound handle.
//! Indices from a register are decorated `NonUniform`.
//!
//! Storage images are decorated Coherent in a program whose global
//! accesses must be coherent (see `mem::order`), so that the surface
//! accesses a fence or barrier orders are visible to other invocations.
//! A strong surface access (`.STRONG.GPU`, a Maxwell `.CG` or `.WT`) makes
//! them Coherent too, and an MMIO one (a Maxwell `.CI`) also Volatile, so
//! every such access reads or writes the memory other invocations see.
//!
//! Binary (`.D`) surface accesses read and write unsigned texels of the
//! access size (8 to 128 bits; `.BA` byte x coordinates are divided by it),
//! so the runtime gives those arrays views of a size-compatible unsigned
//! format; atomics use 32-bit `R32ui` views.
//!
//! The numeric kind of a bound handle's texture is chosen by the runtime:
//! a TEX, TLD, TLD4 or TXD of a bound handle takes the array of the kind
//! its specialization constant gives ([`TEXTURE_FETCH_KIND_SPEC`] onwards;
//! 0 float, 1 signed, 2 unsigned), so integer textures read their integer
//! bits, or with [`KIND_AT_RUN_TIME`] (the default) the kind the runtime's
//! table beside the pool gives ([`TEXTURE_DIMS_BINDING`], bits 8 and up of
//! the texture's word), so one library serves every kind of texture bound
//! to it while the one of the exact kinds compiles. Each bound handle that a
//! SULD.P or SUST.P reads gets a specialization constant
//! ([`TEXTURE_KIND_SPEC`] onwards, listed in `Interface::texture_kinds`)
//! with the image's kind instead. Depth compares, TMML, TXQ and handles from
//! a register always use the float arrays.
//!
//! # Sources
//!
//! As Mesa NAK packs them for SM70 (and checked on an RTX 3090): Ra holds
//! [array index or min LOD] and the coordinates, Rb holds [handle], [LOD or
//! bias], [offsets], [depth reference], [sample]; TXD has [handle],
//! coordinates and [array index | offsets << 16] in Ra and the gradients in
//! Rb. With `.SCR` the list (at most four words) is split 1: Ra; 2: Ra, Rb;
//! 3: Ra, Ra+1, Rb; 4: Ra, Ra+1, Rb, Rb+1. The array index is an integer in
//! bits 0..16, a min LOD a u4.8 in bits 16..32. Results: the components the
//! mask selects, in order, to Rd, Rd+1, Rd2, Rd2+1, or with `.F16` as half
//! pairs to Rd and Rd2.
//!
//! # Limits
//!
//! Vulkan allows a non-constant texel offset only for gathers, so a TEX or
//! TXD offset must be a constant (a ConstOffset, in texels of each level
//! sampled, as on the guest): the immediate that unpredicated moves leave
//! in the register on every path to the instruction (see `Prep::known`);
//! other offsets are rejected. Implicit LODs, biases and TMML take derivatives
//! across quads of lanes in fragment and compute programs (see
//! [`Ctx::quad_derivatives`]); in vertex programs an implicit LOD is LOD 0
//! and a bias the LOD (see `Ctx::quad_or_base`), and TMML is rejected. TXQ
//! takes the dimension its bound handle is sampled with elsewhere in the
//! program; without one, the runtime gives the bound texture's dimension in
//! a specialization constant ([`TEXTURE_DIM_SPEC`] onwards, listed in
//! `Interface::texture_dims`). TXQ of a handle from a register reads the
//! dimension of the texture its id names from a table the runtime keeps
//! beside the pool ([`TEXTURE_DIMS_BINDING`]), as the guest's TXQ reads it
//! from the texture header. TMML names only the base dimension (2D for a 2D array, as
//! NVIDIA's compiler emits it), so its handle's array view is used when the
//! sampling instructions name the array dimension. Buffer textures, TLD.CL, TXD.LC, TXQ sample positions,
//! uniform register handles with an offset, SUQUERY other than the
//! compression status and wrapping INC and DEC are not
//! translated; sparse fault predicates read as resident. Host images are
//! never compressed, so SUQUERY `COMP_STATUS` reads 0, what the hardware
//! returns for an uncompressed surface.

pub mod affine;
mod linear;

use super::mem::tuple_reg;
use super::uniform;
use super::{Code, Ctx, Res, TEXTURE_SET, UNIFORM, bad, cfg};
use crate::fields::Handle;
use crate::program::Stage;
use crate::spirv::{glsl, op};
use crate::{Fields, Inst, Operand};
use std::collections::BTreeMap;

const UNIFORM_CONSTANT: u32 = 0;
const STORAGE_BUFFER: u32 = 12;
const PRIVATE: u32 = 6;
const OP_ARRAY_LENGTH: u16 = 68;
const IMAGE_CLASS: u32 = 11;
const NON_UNIFORM: u32 = 5300;
const COHERENT: u32 = 23;
const VOLATILE: u32 = 21;
const CAP_COMPUTE_DERIVATIVE_GROUP_LINEAR: u32 = 5350;

/// Binding of the sampler pool in set [`TEXTURE_SET`](super::TEXTURE_SET).
pub const SAMPLER_BINDING: u32 = 0;

/// Binding of the texture dimension table in set
/// [`TEXTURE_SET`](super::TEXTURE_SET): a storage buffer of one 32-bit
/// word per texture id of the pool: in bits 0..8 the [`Dim`] of that
/// texture (the dimension its header gives; a six-layer 2D array the
/// runtime also views as a cube stays a 2D array), which TXQ of a handle
/// from a register reads, and in bits 8 and up its [`Kind`], which fetches
/// of bound handles select their array with.
pub const TEXTURE_DIMS_BINDING: u32 = 31;

/// First specialization constant id of the per-handle numeric kinds of
/// formatted surface accesses.
pub const TEXTURE_KIND_SPEC: u32 = 0x100;

/// First specialization constant id of the per-handle storage image
/// formats of formatted float stores (listed in
/// `Interface::surface_formats`; a VkFormat, 0 for none). For R8G8B8A8
/// UNORM (37), R8G8B8A8 SNORM (38) and A2B10G10R10 UNORM (64) the
/// translation quantizes each color channel as the SM86 surface unit does,
/// measured exhaustively on an RTX 3090: NaN to 0, clamp to [0, 1] or
/// [-1, 1], magnitude cut toward zero to 2^-12, 2^-11 or 2^-14, times the
/// code range, rounded half toward zero. It then stores code / range, which
/// a host's own conversion (round to nearest) keeps as that code. The
/// 2-bit alpha of A2B10G10R10 is left to the host.
pub const SURFACE_FORMAT_SPEC: u32 = 0x600;

/// First specialization constant id of the per-handle numeric kinds of
/// fetches (listed in `Interface::texture_fetch_kinds`): the kind, or
/// [`KIND_AT_RUN_TIME`] (the default) for the kind the runtime's table
/// gives when the program runs.
pub const TEXTURE_FETCH_KIND_SPEC: u32 = 0x500;

/// The value of a [`TEXTURE_FETCH_KIND_SPEC`] constant that has the
/// program read the kind from the runtime's table: one library serves
/// every kind, at the cost of a branch per fetch.
pub const KIND_AT_RUN_TIME: u32 = 3;

/// First specialization constant id of the per-handle dimensions (a [`Dim`]
/// value) of textures that TXQ queries and no instruction samples with one
/// dimension.
pub const TEXTURE_DIM_SPEC: u32 = 0x300;

/// How a texture's texels read: the sampled type of its array.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    Float = 0,
    Sint = 1,
    Uint = 2,
}

/// The view type of a sampled-image array.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Dim {
    D1 = 0,
    D2 = 1,
    D3 = 2,
    Cube = 3,
    Array1 = 4,
    Array2 = 5,
    ArrayCube = 6,
    Ms2 = 7,
    ArrayMs2 = 8,
    Buffer = 9,
}

/// Binding of the sampled-image array of `kind` and `dim`.
pub fn texture_binding(kind: Kind, dim: Dim) -> u32 {
    1 + 10 * kind as u32 + dim as u32
}

/// How a storage image's texels read: formatted (P) accesses by numeric
/// kind, binary (D) accesses as unsigned texels of the access size, and
/// 32-bit atomics on an `R32ui` image.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ImageKind {
    Float = 0,
    Sint = 1,
    Uint = 2,
    Raw8 = 3,
    Raw16 = 4,
    Raw32 = 5,
    Raw64 = 6,
    Raw128 = 7,
    Atomic32 = 8,
}

/// The view type of a storage-image array, in the instructions' order.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ImageDim {
    D1 = 0,
    Buffer = 1,
    Array1 = 2,
    D2 = 3,
    Array2 = 4,
    D3 = 5,
}

/// Binding of the storage-image array of `kind` and `dim`.
pub fn image_binding(kind: ImageKind, dim: ImageDim) -> u32 {
    32 + 8 * kind as u32 + dim as u32
}

impl Dim {
    fn spv(self) -> u32 {
        match self {
            Dim::D1 | Dim::Array1 => 0,
            Dim::D2 | Dim::Array2 | Dim::Ms2 | Dim::ArrayMs2 => 1,
            Dim::D3 => 2,
            Dim::Cube | Dim::ArrayCube => 3,
            Dim::Buffer => 5,
        }
    }
    fn arrayed(self) -> bool {
        matches!(
            self,
            Dim::Array1 | Dim::Array2 | Dim::ArrayCube | Dim::ArrayMs2
        )
    }
    fn ms(self) -> bool {
        matches!(self, Dim::Ms2 | Dim::ArrayMs2)
    }
    fn cube(self) -> bool {
        matches!(self, Dim::Cube | Dim::ArrayCube)
    }
    /// The arrayed dimension of the same base (itself when arrayed or 3D).
    fn array_of(self) -> Dim {
        match self {
            Dim::D1 => Dim::Array1,
            Dim::D2 => Dim::Array2,
            Dim::Cube => Dim::ArrayCube,
            Dim::Ms2 => Dim::ArrayMs2,
            d => d,
        }
    }
    /// Coordinates besides the array index.
    fn coords(self) -> usize {
        match self {
            Dim::D1 | Dim::Array1 | Dim::Buffer => 1,
            Dim::D2 | Dim::Array2 | Dim::Ms2 | Dim::ArrayMs2 => 2,
            Dim::D3 | Dim::Cube | Dim::ArrayCube => 3,
        }
    }
    /// Components of a texel offset.
    fn offsets(self) -> usize {
        if self.cube() { 0 } else { self.coords() }
    }
    /// Components of the size query result.
    fn size_len(self) -> usize {
        match self {
            Dim::D1 | Dim::Buffer => 1,
            Dim::D2 | Dim::Cube | Dim::Ms2 | Dim::Array1 => 2,
            Dim::D3 | Dim::Array2 | Dim::ArrayCube | Dim::ArrayMs2 => 3,
        }
    }
}

const TEX_DIMS: [Option<Dim>; 8] = [
    Some(Dim::D1),
    Some(Dim::D2),
    Some(Dim::D3),
    Some(Dim::Cube),
    Some(Dim::Array1),
    Some(Dim::Array2),
    None,
    Some(Dim::ArrayCube),
];

/// Facts about the whole program that single instructions need: the
/// dimension each bound handle is sampled with (for TXQ) and the
/// immediates that moves leave in registers on every path (texel offsets).
#[derive(Default)]
pub(crate) struct Prep {
    /// `None` when instructions name the handle with different dimensions.
    dims: BTreeMap<(u32, u32), Option<Dim>>,
    /// The dimensions TMML names the handle with. NVIDIA's compiler gives
    /// TMML the dimension without the array (a 2D array texture's LOD
    /// query is `TMML 2D`), so these only say the base dimension.
    tmml_dims: BTreeMap<(u32, u32), Option<Dim>>,
    starts: Vec<bool>,
    imm: Vec<Option<(u8, u32)>>,
    vars: BTreeMap<u32, u32>,
    dim_specs: BTreeMap<(u32, u32), u32>,
    /// The private variable that holds the numeric kind of each bound
    /// handle's texture, filled once at the program's entry
    /// ([`Ctx::kind_prologue`]).
    kinds: BTreeMap<(u32, u32), u32>,
    /// Instructions that may run just before each instruction; `None` when
    /// the program has control flow this does not follow (indirect
    /// branches, calls, BREAK).
    preds: Option<Vec<Vec<usize>>>,
    /// The registers each instruction writes or may write.
    writes: Vec<Vec<u8>>,
    /// The uniform registers each instruction writes or may write.
    uwrites: Vec<Vec<u8>>,
    /// The constant bank load of each instruction that is one (see
    /// [`CbufLoad`]).
    loads: Vec<Option<CbufLoad>>,
    /// The predicates each instruction writes or may write.
    pwrites: Vec<Vec<u8>>,
    /// The uniform predicates each instruction writes or may write.
    upwrites: Vec<Vec<u8>>,
    /// The uniform address arithmetic of each instruction (see [`UAdd`]).
    uadds: Vec<Option<UAdd>>,
    /// `0, 1, 2, ...`: each instruction's index, for [`Prep::preds_of`].
    prev: Vec<usize>,
    /// The address word each instruction makes from a c[0] word, if any
    /// (see [`BaseWord`]).
    base_words: Vec<Option<BaseWord>>,
    /// The register and uniform register of each unguarded `MOV Rd, URs`
    /// (see [`Prep::mov_ubase`]).
    umovs: Vec<Option<(u8, u8)>>,
    /// The uniform register and constant of each unguarded `UMOV URd, imm`.
    uimms: Vec<Option<(u8, i64)>>,
    /// The program's instructions, for [`Prep::handle_loads`].
    insts: Vec<Inst>,
    /// The destination and source of each unguarded `UMOV URd, URs` (see
    /// [`Prep::ubase`]).
    ucopies: Vec<Option<(u8, u8)>>,
    /// Each instruction's guard predicate and whether it is negated, when
    /// it has one other than `PT` (see [`Prep::pair_base`]).
    guards: Vec<Option<(u8, bool)>>,
    /// The uniform multiply-add of each instruction that is one of the
    /// forms [`Prep::bank_sum`] follows (see [`UMad`]).
    umads: Vec<Option<UMad>>,
    /// The destination and source of each unguarded `MOV Rd, Rs` (see
    /// [`Prep::bank_sum`]).
    rmovs: Vec<Option<(u8, u8)>>,
}

/// The uniform integer arithmetic a 64-bit sum of two constant bank
/// doublewords is made with: `Wide` is `UIMAD.WIDE.U32 dst, m, b, a`
/// (the pair `dst`, `dst + 1` gets `m * b` plus the pair `a`, `a + 1`),
/// `Mul` is `UIMAD dst, m, b, URZ` and `Add` is `UIADD3 dst, x, y, URZ`
/// with no carry out.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum UMad {
    Wide { dst: u8, m: u8, b: u8, a: u8 },
    Mul { dst: u8, m: u8, b: u8 },
    Add { dst: u8, x: u8, y: u8 },
}

/// The [`UMad`] instruction `i` is, if it is one, unguarded.
fn umad(i: &Inst) -> Option<UMad> {
    if i.guard.is_some() {
        return None;
    }
    let ops: Vec<&Operand> = i
        .ops
        .iter()
        .filter(|o| !matches!(o, Operand::UPred(7, false)))
        .collect();
    let dst = |o: &Operand| match o {
        Operand::UReg(d, _) if *d != 63 => Some(*d),
        _ => None,
    };
    let urz = |o: &Operand| matches!(o, Operand::UReg(63, _));
    match (i.mnemonic, i.mods.as_slice(), ops.as_slice()) {
        ("UIMAD", ["WIDE", "U32"], [d, m, b, a]) => Some(UMad::Wide {
            dst: dst(d)?,
            m: plain_ureg(m)?,
            b: plain_ureg(b)?,
            a: plain_ureg(a)?,
        }),
        ("UIMAD", [], [d, m, b, z]) if urz(z) => Some(UMad::Mul {
            dst: dst(d)?,
            m: plain_ureg(m)?,
            b: plain_ureg(b)?,
        }),
        ("UIADD3", [], [d, x, y, z]) if urz(z) => Some(UMad::Add {
            dst: dst(d)?,
            x: plain_ureg(x)?,
            y: plain_ureg(y)?,
        }),
        _ => None,
    }
}

/// A 64-bit address that is the sum of two constant bank doublewords,
/// the same for every thread: the base at c\[0\] byte `c0` plus the
/// doubleword of bank `bank` at byte `offset` (see [`Prep::bank_sum`]).
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Debug)]
pub struct BankSum {
    pub c0: u32,
    pub bank: u32,
    pub offset: u32,
}

/// One word of a 64-bit address made from a c[0] base: `Lo` is a 32-bit
/// value plus the c[0] word at `offset`, its carry out in predicate
/// `carry` (`LEA` without `.HI`, or `IADD3` with a carry out and no
/// negated source); `Hi` is the c[0] word at `offset` plus that carry
/// and the high words of a 64-bit offset (`IADD3.X dst, x, c[0][offset],
/// y, carry, !PT`, `IMAD.X dst, RZ, RZ, c[0][offset], carry` or
/// `LEA.HI.X dst, lo, c[0][offset], hi, s, carry`). The access is then
/// reached at the low word of its address less the base's: exact for an
/// offset below 4 GiB, which is every offset into one memory pool.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum BaseWord {
    Lo {
        dst: u8,
        carry: u8,
        offset: u32,
    },
    Hi {
        dst: u8,
        carry: u8,
        offset: u32,
    },
    /// Both words at once: `IMAD.WIDE dst, a, b, c[0][offset]` (or
    /// `.U32`), a 64-bit product plus the base.
    Wide {
        dst: u8,
        offset: u32,
    },
}

/// A uniform register pair plus a constant: `Lo` adds `add` to `src`
/// into `dst` with its carry out in `carry` (`UIADD3 dst, UPcarry, src,
/// add, URZ`), `Hi` adds that carry to `src` into `dst`
/// (`UIADD3.X dst, URZ, src, URZ, UPcarry, !UPT`). `UIADD3` adds its
/// 32-bit operands modulo 2^32 and sets the carry from their unsigned
/// sum, so with the carry into the high word the pair gains the
/// immediate as an unsigned 32-bit value: `add` is the immediate's word
/// zero-extended (`-0x10`, the word 0xfffffff0, adds 0xfffffff0).
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
enum UAdd {
    Lo {
        dst: u8,
        src: u8,
        carry: u8,
        add: i64,
    },
    Hi {
        dst: u8,
        src: u8,
        carry: u8,
    },
    /// As `Lo` with a uniform register for the constant: `UIADD3 dst,
    /// UPcarry, a, b, URZ`, one of `a` and `b` the pair's low word and the
    /// other a `UMOV` constant or any other 32-bit uniform value (see
    /// [`Prep::ubase`]).
    LoReg {
        dst: u8,
        a: u8,
        b: u8,
        carry: u8,
    },
    /// As `Lo` with a shifted 32-bit uniform value for the constant:
    /// `ULEA dst, UPcarry, x, src, s` (`(x << s) + src`, its carry out in
    /// `carry`).
    LoLea {
        dst: u8,
        src: u8,
        carry: u8,
    },
}

/// The destination and source of an unguarded `UMOV URd, URs`.
fn ucopy(i: &Inst) -> Option<(u8, u8)> {
    if i.guard.is_some() || i.mnemonic != "UMOV" || !i.mods.is_empty() {
        return None;
    }
    match i.ops.as_slice() {
        [Operand::UReg(d, _), s] if *d != 63 => Some((*d, plain_ureg(s)?)),
        _ => None,
    }
}

/// The destination and constant of an unguarded `UMOV URd, imm`: the
/// 32-bit word the register then holds, zero-extended.
fn uimm(i: &Inst) -> Option<(u8, i64)> {
    if i.guard.is_some() || i.mnemonic != "UMOV" || !i.mods.is_empty() {
        return None;
    }
    match i.ops.as_slice() {
        [Operand::UReg(d, _), v] if *d != 63 => Some((*d, i64::from(imm_of(v)?))),
        _ => None,
    }
}

fn plain_ureg(o: &Operand) -> Option<u8> {
    match o {
        Operand::UReg(n, m) if *n != 63 && !m.neg && !m.not && !m.abs => Some(*n),
        _ => None,
    }
}

fn uadd(i: &Inst) -> Option<UAdd> {
    if i.guard.is_some() || i.mnemonic != "UIADD3" {
        return None;
    }
    match (i.mods.as_slice(), i.ops.as_slice()) {
        (
            [],
            [
                Operand::UReg(d, _),
                Operand::UPred(p, false),
                a,
                k,
                Operand::UReg(63, _),
            ],
        ) if *p != 7 => {
            let add = match k {
                Operand::Hex(_) | Operand::Int(_) => i64::from(imm_of(k)?),
                Operand::UReg(..) => {
                    return Some(UAdd::LoReg {
                        dst: *d,
                        a: plain_ureg(a)?,
                        b: plain_ureg(k)?,
                        carry: *p,
                    });
                }
                _ => return None,
            };
            Some(UAdd::Lo {
                dst: *d,
                src: plain_ureg(a)?,
                carry: *p,
                add,
            })
        }
        (
            ["X"],
            [
                Operand::UReg(d, _),
                Operand::UReg(63, _),
                a,
                Operand::UReg(63, _),
                Operand::UPred(p, false),
                Operand::UPred(7, true),
            ],
        ) if *p != 7 => Some(UAdd::Hi {
            dst: *d,
            src: plain_ureg(a)?,
            carry: *p,
        }),
        _ => None,
    }
}

/// The [`UAdd::LoLea`] `i` is: an unguarded `ULEA dst, UPcarry, x, src,
/// s` with a constant shift below 32.
fn ulea(i: &Inst) -> Option<UAdd> {
    if i.guard.is_some() || i.mnemonic != "ULEA" || !i.mods.is_empty() {
        return None;
    }
    match i.ops.as_slice() {
        [Operand::UReg(d, _), Operand::UPred(p, false), x, src, s]
            if *d != 63 && *p != 7 && imm_of(s).is_some_and(|s| s < 32) =>
        {
            plain_ureg(x)?;
            Some(UAdd::LoLea {
                dst: *d,
                src: plain_ureg(src)?,
                carry: *p,
            })
        }
        _ => None,
    }
}

/// The c[0] byte offset operand `o` names, when it is a plain word of
/// bank 0 with no index and no modifiers.
fn c0_word(o: &Operand) -> Option<u32> {
    match o {
        Operand::CBuf {
            bank: crate::inst::CBank::Imm(0),
            index: None,
            offset,
            mods,
            ..
        } if !mods.neg && !mods.abs && !mods.not && offset % 4 == 0 => u32::try_from(*offset).ok(),
        _ => None,
    }
}

fn plain_reg(o: &Operand) -> bool {
    match o {
        Operand::Reg(_, m) => !m.neg && !m.not && !m.abs && m.swz == crate::inst::Swz::None,
        _ => false,
    }
}

/// The destination register and source uniform register of an unguarded
/// `MOV Rd, URs` (with the full lane mask where it is written).
fn umov(i: &Inst) -> Option<(u8, u8)> {
    if i.guard.is_some() || i.mnemonic != "MOV" || !i.mods.is_empty() {
        return None;
    }
    match i.ops.as_slice() {
        [Operand::Reg(d, _), s] | [Operand::Reg(d, _), s, Operand::Hex(0xf)] if *d != 255 => {
            Some((*d, plain_ureg(s)?))
        }
        _ => None,
    }
}

/// The destination and source register of an unguarded `MOV Rd, Rs`
/// (with the full lane mask where it is written).
fn rmov(i: &Inst) -> Option<(u8, u8)> {
    if i.guard.is_some() || i.mnemonic != "MOV" || !i.mods.is_empty() {
        return None;
    }
    match i.ops.as_slice() {
        [Operand::Reg(d, _), s] | [Operand::Reg(d, _), s, Operand::Hex(0xf)]
            if *d != 255 && plain_reg(s) =>
        {
            match s {
                Operand::Reg(r, _) if *r != 255 => Some((*d, *r)),
                _ => None,
            }
        }
        _ => None,
    }
}

/// The guard predicate of `i` and whether it is negated, when it has a
/// guard other than `PT`.
fn guard_of(i: &Inst) -> Option<(u8, bool)> {
    match i.guard {
        Some(Operand::Pred(p, neg)) if p != 7 => Some((p, neg)),
        _ => None,
    }
}

/// [`BaseWord`] of `i`, also for an instruction guarded by a predicate
/// (see [`Prep::pair_base`]).
fn base_word(i: &Inst) -> Option<BaseWord> {
    if i.guard.is_some() && guard_of(i).is_none() {
        return None;
    }
    let mods: Vec<&str> = i.mods.iter().copied().filter(|m| *m != "U32").collect();
    match (i.mnemonic, mods.as_slice(), i.ops.as_slice()) {
        ("LEA", [], [Operand::Reg(d, _), Operand::Pred(p, false), a, c, s])
            if *p != 7 && plain_reg(a) && imm_of(s).is_some_and(|s| s < 32) =>
        {
            Some(BaseWord::Lo {
                dst: *d,
                carry: *p,
                offset: c0_word(c)?,
            })
        }
        ("IADD3", [], [Operand::Reg(d, _), Operand::Pred(p, false), x, y, z]) if *p != 7 => {
            let srcs = [x, y, z];
            let cs: Vec<u32> = srcs.iter().filter_map(|o| c0_word(o)).collect();
            let rest_ok = srcs.iter().all(|o| c0_word(o).is_some() || plain_reg(o));
            (cs.len() == 1 && rest_ok).then(|| BaseWord::Lo {
                dst: *d,
                carry: *p,
                offset: cs[0],
            })
        }
        (
            "IADD3",
            ["X"],
            [
                Operand::Reg(d, _),
                x,
                y,
                z,
                Operand::Pred(p, false),
                Operand::Pred(7, true),
            ],
        ) if *p != 7 => {
            let srcs = [x, y, z];
            let cs: Vec<u32> = srcs.iter().filter_map(|o| c0_word(o)).collect();
            let rest_ok = srcs.iter().all(|o| c0_word(o).is_some() || plain_reg(o));
            (cs.len() == 1 && rest_ok).then(|| BaseWord::Hi {
                dst: *d,
                carry: *p,
                offset: cs[0],
            })
        }
        ("IMAD", ["WIDE"], [Operand::Reg(d, _), a, b, c])
            if plain_reg(a) && (plain_reg(b) || imm_of(b).is_some()) =>
        {
            Some(BaseWord::Wide {
                dst: *d,
                offset: c0_word(c)?,
            })
        }
        ("LEA", ["HI", "X"], [Operand::Reg(d, _), a, c, b, s, Operand::Pred(p, false)])
            if *p != 7 && plain_reg(a) && plain_reg(b) && imm_of(s).is_some_and(|s| s < 32) =>
        {
            Some(BaseWord::Hi {
                dst: *d,
                carry: *p,
                offset: c0_word(c)?,
            })
        }
        (
            "IMAD",
            ["X"],
            [
                Operand::Reg(d, _),
                Operand::Reg(255, _),
                Operand::Reg(255, _),
                c,
                Operand::Pred(p, false),
            ],
        ) if *p != 7 => Some(BaseWord::Hi {
            dst: *d,
            carry: *p,
            offset: c0_word(c)?,
        }),
        _ => None,
    }
}

/// A whole-word constant bank load (LDC or ULDC): `words` registers from
/// `dst` (uniform ones for ULDC) get the words of bank `bank` from byte
/// `offset`, plus an index register when `indexed`.
#[derive(Clone, Copy)]
struct CbufLoad {
    uniform: bool,
    dst: u8,
    words: u8,
    bank: u32,
    offset: i64,
    indexed: bool,
    guarded: bool,
}

/// Where the handle a texture instruction reads from a register comes
/// from: the word of bank `bank` at byte `offset`, or with `indexed` any
/// word from `offset` to the end of the bank (the load adds an index
/// register whose value is not known).
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct HandleSource {
    pub bank: u32,
    pub offset: u32,
    pub indexed: bool,
}

/// The constant bank load instruction `i` is, if it is a whole-word load
/// from a fixed bank in the plain mode.
fn cbuf_load(i: &Inst) -> Option<CbufLoad> {
    if !matches!(i.mnemonic, "LDC" | "ULDC") {
        return None;
    }
    let cb = i.fields.cbuf;
    let (n, sub) = super::int::cbuf_words(i).ok()?;
    if cb.bank_ureg || sub.is_some() || (i.mnemonic == "LDC" && cb.mode != 0) {
        return None;
    }
    let (uniform, dst) = match i.ops.first()? {
        Operand::Reg(d, _) if *d != 255 => (false, *d),
        Operand::UReg(d, _) if *d != 63 => (true, *d),
        _ => return None,
    };
    Some(CbufLoad {
        uniform,
        dst,
        words: n as u8,
        bank: cb.bank,
        offset: cb.offset,
        indexed: !matches!(cb.index, crate::fields::CbufIndex::None),
        guarded: i.guard.is_some(),
    })
}

/// The instructions that may run right after each one, or `None` for
/// control flow that is not followed. A direct CALL goes on at its callee
/// and every RET at the instruction after any direct CALL: more paths than
/// run, which only makes a value known on all of them rarer.
fn successors(code: &Code) -> Option<Vec<Vec<usize>>> {
    if code.insts.iter().any(|i| i.has(super::pseudo::MX_DISPATCH)) {
        return None;
    }
    let insts = &code.insts;
    let brx = cfg::brx_cases(code);
    let n = insts.len();
    let mut s = vec![Vec::new(); n];
    let call_target = |i: &crate::Inst| match i.ops.last() {
        Some(Operand::Target(t)) if *t > 0 && *t % 16 == 0 => {
            usize::try_from(*t / 16).ok().filter(|&t| t < n)
        }
        _ => None,
    };
    let mut returns = Vec::new();
    for (k, i) in insts.iter().enumerate() {
        if i.mnemonic == "CALL" {
            call_target(i)?;
            returns.push(k + 1);
        }
    }
    for (k, i) in insts.iter().enumerate() {
        let guarded = i.guard.is_some()
            || i.ops
                .iter()
                .any(|o| matches!(o, Operand::Pred(p, not) if *p != 7 || *not));
        match i.mnemonic {
            "BRA" => {
                for o in &i.ops {
                    match o {
                        Operand::Target(t) => {
                            let t = usize::try_from(*t / 16).ok().filter(|&t| t < n)?;
                            s[k].push(t);
                        }
                        Operand::Pred(..) | Operand::UPred(..) => {}
                        _ => return None,
                    }
                }
                if guarded || !i.mods.is_empty() {
                    s[k].push(k + 1);
                }
            }
            "EXIT" | "KILL" if !guarded => {}
            // The cases the translation dispatches the BRX to.
            "BRX" | "BRXU" => s[k].extend(brx.get(&k).into_iter().flatten().copied()),
            "CALL" => {
                s[k].extend(call_target(i));
                if guarded {
                    s[k].push(k + 1);
                }
            }
            "RET" => {
                s[k].extend(returns.iter().copied());
                if guarded {
                    s[k].push(k + 1);
                }
            }
            "JMP" | "JMX" | "BPT" | "RTT" => {
                return None;
            }
            _ => s[k].push(k + 1),
        }
        s[k].retain(|&t| t < n);
    }
    Some(s)
}

fn imm_of(o: &Operand) -> Option<u32> {
    match o {
        Operand::Hex(v) => Some(*v as u32),
        Operand::Int(v) => Some(*v as u32),
        _ => None,
    }
}

impl Prep {
    pub(crate) fn new(code: &Code) -> Prep {
        let insts = &code.insts;
        let n = insts.len();
        let (mut writes, mut uwrites, mut pwrites, mut upwrites) = (
            Vec::with_capacity(n),
            Vec::with_capacity(n),
            Vec::with_capacity(n),
            Vec::with_capacity(n),
        );
        for i in insts {
            let (r, u, pr, up) = uniform::written_by_file(i);
            writes.push(r);
            uwrites.push(u);
            pwrites.push(pr);
            upwrites.push(up);
        }
        let mut p = Prep {
            writes,
            uwrites,
            pwrites,
            upwrites,
            starts: vec![false; n + 1],
            imm: vec![None; n],
            loads: insts.iter().map(cbuf_load).collect(),
            base_words: insts.iter().map(base_word).collect(),
            umovs: insts.iter().map(umov).collect(),
            uimms: insts.iter().map(uimm).collect(),
            insts: insts.clone(),
            ucopies: insts.iter().map(ucopy).collect(),
            guards: insts.iter().map(guard_of).collect(),
            umads: insts.iter().map(umad).collect(),
            rmovs: insts.iter().map(rmov).collect(),
            prev: (0..n).collect(),
            uadds: insts.iter().map(|i| uadd(i).or_else(|| ulea(i))).collect(),
            preds: successors(code).map(|s| {
                let mut p = vec![Vec::new(); n];
                for (k, ts) in s.iter().enumerate() {
                    for &t in ts {
                        p[t].push(k);
                    }
                }
                p
            }),
            ..Prep::default()
        };
        if insts.iter().any(|i| i.has(super::pseudo::MX_DISPATCH)) {
            p.starts.fill(true);
        }
        p.starts[0] = true;
        for (k, i) in insts.iter().enumerate() {
            for o in &i.ops {
                if let Operand::Target(t) = o
                    && let Ok(t) = usize::try_from(*t / 16)
                    && t < n
                {
                    p.starts[t] = true;
                }
            }
            if matches!(
                i.mnemonic,
                "BRA"
                    | "BRX"
                    | "BRXU"
                    | "JMP"
                    | "JMX"
                    | "CALL"
                    | "RET"
                    | "EXIT"
                    | "KILL"
                    | "BSYNC"
                    | "BSSY"
                    | "BREAK"
                    | "WARPSYNC"
                    | "BPT"
                    | "RTT"
            ) {
                p.starts[k + 1] = true;
            }
            if i.guard.is_none() {
                let mov = match (i.mnemonic, i.ops.as_slice()) {
                    ("MOV", [Operand::Reg(d, _), v @ Operand::Reg(255, _)]) if plain_reg(v) => {
                        Some((*d, 0))
                    }
                    ("MOV", [Operand::Reg(d, _), v]) => imm_of(v).map(|v| (*d, v)),
                    ("MOV", [Operand::Reg(d, _), v, m]) if imm_of(m) == Some(0xf) => {
                        imm_of(v).map(|v| (*d, v))
                    }
                    (
                        "IMAD",
                        [
                            Operand::Reg(d, _),
                            Operand::Reg(255, _),
                            Operand::Reg(255, _),
                            v,
                        ],
                    ) if i.has("MOV") => imm_of(v).map(|v| (*d, v)),
                    _ => None,
                };
                p.imm[k] = mov.filter(|(d, _)| *d != 255);
            }
            let tx = i.fields.tex;
            if let Handle::Bound { bank, offset } = tx.handle
                && matches!(i.mnemonic, "TEX" | "TLD4" | "TLD" | "TMML" | "TXD")
            {
                let key = (bank, offset);
                let map = if i.mnemonic == "TMML" {
                    &mut p.tmml_dims
                } else {
                    &mut p.dims
                };
                let dim = match i.mnemonic {
                    "TLD" if tx.ms => match tx.dim {
                        1 => Some(Dim::Ms2),
                        5 => Some(Dim::ArrayMs2),
                        _ => None,
                    },
                    _ => TEX_DIMS[usize::from(tx.dim)],
                };
                if let Some(d) = dim {
                    let e = map.entry(key).or_insert(Some(d));
                    if *e != Some(d) {
                        *e = None;
                    }
                }
            }
        }
        p
    }

    /// The dimension of the texture bound at `key`, from the instructions
    /// that name it: the one dimension the sampling instructions use, which
    /// TMML's base dimension (if any) must match; without sampling
    /// instructions, TMML's dimension.
    pub(crate) fn dim(&self, key: (u32, u32)) -> Option<Dim> {
        let t = self.tmml_dims.get(&key).copied();
        match self.dims.get(&key).copied() {
            Some(Some(d)) => match t {
                None => Some(d),
                Some(Some(b)) if b == d || b.array_of() == d => Some(d),
                _ => None,
            },
            Some(None) => None,
            None => t.flatten(),
        }
    }

    /// The value register `r` holds before instruction `k`: the immediate
    /// that unpredicated moves leave in it on every path that reaches `k`,
    /// with no other instruction that may write `r` between. The paths follow
    /// the program's branches; without them (see [`successors`]) only the
    /// block of `k` counts.
    fn known(&self, k: usize, r: u8) -> Option<u32> {
        let Some(preds) = &self.preds else {
            return self.known_in_block(k, r);
        };
        let names = |j: usize| self.writes[j].contains(&r);
        let mut seen = vec![false; preds.len()];
        let mut todo = vec![k];
        let mut value = None;
        while let Some(at) = todo.pop() {
            if preds[at].is_empty() {
                return None;
            }
            for &j in &preds[at] {
                if std::mem::replace(&mut seen[j], true) {
                    continue;
                }
                match self.imm[j] {
                    Some((d, v)) if d == r => {
                        if value.is_some_and(|x| x != v) {
                            return None;
                        }
                        value = Some(v);
                    }
                    _ if names(j) => return None,
                    _ => todo.push(j),
                }
            }
        }
        value
    }

    /// The constant bank words register `r` (a uniform one with
    /// `uniform`) may hold before instruction `k`: the loads that reach `k`
    /// on every path with no other write of `r` between. `None` when a path
    /// reaches the start of the program, an instruction other than such a
    /// load writes `r`, or the program has control flow this does not
    /// follow.
    fn handle_sources(&self, k: usize, r: u8, uniform: bool) -> Option<Vec<HandleSource>> {
        let preds = self.preds.as_ref()?;
        let names = |j: usize| {
            if uniform {
                self.uwrites[j].contains(&r)
            } else {
                self.writes[j].contains(&r)
            }
        };
        let mut seen = vec![false; preds.len()];
        let mut todo = vec![k];
        let mut out = Vec::new();
        while let Some(at) = todo.pop() {
            if preds[at].is_empty() {
                return None;
            }
            for &j in &preds[at] {
                if std::mem::replace(&mut seen[j], true) {
                    continue;
                }
                if !names(j) {
                    todo.push(j);
                    continue;
                }
                let l = self.loads[j]?;
                if l.uniform != uniform || r < l.dst || r - l.dst >= l.words {
                    return None;
                }
                let at = l.offset + 4 * i64::from(r - l.dst);
                let offset = u32::try_from(at).ok().filter(|o| o % 4 == 0)?;
                out.push(HandleSource {
                    bank: l.bank,
                    offset,
                    indexed: l.indexed,
                });
                if l.guarded {
                    todo.push(j);
                }
            }
        }
        out.sort();
        out.dedup();
        Some(out)
    }

    /// The instructions that may run just before instruction `at`, `None`
    /// at the program's entry. Where the program has control flow
    /// [`Prep::preds`] does not follow, only the instruction before `at`
    /// in its straight-line block, and `None` at a block's start.
    fn preds_of(&self, at: usize) -> Option<&[usize]> {
        match &self.preds {
            Some(p) => Some(p[at].as_slice()).filter(|p| !p.is_empty()),
            None => (at > 0 && !self.starts[at]).then(|| &self.prev[at - 1..at]),
        }
    }

    /// The one instruction that writes what `names` says before
    /// instruction `k` on every path that reaches `k`, when that writer is
    /// not guarded and no path comes from the program's entry without it.
    fn unique_writer(&self, k: usize, names: impl Fn(usize) -> bool) -> Option<usize> {
        let mut seen = vec![false; self.writes.len()];
        let mut todo = vec![k];
        let mut found = None;
        while let Some(at) = todo.pop() {
            let preds = self.preds_of(at)?;
            for &j in preds {
                if std::mem::replace(&mut seen[j], true) {
                    continue;
                }
                if !names(j) {
                    todo.push(j);
                    continue;
                }
                if found.is_some_and(|f| f != j) {
                    return None;
                }
                found = Some(j);
            }
        }
        found
    }

    /// The c[0] byte offset of the 64-bit base that uniform register pair
    /// `u`, `u + 1` holds before instruction `k`, and the least constant
    /// added to it: a ULDC.64 of the base's words, a `UMOV` copy of such a
    /// pair, or such a pair plus a 32-bit value with its carry (`UIADD3
    /// lo, UPp, lo', x, URZ` or `ULEA lo, UPp, x, lo', s`, and
    /// `UIADD3.X hi, URZ, hi', URZ, UPp, !UPT`). The value is a constant
    /// (an immediate or a `UMOV` one), added as its zero-extended 32-bit
    /// word as the carry makes it (see [`UAdd`]), or any other uniform
    /// register, which adds a zero-extended 32-bit value and so at least
    /// 0. The pair then holds the base plus offsets that each are
    /// below 4 GiB; the access stays in the base's pool, as an access past
    /// one such offset does, and the route reaches it at the low word of
    /// its address less the descriptor's start, exact for the pool's
    /// first 4 GiB, which the descriptor covers.
    pub(crate) fn ubase(&self, k: usize, u: u8) -> Option<(u32, i64)> {
        self.ubase_in(k, u, 8)
    }

    fn ubase_in(&self, k: usize, u: u8, depth: u32) -> Option<(u32, i64)> {
        if u >= 62 || depth == 0 {
            return None;
        }
        let jl = self.unique_writer(k, |j| self.uwrites[j].contains(&u))?;
        let jh = self.unique_writer(k, |j| self.uwrites[j].contains(&(u + 1)))?;
        if let (Some((0, lo)), Some((0, hi))) =
            (self.uniform_word(k, u), self.uniform_word(k, u + 1))
        {
            return (hi == lo + 4).then_some((lo, 0));
        }
        if let (Some((dl, s)), Some((dh, sh))) = (self.ucopies[jl], self.ucopies[jh]) {
            if dl != u || dh != u + 1 || sh != s.checked_add(1)? {
                return None;
            }
            for w in [s, s + 1] {
                let at_lo = self.unique_writer(jl, |j| self.uwrites[j].contains(&w))?;
                if self.unique_writer(jh, |j| self.uwrites[j].contains(&w)) != Some(at_lo) {
                    return None;
                }
            }
            return self.ubase_in(jl, s, depth - 1);
        }
        let UAdd::Hi {
            dst: hd,
            src: hs,
            carry: hc,
        } = self.uadds[jh]?
        else {
            return None;
        };
        let (dst, src, carry, add) = match self.uadds[jl]? {
            UAdd::Lo {
                dst,
                src,
                carry,
                add,
            } => (dst, src, carry, add),
            UAdd::LoReg { dst, a, b, carry } => {
                let src = if hs == a.wrapping_add(1) { a } else { b };
                let kreg = if src == a { b } else { a };
                let add = self
                    .unique_writer(jl, |j| self.uwrites[j].contains(&kreg))
                    .and_then(|j| self.uimms[j])
                    .filter(|&(d, _)| d == kreg)
                    .map_or(0, |(_, add)| add);
                (dst, src, carry, add)
            }
            UAdd::LoLea { dst, src, carry } => (dst, src, carry, 0),
            UAdd::Hi { .. } => return None,
        };
        let carried = self.unique_writer(jh, |j| self.upwrites[j].contains(&carry)) == Some(jl);
        if dst != u || hd != u + 1 || hs != src + 1 || hc != carry || !carried {
            return None;
        }
        let (h_src, _) = (
            self.unique_writer(jh, |j| self.uwrites[j].contains(&hs)),
            (),
        );
        if h_src != self.unique_writer(jl, |j| self.uwrites[j].contains(&hs)) {
            return None;
        }
        let (off, k0) = self.ubase_in(jl, src, depth - 1)?;
        Some((off, k0 + add))
    }

    /// The constant bank word (bank, byte offset) uniform register `r`
    /// holds before instruction `k`, when its one writer that reaches `k`
    /// is an unguarded, unindexed ULDC (see [`Prep::preds_of`]).
    pub(crate) fn uniform_word(&self, k: usize, r: u8) -> Option<(u32, u32)> {
        let j = self.unique_writer(k, |j| self.uwrites[j].contains(&r))?;
        let l = self.loads[j]?;
        if !l.uniform || l.indexed || l.guarded || r < l.dst || r - l.dst >= l.words {
            return None;
        }
        let at = l.offset + 4 * i64::from(r - l.dst);
        Some((l.bank, u32::try_from(at).ok().filter(|o| o % 4 == 0)?))
    }

    /// The c[0] byte offset of the 64-bit base that register pair `r`,
    /// `r + 1` holds before instruction `k` plus a 32-bit offset, when the
    /// only writes that reach `k` are a [`BaseWord::Lo`] of `r` from the
    /// base's low word and a [`BaseWord::Hi`] of `r + 1` from its high
    /// word with the carry of that same `Lo`, or one [`BaseWord::Wide`].
    pub(crate) fn pair_base(&self, k: usize, r: u8) -> Option<u32> {
        if r >= 254 {
            return None;
        }
        let jl = self.unique_writer(k, |j| self.writes[j].contains(&r))?;
        let jh = self.unique_writer(k, |j| self.writes[j].contains(&(r + 1)))?;
        if !self.same_guard(k, jl) || !self.same_guard(k, jh) {
            return None;
        }
        if jl == jh {
            return match self.base_words[jl] {
                Some(BaseWord::Wide { dst, offset }) if dst == r => Some(offset),
                _ => None,
            };
        }
        let Some(BaseWord::Lo { dst, carry, offset }) = self.base_words[jl] else {
            return None;
        };
        let Some(BaseWord::Hi {
            dst: hd,
            carry: hc,
            offset: ho,
        }) = self.base_words[jh]
        else {
            return None;
        };
        let carried = self.unique_writer(jh, |j| self.pwrites[j].contains(&carry)) == Some(jl);
        (dst == r && hd == r + 1 && hc == carry && ho == offset + 4 && carried).then_some(offset)
    }

    /// Whether writer `j` of an address word runs whenever instruction `k`
    /// does: `j` is unguarded, or `k` has the same guard and the writes of
    /// the guard predicate that reach `j` and `k` are the same one (so the
    /// predicate holds the same value at both).
    fn same_guard(&self, k: usize, j: usize) -> bool {
        let Some((p, neg)) = self.guards[j] else {
            return true;
        };
        if self.guards[k] != Some((p, neg)) {
            return false;
        }
        let at_k = self.unique_writer(k, |w| self.pwrites[w].contains(&p));
        at_k.is_some() && at_k == self.unique_writer(j, |w| self.pwrites[w].contains(&p))
    }

    /// [`Prep::ubase`] of the uniform pair that register pair `r`, `r + 1`
    /// copies before instruction `k`: the only writes of `r` and `r + 1`
    /// that reach `k` are `MOV r, URu` and `MOV r + 1, URu+1`, and the
    /// writes of `URu` and `URu+1` that reach both copies are the same
    /// ones, so the pair holds the uniform pair's value.
    pub(crate) fn mov_ubase(&self, k: usize, r: u8) -> Option<(u32, i64)> {
        if r >= 254 {
            return None;
        }
        let jl = self.unique_writer(k, |j| self.writes[j].contains(&r))?;
        let jh = self.unique_writer(k, |j| self.writes[j].contains(&(r + 1)))?;
        let (Some((dl, u)), Some((dh, uh))) = (self.umovs[jl], self.umovs[jh]) else {
            return None;
        };
        if dl != r || dh != r + 1 || uh != u.checked_add(1)? {
            return None;
        }
        for w in [u, u + 1] {
            let at_lo = self.unique_writer(jl, |j| self.uwrites[j].contains(&w))?;
            if self.unique_writer(jh, |j| self.uwrites[j].contains(&w)) != Some(at_lo) {
                return None;
            }
        }
        self.ubase(jl, u)
    }

    /// The [`BankSum`] the address operand of instruction `k` holds
    /// besides its constant offset: a uniform register pair, or a register
    /// pair copied (`MOV`) from two uniform registers, made by
    /// `UIMAD.WIDE.U32 lo, URm, URb, URa`, `UIMAD URt, URm', URb+1, URZ`
    /// and `UIADD3 hi, lo+1, URt, URZ` (`m` and `m'` the constant 1), with
    /// `URb`, `URb+1` loaded from a c\[0\] doubleword and `URa`, `URa+1`
    /// from one doubleword of a bank. The address is that sum exactly and
    /// no other value: every write named is the only one that reaches its
    /// reader and none is guarded.
    pub(crate) fn bank_sum(
        &self,
        k: usize,
        reg: Option<(u8, bool)>,
        ureg: Option<u8>,
        shift: u32,
    ) -> Option<BankSum> {
        match (reg, ureg) {
            (None, Some(u)) if u < 62 => self.sum_pair(k, u, k, u + 1),
            (Some((r, true)), None) if shift == 0 && r < 254 => {
                let (jl, ul) = self.copied_ureg(k, r, 4)?;
                let (jh, uh) = self.copied_ureg(k, r + 1, 4)?;
                self.sum_pair(jl, ul, jh, uh)
            }
            _ => None,
        }
    }

    /// The `MOV Rd, URu` whose value register `r` holds before instruction
    /// `k`, directly or through up to `depth` plain register copies, and
    /// `u`: every write named is the only one that reaches its reader.
    fn copied_ureg(&self, k: usize, r: u8, depth: u32) -> Option<(usize, u8)> {
        let j = self.unique_writer(k, |j| self.writes[j].contains(&r))?;
        match (self.umovs[j], self.rmovs[j]) {
            (Some((d, u)), _) if d == r => Some((j, u)),
            (_, Some((d, s))) if d == r && depth > 0 => self.copied_ureg(j, s, depth - 1),
            _ => None,
        }
    }

    /// [`Prep::bank_sum`] of the low word in uniform register `lo` as
    /// instruction `kl` reads it and the high word in `hi` as `kh` does.
    fn sum_pair(&self, kl: usize, lo: u8, kh: usize, hi: u8) -> Option<BankSum> {
        // A UIMAD.WIDE writes its pair only, whatever the decoder's
        // write sets allow for it.
        let w = |j: usize, r: u8| match self.umads[j] {
            Some(UMad::Wide { dst, .. }) => r == dst || r == dst + 1,
            _ => self.uwrites[j].contains(&r),
        };
        let word = |at: usize, r: u8| {
            let j = self.unique_writer(at, |j| w(j, r))?;
            let l = self.loads[j]?;
            if !l.uniform || l.indexed || l.guarded || r < l.dst || r - l.dst >= l.words {
                return None;
            }
            let at = l.offset + 4 * i64::from(r - l.dst);
            Some((l.bank, u32::try_from(at).ok().filter(|o| o % 4 == 0)?))
        };
        let one = |at: usize, m: u8| {
            let j = self.unique_writer(at, |j| w(j, m))?;
            (self.uimms[j]? == (m, 1)).then_some(())
        };
        let jw = self.unique_writer(kl, |j| w(j, lo))?;
        let UMad::Wide { dst, m, b, a } = self.umads[jw]? else {
            return None;
        };
        if dst != lo || lo >= 62 || b >= 62 || a >= 62 {
            return None;
        }
        one(jw, m)?;
        let (Some((0, c0)), Some((0, c0h))) = (word(jw, b), word(jw, b + 1)) else {
            return None;
        };
        let ((bank, offset), (bank_h, offset_h)) = (word(jw, a)?, word(jw, a + 1)?);
        if c0h != c0 + 4
            || bank_h != bank
            || offset_h != offset + 4
            || !c0.is_multiple_of(8)
            || !offset.is_multiple_of(8)
            || c0 > 0xfff8
            || bank > 0xff
        {
            return None;
        }
        let ja = self.unique_writer(kh, |j| w(j, hi))?;
        let UMad::Add { dst: hd, x, y } = self.umads[ja]? else {
            return None;
        };
        let t = if x == lo + 1 {
            y
        } else if y == lo + 1 {
            x
        } else {
            return None;
        };
        if hd != hi || t == lo + 1 || self.unique_writer(ja, |j| w(j, lo + 1)) != Some(jw) {
            return None;
        }
        let jt = self.unique_writer(ja, |j| w(j, t))?;
        let UMad::Mul {
            dst: td,
            m: m2,
            b: b2,
        } = self.umads[jt]?
        else {
            return None;
        };
        if td != t {
            return None;
        }
        one(jt, m2)?;
        if word(jt, b2) != Some((0, c0 + 4)) {
            return None;
        }
        Some(BankSum { c0, bank, offset })
    }

    /// [`Prep::known`] within the block of `k` only.
    fn known_in_block(&self, k: usize, r: u8) -> Option<u32> {
        let mut j = k;
        loop {
            if j == 0 || self.starts.get(j).copied().unwrap_or(true) {
                return None;
            }
            j -= 1;
            if let Some((d, v)) = self.imm.get(j).copied().flatten()
                && d == r
            {
                return Some(v);
            }
            if self.writes[j].contains(&r) {
                return None;
            }
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Slot {
    Packed,
    Coord(u8),
    Handle,
    Lod,
    Off,
    Ptp(u8),
    Dc,
    Ms,
    Grad(u8),
}

struct Srcs {
    vals: Vec<(Slot, u32, Option<u8>)>,
}

impl Srcs {
    fn get(&self, s: Slot) -> Res<u32> {
        match self.vals.iter().find(|v| v.0 == s) {
            Some(v) => Ok(v.1),
            None => bad(format!("texture source {s:?}")),
        }
    }
    fn reg(&self, s: Slot) -> Option<u8> {
        self.vals.iter().find(|v| v.0 == s).and_then(|v| v.2)
    }
}

/// Loads the source words named by `g0` (from Ra) and `g1` (from Rb), or
/// with `scr` the scalar split of both lists.
fn sources(c: &mut Ctx, g0: &[Slot], g1: &[Slot], scr: bool) -> Res<Srcs> {
    let (ra, rb) = (c.fields.ra, c.fields.rb);
    let mut place: Vec<(Slot, u8, u8)> = Vec::new();
    if scr {
        let all: Vec<Slot> = g0.iter().chain(g1).copied().collect();
        let spots: &[(u8, u8)] = match all.len() {
            1 => &[(ra, 0)],
            2 => &[(ra, 0), (rb, 0)],
            3 if c.fields.tex.scr_first_alone => &[(ra, 0), (rb, 0), (rb, 1)],
            3 => &[(ra, 0), (ra, 1), (rb, 0)],
            4 => &[(ra, 0), (ra, 1), (rb, 0), (rb, 1)],
            n => return bad(format!("scalar texture with {n} sources")),
        };
        for (s, &(b, o)) in all.iter().zip(spots) {
            place.push((*s, b, o));
        }
    } else {
        for (k, s) in g0.iter().enumerate() {
            place.push((*s, ra, k as u8));
        }
        for (k, s) in g1.iter().enumerate() {
            place.push((*s, rb, k as u8));
        }
    }
    let mut vals = Vec::new();
    for (s, base, off) in place {
        if base == 255 {
            let z = c.m.c_u32(0);
            vals.push((s, z, None));
            continue;
        }
        let r = u32::from(base) + u32::from(off);
        if r >= 255 {
            return bad("texture source past R254");
        }
        let v = c.load_reg(r as u8);
        vals.push((s, v, Some(r as u8)));
    }
    Ok(Srcs { vals })
}

/// The handle word of a bound (`Some((bank, byte offset))`) or bindless
/// texture, and whether its index may diverge.
fn handle(c: &mut Ctx, key: Option<(u32, u32)>, s: &Srcs) -> Res<(u32, bool)> {
    if key.is_none() {
        c.iface.bindless = true;
    }
    if key.is_none()
        && let Handle::UReg { n, .. } = c.fields.tex.handle
    {
        note_register_handle(c, Some(n), true);
        let h = ur_handle(c)?;
        c.trace_write(super::trace::TRACE_HANDLE, h);
        return Ok((h, false));
    }
    match key {
        Some((bank, off)) => {
            c.iface.textures.insert((bank, off));
            Ok((c.load_cbuf(bank, i64::from(off))?, false))
        }
        None => {
            note_register_handle(c, s.reg(Slot::Handle), false);
            let h = s.get(Slot::Handle)?;
            c.trace_write(super::trace::TRACE_HANDLE, h);
            Ok((h, true))
        }
    }
}

/// Notes in the interface where the handle in register `r` (a uniform one
/// with `uniform`) of this texture instruction comes from, or that it may
/// come from anywhere.
fn note_register_handle(c: &mut Ctx, r: Option<u8>, uniform: bool) {
    let k = (c.pc / 16) as usize;
    match r.and_then(|r| c.tex.handle_sources(k, r, uniform)) {
        Some(found) => c.iface.handle_sources.extend(found),
        None => {
            c.iface.register_handles = true;
            match r.and_then(|r| c.tex.handle_loads(k, r, uniform, c.stage)) {
                Some(found) => c.iface.handle_loads.extend(found),
                None => c.iface.handle_untraced = true,
            }
        }
    }
}

/// Whether the handle of a texture instruction is a register source.
fn reg_handle(c: &Ctx, key: Option<(u32, u32)>) -> bool {
    key.is_none() && !matches!(c.fields.tex.handle, Handle::UReg { .. })
}

/// The handle of a texture instruction that names a uniform register
/// pair: the texture index in the first register and the sampler index in
/// the second, repacked into the combined handle word.
fn ur_handle(c: &mut Ctx) -> Res<u32> {
    let Handle::UReg { n, plain } = c.fields.tex.handle else {
        return bad("texture handle in a uniform register with an offset");
    };
    if !plain || n >= 62 {
        return bad("texture handle in a uniform register with an offset");
    }
    let t = c.load_ureg(n);
    let sm = c.load_ureg(n + 1);
    let t = c.and_k(t, 0xfffff);
    let sm = c.sh(op::SHIFT_LEFT_LOGICAL, sm, 20);
    Ok(c.ib(op::BITWISE_OR, t, sm))
}

/// The bound handle of a texture instruction, `None` for `.B`.
fn texref(c: &Ctx) -> Res<Option<(u32, u32)>> {
    match c.fields.tex.handle {
        Handle::Bound { bank, offset } => Ok(Some((bank, offset))),
        Handle::Reg | Handle::UReg { .. } => Ok(None),
        _ => bad("texture handle form"),
    }
}

/// A fetch of one numeric kind from the parameters of a shared kind function.
type KindFetch<'a> = dyn Fn(&mut Ctx, Kind, &[u32]) -> Res<u32> + 'a;

impl Ctx {
    fn texture_dim_spec(&mut self, key: (u32, u32), default: Dim) -> u32 {
        if let Some(&value) = self.tex.dim_specs.get(&key) {
            return value;
        }
        let id = TEXTURE_DIM_SPEC + self.iface.texture_dims.len() as u32;
        self.iface.texture_dims.insert(key, id);
        let value = self.m.spec_u32(default as u32, id);
        self.tex.dim_specs.insert(key, value);
        value
    }

    fn texture_1d_or_buffer(
        &mut self,
        dim: u32,
        mut f: impl FnMut(&mut Ctx, Dim) -> Res<u32>,
    ) -> Res<u32> {
        let [buf, image, merge] = [(); 3].map(|_| self.m.id());
        let target = self.m.c_u32(Dim::Buffer as u32);
        let b = self.boolt();
        let is_buffer = self.m.emit(op::I_EQUAL, b, &[dim, target]);
        self.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
        self.m
            .emit_void(op::BRANCH_CONDITIONAL, &[is_buffer, buf, image]);
        self.m.emit_void(op::LABEL, &[buf]);
        let vbuf = f(self, Dim::Buffer)?;
        let bpred = self.m.block();
        self.m.emit_void(op::BRANCH, &[merge]);
        self.m.emit_void(op::LABEL, &[image]);
        let vimg = f(self, Dim::D1)?;
        let ipred = self.m.block();
        self.m.emit_void(op::BRANCH, &[merge]);
        self.m.emit_void(op::LABEL, &[merge]);
        let ty = self.tx_uvec4();
        Ok(self.m.emit(op::PHI, ty, &[vbuf, bpred, vimg, ipred]))
    }

    /// The [`Dim`] of the texture whose id handle `h` holds, from the
    /// runtime's table ([`TEXTURE_DIMS_BINDING`]).
    fn texture_dim_of(&mut self, h: u32) -> u32 {
        let w = self.texture_word_of(h);
        self.tx_opk(op::BITWISE_AND, w, 0xff)
    }

    /// The [`Kind`] of the texture bound handle `key` names: a private
    /// variable [`Ctx::kind_prologue`] fills once at entry, so a fetch in
    /// a loop reads a value its draw keeps, not the table.
    fn texture_kind_of(&mut self, key: (u32, u32)) -> u32 {
        let u = self.u32t();
        let var = match self.tex.kinds.get(&key) {
            Some(&v) => v,
            None => {
                self.texture_dims_var();
                self.cbuf_var(key.0).ok();
                let p = self.m.t_ptr(PRIVATE, u);
                let var = self.m.id();
                let z = self.m.c_u32(0);
                crate::spirv::inst(&mut self.m.types, op::VARIABLE, &[p, var, PRIVATE, z]);
                self.globals.push(var);
                self.tex.kinds.insert(key, var);
                var
            }
        };
        self.m.emit(op::LOAD, u, &[var])
    }

    /// The instructions that fill the kind variables of
    /// [`Ctx::texture_kind_of`]: each bound handle's word of its constant
    /// bank, its texture id (clamped to the table, since a draw may leave
    /// a handle it never samples unset), and bits 8 and up of that
    /// texture's word of the runtime's table ([`TEXTURE_DIMS_BINDING`]). Placed at the entry
    /// of `main`, where only constants are known.
    pub(crate) fn kind_prologue(&mut self) -> Vec<u32> {
        let mut out = Vec::new();
        let kinds: Vec<((u32, u32), u32)> = self.tex.kinds.iter().map(|(&k, &v)| (k, v)).collect();
        if kinds.is_empty() {
            return out;
        }
        let u = self.u32t();
        let pu = self.m.t_ptr(UNIFORM, u);
        let ps = self.m.t_ptr(STORAGE_BUFFER, u);
        let dims = self.texture_dims_var();
        let zero = self.m.c_u32(0);
        let mask = self.m.c_u32(0xfffff);
        let eight = self.m.c_u32(8);
        let one = self.m.c_u32(1);
        let glsl_set = self.glsl;
        for ((bank, off), var) in kinds {
            let Ok(cb) = self.cbuf_var(bank) else {
                continue;
            };
            let vi = self.m.c_u32(off / 16);
            let ci = self.m.c_u32((off / 4) % 4);
            let (a, h, id, b, w, k) = (
                self.m.id(),
                self.m.id(),
                self.m.id(),
                self.m.id(),
                self.m.id(),
                self.m.id(),
            );
            crate::spirv::inst(&mut out, op::ACCESS_CHAIN, &[pu, a, cb, zero, vi, ci]);
            crate::spirv::inst(&mut out, op::LOAD, &[u, h, a]);
            crate::spirv::inst(&mut out, op::BITWISE_AND, &[u, id, h, mask]);
            let (len, last, at) = (self.m.id(), self.m.id(), self.m.id());
            crate::spirv::inst(&mut out, OP_ARRAY_LENGTH, &[u, len, dims, 0]);
            crate::spirv::inst(&mut out, op::I_SUB, &[u, last, len, one]);
            crate::spirv::inst(
                &mut out,
                op::EXT_INST,
                &[u, at, glsl_set, glsl::U_MIN, id, last],
            );
            crate::spirv::inst(&mut out, op::ACCESS_CHAIN, &[ps, b, dims, zero, at]);
            crate::spirv::inst(&mut out, op::LOAD, &[u, w, b]);
            crate::spirv::inst(&mut out, op::SHIFT_RIGHT_LOGICAL, &[u, k, w, eight]);
            crate::spirv::inst(&mut out, op::STORE, &[var, k]);
        }
        out
    }

    /// The word of the runtime's table ([`TEXTURE_DIMS_BINDING`]) for the
    /// texture whose id handle `h` holds.
    fn texture_word_of(&mut self, h: u32) -> u32 {
        let u = self.u32t();
        let var = self.texture_dims_var();
        let id = self.and_k(h, 0xfffff);
        let id = self.clamp_texture_id(id);
        let z = self.m.c_u32(0);
        let pu = self.m.t_ptr(STORAGE_BUFFER, u);
        let p = self.m.emit(op::ACCESS_CHAIN, pu, &[var, z, id]);
        self.m.emit(op::LOAD, u, &[p])
    }

    /// The id of a descriptor array slot for texture id `id` (the handle's
    /// low 20 bits): the id itself, or the last slot when it is past the
    /// arrays, which hold as many slots as the table of texture words
    /// ([`TEXTURE_DIMS_BINDING`]) has words. A handle may name any of the
    /// 2^20 ids, and an index past a descriptor array reads whatever the
    /// host has after it. On the console an id outside the pool reads a
    /// header nothing was written to, and the runtime keeps the last slot
    /// null (zeros) for the same read.
    fn clamp_texture_id(&mut self, id: u32) -> u32 {
        let key = vec![u32::MAX - 2, id];
        if let Some(v) = self.m.recall(&key) {
            return v;
        }
        let u = self.u32t();
        let dims = self.texture_dims_var();
        let len = self.m.emit(OP_ARRAY_LENGTH, u, &[dims, 0]);
        let one = self.m.c_u32(1);
        let last = self.m.emit(op::I_SUB, u, &[len, one]);
        let v = self.ext(u, glsl::U_MIN, &[id, last]);
        self.m.remember(key, v);
        v
    }

    /// The runtime's table of texture words ([`TEXTURE_DIMS_BINDING`]).
    fn texture_dims_var(&mut self) -> u32 {
        let u = self.u32t();
        match self.tex.vars.get(&TEXTURE_DIMS_BINDING) {
            Some(&v) => v,
            None => {
                let arr = self.m.t_runtime_array(u);
                self.m.deco(arr, 6, &[4]);
                let st = self.m.t_struct_unique(&[arr]);
                self.m.deco(st, 2, &[]);
                self.m.member_deco(st, 0, 35, &[0]);
                self.m.member_deco(st, 0, 24, &[]);
                let p = self.m.t_ptr(STORAGE_BUFFER, st);
                let var = self.m.global(p, STORAGE_BUFFER);
                self.m.deco(var, 34, &[TEXTURE_SET]);
                self.m.deco(var, 33, &[TEXTURE_DIMS_BINDING]);
                self.globals.push(var);
                self.tex.vars.insert(TEXTURE_DIMS_BINDING, var);
                self.iface.texture_bindings.insert(TEXTURE_DIMS_BINDING);
                var
            }
        }
    }

    fn tx_i32(&mut self) -> u32 {
        self.m.t_i32()
    }

    fn tx_op(&mut self, opc: u16, a: u32, b: u32) -> u32 {
        let key = vec![u32::MAX - 1, u32::from(opc), a, b];
        if let Some(v) = self.m.recall(&key) {
            return v;
        }
        let u = self.u32t();
        let v = self.m.emit(opc, u, &[a, b]);
        self.m.remember(key, v);
        v
    }

    fn tx_opk(&mut self, opc: u16, a: u32, k: u32) -> u32 {
        let kc = self.m.c_u32(k);
        self.tx_op(opc, a, kc)
    }

    fn descriptor_var(&mut self, binding: u32, ty: u32) -> u32 {
        if let Some(&v) = self.tex.vars.get(&binding) {
            return v;
        }
        self.cap(5302);
        let rt = self.m.t_runtime_array(ty);
        let p = self.m.t_ptr(UNIFORM_CONSTANT, rt);
        let var = self.m.global(p, UNIFORM_CONSTANT);
        self.m.deco(var, 34, &[TEXTURE_SET]);
        self.m.deco(var, 33, &[binding]);
        if binding >= image_binding(ImageKind::Float, ImageDim::D1) {
            if self.mem.coherent() || self.mem.images_coherent {
                self.m.deco(var, COHERENT, &[]);
            }
            if self.mem.images_volatile {
                self.m.deco(var, VOLATILE, &[]);
            }
        }
        self.globals.push(var);
        self.iface.texture_bindings.insert(binding);
        self.tex.vars.insert(binding, var);
        var
    }

    /// A pointer to element `index` of the descriptor array at `binding`.
    fn descriptor_ptr(&mut self, binding: u32, ty: u32, index: u32, nonuniform: bool) -> u32 {
        let var = self.descriptor_var(binding, ty);
        let p = self.m.t_ptr(UNIFORM_CONSTANT, ty);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, index]);
        if nonuniform {
            self.cap(5301);
            self.m.deco(ptr, NON_UNIFORM, &[]);
        }
        ptr
    }

    fn descriptor(&mut self, binding: u32, ty: u32, index: u32, nonuniform: bool) -> u32 {
        let key = vec![u32::MAX, binding, ty, index, u32::from(nonuniform)];
        let reload = self.mem.volatile_headers && binding != SAMPLER_BINDING;
        if !reload && let Some(v) = self.m.recall(&key) {
            return v;
        }
        let ptr = self.descriptor_ptr(binding, ty, index, nonuniform);
        let v = if reload {
            self.m.emit(op::LOAD, ty, &[ptr, 1])
        } else {
            self.m.emit(op::LOAD, ty, &[ptr])
        };
        if nonuniform {
            self.m.deco(v, NON_UNIFORM, &[]);
        }
        if !reload {
            self.m.remember(key, v);
        }
        v
    }

    fn sampled_type(&mut self, k: Kind) -> u32 {
        match k {
            Kind::Float => self.f32t(),
            Kind::Sint => self.tx_i32(),
            Kind::Uint => self.u32t(),
        }
    }

    fn texture_type(&mut self, k: Kind, d: Dim) -> u32 {
        let st = self.sampled_type(k);
        match d {
            Dim::D1 | Dim::Array1 => self.cap(43),
            Dim::ArrayCube => self.cap(45),
            Dim::Buffer => self.cap(46),
            _ => {}
        }
        self.m.t_image([
            st,
            d.spv(),
            0,
            u32::from(d.arrayed()),
            u32::from(d.ms()),
            1,
            0,
        ])
    }

    /// The texture at `handle` of kind `k` and dimension `d`.
    fn texture(&mut self, k: Kind, d: Dim, h: u32, nonuniform: bool) -> u32 {
        let ty = self.texture_type(k, d);
        let idx = self.tx_opk(op::BITWISE_AND, h, 0xf_ffff);
        let idx = self.clamp_texture_id(idx);
        if d == Dim::Buffer {
            self.cap(if nonuniform { 5311 } else { 5304 });
        } else if nonuniform {
            self.cap(5307);
        }
        self.descriptor(texture_binding(k, d), ty, idx, nonuniform)
    }

    /// The texture at `handle` combined with the sampler it names.
    fn sampled(&mut self, k: Kind, d: Dim, h: u32, nonuniform: bool) -> (u32, u32) {
        let smp = self.sampler(k, h, nonuniform);
        self.sampled_with(k, d, h, nonuniform, smp)
    }

    /// The sampler `handle` names.
    fn sampler(&mut self, k: Kind, h: u32, nonuniform: bool) -> u32 {
        let st = self.m.t_sampler();
        let mut sidx = self.tx_opk(op::SHIFT_RIGHT_LOGICAL, h, 20);
        // A bindless handle may pair one sampler with both integer and float images.
        if k != Kind::Float && self.host.integer_sampler_bank {
            sidx = self.tx_opk(op::BITWISE_OR, sidx, 4096);
        }
        self.descriptor(SAMPLER_BINDING, st, sidx, nonuniform)
    }

    /// [`Ctx::sampled`] with the sampler already loaded.
    fn sampled_with(&mut self, k: Kind, d: Dim, h: u32, nonuniform: bool, smp: u32) -> (u32, u32) {
        let img = self.texture(k, d, h, nonuniform);
        let ity = self.texture_type(k, d);
        let sit = self.m.t_sampled_image(ity);
        let si = self.m.emit(op::SAMPLED_IMAGE, sit, &[img, smp]);
        if nonuniform {
            self.m.deco(si, NON_UNIFORM, &[]);
        }
        (si, img)
    }

    fn tx_uvec4(&mut self) -> u32 {
        let u = self.u32t();
        self.m.t_vec(u, 4)
    }

    /// A texel of any kind as four words.
    fn texel_bits(&mut self, v: u32, k: Kind) -> u32 {
        let t = self.tx_uvec4();
        if k == Kind::Uint {
            v
        } else {
            self.m.emit(op::BITCAST, t, &[v])
        }
    }

    /// Runs `f` for the numeric kind the runtime picks for bound handle
    /// `key` (or for floats only), merging the four result words: the kind
    /// of the texture handle `h` names, read at run time, or without `h` a
    /// specialization constant of `key`.
    fn by_kind(
        &mut self,
        key: Option<(u32, u32)>,
        ints: bool,
        h: Option<u32>,
        f: &mut dyn FnMut(&mut Ctx, Kind) -> Res<u32>,
    ) -> Res<u32> {
        let Some(key) = key.filter(|_| ints) else {
            return f(self, Kind::Float);
        };
        let b = self.boolt();
        let zero = self.m.c_u32(0);
        let one = self.m.c_u32(1);
        let (is_f, is_s) = if h.is_some() {
            let next = TEXTURE_FETCH_KIND_SPEC + self.iface.texture_fetch_kinds.len() as u32;
            let id = *self.iface.texture_fetch_kinds.entry(key).or_insert(next);
            let sc = self.m.spec_u32(KIND_AT_RUN_TIME, id);
            let rt = self.m.c_u32(KIND_AT_RUN_TIME);
            let at_run = self.m.spec_op(b, op::I_EQUAL, &[sc, rt]);
            let table = self.texture_kind_of(key);
            let u = self.u32t();
            let kc = self.m.emit(op::SELECT, u, &[at_run, table, sc]);
            (
                self.m.emit(op::I_EQUAL, b, &[kc, zero]),
                self.m.emit(op::I_EQUAL, b, &[kc, one]),
            )
        } else {
            let next = TEXTURE_KIND_SPEC + self.iface.texture_kinds.len() as u32;
            let id = *self.iface.texture_kinds.entry(key).or_insert(next);
            let kc = self.m.spec_u32(0, id);
            (
                self.m.spec_op(b, op::I_EQUAL, &[kc, zero]),
                self.m.spec_op(b, op::I_EQUAL, &[kc, one]),
            )
        };
        let (lf, ln, ls, lu, m2, m) = (
            self.m.id(),
            self.m.id(),
            self.m.id(),
            self.m.id(),
            self.m.id(),
            self.m.id(),
        );
        let t = self.tx_uvec4();
        self.m.emit_void(op::SELECTION_MERGE, &[m, 0]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[is_f, lf, ln]);
        self.m.emit_void(op::LABEL, &[lf]);
        let vf = f(self, Kind::Float)?;
        let ef = self.m.block();
        self.m.emit_void(op::BRANCH, &[m]);
        self.m.emit_void(op::LABEL, &[ln]);
        self.m.emit_void(op::SELECTION_MERGE, &[m2, 0]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[is_s, ls, lu]);
        self.m.emit_void(op::LABEL, &[ls]);
        let vs = f(self, Kind::Sint)?;
        let es = self.m.block();
        self.m.emit_void(op::BRANCH, &[m2]);
        self.m.emit_void(op::LABEL, &[lu]);
        let vu = f(self, Kind::Uint)?;
        let eu = self.m.block();
        self.m.emit_void(op::BRANCH, &[m2]);
        self.m.emit_void(op::LABEL, &[m2]);
        let vn = self.m.emit(op::PHI, t, &[vs, es, vu, eu]);
        self.m.emit_void(op::BRANCH, &[m]);
        self.m.emit_void(op::LABEL, &[m]);
        Ok(self.m.emit(op::PHI, t, &[vf, ef, vn, m2]))
    }

    /// [`Ctx::by_kind`] as a function shared by every fetch of the same
    /// form on the same bound handle: `args` are (value, type) pairs the
    /// function takes and `f` reads back as parameters, so the three
    /// numeric kinds are written once per form, not once per fetch.
    fn kinded(
        &mut self,
        key: Option<(u32, u32)>,
        ints: bool,
        tag: String,
        args: &[(u32, u32)],
        f: &KindFetch<'_>,
    ) -> Res<u32> {
        let vals: Vec<u32> = args.iter().map(|a| a.0).collect();
        let Some(k) = key.filter(|_| ints) else {
            return self.by_kind(None, false, None, &mut |c, k| f(c, k, &vals));
        };
        let tys: Vec<u32> = args.iter().map(|a| a.1).collect();
        let t = self.tx_uvec4();
        self.shared_typed(format!("kind {tag} {k:?}"), t, &tys, &vals, |c, p| {
            let p = p.to_vec();
            c.by_kind(key, true, Some(p[0]), &mut |c, k| f(c, k, &p))
        })
    }

    fn tx_fvec(&mut self, parts: &[u32]) -> u32 {
        if parts.len() == 1 {
            return parts[0];
        }
        let f = self.f32t();
        let t = self.m.t_vec(f, parts.len() as u32);
        self.m.emit(op::COMPOSITE_CONSTRUCT, t, parts)
    }

    fn tx_ivec(&mut self, parts: &[u32]) -> u32 {
        if parts.len() == 1 {
            return parts[0];
        }
        let i = self.tx_i32();
        let t = self.m.t_vec(i, parts.len() as u32);
        self.m.emit(op::COMPOSITE_CONSTRUCT, t, parts)
    }

    fn tx_as_i32(&mut self, u: u32) -> u32 {
        let i = self.tx_i32();
        self.m.emit(op::BITCAST, i, &[u])
    }

    fn tx_u2f(&mut self, u: u32) -> u32 {
        let f = self.f32t();
        self.m.emit(op::CONVERT_U_TO_F, f, &[u])
    }

    /// The array layer of a packed index word, as a float coordinate.
    fn layer_f(&mut self, packed: u32) -> u32 {
        let l = self.tx_opk(op::BITWISE_AND, packed, 0xffff);
        self.tx_u2f(l)
    }

    /// The min LOD (u4.8 in bits 16..32) of a packed index word.
    fn min_lod(&mut self, packed: u32) -> u32 {
        let hi = self.tx_opk(op::SHIFT_RIGHT_LOGICAL, packed, 16);
        let f = self.tx_u2f(hi);
        let k = self.m.c_f32((1.0f32 / 256.0).to_bits());
        let t = self.f32t();
        self.m.emit(op::F_MUL, t, &[f, k])
    }

    /// Constant texel offsets: `bits`-bit signed fields of `v`.
    fn const_offset(&mut self, v: u32, n: usize, bits: u32) -> u32 {
        let parts: Vec<u32> = (0..n as u32)
            .map(|k| {
                let f = (v >> (bits * k)) & ((1 << bits) - 1);
                let s = ((f << (32 - bits)) as i32) >> (32 - bits);
                self.m.c_i32(s)
            })
            .collect();
        if n == 1 {
            return parts[0];
        }
        let i = self.tx_i32();
        let t = self.m.t_vec(i, n as u32);
        self.m.c_composite(t, &parts)
    }

    /// An explicit-LOD sample `opc` of type `ty` with the operands `a`, whose operand at `at` is the constant
    /// offset, for the run-time offsets of `off` (`n` signed 4-bit fields from bit 0): a switch on the fields with
    /// one case per value, each sampling with that value as its constant offset, so every invocation samples with
    /// exactly its own offsets (SPIR-V's ConstOffset must be a constant). The sampled image `a[0]` is made again
    /// in each case from `si`'s image and sampler: SPIR-V lets an OpSampledImage be used only in its own block.
    #[allow(clippy::too_many_arguments)]
    fn sample_each_offset(
        &mut self,
        opc: u16,
        ty: u32,
        a: &[u32],
        at: usize,
        off: u32,
        n: usize,
        si: (u32, u32, u32, bool),
    ) -> u32 {
        let cases = 1u32 << (4 * n);
        let sel = self.tx_opk(op::BITWISE_AND, off, cases - 1);
        let merge = self.m.id();
        let labels: Vec<u32> = (0..cases).map(|_| self.m.id()).collect();
        let mut sw = vec![sel, labels[0]];
        for v in 1..cases {
            sw.push(v);
            sw.push(labels[v as usize]);
        }
        self.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
        self.m.emit_void(op::SWITCH, &sw);
        let mut phi = Vec::new();
        for v in 0..cases {
            let l = labels[v as usize];
            self.m.emit_void(op::LABEL, &[l]);
            let mut a = a.to_vec();
            let (sit, img, smp, nonuniform) = si;
            a[0] = self.m.emit(op::SAMPLED_IMAGE, sit, &[img, smp]);
            if nonuniform {
                self.m.deco(a[0], NON_UNIFORM, &[]);
            }
            a[at] = self.const_offset(v, n, 4);
            let r = self.m.emit(opc, ty, &a);
            self.m.emit_void(op::BRANCH, &[merge]);
            phi.extend([r, l]);
        }
        self.m.emit_void(op::LABEL, &[merge]);
        self.m.emit(op::PHI, ty, &phi)
    }

    /// Run-time texel offsets: `bits`-bit signed fields of `v` from bit
    /// `at`.
    fn dyn_offsets(&mut self, v: u32, n: usize, bits: u32, at: u32) -> Vec<u32> {
        let i = self.tx_i32();
        let vi = self.tx_as_i32(v);
        (0..n as u32)
            .map(|k| {
                let o = self.m.c_u32(at + bits * k);
                let w = self.m.c_u32(bits);
                self.m.emit(op::BIT_FIELD_S_EXTRACT, i, &[vi, o, w])
            })
            .collect()
    }

    /// The texel offset image operand of word `v` (4-bit fields from bit
    /// `at`) for register `reg` at this instruction, when it is a known
    /// constant.
    fn known_offset(&mut self, reg: Option<u8>, d: Dim, bits: u32, at: u32) -> Option<u32> {
        let k = (self.pc / 16) as usize;
        let v = match reg {
            None => 0,
            Some(r) => self.tex.known(k, r)?,
        };
        Some(self.const_offset(v >> at, d.offsets(), bits))
    }

    /// Implicit LODs take derivatives across each quad of lanes (lanes
    /// `4n` to `4n + 3`, as x, x + 1, then the next row), in compute
    /// programs too (measured on an RTX 3090). A compute program gets the
    /// same quads from the linear derivative groups of
    /// `SPV_KHR_compute_shader_derivatives`; a vertex program has no
    /// derivatives in Vulkan.
    fn quad_derivatives(&mut self, what: &str) -> Res<()> {
        self.quad_or_base(what, false).map(|_| ())
    }

    /// [`Ctx::quad_derivatives`]; with `base_zero`, a stage without
    /// derivatives (vertex, tessellation, geometry) answers `false`
    /// instead of refusing: its implicit LOD has a base level of detail of
    /// zero. That is GLSL's rule for every stage but the fragment one
    /// (GLSL 4.60, 8.9 "Texture Functions": other stages "operate as though
    /// the base level of detail were computed as zero"), which NVIDIA's
    /// compiler relies on when it leaves an implicit-LOD `TEX` in a Switch 1
    /// vertex program, and what Mesa's NVIDIA compiler NAK asks of NIR
    /// (`nir_lower_tex_options::lower_invalid_implicit_lod`, an explicit
    /// LOD of 0 in a stage without implicit derivatives).
    fn quad_or_base(&mut self, what: &str, base_zero: bool) -> Res<bool> {
        match self.stage {
            Stage::Fragment => Ok(true),
            Stage::Compute if self.simt.is_some() => bad(format!(
                "{what} with an implicit LOD on the software warp path"
            )),
            Stage::Compute => {
                self.cap(CAP_COMPUTE_DERIVATIVE_GROUP_LINEAR);
                self.exts.insert("SPV_KHR_compute_shader_derivatives");
                self.iface.compute_derivatives = true;
                Ok(true)
            }
            _ if base_zero => Ok(false),
            _ => bad(format!(
                "{what} with an implicit LOD outside a fragment or compute shader"
            )),
        }
    }

    /// f32 bits to f16 bits, rounding to nearest even or toward zero.
    fn f16_bits(&mut self, x: u32, rz: bool) -> u32 {
        let u = self.u32t();
        let b = self.boolt();
        let sign = self.tx_opk(op::SHIFT_RIGHT_LOGICAL, x, 16);
        let sign = self.tx_opk(op::BITWISE_AND, sign, 0x8000);
        let e = self.tx_opk(op::SHIFT_RIGHT_LOGICAL, x, 23);
        let e = self.tx_opk(op::BITWISE_AND, e, 0xff);
        let man = self.tx_opk(op::BITWISE_AND, x, 0x7f_ffff);
        let c113 = self.m.c_u32(113);
        let norm = self.m.emit(op::U_GREATER_THAN_EQUAL, b, &[e, c113]);
        let en = self.tx_opk(op::I_SUB, e, 112);
        let en = self.tx_opk(op::SHIFT_LEFT_LOGICAL, en, 10);
        let mh = self.tx_opk(op::SHIFT_RIGHT_LOGICAL, man, 13);
        let qn = self.tx_op(op::BITWISE_OR, en, mh);
        let rn = self.tx_opk(op::BITWISE_AND, man, 0x1fff);
        let zero = self.m.c_u32(0);
        let ez = self.m.emit(op::I_EQUAL, b, &[e, zero]);
        let imp = self.m.c_u32(0x80_0000);
        let imp = self.select(u, ez, zero, imp);
        let m = self.tx_op(op::BITWISE_OR, man, imp);
        let c126 = self.m.c_u32(126);
        let sh = self.tx_op(op::I_SUB, c126, e);
        let c31 = self.m.c_u32(31);
        let sh = self.ext(u, glsl::U_MIN, &[sh, c31]);
        let qs = self.tx_op(op::SHIFT_RIGHT_LOGICAL, m, sh);
        let one = self.m.c_u32(1);
        let bit = self.tx_op(op::SHIFT_LEFT_LOGICAL, one, sh);
        let mask = self.tx_op(op::I_SUB, bit, one);
        let rs = self.tx_op(op::BITWISE_AND, m, mask);
        let hs = self.tx_opk(op::SHIFT_RIGHT_LOGICAL, bit, 1);
        let q = self.select(u, norm, qn, qs);
        let q = if rz {
            q
        } else {
            let rem = self.select(u, norm, rn, rs);
            let h = self.m.c_u32(0x1000);
            let half = self.select(u, norm, h, hs);
            let gt = self.m.emit(op::U_GREATER_THAN, b, &[rem, half]);
            let eq = self.m.emit(op::I_EQUAL, b, &[rem, half]);
            let odd = self.tx_opk(op::BITWISE_AND, q, 1);
            let odd = self.m.emit(op::I_NOT_EQUAL, b, &[odd, zero]);
            let tie = self.m.emit(op::LOGICAL_AND, b, &[eq, odd]);
            let up = self.m.emit(op::LOGICAL_OR, b, &[gt, tie]);
            let inc = self.select(u, up, one, zero);
            self.tx_op(op::I_ADD, q, inc)
        };
        let c143 = self.m.c_u32(143);
        let big = self.m.emit(op::U_GREATER_THAN_EQUAL, b, &[e, c143]);
        let ovf = self.m.c_u32(if rz { 0x7bff } else { 0x7c00 });
        let q = self.select(u, big, ovf, q);
        let c255 = self.m.c_u32(255);
        let special = self.m.emit(op::I_EQUAL, b, &[e, c255]);
        let mz = self.m.emit(op::I_EQUAL, b, &[man, zero]);
        let inf = self.m.c_u32(0x7c00);
        let nan = self.m.c_u32(0x7fff);
        let sp = self.select(u, mz, inf, nan);
        let q = self.select(u, special, sp, q);
        self.tx_op(op::BITWISE_OR, sign, q)
    }

    /// Writes the components of `v` (four words) that the mask selects to
    /// Rd, Rd+1, Rd2, Rd2+1, or as half pairs to Rd and Rd2.
    fn tex_result(&mut self, v: u32, mask: u32, f16: u32) {
        let (rd, rd2) = (self.fields.rd, self.fields.rc);
        let u = self.u32t();
        let comps: Vec<u32> = (0..4)
            .filter(|k| mask >> k & 1 != 0)
            .map(|k| self.m.emit(op::COMPOSITE_EXTRACT, u, &[v, k]))
            .collect();
        let next = |r: u8| if r == 255 { 255 } else { r.saturating_add(1) };
        let mut outs = Vec::new();
        if f16 != 0 {
            let halves: Vec<u32> = comps.iter().map(|&x| self.f16_bits(x, f16 == 2)).collect();
            for (n, pair) in halves.chunks(2).enumerate() {
                let w = if pair.len() == 2 {
                    let hi = self.tx_opk(op::SHIFT_LEFT_LOGICAL, pair[1], 16);
                    self.tx_op(op::BITWISE_OR, pair[0], hi)
                } else {
                    pair[0]
                };
                outs.push((if n == 0 { rd } else { rd2 }, w));
            }
        } else {
            let dests = [rd, next(rd), rd2, next(rd2)];
            for (d, x) in dests.iter().zip(comps) {
                outs.push((*d, x));
            }
        }
        for (d, x) in outs {
            self.store_reg(d, x);
        }
    }

    /// Clears the sparse fault predicate at bits 81..84, if any.
    fn no_fault(&mut self) {
        let p = self.fields.tex.fault;
        if p != 7 {
            let f = self.m.c_bool(false);
            self.store_pred(p, f);
        }
    }

    fn f4_from_scalar(&mut self, r: u32) -> u32 {
        let z = self.m.c_f32(0);
        let one = self.m.c_f32(1.0f32.to_bits());
        let f = self.f32t();
        let t = self.m.t_vec(f, 4);
        self.m.emit(op::COMPOSITE_CONSTRUCT, t, &[r, z, z, one])
    }

    fn tx_uvec4_of(&mut self, parts: [u32; 4]) -> u32 {
        let t = self.tx_uvec4();
        self.m.emit(op::COMPOSITE_CONSTRUCT, t, &parts)
    }
}

mod txa;

pub(crate) fn inst(c: &mut Ctx, i: &Inst) -> Option<Res<()>> {
    Some(match i.mnemonic {
        "TEX" => tex(c),
        "TLD" => tld(c),
        "TLD4" => tld4(c),
        "TMML" => tmml(c),
        "TXD" => txd(c),
        "TXA" => txa::address(c),
        "TXQ" => txq(c),
        "SULD" | "SUST" | "SUATOM" | "SURED" => surface(c, i),
        "SUQUERY" => suquery(c, i),
        _ => return None,
    })
}

fn suquery(c: &mut Ctx, i: &Inst) -> Res<()> {
    let tx = c.fields.tex;
    if tx.query != 0 || tx.fault != 7 {
        return bad("SUQUERY form");
    }
    let z = c.m.c_u32(0);
    c.store_dst(&i.ops[0], z)
}

fn dim_at(w: Fields, table: &[Option<Dim>; 8]) -> Res<Dim> {
    match table[usize::from(w.tex.dim)] {
        Some(d) => Ok(d),
        None => bad("texture dimension"),
    }
}

fn coord_slots(d: Dim) -> Vec<Slot> {
    (0..d.coords() as u8).map(Slot::Coord).collect()
}

/// Float coordinates of a sample. The hardware takes cube coordinates as
/// already divided by the major axis (the compiler normalizes them first)
/// and does not divide again, so the major component becomes exactly 1 or
/// -1 for Vulkan's divide to keep the other two as given.
fn float_coords(c: &mut Ctx, s: &Srcs, d: Dim) -> Res<Vec<u32>> {
    let mut v = Vec::new();
    for k in 0..d.coords() as u8 {
        let x = s.get(Slot::Coord(k))?;
        v.push(c.as_float(x));
    }
    if d.cube() {
        let f = c.f32t();
        let b = c.boolt();
        let a: Vec<u32> = v.iter().map(|&x| c.ext(f, glsl::F_ABS, &[x])).collect();
        let z_ge_x = c.m.emit(op::F_ORD_GREATER_THAN_EQUAL, b, &[a[2], a[0]]);
        let z_ge_y = c.m.emit(op::F_ORD_GREATER_THAN_EQUAL, b, &[a[2], a[1]]);
        let is_z = c.m.emit(op::LOGICAL_AND, b, &[z_ge_x, z_ge_y]);
        let y_ge_x = c.m.emit(op::F_ORD_GREATER_THAN_EQUAL, b, &[a[1], a[0]]);
        let not_z = c.m.emit(op::LOGICAL_NOT, b, &[is_z]);
        let is_y = c.m.emit(op::LOGICAL_AND, b, &[not_z, y_ge_x]);
        let not_y = c.m.emit(op::LOGICAL_NOT, b, &[is_y]);
        let is_x = c.m.emit(op::LOGICAL_AND, b, &[not_z, not_y]);
        for (k, pick) in [(0, is_x), (1, is_y), (2, is_z)] {
            let unit = c.ext(f, glsl::F_SIGN, &[v[k]]);
            v[k] = c.select(f, pick, unit, v[k]);
        }
    }
    Ok(v)
}

fn with_layer(c: &mut Ctx, s: &Srcs, d: Dim, mut coords: Vec<u32>) -> Res<u32> {
    if d.arrayed() {
        let p = s.get(Slot::Packed)?;
        let l = c.layer_f(p);
        coords.push(l);
    }
    Ok(c.tx_fvec(&coords))
}

fn tex(c: &mut Ctx) -> Res<()> {
    let w = c.fields;
    let tx = w.tex;
    let key = texref(c)?;
    let d = dim_at(w, &TEX_DIMS)?;
    let scr = tx.scr;
    let lod = tx.lod;
    let aoffi = tx.aoffi;
    let dc = tx.dc;
    if lod >= 6 {
        return bad("TEX.LC.FDV");
    }
    if aoffi && d.cube() {
        return bad("TEX.AOFFI on a cube");
    }
    let lc = matches!(lod, 4 | 5);
    let mut g0 = Vec::new();
    if d.arrayed() || lc {
        g0.push(Slot::Packed);
    }
    g0.extend(coord_slots(d));
    let mut g1 = Vec::new();
    if reg_handle(c, key) {
        g1.push(Slot::Handle);
    }
    if matches!(lod, 2 | 3 | 5) {
        g1.push(Slot::Lod);
    }
    if aoffi {
        g1.push(Slot::Off);
    }
    if dc {
        g1.push(Slot::Dc);
    }
    let s = sources(c, &g0, &g1, scr)?;
    let (h, nu) = handle(c, key, &s)?;
    // In a stage without derivatives the base level of detail is zero (see `Ctx::quad_or_base`): no LOD is LOD
    // 0 and a bias is the LOD itself; a LOD clamp needs an implicit LOD, which such a stage cannot have.
    let mut implicit = matches!(lod, 0 | 2 | 4 | 5);
    let mut base_bias = false;
    if implicit && !c.quad_or_base("TEX", matches!(lod, 0 | 2))? {
        implicit = false;
        base_bias = lod == 2;
    }
    let konst = if aoffi {
        c.known_offset(s.reg(Slot::Off), d, 4, 0)
    } else {
        None
    };
    let dyn_off = if aoffi && konst.is_none() {
        if implicit {
            return bad("TEX offsets not known at translation with an implicit LOD");
        }
        if d.offsets() > 2 {
            return bad("TEX offsets not known at translation in three dimensions");
        }
        Some(s.get(Slot::Off)?)
    } else {
        None
    };
    let coords = float_coords(c, &s, d)?;
    let mut mask = 0u32;
    let lod_v = if implicit {
        None
    } else if lod == 3 || base_bias {
        let l = s.get(Slot::Lod)?;
        Some(c.as_float(l))
    } else {
        Some(c.m.c_f32(0))
    };
    let coord = with_layer(c, &s, d, coords)?;
    let f32t = c.f32t();
    let ncoord = d.coords() + usize::from(d.arrayed());
    let cty = if ncoord == 1 {
        f32t
    } else {
        c.m.t_vec(f32t, ncoord as u32)
    };
    let dref = if dc {
        let r = s.get(Slot::Dc)?;
        Some(c.as_float(r))
    } else {
        None
    };
    let mut args = vec![(h, c.u32t()), (coord, cty)];
    if implicit && matches!(lod, 2 | 5) {
        mask |= 1;
        let b = s.get(Slot::Lod)?;
        let b = c.as_float(b);
        args.push((b, f32t));
    }
    if let Some(l) = lod_v {
        mask |= 2;
        args.push((l, f32t));
    }
    if konst.is_some() || dyn_off.is_some() {
        mask |= 8;
    }
    if implicit && lc {
        c.cap(42);
        mask |= 0x80;
        let p = s.get(Slot::Packed)?;
        let m = c.min_lod(p);
        args.push((m, f32t));
    }
    if let Some(r) = dref {
        args.push((r, f32t));
    }
    if let Some(o) = dyn_off {
        let u = c.u32t();
        args.push((o, u));
    }
    let noff = d.offsets();
    let tag = format!(
        "TEX {d:?} {mask} {nu} {konst:?} {dc} {implicit} {}",
        dyn_off.is_some()
    );
    let v = c.kinded(key, !dc, tag, &args, &|c, k, p| {
        let (p, off) = match dyn_off {
            Some(_) => (&p[..p.len() - 1], p.last().copied()),
            None => (p, None),
        };
        let smp = c.sampler(k, p[0], nu);
        let (si, image) = c.sampled_with(k, d, p[0], nu, smp);
        let mut a = vec![si, p[1]];
        let mut rest = p[2..].iter().copied();
        let mut ops = Vec::new();
        if mask & 1 != 0 {
            ops.extend(rest.next());
        }
        if mask & 2 != 0 {
            ops.extend(rest.next());
        }
        let at_off = (mask & 8 != 0).then_some(ops.len());
        if mask & 8 != 0 {
            ops.extend(konst.or(Some(0)));
        }
        if mask & 0x80 != 0 {
            ops.extend(rest.next());
        }
        if dc {
            a.extend(rest.next());
        }
        let at_off = at_off.map(|k| a.len() + 1 + k);
        if mask != 0 {
            a.push(mask);
            a.extend(ops);
        }
        let opc = match (dc, implicit) {
            (false, true) => op::IMAGE_SAMPLE_IMPLICIT_LOD,
            (false, false) => op::IMAGE_SAMPLE_EXPLICIT_LOD,
            (true, true) => op::IMAGE_SAMPLE_DREF_IMPLICIT_LOD,
            (true, false) => op::IMAGE_SAMPLE_DREF_EXPLICIT_LOD,
        };
        let rt = if dc {
            c.f32t()
        } else {
            let st = c.sampled_type(k);
            c.m.t_vec(st, 4)
        };
        let r = match (off, at_off) {
            (Some(o), Some(at)) => {
                let ity = c.texture_type(k, d);
                let sit = c.m.t_sampled_image(ity);
                c.sample_each_offset(opc, rt, &a, at, o, noff, (sit, image, smp, nu))
            }
            _ => c.m.emit(opc, rt, &a),
        };
        if dc {
            let v4 = c.f4_from_scalar(r);
            Ok(c.texel_bits(v4, Kind::Float))
        } else {
            let mut r = r;
            if c.host.rdna_exact
                && k == Kind::Float
                && d == Dim::D2
                && mask == 2
                && let Some(key) = key
            {
                r = linear::sample(c, key, image, p[1], r);
            }
            Ok(c.texel_bits(r, k))
        }
    })?;
    c.no_fault();
    let mask = u32::from(w.mask);
    let f16 = u32::from(tx.f16);
    if f16 == 3 {
        return bad("TEX.F16 mode");
    }
    c.tex_result(v, mask, f16);
    Ok(())
}

fn tld(c: &mut Ctx) -> Res<()> {
    let w = c.fields;
    let tx = w.tex;
    let key = texref(c)?;
    let ms = tx.ms;
    if tx.cl {
        return bad("TLD.CL");
    }
    let lod = tx.lod;
    if lod != 1 && lod != 3 {
        return bad("TLD LOD mode");
    }
    let aoffi = tx.aoffi;
    let d = match (tx.dim, ms) {
        (0, false) => Dim::D1,
        (1, false) => Dim::D2,
        (2, false) => Dim::D3,
        (4, false) => Dim::Array1,
        (5, false) => Dim::Array2,
        (1, true) => Dim::Ms2,
        (5, true) => Dim::ArrayMs2,
        _ => return bad("TLD dimension"),
    };
    let mut g0 = Vec::new();
    if d.arrayed() {
        g0.push(Slot::Packed);
    }
    g0.extend(coord_slots(d));
    let mut g1 = Vec::new();
    if reg_handle(c, key) {
        g1.push(Slot::Handle);
    }
    if lod == 3 {
        g1.push(Slot::Lod);
    }
    if aoffi {
        g1.push(Slot::Off);
    }
    if ms {
        g1.push(Slot::Ms);
    }
    let s = sources(c, &g0, &g1, tx.scr)?;
    let (h, nu) = handle(c, key, &s)?;
    let mut coords = Vec::new();
    for n in 0..d.coords() as u8 {
        let x = s.get(Slot::Coord(n))?;
        coords.push(c.tx_as_i32(x));
    }
    let mut konst = None;
    if aoffi {
        konst = c.known_offset(s.reg(Slot::Off), d, 4, 0);
        if konst.is_none() {
            let o = s.get(Slot::Off)?;
            let offs = c.dyn_offsets(o, d.offsets(), 4, 0);
            let i = c.tx_i32();
            for (n, o) in offs.iter().enumerate() {
                coords[n] = c.m.emit(op::I_ADD, i, &[coords[n], *o]);
            }
        }
    }
    if d.arrayed() {
        let p = s.get(Slot::Packed)?;
        let l = c.tx_opk(op::BITWISE_AND, p, 0xffff);
        coords.push(c.tx_as_i32(l));
    }
    let ncoord = coords.len();
    let coord = c.tx_ivec(&coords);
    let i32t = c.tx_i32();
    let cty = if ncoord == 1 {
        i32t
    } else {
        c.m.t_vec(i32t, ncoord as u32)
    };
    let mut mask = 0;
    let mut args = vec![(h, c.u32t()), (coord, cty)];
    let mut konst_arg = None;
    if !ms {
        mask |= 2;
        let l = if lod == 3 {
            let l = s.get(Slot::Lod)?;
            c.tx_as_i32(l)
        } else {
            c.m.c_i32(0)
        };
        args.push((l, i32t));
    }
    if let Some(k) = konst {
        mask |= 8;
        konst_arg = Some(k);
    }
    if ms {
        mask |= 0x40;
        let m = s.get(Slot::Ms)?;
        let m = c.tx_as_i32(m);
        args.push((m, i32t));
    }
    let fetch = |c: &mut Ctx, d| {
        let tag = format!("TLD {d:?} {mask} {nu} {konst_arg:?}");
        c.kinded(key, true, tag, &args, &|c, k, p| {
            let img = c.texture(k, d, p[0], nu);
            let st = c.sampled_type(k);
            let t = c.m.t_vec(st, 4);
            let r = if d == Dim::Buffer {
                let ix = match konst_arg {
                    Some(offset) => c.m.emit(op::I_ADD, i32t, &[p[1], offset]),
                    None => p[1],
                };
                c.m.emit(op::IMAGE_FETCH, t, &[img, ix])
            } else {
                let mut a = vec![img, p[1], mask];
                let mut rest = p[2..].iter().copied();
                if !ms {
                    a.extend(rest.next());
                }
                a.extend(konst_arg);
                if ms {
                    a.extend(rest.next());
                }
                c.m.emit(op::IMAGE_FETCH, t, &a)
            };
            Ok(c.texel_bits(r, k))
        })
    };
    let v = if d == Dim::D1 && c.uniform_texel_buffers {
        let sel = match key {
            Some(k) => c.texture_dim_spec(k, Dim::D1),
            None => c.texture_dim_of(h),
        };
        c.texture_1d_or_buffer(sel, fetch)?
    } else {
        fetch(c, d)?
    };
    c.no_fault();
    let f16 = u32::from(tx.f16);
    if f16 == 3 {
        return bad("TLD.F16 mode");
    }
    c.tex_result(v, u32::from(w.mask), f16);
    Ok(())
}

fn tld4(c: &mut Ctx) -> Res<()> {
    let w = c.fields;
    let tx = w.tex;
    let key = texref(c)?;
    let d = match tx.dim {
        1 => Dim::D2,
        3 => Dim::Cube,
        5 => Dim::Array2,
        7 => Dim::ArrayCube,
        _ => return bad("TLD4 dimension"),
    };
    let comp = u32::from(tx.component);
    let offmode = tx.offsets;
    let dc = tx.dc;
    if offmode == 3 || (offmode != 0 && d.cube()) {
        return bad("TLD4 offsets");
    }
    let mut g0 = Vec::new();
    if d.arrayed() {
        g0.push(Slot::Packed);
    }
    g0.extend(coord_slots(d));
    let mut g1 = Vec::new();
    if reg_handle(c, key) {
        g1.push(Slot::Handle);
    }
    match offmode {
        1 => g1.push(Slot::Off),
        2 => g1.extend([Slot::Ptp(0), Slot::Ptp(1)]),
        _ => {}
    }
    if dc {
        g1.push(Slot::Dc);
    }
    let s = sources(c, &g0, &g1, tx.scr)?;
    let (h, nu) = handle(c, key, &s)?;
    let k_at = (c.pc / 16) as usize;
    let v = c.by_kind(key, !dc, Some(h), &mut |c, k| {
        c.cap(25);
        let (si, _) = c.sampled(k, d, h, nu);
        let coords = float_coords(c, &s, d)?;
        let coord = with_layer(c, &s, d, coords)?;
        let st = c.sampled_type(k);
        let t = c.m.t_vec(st, 4);
        let mut base = vec![si, coord];
        if dc {
            let r = s.get(Slot::Dc)?;
            base.push(c.as_float(r));
        } else {
            base.push(c.m.c_u32(comp));
        }
        let opc = if dc {
            op::IMAGE_DREF_GATHER
        } else {
            op::IMAGE_GATHER
        };
        let r = match offmode {
            1 => {
                let mut a = base.clone();
                match c.known_offset(s.reg(Slot::Off), d, 8, 0) {
                    Some(k) => a.extend([8, k]),
                    None => {
                        let o = s.get(Slot::Off)?;
                        let offs = c.dyn_offsets(o, 2, 8, 0);
                        let ov = c.tx_ivec(&offs);
                        a.extend([0x10, ov]);
                    }
                }
                c.m.emit(opc, t, &a)
            }
            2 => {
                let p0 = s.reg(Slot::Ptp(0)).map(|r| c.tex.known(k_at, r));
                let p1 = s.reg(Slot::Ptp(1)).map(|r| c.tex.known(k_at, r));
                let known = match (p0, p1) {
                    (Some(Some(a)), Some(Some(b))) => Some((a, b)),
                    (None, None) => Some((0, 0)),
                    (None, Some(Some(b))) => Some((0, b)),
                    (Some(Some(a)), None) => Some((a, 0)),
                    _ => None,
                };
                if let Some((a, b)) = known {
                    let i = c.tx_i32();
                    let iv2 = c.m.t_vec(i, 2);
                    let parts: Vec<u32> = (0..4)
                        .map(|n| {
                            let word = if n < 2 { a } else { b };
                            c.const_offset(word >> (16 * (n % 2)), 2, 8)
                        })
                        .collect();
                    let arr = c.m.t_array(iv2, 4);
                    let k = c.m.c_composite(arr, &parts);
                    let mut a = base.clone();
                    a.extend([0x20, k]);
                    c.m.emit(opc, t, &a)
                } else {
                    let p0 = s.get(Slot::Ptp(0))?;
                    let p1 = s.get(Slot::Ptp(1))?;
                    let mut parts = Vec::new();
                    for n in 0..4u32 {
                        let word = if n < 2 { p0 } else { p1 };
                        let offs = c.dyn_offsets(word, 2, 8, 16 * (n % 2));
                        let ov = c.tx_ivec(&offs);
                        let mut a = base.clone();
                        a.extend([0x10, ov]);
                        let g = c.m.emit(opc, t, &a);
                        parts.push(c.m.emit(op::COMPOSITE_EXTRACT, st, &[g, 3]));
                    }
                    c.m.emit(op::COMPOSITE_CONSTRUCT, t, &parts)
                }
            }
            _ => c.m.emit(opc, t, &base),
        };
        Ok(c.texel_bits(r, k))
    })?;
    c.no_fault();
    let f16 = u32::from(tx.f16);
    if f16 == 3 {
        return bad("TLD4.F16 mode");
    }
    c.tex_result(v, u32::from(w.mask), f16);
    Ok(())
}

fn tmml(c: &mut Ctx) -> Res<()> {
    let w = c.fields;
    let key = texref(c)?;
    let d = dim_at(w, &TEX_DIMS)?;
    let mut g0 = Vec::new();
    if d.arrayed() {
        g0.push(Slot::Packed);
    }
    g0.extend(coord_slots(d));
    let g1 = if reg_handle(c, key) {
        vec![Slot::Handle]
    } else {
        Vec::new()
    };
    let s = sources(c, &g0, &g1, false)?;
    let (h, nu) = handle(c, key, &s)?;
    let zero = c.m.c_u32(0);
    if w.mask & 4 != 0 {
        return bad("TMML third component");
    }
    c.quad_derivatives("TMML")?;
    let v = {
        c.cap(50);
        let view = match key.and_then(|k| c.tex.dim(k)) {
            Some(a) if !d.arrayed() && a == d.array_of() => a,
            _ => d,
        };
        let (si, _) = c.sampled(Kind::Float, view, h, nu);
        let coords = float_coords(c, &s, d)?;
        let coord = c.tx_fvec(&coords);
        let f = c.f32t();
        let v2 = c.m.t_vec(f, 2);
        let q = c.m.emit(op::IMAGE_QUERY_LOD, v2, &[si, coord]);
        let x = c.m.emit(op::COMPOSITE_EXTRACT, f, &[q, 0]);
        let y = c.m.emit(op::COMPOSITE_EXTRACT, f, &[q, 1]);
        let k256 = c.m.c_f32(256.0f32.to_bits());
        let fz = c.m.c_f32(0);
        let x = c.ext(f, glsl::N_MAX, &[x, fz]);
        let xs = c.m.emit(op::F_MUL, f, &[x, k256]);
        let ys = c.m.emit(op::F_MUL, f, &[y, k256]);
        let i = c.tx_i32();
        let u = c.u32t();
        let yi = c.m.emit(op::CONVERT_F_TO_S, i, &[ys]);
        let yu = c.m.emit(op::BITCAST, u, &[yi]);
        let xu = c.m.emit(op::CONVERT_F_TO_U, u, &[xs]);
        let rel = c.tx_opk(op::BITWISE_AND, yu, 0xffff);
        let abs = c.tx_opk(op::BITWISE_AND, xu, 0xffff);
        c.tx_uvec4_of([rel, abs, zero, zero])
    };
    c.tex_result(v, u32::from(w.mask), 0);
    Ok(())
}

fn txd(c: &mut Ctx) -> Res<()> {
    let w = c.fields;
    let tx = w.tex;
    let key = texref(c)?;
    let d = match tx.dim {
        0 => Dim::D1,
        1 => Dim::D2,
        4 => Dim::Array1,
        5 => Dim::Array2,
        _ => return bad("TXD dimension"),
    };
    if tx.lc {
        return bad("TXD.LC");
    }
    let aoffi = tx.aoffi;
    let mut g0 = Vec::new();
    if reg_handle(c, key) {
        g0.push(Slot::Handle);
    }
    g0.extend(coord_slots(d));
    if d.arrayed() || aoffi {
        g0.push(Slot::Packed);
    }
    let g1: Vec<Slot> = (0..2 * d.coords() as u8).map(Slot::Grad).collect();
    let s = sources(c, &g0, &g1, false)?;
    let (h, nu) = handle(c, key, &s)?;
    let konst = if aoffi {
        match c.known_offset(s.reg(Slot::Packed), d, 4, 16) {
            Some(k) => Some(k),
            None => return bad("TXD offsets not known at translation"),
        }
    } else {
        None
    };
    let v = c.by_kind(key, true, Some(h), &mut |c, k| {
        let (si, _) = c.sampled(k, d, h, nu);
        let coords = float_coords(c, &s, d)?;
        let coord = with_layer(c, &s, d, coords)?;
        let mut dx = Vec::new();
        let mut dy = Vec::new();
        for n in 0..d.coords() as u8 {
            let a = s.get(Slot::Grad(2 * n))?;
            let b = s.get(Slot::Grad(2 * n + 1))?;
            dx.push(c.as_float(a));
            dy.push(c.as_float(b));
        }
        let dx = c.tx_fvec(&dx);
        let dy = c.tx_fvec(&dy);
        let mut args = vec![si, coord];
        match konst {
            Some(k) => args.extend([4 | 8, dx, dy, k]),
            None => args.extend([4, dx, dy]),
        }
        let st = c.sampled_type(k);
        let t = c.m.t_vec(st, 4);
        let r = c.m.emit(op::IMAGE_SAMPLE_EXPLICIT_LOD, t, &args);
        Ok(c.texel_bits(r, k))
    })?;
    c.no_fault();
    let f16 = u32::from(tx.f16);
    if f16 == 3 {
        return bad("TXD.F16 mode");
    }
    c.tex_result(v, u32::from(w.mask), f16);
    Ok(())
}

fn txq(c: &mut Ctx) -> Res<()> {
    let w = c.fields;
    let key = texref(c)?;
    let query = u32::from(w.tex.query);
    if query >= 2 {
        return bad("TXQ query");
    }
    let mut g0 = Vec::new();
    if reg_handle(c, key) {
        g0.push(Slot::Handle);
    }
    if query == 0 {
        g0.push(Slot::Lod);
    }
    let s = sources(c, &g0, &[], false)?;
    let (h, nu) = handle(c, key, &s)?;
    let lod = if query == 0 {
        Some(s.get(Slot::Lod)?)
    } else {
        None
    };
    c.cap(50);
    let v = match key.map(|k| (k, c.tex.dim(k))) {
        Some((k, Some(Dim::D1))) if c.uniform_texel_buffers => {
            let sel = c.texture_dim_spec(k, Dim::D1);
            c.texture_1d_or_buffer(sel, |c, dim| Ok(txq_of(c, dim, h, nu, lod)))?
        }
        Some((_, Some(d))) => txq_of(c, d, h, nu, lod),
        Some((k, None)) => {
            let sel = c.texture_dim_spec(k, Dim::D2);
            txq_by_dim(c, sel, h, nu, lod)
        }
        None => {
            let sel = c.texture_dim_of(h);
            txq_by_dim(c, sel, h, nu, lod)
        }
    };
    c.tex_result(v, u32::from(w.mask), 0);
    Ok(())
}

/// TXQ of the texture at `h` viewed as the dimension `sel` names (a [`Dim`]
/// value; any other value reads as 2D).
fn txq_by_dim(c: &mut Ctx, sel: u32, h: u32, nu: bool, lod: Option<u32>) -> u32 {
    query_by_dim(c, sel, |c, d| txq_of(c, d, h, nu, lod))
}

fn query_by_dim(c: &mut Ctx, sel: u32, query: impl Fn(&mut Ctx, Dim) -> u32) -> u32 {
    let t = c.tx_uvec4();
    let merge = c.m.id();
    let count = ALL_DIMS.len() - usize::from(!c.uniform_texel_buffers);
    let dims = &ALL_DIMS[..count];
    let labels: Vec<u32> = dims.iter().map(|_| c.m.id()).collect();
    let mut sw = vec![sel, labels[Dim::D2 as usize]];
    for (d, l) in dims.iter().zip(&labels) {
        sw.extend([*d as u32, *l]);
    }
    c.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
    c.m.emit_void(op::SWITCH, &sw);
    let mut phi = Vec::new();
    for (d, l) in dims.iter().zip(&labels) {
        c.m.emit_void(op::LABEL, &[*l]);
        let v = query(c, *d);
        phi.extend([v, *l]);
        c.m.emit_void(op::BRANCH, &[merge]);
    }
    c.m.emit_void(op::LABEL, &[merge]);
    c.m.emit(op::PHI, t, &phi)
}

/// Every texture dimension, in [`Dim`]'s order.
const ALL_DIMS: [Dim; 10] = [
    Dim::D1,
    Dim::D2,
    Dim::D3,
    Dim::Cube,
    Dim::Array1,
    Dim::Array2,
    Dim::ArrayCube,
    Dim::Ms2,
    Dim::ArrayMs2,
    Dim::Buffer,
];

/// TXQ of the texture at `h` viewed as `d`: the size at `lod` (TEX_HEADER_DIMENSION)
/// or the sample count without one.
fn txq_of(c: &mut Ctx, d: Dim, h: u32, nu: bool, lod: Option<u32>) -> u32 {
    let img = c.texture(Kind::Float, d, h, nu);
    let u = c.u32t();
    let i = c.tx_i32();
    let b = c.boolt();
    let zero = c.m.c_u32(0);
    let one = c.m.c_u32(1);
    if d == Dim::Buffer {
        return if lod.is_some() {
            let size = c.m.emit(op::IMAGE_QUERY_SIZE, i, &[img]);
            let width = c.m.emit(op::BITCAST, u, &[size]);
            c.tx_uvec4_of([width, one, zero, one])
        } else {
            c.tx_uvec4_of([zero, zero, one, zero])
        };
    }
    if let Some(lod) = lod {
        let n = d.size_len();
        let st = if n == 1 { i } else { c.m.t_vec(i, n as u32) };
        let (size, levels) = if d.ms() {
            (c.m.emit(op::IMAGE_QUERY_SIZE, st, &[img]), one)
        } else {
            let li = c.m.emit(op::IMAGE_QUERY_LEVELS, i, &[img]);
            let lu = c.m.emit(op::BITCAST, u, &[li]);
            let top = c.tx_op(op::I_SUB, lu, one);
            let cl = c.ext(u, glsl::U_MIN, &[lod, top]);
            let cli = c.m.emit(op::BITCAST, i, &[cl]);
            (c.m.emit(op::IMAGE_QUERY_SIZE_LOD, st, &[img, cli]), lu)
        };
        let ok = c.m.emit(op::U_LESS_THAN, b, &[lod, levels]);
        let mut parts = Vec::new();
        for k in 0..n {
            let x = if n == 1 {
                size
            } else {
                c.m.emit(op::COMPOSITE_EXTRACT, i, &[size, k as u32])
            };
            let x = c.m.emit(op::BITCAST, u, &[x]);
            parts.push(c.select(u, ok, x, zero));
        }
        if d == Dim::D1 {
            parts.push(c.select(u, ok, one, zero));
        }
        while parts.len() < 3 {
            parts.push(zero);
        }
        c.tx_uvec4_of([parts[0], parts[1], parts[2], levels])
    } else {
        let samples = if d.ms() {
            let si = c.m.emit(op::IMAGE_QUERY_SAMPLES, i, &[img]);
            c.m.emit(op::BITCAST, u, &[si])
        } else {
            one
        };
        c.tx_uvec4_of([zero, zero, samples, zero])
    }
}

const SURF_DIMS: [ImageDim; 6] = [
    ImageDim::D1,
    ImageDim::Buffer,
    ImageDim::Array1,
    ImageDim::D2,
    ImageDim::Array2,
    ImageDim::D3,
];

impl ImageDim {
    fn coords(self) -> usize {
        match self {
            ImageDim::D1 | ImageDim::Buffer => 1,
            ImageDim::Array1 | ImageDim::D2 => 2,
            ImageDim::Array2 | ImageDim::D3 => 3,
        }
    }
}

fn image_type(c: &mut Ctx, k: ImageKind, d: ImageDim) -> u32 {
    let st = match k {
        ImageKind::Float => c.f32t(),
        ImageKind::Sint => c.m.t_i32(),
        _ => c.u32t(),
    };
    let (dim, arrayed) = match d {
        ImageDim::D1 => (0, 0),
        ImageDim::Array1 => (0, 1),
        ImageDim::Buffer => (5, 0),
        ImageDim::D2 => (1, 0),
        ImageDim::Array2 => (1, 1),
        ImageDim::D3 => (2, 0),
    };
    match d {
        ImageDim::D1 | ImageDim::Array1 => c.cap(44),
        ImageDim::Buffer => c.cap(47),
        _ => {}
    }
    let format = if k == ImageKind::Atomic32 { 33 } else { 0 };
    c.m.t_image([st, dim, 0, arrayed, 0, 2, format])
}

/// The value of a formatted surface access's kind constant ([`TEXTURE_KIND_SPEC`] onwards) for an RGB9E5 image: the
/// access moves the image's 32-bit texels unchanged through its raw storage image. The console has no shared-exponent
/// surface encoder: a formatted store to an RGB9E5 surface writes the first data word as the texel and a formatted load
/// returns the texel as an R32UI load does, so a program packs and unpacks the format itself (a game's upscale pass
/// stores the RGB9E5 words of its scene that it packed in integer operations). Hosts give the format no storage image
/// (an RTX 3090 has no storage feature for it), so its raw 32-bit view is the image's only storage view.
pub const SURFACE_KIND_RGB9E5: u32 = 4;

/// Quantizes the float words `parts` of a formatted store to bound handle
/// `key` as the SM86 surface unit does (see [`SURFACE_FORMAT_SPEC`]).
fn surface_quantize(c: &mut Ctx, key: (u32, u32), parts: &mut [u32]) {
    let next = SURFACE_FORMAT_SPEC + c.iface.surface_formats.len() as u32;
    let id = *c.iface.surface_formats.entry(key).or_insert(next);
    let u = c.u32t();
    let f = c.f32t();
    let b = c.boolt();
    let fmt = c.m.spec_u32(0, id);
    let is = |c: &mut Ctx, v: u32| {
        let k = c.m.c_u32(v);
        c.m.spec_op(b, op::I_EQUAL, &[fmt, k])
    };
    let (u8f, s8f, u10f) = (is(c, 37), is(c, 38), is(c, 64));
    let kf = |c: &mut Ctx, v: f32| c.m.c_f32(v.to_bits());
    let pick = |c: &mut Ctx, a: f32, bb: f32, cc: f32| {
        let (x, y, z) = (kf(c, a), kf(c, bb), kf(c, cc));
        let t = c.m.emit(op::SELECT, f, &[s8f, y, z]);
        c.m.emit(op::SELECT, f, &[u8f, x, t])
    };
    let scale = pick(c, 255.0, 127.0, 1023.0);
    let inv = pick(c, 1.0 / 255.0, 1.0 / 127.0, 1.0 / 1023.0);
    let grid = pick(c, 4096.0, 2048.0, 16384.0);
    let ungrid = pick(c, 1.0 / 4096.0, 1.0 / 2048.0, 1.0 / 16384.0);
    let neg1 = kf(c, -1.0);
    let zero = kf(c, 0.0);
    let one = kf(c, 1.0);
    let half = kf(c, 0.5);
    let lo = c.m.emit(op::SELECT, f, &[s8f, neg1, zero]);
    let n8 = c.m.emit(op::LOGICAL_OR, b, &[u8f, s8f]);
    let any = c.m.emit(op::LOGICAL_OR, b, &[n8, u10f]);
    for (j, w) in parts.iter_mut().enumerate().take(4) {
        let x = c.m.emit(op::BITCAST, f, &[*w]);
        let nan = c.m.emit(op::IS_NAN, b, &[x]);
        let x = c.m.emit(op::SELECT, f, &[nan, zero, x]);
        let x = c.ext(f, 43, &[x, lo, one]);
        let a = c.ext(f, glsl::F_ABS, &[x]);
        let g = c.m.emit(op::F_MUL, f, &[a, grid]);
        let g = c.ext(f, glsl::TRUNC, &[g]);
        let q = c.m.emit(op::F_MUL, f, &[g, ungrid]);
        let cv = c.m.emit(op::F_MUL, f, &[q, scale]);
        let cv = c.m.emit(op::F_SUB, f, &[cv, half]);
        let code = c.ext(f, glsl::CEIL, &[cv]);
        let r = c.m.emit(op::F_MUL, f, &[code, inv]);
        let neg = c.m.emit(op::F_ORD_LESS_THAN, b, &[x, zero]);
        let nr = c.m.emit(op::F_NEGATE, f, &[r]);
        let r = c.m.emit(op::SELECT, f, &[neg, nr, r]);
        let r = c.m.emit(op::BITCAST, u, &[r]);
        let on = if j == 3 { n8 } else { any };
        *w = c.m.emit(op::SELECT, u, &[on, r, *w]);
    }
}

fn surface(c: &mut Ctx, i: &Inst) -> Res<()> {
    let w = c.fields;
    let tx = w.tex;
    let key = match tx.handle {
        Handle::Reg => None,
        Handle::Bound { bank, offset } => Some((bank, offset)),
        _ => return bad(format!("{} handle form", i.mnemonic)),
    };
    let formatted = matches!(i.mnemonic, "SULD" | "SUST") && i.has("P");
    let load = i.mnemonic == "SULD";
    let store = i.mnemonic == "SUST";
    let red = i.mnemonic == "SURED";
    let d = match SURF_DIMS.get(usize::from(tx.dim)) {
        Some(d) => *d,
        None => return bad("surface dimension"),
    };
    let (ra, rb, rd) = (w.ra, w.rb, w.rd);
    let h = match key {
        Some((bank, off)) => {
            c.iface.textures.insert((bank, off));
            c.iface.bound_images.insert((bank, off));
            c.load_cbuf(bank, i64::from(off))?
        }
        None => {
            let r = w.rc;
            if r == 255 {
                return bad("surface handle RZ");
            }
            c.load_reg(r)
        }
    };
    let nu = key.is_none();
    let reg_at = |c: &mut Ctx, base: u8, k: usize| -> Res<u32> {
        if base == 255 {
            return Ok(c.m.c_u32(0));
        }
        let r = usize::from(base) + k;
        if r >= 255 {
            return bad("surface operand past R254");
        }
        Ok(c.load_reg(r as u8))
    };
    let mut coords = Vec::new();
    for k in 0..d.coords() {
        let x = reg_at(c, ra, k)?;
        coords.push(x);
    }
    let size = if formatted || !tx.ba {
        1
    } else if !(load || store) {
        4
    } else {
        match tx.ty {
            0 | 1 => 1,
            2 | 3 => 2,
            5 => 8,
            6 => 16,
            _ => 4,
        }
    };
    if size > 1 {
        coords[0] = c.tx_opk(op::U_DIV, coords[0], size);
    }
    let ci: Vec<u32> = coords.iter().map(|&x| c.tx_as_i32(x)).collect();
    let coord = c.tx_ivec(&ci);
    if nu {
        c.cap(5301);
        c.cap(5309);
    }
    let idx = c.tx_opk(op::BITWISE_AND, h, 0xf_ffff);
    let idx = c.clamp_texture_id(idx);
    if !store && !red {
        c.no_fault();
    }
    if formatted {
        let n = match w.mask {
            1 => 1,
            3 => 2,
            15 => 4,
            _ => return bad("surface channels"),
        };
        let mut data = Vec::new();
        if store {
            for k in 0..n {
                let x = reg_at(c, rb, k)?;
                data.push(x);
            }
        }
        let packed = key.map(|key| {
            let next = TEXTURE_KIND_SPEC + c.iface.texture_kinds.len() as u32;
            let id = *c.iface.texture_kinds.entry(key).or_insert(next);
            let b = c.boolt();
            let kc = c.m.spec_u32(0, id);
            let p = c.m.c_u32(SURFACE_KIND_RGB9E5);
            c.m.spec_op(b, op::I_EQUAL, &[kc, p])
        });
        let (lp, ln, lm) = (c.m.id(), c.m.id(), c.m.id());
        let vars: [u32; 4] = std::array::from_fn(|_| {
            let v = c.m.id();
            c.locals.push(v);
            v
        });
        let put = |c: &mut Ctx, v: u32| {
            let u = c.u32t();
            for (k, &var) in vars.iter().enumerate() {
                let x = c.m.emit(op::COMPOSITE_EXTRACT, u, &[v, k as u32]);
                c.m.emit_void(op::STORE, &[var, x]);
            }
        };
        let vp = if let Some(is_p) = packed {
            c.m.emit_void(op::SELECTION_MERGE, &[lm, 0]);
            c.m.emit_void(op::BRANCH_CONDITIONAL, &[is_p, lp, ln]);
            c.m.emit_void(op::LABEL, &[lp]);
            let ty = image_type(c, ImageKind::Raw32, d);
            let img = c.descriptor(image_binding(ImageKind::Raw32, d), ty, idx, nu);
            let t4 = c.tx_uvec4();
            let v = if load {
                c.cap(55);
                let r = c.m.emit(op::IMAGE_READ, t4, &[img, coord]);
                let u = c.u32t();
                let w = c.m.emit(op::COMPOSITE_EXTRACT, u, &[r, 0]);
                let zero = c.m.c_u32(0);
                let one = c.m.c_u32(1);
                c.tx_uvec4_of([w, zero, zero, one])
            } else {
                c.cap(56);
                let zero = c.m.c_u32(0);
                let w = data.first().copied().unwrap_or(zero);
                let uv = c.tx_uvec4_of([w, zero, zero, zero]);
                c.m.emit_void(op::IMAGE_WRITE, &[img, coord, uv]);
                uv
            };
            put(c, v);
            c.m.emit_void(op::BRANCH, &[lm]);
            c.m.emit_void(op::LABEL, &[ln]);
            Some(())
        } else {
            None
        };
        let v = c.by_kind(key, true, None, &mut |c, k| {
            let ik = match k {
                Kind::Float => ImageKind::Float,
                Kind::Sint => ImageKind::Sint,
                Kind::Uint => ImageKind::Uint,
            };
            let ty = image_type(c, ik, d);
            let img = c.descriptor(image_binding(ik, d), ty, idx, nu);
            let st = c.sampled_type(k);
            let t = c.m.t_vec(st, 4);
            if load {
                c.cap(55);
                let r = c.m.emit(op::IMAGE_READ, t, &[img, coord]);
                Ok(c.texel_bits(r, k))
            } else {
                c.cap(56);
                let zero = c.m.c_u32(0);
                let mut parts = data.clone();
                while parts.len() < 4 {
                    parts.push(zero);
                }
                if c.host.rdna_exact
                    && k == Kind::Float
                    && let Some(key) = key
                {
                    surface_quantize(c, key, &mut parts);
                }
                let uv = c.tx_uvec4_of([parts[0], parts[1], parts[2], parts[3]]);
                let tv = if k == Kind::Uint {
                    uv
                } else {
                    c.m.emit(op::BITCAST, t, &[uv])
                };
                c.m.emit_void(op::IMAGE_WRITE, &[img, coord, tv]);
                Ok(uv)
            }
        })?;
        let v = match vp {
            Some(()) => {
                put(c, v);
                c.m.emit_void(op::BRANCH, &[lm]);
                c.m.emit_void(op::LABEL, &[lm]);
                let u = c.u32t();
                let parts = vars.map(|var| c.m.emit(op::LOAD, u, &[var]));
                c.tx_uvec4_of(parts)
            }
            None => v,
        };
        if load {
            let u = c.u32t();
            for k in 0..n {
                let x = c.m.emit(op::COMPOSITE_EXTRACT, u, &[v, k as u32]);
                c.store_reg(tuple_reg(rd, k as u32)?, x);
            }
        }
        return Ok(());
    }
    if load || store {
        let t = tx.ty;
        let (ik, n) = match t {
            0 | 1 => (ImageKind::Raw8, 1),
            2 | 3 => (ImageKind::Raw16, 1),
            4 => (ImageKind::Raw32, 1),
            5 => (ImageKind::Raw64, 2),
            6 => (ImageKind::Raw128, 4),
            _ => return bad("surface type"),
        };
        let ty = image_type(c, ik, d);
        let img = c.descriptor(image_binding(ik, d), ty, idx, nu);
        let t4 = c.tx_uvec4();
        let u = c.u32t();
        if load {
            c.cap(55);
            let r = c.m.emit(op::IMAGE_READ, t4, &[img, coord]);
            for k in 0..n {
                let mut x = c.m.emit(op::COMPOSITE_EXTRACT, u, &[r, k as u32]);
                if t == 1 || t == 3 {
                    let i = c.tx_i32();
                    let xi = c.tx_as_i32(x);
                    let o = c.m.c_u32(0);
                    let wd = c.m.c_u32(if t == 1 { 8 } else { 16 });
                    let s = c.m.emit(op::BIT_FIELD_S_EXTRACT, i, &[xi, o, wd]);
                    x = c.m.emit(op::BITCAST, u, &[s]);
                }
                c.store_reg(tuple_reg(rd, k as u32)?, x);
            }
        } else {
            c.cap(56);
            let zero = c.m.c_u32(0);
            let mut parts = Vec::new();
            for k in 0..n {
                parts.push(reg_at(c, rb, k)?);
            }
            while parts.len() < 4 {
                parts.push(zero);
            }
            let uv = c.tx_uvec4_of([parts[0], parts[1], parts[2], parts[3]]);
            c.m.emit_void(op::IMAGE_WRITE, &[img, coord, uv]);
        }
        return Ok(());
    }
    let aop = tx.atom;
    let ty = tx.ty;
    if !matches!(ty, 0 | 1) {
        return bad("SUATOM type");
    }
    let signed = ty == 1;
    let opc = match aop {
        _ if i.has("CAS") => op::ATOMIC_COMPARE_EXCHANGE,
        0 => op::ATOMIC_I_ADD,
        1 if signed => op::ATOMIC_S_MIN,
        1 => op::ATOMIC_U_MIN,
        2 if signed => op::ATOMIC_S_MAX,
        2 => op::ATOMIC_U_MAX,
        5 => op::ATOMIC_AND,
        6 => op::ATOMIC_OR,
        7 => op::ATOMIC_XOR,
        8 => op::ATOMIC_EXCHANGE,
        _ => return bad("SUATOM operation"),
    };
    let ity = image_type(c, ImageKind::Atomic32, d);
    let ptr = c.descriptor_ptr(image_binding(ImageKind::Atomic32, d), ity, idx, nu);
    let u = c.u32t();
    let pt = c.m.t_ptr(IMAGE_CLASS, u);
    let zero = c.m.c_u32(0);
    let tp = c.m.emit(op::IMAGE_TEXEL_POINTER, pt, &[ptr, coord, zero]);
    if nu {
        c.m.deco(tp, NON_UNIFORM, &[]);
    }
    let data = reg_at(c, rb, 0)?;
    let scope = c.m.c_u32(1);
    let r = if opc == op::ATOMIC_COMPARE_EXCHANGE {
        let replacement = reg_at(c, rb, 1)?;
        c.m.emit(opc, u, &[tp, scope, zero, zero, replacement, data])
    } else {
        c.m.emit(opc, u, &[tp, scope, zero, data])
    };
    if !red && rd != 255 {
        c.store_reg(rd, r);
    }
    Ok(())
}

/// A texture handle loaded from guest memory: the 32-bit word at the
/// offset [`HandleLoad::ops`] computes past the base of storage buffer slot
/// [`HandleLoad::slot`] of the program's stage. The ops are a postfix
/// program over sets of 32-bit values (see the `HOP_*` codes), each
/// `[code, a, b]`; a set stands for every value the offset may have.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct HandleLoad {
    pub slot: u32,
    pub ops: Vec<[u32; 3]>,
}

/// Pushes the constant `a`.
pub const HOP_IMM: u32 = 0;
/// Pushes the word of constant bank `a` at byte `b`.
pub const HOP_CBUF: u32 = 1;
/// Pops c, b, a; pushes LOP3 with truth table `a` (bit `x<<2|y<<1|z`).
pub const HOP_LOP3: u32 = 2;
/// Pops two values; pushes their sum (mod 2^32).
pub const HOP_ADD: u32 = 3;
/// Pops one; pushes its negation (mod 2^32).
pub const HOP_NEG: u32 = 4;
/// Pops one; pushes it shifted left by `a` (below 32).
pub const HOP_SHL: u32 = 5;
/// Pops two; pushes their product (mod 2^32).
pub const HOP_MUL: u32 = 6;
/// Pops `a` sets; pushes their union.
pub const HOP_UNION: u32 = 7;
/// Pushes every 32-bit value: a value the walk cannot name (a load from
/// memory, a program input, an op with no `HOP_*` code).
pub const HOP_ANY: u32 = 8;

/// Most ops of one [`HandleLoad`] offset; more is untraced.
const HANDLE_OPS: usize = 96;

impl Prep {
    /// Writers of `r` (a uniform register with `uniform`) that may reach
    /// instruction `k`, walking past guarded ones. `None` when a path
    /// reaches the program's entry or the control flow is not followed.
    fn writers_of(&self, k: usize, r: u8, uniform: bool) -> Option<Vec<usize>> {
        let preds = self.preds.as_ref()?;
        let names = |j: usize| {
            if uniform {
                self.uwrites[j].contains(&r)
            } else {
                self.writes[j].contains(&r)
            }
        };
        let mut seen = vec![false; preds.len()];
        let mut todo = vec![k];
        let mut out = Vec::new();
        while let Some(at) = todo.pop() {
            if preds[at].is_empty() {
                return None;
            }
            for &j in &preds[at] {
                if std::mem::replace(&mut seen[j], true) {
                    continue;
                }
                if !names(j) {
                    todo.push(j);
                    continue;
                }
                out.push(j);
                if self.insts[j].guard.is_some() {
                    todo.push(j);
                }
            }
        }
        out.sort_unstable();
        Some(out)
    }

    /// The loads from guest memory the handle in `r` (uniform with
    /// `uniform`) before instruction `k` comes from, following register
    /// copies; `None` when any source is something else.
    pub(crate) fn handle_loads(
        &self,
        k: usize,
        r: u8,
        uniform: bool,
        stage: Stage,
    ) -> Option<Vec<HandleLoad>> {
        let mut out = Vec::new();
        self.handle_loads_in(k, r, uniform, stage, &mut out, 0)?;
        out.sort();
        out.dedup();
        Some(out)
    }

    fn handle_loads_in(
        &self,
        k: usize,
        r: u8,
        uniform: bool,
        stage: Stage,
        out: &mut Vec<HandleLoad>,
        depth: u32,
    ) -> Option<()> {
        if depth > 8 || (uniform && r == 63) || (!uniform && r == 255) {
            return None;
        }
        for j in self.writers_of(k, r, uniform)? {
            let i = &self.insts[j];
            let src = |o: Option<&Operand>| match o {
                Some(Operand::Reg(s, m)) if !m.neg && !m.not && !m.abs => Some((*s, false)),
                Some(Operand::UReg(s, m)) if !m.neg && !m.not && !m.abs => Some((*s, true)),
                _ => None,
            };
            let dst_ok = match i.ops.first() {
                Some(Operand::Reg(d, _)) => !uniform && *d == r,
                Some(Operand::UReg(d, _)) => uniform && *d == r,
                _ => false,
            };
            match i.mnemonic {
                "R2UR" | "UMOV" | "MOV"
                    if dst_ok && i.ops.len() == 2
                        || (i.mnemonic == "MOV"
                            && dst_ok
                            && i.ops.len() == 3
                            && imm_of(&i.ops[2]) == Some(0xf)) =>
                {
                    let (s, u) = src(i.ops.get(1))?;
                    self.handle_loads_in(j, s, u, stage, out, depth + 1)?;
                }
                "LDG" if !uniform => {
                    let Some(Operand::Reg(d, _)) = i.ops.first() else {
                        return None;
                    };
                    let mut words = 1u8;
                    for m in &i.mods {
                        match *m {
                            "64" => words = 2,
                            "128" => words = 4,
                            "U8" | "S8" | "U16" | "S16" => return None,
                            _ => {}
                        }
                    }
                    if r < *d || r - *d >= words {
                        return None;
                    }
                    let Some(Operand::Sym(s)) = i.ops.get(1) else {
                        return None;
                    };
                    let a = super::mem::parse_addr(s, true).ok()?;
                    let u = a.ureg?;
                    if a.shift != 0 {
                        return None;
                    }
                    // The base: the pair a ULDC.64 loads from a slot row of c[0].
                    let ws = self.writers_of(j, u, true)?;
                    let [w] = ws.as_slice() else { return None };
                    if !self.uwrites[*w].contains(&(u + 1)) || self.insts[*w].guard.is_some() {
                        return None;
                    }
                    let l = self.loads[*w]?;
                    if !l.uniform
                        || l.bank != 0
                        || l.indexed
                        || l.dst != u
                        || l.words != 2
                        || l.offset % 16 != 0
                    {
                        return None;
                    }
                    let first = super::mem::slots::slot_row(stage)?;
                    let row = u32::try_from(l.offset / 16).ok()?;
                    if !(first..first + super::mem::slots::STORAGE_SLOTS).contains(&row) {
                        return None;
                    }
                    let add = a.offset + 4 * i64::from(r - *d);
                    let mut ops = Vec::new();
                    match a.reg {
                        Some((rr, false)) => {
                            self.int_value(j, rr, false, &mut ops, 0)?;
                            ops.push([HOP_IMM, add as u32, 0]);
                            ops.push([HOP_ADD, 0, 0]);
                        }
                        None => ops.push([HOP_IMM, add as u32, 0]),
                        _ => return None,
                    }
                    if ops.len() > HANDLE_OPS {
                        return None;
                    }
                    out.push(HandleLoad {
                        slot: row - first,
                        ops,
                    });
                }
                _ => return None,
            }
        }
        Some(())
    }

    /// Pushes the ops of the values `r` (uniform with `uniform`) may hold
    /// before instruction `k`: [`HOP_ANY`] for a value made by anything but
    /// constant bank words, constants and the integer ops the `HOP_*`
    /// codes have. `None` only past [`HANDLE_OPS`].
    fn int_value(
        &self,
        k: usize,
        r: u8,
        uniform: bool,
        ops: &mut Vec<[u32; 3]>,
        depth: u32,
    ) -> Option<()> {
        let mark = ops.len();
        if self.int_value_in(k, r, uniform, ops, depth).is_none() {
            ops.truncate(mark);
            ops.push([HOP_ANY, 0, 0]);
        }
        (ops.len() <= HANDLE_OPS).then_some(())
    }

    fn int_value_in(
        &self,
        k: usize,
        r: u8,
        uniform: bool,
        ops: &mut Vec<[u32; 3]>,
        depth: u32,
    ) -> Option<()> {
        if (uniform && r == 63) || (!uniform && r == 255) {
            ops.push([HOP_IMM, 0, 0]);
            return Some(());
        }
        if depth > 12 || ops.len() > HANDLE_OPS {
            return None;
        }
        let ws = self.writers_of(k, r, uniform)?;
        for &j in &ws {
            self.int_writer(j, r, uniform, ops, depth)?;
        }
        if ws.len() > 1 {
            ops.push([HOP_UNION, ws.len() as u32, 0]);
        }
        Some(())
    }

    /// The ops of one operand's value at instruction `j`.
    fn int_operand(
        &self,
        j: usize,
        o: &Operand,
        ops: &mut Vec<[u32; 3]>,
        depth: u32,
    ) -> Option<()> {
        let neg = match o {
            Operand::Reg(s, m) | Operand::UReg(s, m) => {
                if m.not || m.abs {
                    return None;
                }
                self.int_value(j, *s, matches!(o, Operand::UReg(..)), ops, depth + 1)?;
                m.neg
            }
            Operand::Int(v) => {
                ops.push([HOP_IMM, *v as u32, 0]);
                false
            }
            Operand::Hex(v) => {
                ops.push([HOP_IMM, *v as u32, 0]);
                false
            }
            Operand::CBuf {
                bank: crate::inst::CBank::Imm(b),
                index: None,
                offset,
                mods,
                ..
            } => {
                if mods.not || mods.abs || offset % 4 != 0 {
                    return None;
                }
                ops.push([HOP_CBUF, *b, u32::try_from(*offset).ok()?]);
                mods.neg
            }
            _ => return None,
        };
        if neg {
            ops.push([HOP_NEG, 0, 0]);
        }
        Some(())
    }

    fn int_writer(
        &self,
        j: usize,
        r: u8,
        uniform: bool,
        ops: &mut Vec<[u32; 3]>,
        depth: u32,
    ) -> Option<()> {
        let i = &self.insts[j];
        if let Some(l) = self.loads[j] {
            if l.indexed || l.uniform != uniform || r < l.dst || r - l.dst >= l.words {
                return None;
            }
            let at = l.offset + 4 * i64::from(r - l.dst);
            ops.push([HOP_CBUF, l.bank, u32::try_from(at).ok()?]);
            return Some(());
        }
        match i.ops.first() {
            Some(Operand::Reg(d, _)) if !uniform && *d == r => {}
            Some(Operand::UReg(d, _)) if uniform && *d == r => {}
            _ => return None,
        }
        // Sources past the destination, with no predicate operands (carry
        // outputs or inputs make the value depend on more than this).
        let srcs: Vec<&Operand> = i.ops[1..].iter().collect();
        if srcs
            .iter()
            .any(|o| matches!(o, Operand::Pred(..) | Operand::UPred(..)))
            && !matches!(i.mnemonic, "SEL" | "USEL" | "LOP3" | "ULOP3")
        {
            return None;
        }
        let only = |allowed: &[&str]| i.mods.iter().all(|m| allowed.contains(m));
        match (i.mnemonic, srcs.as_slice()) {
            ("MOV" | "UMOV" | "R2UR", [v]) if i.mods.is_empty() => {
                self.int_operand(j, v, ops, depth)
            }
            ("MOV" | "UMOV", [v, m]) if i.mods.is_empty() && imm_of(m) == Some(0xf) => {
                self.int_operand(j, v, ops, depth)
            }
            ("IADD3" | "UIADD3", [a, b, c]) if i.mods.is_empty() => {
                self.int_operand(j, a, ops, depth)?;
                self.int_operand(j, b, ops, depth)?;
                ops.push([HOP_ADD, 0, 0]);
                self.int_operand(j, c, ops, depth)?;
                ops.push([HOP_ADD, 0, 0]);
                Some(())
            }
            (
                "LOP3" | "ULOP3",
                [
                    a,
                    b,
                    c,
                    lut,
                    Operand::Pred(7, true) | Operand::UPred(7, true),
                ],
            ) if only(&["LUT"]) => {
                let lut = imm_of(lut)?;
                self.int_operand(j, a, ops, depth)?;
                self.int_operand(j, b, ops, depth)?;
                self.int_operand(j, c, ops, depth)?;
                ops.push([HOP_LOP3, lut & 0xff, 0]);
                Some(())
            }
            ("SHF" | "USHF", [a, s, Operand::Reg(255, _) | Operand::UReg(63, _)])
                if only(&["L", "U32"]) && i.has("L") =>
            {
                let s = imm_of(s).filter(|&s| s < 32)?;
                self.int_operand(j, a, ops, depth)?;
                ops.push([HOP_SHL, s, 0]);
                Some(())
            }
            ("LEA" | "ULEA", [a, b, s]) if i.mods.is_empty() => {
                let s = imm_of(s).filter(|&s| s < 32)?;
                self.int_operand(j, a, ops, depth)?;
                ops.push([HOP_SHL, s, 0]);
                self.int_operand(j, b, ops, depth)?;
                ops.push([HOP_ADD, 0, 0]);
                Some(())
            }
            ("IMAD" | "UIMAD", [a, b, c]) if only(&["MOV", "SHL", "U32", "IADD"]) => {
                self.int_operand(j, a, ops, depth)?;
                self.int_operand(j, b, ops, depth)?;
                ops.push([HOP_MUL, 0, 0]);
                self.int_operand(j, c, ops, depth)?;
                ops.push([HOP_ADD, 0, 0]);
                Some(())
            }
            // Either source, whatever the predicate.
            ("SEL" | "USEL", [a, b, Operand::Pred(..) | Operand::UPred(..)])
                if i.mods.is_empty() =>
            {
                self.int_operand(j, a, ops, depth)?;
                self.int_operand(j, b, ops, depth)?;
                ops.push([HOP_UNION, 2, 0]);
                Some(())
            }
            _ => None,
        }
    }
}
