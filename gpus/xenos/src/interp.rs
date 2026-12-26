//! A reference CPU interpreter of one Xenos shader invocation, on `f32`
//! registers: the oracle the shader translator's known-answer tests compare
//! against. It is not a run-time path; relift never interprets guest code
//! at run time.
//!
//! The semantics are the documented behaviour of each opcode in Xenia's
//! `src/xenia/gpu/ucode.h` and `shader_interpreter.cc` (facts only, no
//! code). Every numeric choice is listed here with its source:
//!
//! - Multiplication follows the Direct3D 9 legacy rule: if either factor is
//!   ±0 (or a denormal, flushed to ±0 on read) the product is +0, even
//!   against infinity or NaN. It applies to `MULv`, `MULADDv`, the dot
//!   products, `DSTv`, `MULs`, `MUL_PREVs`, `MUL_PREV2s` and `MUL_CONST`.
//!   Source: Xenia `ucode.h` (R5xx Acceleration 8.7.5 "Legacy multiply
//!   behavior", tested on Adreno 200). [`legacy_mul`].
//! - `MULADDv` rounds the product before the addition (not fused), and the
//!   addition is done even for a zero product, so `0 * x + -0` is +0.
//!   Source: Xenia `ucode.h` (GCN `v_mad_legacy_f32`) and its interpreter.
//!   Xenia's `kMad` note says the leaked `sq_alu` model fuses; the
//!   unfused rule is the one Xenia runs games with.
//! - Dot products sum the legacy products in X, Y, Z, W order starting from
//!   +0. Source: Xenia's interpreter (MSDN order).
//! - Every operand is read with denormals flushed to a zero of the same
//!   sign, then `|x|`, then negation. Source: Xenia's interpreter.
//! - `abs_constants` takes `|x|` of every constant operand, vector and
//!   scalar (Xenia `ucode.h`; Xenia's interpreter applies it to none). The
//!   temporary of `MUL/ADD/SUB_CONST` takes no `|x|` but the negation
//!   (Xenia's interpreter).
//! - `MAX` is `a >= b ? a : b` and `MIN` is `a < b ? a : b`, so a NaN in
//!   either operand gives `b`. The same comparison picks `MAXA*`'s result.
//!   Source: Xenia `ucode.h` (Direct3D 9 rule).
//! - `MAX4v` uses `>=` in X, Y, Z, W priority (Xenia `ucode.h` notes the
//!   leaked `sq_alu` uses `>`; MSDN, R600 and GCN use `>=`).
//! - `RECIP_*` and `RECIPSQ_*` of exactly 1 give exactly 1. Otherwise the
//!   IEEE forms give `1 / x` and `1 / sqrt(x)`, so 0 gives +inf and -0
//!   gives -inf; `*_CLAMP` turns ±inf into ±`f32::MAX`, `*_FF` into ±0.
//!   Source: Xenia `ucode.h`.
//! - `LOG_IEEE` of 1 is 0, of ±0 is -inf, of a negative is NaN;
//!   `LOG_CLAMP` turns -inf into -`f32::MAX`. `EXP_IEEE` is `2^x` (0 gives
//!   exactly 1). Source: Xenia `ucode.h`.
//! - `SIN` and `COS` take radians over the whole `f32` range, computed with
//!   Rust's `f32::sin` and `f32::cos` (Xenia `ucode.h`: `sin(src0.a)`). The
//!   console's accuracy outside [-π, π] is undocumented; known-answer tests
//!   compare inside that range only.
//! - `MAXA*` set `a0 = clamp(floor(x + 0.5), -256, 255)`, `MAXASFs` without
//!   the 0.5; NaN gives -256 (MSDN's clamp, quoted in Xenia `ucode.h`).
//! - Clamping (`vector_clamp`, `scalar_clamp`) saturates to [0, 1] with NaN
//!   giving 0, applied after the previous-scalar register is updated, so
//!   `ps` keeps the unclamped value (Xenia's interpreter).
//! - The vector and scalar operations of an ALU instruction are co-issued:
//!   both read their operands, `a0`, `aL` and `ps` before either writes.
//!   When both set `a0` or the predicate, the scalar value is kept.
//! - A predicated ALU instruction whose predicate fails changes nothing,
//!   `ps` included (Xenia `ucode.h`).
//! - `aL` is `iteration * step + start` of the innermost loop, clamped to
//!   [-256, 256] (Xenia, from the leaked sequencer specification); it is 0
//!   outside loops. Relative temporaries wrap modulo 64; relative constants
//!   outside the caller's constant slice read 0.
//! - A conditional `*_END` exec whose condition fails runs nothing and does
//!   not end the program; `RETURN` outside a call does nothing (Xenia's
//!   interpreter).
//! - A repeat `LOOP_START` resumes the iteration count the last loop at the
//!   same depth left (Xenia's per-depth iterator).
//! - Loops or calls nesting past 4 levels, running past the last CF
//!   instruction and a mini vertex fetch before any full one are [`Stop`]s,
//!   not silent skips as in Xenia's interpreter.
//! - The serialize, yield and predicate-clean bits, `ALLOC` and
//!   `MARK_VS_FETCH_DONE` change no register value and are ignored.

use crate::decode::{Program, Slot};
use crate::isa::{
    Alu, Cf, DstSel, ExecCond, Export, Fetch, FetchOp, ScalarArgs, ScalarOp, TextureFetch,
    VectorOp, VertexFetch,
};
use std::collections::BTreeMap;
use std::fmt;

/// Where a vertex fetch reads: element dword `base + index * stride +
/// fetch.offset` of vertex fetch constant `constant`. A mini fetch gets
/// the constant, stride and index of the last full fetch.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct VertexAddress {
    pub constant: u32,
    pub stride: u32,
    /// `floor(src + 0.5)` for a rounded index, else `floor(src)`, converted
    /// with saturation (NaN gives 0).
    pub index: i32,
}

/// The caller's memory and texture units.
pub trait Fetcher {
    /// The element a vertex fetch reads, converted from `fetch.format`
    /// with its signedness, normalization and `exp_adjust` applied. The
    /// interpreter applies `fetch.dst_sel`.
    fn vertex(&mut self, fetch: &VertexFetch, at: VertexAddress) -> [f32; 4];

    /// A texture fetch or texture-unit operation at the three source
    /// components `fetch.src_comp` names. `None` writes nothing (the
    /// `SET_*` operations). The interpreter applies `fetch.dst_sel`.
    fn texture(&mut self, fetch: &TextureFetch, coords: [f32; 3]) -> Option<[f32; 4]>;
}

/// A [`Fetcher`] with no memory: every fetch that returns data returns
/// zero (as Xenia's interpreter does for textures); `SET_*` returns
/// nothing.
pub struct NoFetch;

impl Fetcher for NoFetch {
    fn vertex(&mut self, _: &VertexFetch, _: VertexAddress) -> [f32; 4] {
        [0.0; 4]
    }

    fn texture(&mut self, fetch: &TextureFetch, _: [f32; 3]) -> Option<[f32; 4]> {
        match fetch.op {
            FetchOp::SetTexLod | FetchOp::SetGradientsH | FetchOp::SetGradientsV => None,
            _ => Some([0.0; 4]),
        }
    }
}

/// The state an invocation starts from.
#[derive(Clone, Debug)]
pub struct Inputs<'a> {
    /// Temporary registers at entry (the vertex index in `R0.x`, a pixel
    /// shader's interpolants in its first registers).
    pub regs: [[f32; 4]; 64],
    /// The stage's float constants; an index outside reads zero.
    pub consts: &'a [[f32; 4]],
    /// Bool constants: bool `i` is bit `i & 31` of word `i >> 5`.
    pub bools: [u32; 8],
    /// Loop constants: count in bits 0..8, `aL` start in 8..16, signed
    /// step in 16..24.
    pub loops: [u32; 32],
    /// The most CF instructions to run before [`Stop::StepLimit`].
    pub step_limit: usize,
}

impl Default for Inputs<'_> {
    fn default() -> Self {
        Inputs {
            regs: [[0.0; 4]; 64],
            consts: &[],
            bools: [0; 8],
            loops: [0; 32],
            step_limit: 1 << 20,
        }
    }
}

/// Why an invocation stopped without finishing.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stop {
    /// Control reached CF index `.0`, past the program.
    RanPastCf(usize),
    StepLimit,
    LoopDepth,
    CallDepth,
    /// `LOOP_END` with no loop running.
    LoopUnderflow,
    /// A mini vertex fetch ran before any full one.
    MiniFetchFirst,
    /// An exec reaches slot `.0`, which holds no ALU or fetch instruction.
    EmptySlot(usize),
}

impl fmt::Display for Stop {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Stop::RanPastCf(i) => write!(f, "control reached cf {i}, past the program"),
            Stop::StepLimit => write!(f, "step limit reached"),
            Stop::LoopDepth => write!(f, "loops nest past 4"),
            Stop::CallDepth => write!(f, "calls nest past 4"),
            Stop::LoopUnderflow => write!(f, "LOOP_END outside a loop"),
            Stop::MiniFetchFirst => write!(f, "mini vertex fetch before a full one"),
            Stop::EmptySlot(s) => write!(f, "exec reaches slot {s}, which is no instruction"),
        }
    }
}

impl std::error::Error for Stop {}

/// The result of an invocation.
#[derive(Clone, Debug, PartialEq)]
pub struct Outcome {
    /// Each export register written: its value and the components written.
    pub exports: BTreeMap<u32, ([f32; 4], u32)>,
    pub killed: bool,
    pub regs: [[f32; 4]; 64],
    pub predicate: bool,
    pub a0: i32,
    pub previous_scalar: f32,
    /// ALU and fetch instructions run (predicated-off ones not counted).
    pub instructions: usize,
}

impl Outcome {
    /// The value of an export, by role.
    pub fn export(&self, stage: crate::isa::Stage, e: Export) -> Option<[f32; 4]> {
        (0..64)
            .find(|&r| Export::from_reg(stage, r) == Some(e))
            .and_then(|r| self.exports.get(&r))
            .map(|v| v.0)
    }
}

#[derive(Clone, Copy, Default)]
struct Loop {
    count: u32,
    start: i32,
    step: i32,
    iter: u32,
}

struct State<'a, 'b> {
    inp: &'b Inputs<'a>,
    out: Outcome,
    loops: Vec<Loop>,
    iters: [u32; 4],
    calls: Vec<usize>,
    last_full: Option<VertexAddress>,
}

/// A denormal flushed to a zero of the same sign.
pub fn flush(x: f32) -> f32 {
    if x.is_subnormal() {
        0.0f32.copysign(x)
    } else {
        x
    }
}

/// The Direct3D 9 legacy product: +0 when either factor is ±0, else the
/// IEEE product.
pub fn legacy_mul(a: f32, b: f32) -> f32 {
    if a == 0.0 || b == 0.0 { 0.0 } else { a * b }
}

fn saturate(x: f32) -> f32 {
    if x >= 1.0 {
        1.0
    } else if x > 0.0 {
        x
    } else {
        0.0
    }
}

fn max(a: f32, b: f32) -> f32 {
    if a >= b { a } else { b }
}

fn min(a: f32, b: f32) -> f32 {
    if a < b { a } else { b }
}

fn b2f(x: bool) -> f32 {
    if x { 1.0 } else { 0.0 }
}

fn a0_clamp(x: f32) -> i32 {
    if x >= -256.0 {
        x.min(255.0) as i32
    } else {
        -256
    }
}

fn modify(x: f32, abs: bool, neg: bool) -> f32 {
    let x = flush(x);
    let x = if abs { x.abs() } else { x };
    if neg { -x } else { x }
}

impl State<'_, '_> {
    fn al(&self) -> i32 {
        match self.loops.last() {
            Some(l) => (l.iter as i32)
                .wrapping_mul(l.step)
                .wrapping_add(l.start)
                .clamp(-256, 256),
            None => 0,
        }
    }

    fn temp_index(&self, reg: u32, rel: bool) -> usize {
        let r = reg as i32 + if rel { self.al() } else { 0 };
        (r & 63) as usize
    }

    fn constant(&self, index: u32, rel: bool, a0: bool) -> [f32; 4] {
        let mut i = i64::from(index);
        if rel {
            i += i64::from(if a0 { self.out.a0 } else { self.al() });
        }
        usize::try_from(i)
            .ok()
            .and_then(|i| self.inp.consts.get(i))
            .copied()
            .unwrap_or([0.0; 4])
    }

    fn raw_operand(&self, a: &Alu, i: usize) -> ([f32; 4], bool) {
        let s = &a.src[i];
        if s.temp {
            let r = self.temp_index(s.temp_index(), s.temp_relative());
            (self.out.regs[r], s.temp_abs())
        } else {
            (
                self.constant(s.reg, a.const_relative(i), a.const_a0),
                a.abs_constants,
            )
        }
    }

    fn operand(&self, a: &Alu, i: usize) -> [f32; 4] {
        let (v, abs) = self.raw_operand(a, i);
        let s = &a.src[i];
        std::array::from_fn(|k| modify(v[s.component(k as u32) as usize], abs, s.negate))
    }

    fn scalar_operands(&self, a: &Alu) -> [f32; 2] {
        let s = &a.src[2];
        match a.scalar_op.args() {
            ScalarArgs::None => [0.0; 2],
            ScalarArgs::A | ScalarArgs::AB => {
                let (v, abs) = self.raw_operand(a, 2);
                [3, 0].map(|k| modify(v[s.component(k) as usize], abs, s.negate))
            }
            ScalarArgs::ConstTemp => {
                let c = self.constant(s.reg, a.const_relative(2), a.const_a0);
                let t = self.out.regs[a.scalar_const_temp() as usize];
                [
                    modify(c[s.component(3) as usize], a.abs_constants, s.negate),
                    modify(t[s.component(0) as usize], false, s.negate),
                ]
            }
        }
    }

    fn alu(&mut self, a: &Alu) {
        let n = a.vector_op.sources();
        let mut v = [[0.0f32; 4]; 3];
        for (i, o) in v.iter_mut().enumerate().take(n) {
            *o = self.operand(a, i);
        }
        let [sa, sb] = self.scalar_operands(a);
        let ps = self.out.previous_scalar;
        let vr = vector(a.vector_op, &v);
        let sr = scalar(a.scalar_op, sa, sb, ps);
        for p in [vr.pred, sr.pred].into_iter().flatten() {
            self.out.predicate = p;
        }
        for x in [vr.a0, sr.a0].into_iter().flatten() {
            self.out.a0 = x;
        }
        self.out.killed |= vr.kill || sr.kill;
        self.out.previous_scalar = sr.value;
        let vval = if a.vector_clamp {
            vr.value.map(saturate)
        } else {
            vr.value
        };
        let sval = if a.scalar_clamp {
            saturate(sr.value)
        } else {
            sr.value
        };
        if a.export {
            if a.vector_write() | a.scalar_write() | a.export_one() | a.export_zero() == 0 {
                return;
            }
            let e = self
                .out
                .exports
                .entry(a.vector_dest)
                .or_insert(([0.0; 4], 0));
            for (k, slot) in e.0.iter_mut().enumerate() {
                let bit = 1 << k;
                let val = if a.vector_write() & bit != 0 {
                    vval[k]
                } else if a.scalar_write() & bit != 0 {
                    sval
                } else if a.export_one() & bit != 0 {
                    1.0
                } else if a.export_zero() & bit != 0 {
                    0.0
                } else {
                    continue;
                };
                *slot = val;
                e.1 |= bit;
            }
            return;
        }
        let vd = self.temp_index(a.vector_dest, a.vector_dest_rel);
        let sd = self.temp_index(a.scalar_dest, a.scalar_dest_rel);
        for (k, x) in vval.iter().enumerate() {
            if (a.vector_mask >> k) & 1 != 0 {
                self.out.regs[vd][k] = *x;
            }
        }
        for (k, x) in self.out.regs[sd].iter_mut().enumerate() {
            if (a.scalar_mask >> k) & 1 != 0 {
                *x = sval;
            }
        }
    }

    fn store(&mut self, dst: u32, rel: bool, sel: &[DstSel; 4], v: [f32; 4]) {
        let r = self.temp_index(dst, rel);
        for (k, s) in sel.iter().enumerate() {
            self.out.regs[r][k] = match s {
                DstSel::X => v[0],
                DstSel::Y => v[1],
                DstSel::Z => v[2],
                DstSel::W => v[3],
                DstSel::Zero => 0.0,
                DstSel::One => 1.0,
                DstSel::Keep => continue,
            };
        }
    }

    fn vertex_fetch(&mut self, f: &VertexFetch, fetcher: &mut dyn Fetcher) -> Result<(), Stop> {
        let at = if f.mini {
            self.last_full.ok_or(Stop::MiniFetchFirst)?
        } else {
            let src = self.out.regs[self.temp_index(f.src, f.src_rel)][f.src_comp as usize];
            let round = if f.index_rounded { 0.5 } else { 0.0 };
            let at = VertexAddress {
                constant: f.constant,
                stride: f.stride,
                index: (src + round).floor() as i32,
            };
            self.last_full = Some(at);
            at
        };
        let v = fetcher.vertex(f, at);
        self.store(f.dst, f.dst_rel, &f.dst_sel, v);
        Ok(())
    }

    fn fetch(&mut self, f: &Fetch, fetcher: &mut dyn Fetcher) -> Result<(), Stop> {
        match f {
            Fetch::Vertex(v) => self.vertex_fetch(v, fetcher)?,
            Fetch::Texture(t) => {
                let r = self.out.regs[self.temp_index(t.src, t.src_rel)];
                let coords = t.src_comp.map(|c| r[c as usize]);
                if let Some(v) = fetcher.texture(t, coords) {
                    self.store(t.dst, t.dst_rel, &t.dst_sel, v);
                }
            }
        }
        Ok(())
    }

    fn bool_const(&self, i: u32) -> bool {
        (self.inp.bools[((i >> 5) & 7) as usize] >> (i & 31)) & 1 != 0
    }
}

/// What one vector or scalar operation produced.
struct OpResult<T> {
    value: T,
    pred: Option<bool>,
    a0: Option<i32>,
    kill: bool,
}

fn plain<T>(value: T) -> OpResult<T> {
    OpResult {
        value,
        pred: None,
        a0: None,
        kill: false,
    }
}

fn vector(op: VectorOp, v: &[[f32; 4]; 3]) -> OpResult<[f32; 4]> {
    let [s0, s1, s2] = v;
    let each = |f: &dyn Fn(usize) -> f32| -> [f32; 4] { std::array::from_fn(f) };
    let dot = |n: usize| (0..n).fold(0.0f32, |acc, i| acc + legacy_mul(s0[i], s1[i]));
    let push = |c: &dyn Fn(f32) -> bool| OpResult {
        value: [if s0[0] == 0.0 && c(s1[0]) {
            0.0
        } else {
            s0[0] + 1.0
        }; 4],
        pred: Some(s0[3] == 0.0 && c(s1[3])),
        a0: None,
        kill: false,
    };
    let kill = |c: &dyn Fn(f32, f32) -> bool| {
        let k = (0..4).any(|i| c(s0[i], s1[i]));
        OpResult {
            value: [b2f(k); 4],
            pred: None,
            a0: None,
            kill: k,
        }
    };
    match op {
        VectorOp::Add => plain(each(&|i| s0[i] + s1[i])),
        VectorOp::Mul => plain(each(&|i| legacy_mul(s0[i], s1[i]))),
        VectorOp::Max => plain(each(&|i| max(s0[i], s1[i]))),
        VectorOp::Min => plain(each(&|i| min(s0[i], s1[i]))),
        VectorOp::Seq => plain(each(&|i| b2f(s0[i] == s1[i]))),
        VectorOp::Sgt => plain(each(&|i| b2f(s0[i] > s1[i]))),
        VectorOp::Sge => plain(each(&|i| b2f(s0[i] >= s1[i]))),
        VectorOp::Sne => plain(each(&|i| b2f(s0[i] != s1[i]))),
        VectorOp::Frc => plain(each(&|i| s0[i] - s0[i].floor())),
        VectorOp::Trunc => plain(each(&|i| s0[i].trunc())),
        VectorOp::Floor => plain(each(&|i| s0[i].floor())),
        VectorOp::Mad => plain(each(&|i| legacy_mul(s0[i], s1[i]) + s2[i])),
        VectorOp::CndEq => plain(each(&|i| if s0[i] == 0.0 { s1[i] } else { s2[i] })),
        VectorOp::CndGe => plain(each(&|i| if s0[i] >= 0.0 { s1[i] } else { s2[i] })),
        VectorOp::CndGt => plain(each(&|i| if s0[i] > 0.0 { s1[i] } else { s2[i] })),
        VectorOp::Dp4 => plain([dot(4); 4]),
        VectorOp::Dp3 => plain([dot(3); 4]),
        VectorOp::Dp2Add => plain([dot(2) + s2[0]; 4]),
        VectorOp::Cube => plain(cube(s0[2], s0[3], s0[0])),
        VectorOp::Max4 => {
            let x = if s0[0] >= s0[1] && s0[0] >= s0[2] && s0[0] >= s0[3] {
                s0[0]
            } else if s0[1] >= s0[2] && s0[1] >= s0[3] {
                s0[1]
            } else if s0[2] >= s0[3] {
                s0[2]
            } else {
                s0[3]
            };
            plain([x; 4])
        }
        VectorOp::SetpEqPush => push(&|x| x == 0.0),
        VectorOp::SetpNePush => push(&|x| x != 0.0),
        VectorOp::SetpGtPush => push(&|x| x > 0.0),
        VectorOp::SetpGePush => push(&|x| x >= 0.0),
        VectorOp::KillEq => kill(&|a, b| a == b),
        VectorOp::KillGt => kill(&|a, b| a > b),
        VectorOp::KillGe => kill(&|a, b| a >= b),
        VectorOp::KillNe => kill(&|a, b| a != b),
        VectorOp::Dst => plain([1.0, legacy_mul(s0[1], s1[1]), s0[2], s1[3]]),
        VectorOp::MaxA => OpResult {
            value: each(&|i| max(s0[i], s1[i])),
            pred: None,
            a0: Some(a0_clamp((s0[3] + 0.5).floor())),
            kill: false,
        },
    }
}

/// `CUBEv` of the direction (x, y, z), read from `src1.zwx` (the
/// `src0.zzxy` convention of Xenia `ucode.h`): T, S, 2 times the signed
/// major axis, face index (Xenia `ucode.h`, after the GCN ISA).
fn cube(x: f32, y: f32, z: f32) -> [f32; 4] {
    let (xa, ya, za) = (x.abs(), y.abs(), z.abs());
    let (t, s, ma, face) = if za >= xa && za >= ya {
        let n = z < 0.0;
        (-y, if n { -x } else { x }, z, if n { 5.0 } else { 4.0 })
    } else if ya >= xa {
        let n = y < 0.0;
        (if n { -z } else { z }, x, y, if n { 3.0 } else { 2.0 })
    } else {
        let n = x < 0.0;
        (-y, if n { z } else { -z }, x, if n { 1.0 } else { 0.0 })
    };
    [t, s, 2.0 * ma, face]
}

fn inf_to(x: f32, to: f32) -> f32 {
    if x == f32::INFINITY {
        to
    } else if x == f32::NEG_INFINITY {
        -to
    } else {
        x
    }
}

/// `RECIP*` before clamping: exactly 1 for 1, else the IEEE quotient.
pub fn recip(a: f32) -> f32 {
    if a == 1.0 { 1.0 } else { 1.0 / a }
}

/// `RECIPSQ*` before clamping: exactly 1 for 1, else `1 / sqrt(a)`.
pub fn recip_sqrt(a: f32) -> f32 {
    if a == 1.0 { 1.0 } else { 1.0 / a.sqrt() }
}

/// `LOG_IEEE`: exactly 0 for 1, else `log2(a)`.
pub fn log2(a: f32) -> f32 {
    if a == 1.0 { 0.0 } else { a.log2() }
}

/// `EXP_IEEE`: exactly 1 for 0, else `2^a`.
pub fn exp2(a: f32) -> f32 {
    if a == 0.0 { 1.0 } else { a.exp2() }
}

fn scalar(op: ScalarOp, a: f32, b: f32, ps: f32) -> OpResult<f32> {
    let setp = |p: bool, value: f32| OpResult {
        value,
        pred: Some(p),
        a0: None,
        kill: false,
    };
    let setb = |p: bool| setp(p, b2f(!p));
    let kill = |k: bool| OpResult {
        value: b2f(k),
        pred: None,
        a0: None,
        kill: k,
    };
    let maxa = |a0: i32| OpResult {
        value: max(a, b),
        pred: None,
        a0: Some(a0),
        kill: false,
    };
    match op {
        ScalarOp::Adds | ScalarOp::Addsc0 | ScalarOp::Addsc1 => plain(a + b),
        ScalarOp::AddsPrev => plain(a + ps),
        ScalarOp::Muls | ScalarOp::Mulsc0 | ScalarOp::Mulsc1 => plain(legacy_mul(a, b)),
        ScalarOp::MulsPrev => plain(legacy_mul(a, ps)),
        ScalarOp::MulsPrev2 => {
            if ps == -f32::MAX || !ps.is_finite() || !b.is_finite() || b <= 0.0 {
                plain(-f32::MAX)
            } else {
                plain(legacy_mul(a, ps))
            }
        }
        ScalarOp::Maxs => plain(max(a, b)),
        ScalarOp::Mins => plain(min(a, b)),
        ScalarOp::Seqs => plain(b2f(a == 0.0)),
        ScalarOp::Sgts => plain(b2f(a > 0.0)),
        ScalarOp::Sges => plain(b2f(a >= 0.0)),
        ScalarOp::Snes => plain(b2f(a != 0.0)),
        ScalarOp::Frcs => plain(a - a.floor()),
        ScalarOp::Truncs => plain(a.trunc()),
        ScalarOp::Floors => plain(a.floor()),
        ScalarOp::Exp => plain(exp2(a)),
        ScalarOp::Logc => {
            let x = log2(a);
            plain(if x == f32::NEG_INFINITY { -f32::MAX } else { x })
        }
        ScalarOp::Log => plain(log2(a)),
        ScalarOp::Rcpc => plain(inf_to(recip(a), f32::MAX)),
        ScalarOp::Rcpf => plain(inf_to(recip(a), 0.0)),
        ScalarOp::Rcp => plain(recip(a)),
        ScalarOp::Rsqc => plain(inf_to(recip_sqrt(a), f32::MAX)),
        ScalarOp::Rsqf => plain(inf_to(recip_sqrt(a), 0.0)),
        ScalarOp::Rsq => plain(recip_sqrt(a)),
        ScalarOp::MaxAs => maxa(a0_clamp((a + 0.5).floor())),
        ScalarOp::MaxAsf => maxa(a0_clamp(a.floor())),
        ScalarOp::Subs | ScalarOp::Subsc0 | ScalarOp::Subsc1 => plain(a - b),
        ScalarOp::SubsPrev => plain(a - ps),
        ScalarOp::SetpEq => setb(a == 0.0),
        ScalarOp::SetpNe => setb(a != 0.0),
        ScalarOp::SetpGt => setb(a > 0.0),
        ScalarOp::SetpGe => setb(a >= 0.0),
        ScalarOp::SetpInv => {
            if a == 1.0 {
                setp(true, 0.0)
            } else {
                setp(false, if a == 0.0 { 1.0 } else { a })
            }
        }
        ScalarOp::SetpPop => {
            let c = a - 1.0;
            if c <= 0.0 {
                setp(true, 0.0)
            } else {
                setp(false, c)
            }
        }
        ScalarOp::SetpClr => setp(false, f32::MAX),
        ScalarOp::SetpRstr => {
            if a == 0.0 {
                setp(true, 0.0)
            } else {
                setp(false, a)
            }
        }
        ScalarOp::KillsEq => kill(a == 0.0),
        ScalarOp::KillsGt => kill(a > 0.0),
        ScalarOp::KillsGe => kill(a >= 0.0),
        ScalarOp::KillsNe => kill(a != 0.0),
        ScalarOp::KillsOne => kill(a == 1.0),
        ScalarOp::Sqrt => plain(a.sqrt()),
        ScalarOp::Sin => plain(a.sin()),
        ScalarOp::Cos => plain(a.cos()),
        ScalarOp::RetainPrev => plain(ps),
    }
}

/// Runs one invocation of `p` from `inp`, with fetches served by
/// `fetcher`.
pub fn run(p: &Program, inp: &Inputs<'_>, fetcher: &mut dyn Fetcher) -> Result<Outcome, Stop> {
    let mut st = State {
        inp,
        out: Outcome {
            exports: BTreeMap::new(),
            killed: false,
            regs: inp.regs,
            predicate: false,
            a0: 0,
            previous_scalar: 0.0,
            instructions: 0,
        },
        loops: Vec::new(),
        iters: [0; 4],
        calls: Vec::new(),
        last_full: None,
    };
    let mut pc = 0usize;
    let mut steps = 0usize;
    loop {
        steps += 1;
        if steps > inp.step_limit {
            return Err(Stop::StepLimit);
        }
        let c = p.cf.get(pc).ok_or(Stop::RanPastCf(pc))?;
        let mut next = pc + 1;
        match c {
            Cf::Nop | Cf::Alloc { .. } | Cf::MarkVsFetchDone => {}
            Cf::Exec(e) => {
                let taken = match e.cond {
                    ExecCond::Always => true,
                    ExecCond::Bool { index, value } => st.bool_const(index) == value,
                    ExecCond::Pred { value } => st.out.predicate == value,
                };
                if taken {
                    for k in 0..e.count {
                        let s = (e.addr + k) as usize;
                        match p.slots.get(s) {
                            Some(Slot::Alu(a)) => {
                                if !a.predicated || a.pred_value == st.out.predicate {
                                    st.alu(a);
                                    st.out.instructions += 1;
                                }
                            }
                            Some(Slot::Fetch(f)) => {
                                let (pr, pv) = match f {
                                    Fetch::Vertex(v) => (v.predicated, v.pred_value),
                                    Fetch::Texture(t) => (t.predicated, t.pred_value),
                                };
                                if !pr || pv == st.out.predicate {
                                    st.fetch(f, fetcher)?;
                                    st.out.instructions += 1;
                                }
                            }
                            _ => return Err(Stop::EmptySlot(s)),
                        }
                    }
                    if e.op.ends() {
                        return Ok(st.out);
                    }
                }
            }
            Cf::LoopStart {
                addr,
                loop_id,
                repeat,
                ..
            } => {
                let depth = st.loops.len();
                if depth == 4 {
                    return Err(Stop::LoopDepth);
                }
                let k = inp.loops[*loop_id as usize];
                if !*repeat {
                    st.iters[depth] = 0;
                }
                let l = Loop {
                    count: k & 0xff,
                    start: ((k >> 8) & 0xff) as i32,
                    step: i32::from(((k >> 16) & 0xff) as u8 as i8),
                    iter: st.iters[depth],
                };
                if l.iter >= l.count {
                    next = *addr as usize;
                } else {
                    st.loops.push(l);
                }
            }
            Cf::LoopEnd {
                addr,
                pred_break,
                value,
                ..
            } => {
                let l = st.loops.last_mut().ok_or(Stop::LoopUnderflow)?;
                l.iter += 1;
                let iter = l.iter;
                let brk = *pred_break && *value == st.out.predicate;
                if iter < l.count && !brk {
                    next = *addr as usize;
                } else {
                    st.loops.pop();
                    st.iters[st.loops.len()] = iter;
                }
            }
            Cf::CondCall { addr, branch, .. } | Cf::CondJmp { addr, branch, .. } => {
                let take = branch.unconditional
                    || if branch.predicated {
                        st.out.predicate == branch.value
                    } else {
                        st.bool_const(branch.bool_index) == branch.value
                    };
                if take {
                    if matches!(c, Cf::CondCall { .. }) {
                        if st.calls.len() == 4 {
                            return Err(Stop::CallDepth);
                        }
                        st.calls.push(pc + 1);
                    }
                    next = *addr as usize;
                }
            }
            Cf::Return { .. } => {
                if let Some(r) = st.calls.pop() {
                    next = r;
                }
            }
        }
        pc = next;
    }
}
