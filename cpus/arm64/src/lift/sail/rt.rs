//! What the generated templates call: the guest state as the instruction
//! sees it while it runs, branch exits, and the integer helpers their static
//! code uses. These are the hand-written side of the cut line.

use relift_ir::{BinOp, Builder, CmpOp, Exit, Flow, FpOp, FpRound, Next, Reg, UnOp, Value, Width};

use super::super::LiftError;
use crate::cpu::{Cpu, Va};
use crate::decode::{Encoding, Feature};
use crate::regs;

/// Where a branch goes.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    /// A known address.
    Const(u64),
    /// A computed address.
    Dynamic(Value),
}

/// The kind of a branch.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A plain jump.
    Jump,
    /// A call returning to the next instruction.
    Call,
    /// A return.
    Return,
}

/// The guest state of one instruction while its template runs.
///
/// IR reads see the block's entry state and IR writes land at its end, but
/// Sail semantics read their own writes; `St` keeps the current value of
/// each slot the template wrote and emits the writes in [`St::finish`].
#[derive(Debug)]
pub struct St {
    cur: Vec<Option<Value>>,
    exit: Option<(Next, Kind)>,
    fp: bool,
    flags_slow: bool,
    qc: Option<Value>,
    cpu: Cpu,
}

impl St {
    /// A state that has written nothing, on the CPU `cpu`.
    pub fn new(cpu: Cpu) -> St {
        St {
            cur: Vec::new(),
            exit: None,
            fp: false,
            flags_slow: false,
            qc: None,
            cpu,
        }
    }

    /// Whether the CPU implements `f`; templates whose Arm semantics branch
    /// on a feature test it at lift time.
    pub fn has(&self, f: Feature) -> bool {
        self.cpu.features.has(f)
    }

    /// Refuses the instruction `encoding` unless the CPU's address layout
    /// has `bits` address bits and the top-byte setting `tbi`: the layout
    /// its template's Arm semantics were generated for, which it tests at
    /// lift time.
    pub fn require_va(&self, encoding: Encoding, bits: u8, tbi: bool) -> Result<(), LiftError> {
        self.require_layout(encoding, bits, tbi, false)
    }

    /// [`St::require_va`] for a layout whose top-byte ignore may apply to
    /// data only (`tbid`).
    pub fn require_layout(
        &self,
        encoding: Encoding,
        bits: u8,
        tbi: bool,
        tbid: bool,
    ) -> Result<(), LiftError> {
        let want = Va { bits, tbi, tbid };
        if self.cpu.va == want {
            return Ok(());
        }
        Err(LiftError::Layout {
            encoding,
            want,
            have: self.cpu.va,
        })
    }

    /// Records that the instruction's semantics assume FPCR zero.
    pub fn assume_default_fpcr(&mut self) {
        self.fp = true;
    }

    /// Records that the host cannot give the instruction's FPSR flags, so in
    /// a program that produces them it runs on the slow path.
    pub fn assume_flags_slow(&mut self) {
        self.flags_slow = true;
    }

    /// Whether the instruction's flags need the slow path.
    pub fn flags_need_slow(&self) -> bool {
        self.flags_slow
    }

    /// Whether the instruction assumes FPCR zero.
    pub fn assumes_default_fpcr(&self) -> bool {
        self.fp
    }

    /// Sets FPSR.QC (saturation), or, under the condition `g`, only when
    /// `g` is 1. QC is sticky: the conditions of one instruction are ORed
    /// and [`St::finish`] ORs the bit into FPSR once.
    pub fn set_qc(&mut self, b: &mut Builder, g: Option<Value>) {
        let g = match g {
            Some(g) => g,
            None => b.konst(Width::new(1), 1),
        };
        self.qc = Some(match self.qc {
            Some(q) => b.bin(BinOp::Or, q, g),
            None => g,
        });
    }

    /// The current value of `r`.
    pub fn get(&mut self, b: &mut Builder, r: Reg) -> Value {
        if let Some(Some(v)) = self.cur.get(r.index()) {
            return *v;
        }
        b.get(r)
    }

    /// Writes `v` to `r`, or, under the condition `g`, keeps the old value
    /// when `g` is 0.
    pub fn set(&mut self, b: &mut Builder, r: Reg, v: Value, g: Option<Value>) {
        let v = match g {
            Some(g) => {
                let old = self.get(b, r);
                b.select(g, v, old)
            }
            None => v,
        };
        if self.cur.len() <= r.index() {
            self.cur.resize(r.index() + 1, None);
        }
        self.cur[r.index()] = Some(v);
    }

    /// `X[n]` truncated to `w` bits; 31 reads zero.
    pub fn x_read(&mut self, b: &mut Builder, n: u32, w: u32) -> Value {
        let w = Width::new(w);
        if n >= 31 {
            return b.konst(w, 0);
        }
        let v = self.get(b, regs::x(n));
        b.trunc(v, w)
    }

    /// Writes `X[n]` zero-extended; 31 discards the value. A discarded
    /// floating-point result still raises its FPSR flags, so it is kept
    /// alive by a flag raise that depends on it and is always zero.
    pub fn x_set(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        if n >= 31 {
            if self.fp {
                let never = b.cmp(CmpOp::Ult, v, v);
                let w32 = Width::W32;
                let m = b.zext(never, w32);
                b.intrinsic(crate::lift::system::FP_RAISE, &[m], None);
            }
            return;
        }
        let v = b.zext(v, Width::W64);
        self.set(b, regs::x(n), v, g);
    }

    /// `V[n]` truncated to `w` bits.
    pub fn v_read(&mut self, b: &mut Builder, n: u32, w: u32) -> Value {
        let v = self.get(b, regs::vreg(n));
        if w == 128 {
            return v;
        }
        b.trunc(v, Width::new(w))
    }

    /// Writes `V[n]` zero-extended to 128 bits.
    pub fn v_set(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        let v = if b.width(v) == Width::W128 {
            v
        } else {
            b.zext(v, Width::W128)
        };
        self.set(b, regs::vreg(n), v, g);
    }

    /// `SP`.
    pub fn sp_read(&mut self, b: &mut Builder) -> Value {
        self.get(b, regs::SP)
    }

    /// Writes `SP`.
    pub fn sp_set(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        self.set(b, regs::SP, v, g);
    }

    /// Records a branch to `t`, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, b: &mut Builder, t: Target, k: Kind, g: Option<Value>) {
        let fall = b.pc().wrapping_add(4);
        let next = match (t, g) {
            (Target::Const(c), None) => Next::Const(c),
            (Target::Dynamic(v), None) => Next::Dynamic(v),
            (Target::Const(c), Some(g)) => Next::Select {
                cond: g,
                taken: c,
                not_taken: fall,
            },
            (Target::Dynamic(v), Some(g)) => {
                let f = b.konst(Width::W64, u128::from(fall));
                Next::Dynamic(b.select(g, v, f))
            }
        };
        self.exit = Some((next, k));
    }

    /// The branch target check of FEAT_BTI for the indirect branch `word` at the block's pc, on a CPU that has it: an
    /// intrinsic that says whether the target is an instruction of a guarded page that does not accept the branch's
    /// `BTYPE`, and a guard that leaves the block for [`SLOW_BTI`] when it does. `RET` sets `BTYPE` 0 and checks
    /// nothing. Call it before [`St::finish`].
    pub fn bti_check(&mut self, b: &mut Builder, word: u32) {
        if !self.has(Feature::BTI) {
            return;
        }
        let Some((Next::Dynamic(target), kind)) = self.exit else {
            return;
        };
        let code = match kind {
            Kind::Return => return,
            Kind::Call => crate::lift::system::BTI_BLR,
            Kind::Jump if matches!(word >> 5 & 31, 16 | 17) => crate::lift::system::BTI_BR_X16,
            Kind::Jump => crate::lift::system::BTI_BR,
        };
        let pc = b.konst(Width::W64, u128::from(b.pc()));
        let kind = b.konst(Width::W32, code);
        let fault = b.intrinsic(
            crate::lift::system::BTI_FAULT,
            &[pc, target, kind],
            Some(Width::W1),
        );
        b.guard(fault, super::SLOW_BTI);
    }

    /// Emits the writes and gives the instruction's exit.
    pub fn finish(mut self, b: &mut Builder) -> Exit {
        if let Some(q) = self.qc.take() {
            let f = self.get(b, regs::FPSR);
            let q = b.zext(q, Width::W32);
            let k = b.konst(Width::W32, 27);
            let q = b.bin(BinOp::Shl, q, k);
            let f = b.bin(BinOp::Or, f, q);
            self.set(b, regs::FPSR, f, None);
        }
        for (i, v) in self.cur.iter().enumerate() {
            if let Some(v) = v {
                b.set(Reg(i as u16), *v);
            }
        }
        let fall = b.pc().wrapping_add(4);
        match self.exit {
            None => Exit {
                next: Next::Const(fall),
                flow: Flow::Jump,
            },
            // A BL over one word (`bl .+8`) is the inline-literal idiom of
            // code that runs before relocation: the "callee" reads the word
            // through x30 and never returns to it, so it is a jump that sets
            // x30 rather than a call with a return point at the word.
            Some((next @ Next::Const(t), Kind::Call)) if t == fall.wrapping_add(4) => Exit {
                next,
                flow: Flow::Jump,
            },
            Some((next, k)) => Exit {
                next,
                flow: match k {
                    Kind::Jump => Flow::Jump,
                    Kind::Call => Flow::Call { ret: fall },
                    Kind::Return => Flow::Return,
                },
            },
        }
    }
}

/// The two's complement value of the low `w` bits of `x`.
pub fn sint(x: u128, w: u32) -> i128 {
    if w == 0 || w >= 128 {
        return x as i128;
    }
    let s = 128 - w;
    ((x << s) as i128) >> s
}

/// The low `w` bits of `x` sign-extended to `n` bits.
pub fn sext(x: u128, w: u32, n: u32) -> u128 {
    (sint(x, w) as u128) & mask(n)
}

/// The all-ones value of `w` bits.
pub fn mask(w: u32) -> u128 {
    if w >= 128 {
        u128::MAX
    } else {
        (1u128 << w) - 1
    }
}

fn amount(n: i128) -> u32 {
    n.clamp(0, 255) as u32
}

/// `x >> n`, 0 once `n` reaches 128.
pub fn lshr(x: u128, n: i128) -> u128 {
    x.checked_shr(amount(n)).unwrap_or(0)
}

/// `x << n` within `w` bits.
pub fn shl(x: u128, n: i128, w: u32) -> u128 {
    x.checked_shl(amount(n)).unwrap_or(0) & mask(w)
}

/// Arithmetic `x >> n` within `w` bits.
pub fn ashr(x: u128, n: i128, w: u32) -> u128 {
    let s = sint(x, w);
    (s >> amount(n).min(127)) as u128 & mask(w)
}

/// Count of leading zeros of the low `w` bits of `x`.
pub fn clz(x: u128, w: u32) -> i128 {
    i128::from(w) - i128::from(128 - (x & mask(w)).leading_zeros())
}

/// Truncating division; 0 for division by zero.
pub fn tdiv(a: i128, b: i128) -> i128 {
    if b == 0 { 0 } else { a.wrapping_div(b) }
}

/// Remainder of truncating division; `a` for division by zero.
pub fn tmod(a: i128, b: i128) -> i128 {
    if b == 0 { a } else { a.wrapping_rem(b) }
}

/// Floor (Euclidean) division; 0 for division by zero.
pub fn fdiv(a: i128, b: i128) -> i128 {
    if b == 0 { 0 } else { a.div_euclid(b) }
}

/// Euclidean remainder; `a` for division by zero.
pub fn fmod(a: i128, b: i128) -> i128 {
    if b == 0 { a } else { a.rem_euclid(b) }
}

/// `2^n`, 0 outside 0 to 126.
pub fn pow2(n: i128) -> i128 {
    if (0..127).contains(&n) { 1i128 << n } else { 0 }
}

/// `a << n` on integers.
pub fn shl_int(a: i128, n: i128) -> i128 {
    a.checked_shl(amount(n)).unwrap_or(0)
}

/// `a >> n` on integers, rounding toward minus infinity.
pub fn shr_int(a: i128, n: i128) -> i128 {
    a >> amount(n).min(127)
}

/// `x << n` on Sail integers held in 128 bits: exact when the result fits,
/// else the sign-saturated value with its low 64 bits clear (what the exact
/// product truncates to in 64 bits, and beyond any saturation bound).
pub fn shl_int_ir(b: &mut Builder, x: Value, n: Value) -> Value {
    let w = Width::W128;
    let exact = b.bin(relift_ir::BinOp::Shl, x, n);
    let back = b.bin(relift_ir::BinOp::AShr, exact, n);
    let k128 = b.konst(w, 128);
    let in_range = b.cmp(relift_ir::CmpOp::Ult, n, k128);
    let same = b.cmp(relift_ir::CmpOp::Eq, back, x);
    let small = b.and(in_range, same);
    let zero = b.konst(w, 0);
    let is_zero = b.cmp(relift_ir::CmpOp::Eq, x, zero);
    let neg = b.cmp(relift_ir::CmpOp::Slt, x, zero);
    let hi_pos = b.konst(w, (u128::MAX >> 1) & !u128::from(u64::MAX));
    let hi_neg = b.konst(w, 1u128 << 127);
    let sat = b.select(neg, hi_neg, hi_pos);
    let big = b.select(is_zero, zero, sat);
    b.select(small, exact, big)
}

/// `DecodeBitMasks` for `m`-bit masks: `(wmask, tmask, valid)`; `valid` is
/// false where the Arm pseudocode is UNDEFINED.
pub fn decode_bit_masks(
    immn: u128,
    imms: u128,
    immr: u128,
    immediate: bool,
    m: u32,
) -> (u128, u128, bool) {
    let v = ((immn & 1) << 6) | (!imms & 0x3f);
    if v == 0 {
        return (0, 0, false);
    }
    let len = 127 - v.leading_zeros();
    if len < 1 || (1u32 << len) > m {
        return (0, 0, false);
    }
    let levels = mask(len);
    if immediate && imms & levels == levels {
        return (0, 0, false);
    }
    let s = (imms & levels) as u32;
    let r = (immr & levels) as u32;
    let esize = 1u32 << len;
    let d = (s.wrapping_sub(r)) & (levels as u32);
    let welem = mask(s + 1);
    let telem = mask(d + 1);
    let rot = if r == 0 {
        welem
    } else {
        ((welem >> r) | (welem << (esize - r))) & mask(esize)
    };
    let (mut w, mut t) = (0u128, 0u128);
    let mut i = 0;
    while i < m {
        w |= rot << i;
        t |= telem << i;
        i += esize;
    }
    (w & mask(m), t & mask(m), true)
}

/// FPSR cumulative flag bits.
const FPSR_IOC: u128 = 0x01;
const FPSR_DZC: u128 = 0x02;
const FPSR_OFC: u128 = 0x04;
const FPSR_UFC: u128 = 0x08;
const FPSR_IXC: u128 = 0x10;
const FPSR_IDC: u128 = 0x80;

thread_local! {
    static EXACT_HOST: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
    static FZ_FPCR: std::cell::Cell<Option<Value>> = const { std::cell::Cell::new(None) };
    static FZ_EXACT: std::cell::Cell<bool> = const { std::cell::Cell::new(true) };
}

/// Runs the template `f` and reports whether every floating-point operation it built holds under FPCR.FZ as well as
/// under FPCR zero (see [`Fp`]): single and double precision arithmetic (its `FpOp`s take FPCR, `relift/arm64/abi.h`),
/// compares, min/max, the reciprocal and square root estimates and steps (they flush a denormal operand to zero when
/// `fpcr`, the instruction's FPCR, has FZ set), conversions between integers, fixed point, single and double, and the
/// roundings to an integral value other than FRINTX. Half precision, FRINTX and FCVTXN are not. `fpcr` is `None` where
/// the block's guard leaves for the slow path on any nonzero FPCR, so nothing is flushed.
pub fn fz_scope<T>(fpcr: Option<Value>, f: impl FnOnce() -> T) -> (T, bool) {
    struct Reset(Option<Value>, bool);
    impl Drop for Reset {
        fn drop(&mut self) {
            FZ_FPCR.with(|c| c.set(self.0));
            FZ_EXACT.with(|c| c.set(self.1));
        }
    }
    let _reset = Reset(
        FZ_FPCR.with(|c| c.replace(fpcr)),
        FZ_EXACT.with(|c| c.replace(true)),
    );
    let r = f();
    (r, FZ_EXACT.with(|c| c.get()))
}

/// Records that the template built an operation whose result under FPCR.FZ the lifted code does not give.
pub fn not_fz_exact() {
    FZ_EXACT.with(|c| c.set(false));
}

/// Runs `f` lifting for the C emitter, whose FP add, subtract, multiply,
/// divide, square root and fused multiply-add of 32 and 64 bits give the
/// Arm result, NaNs included (`relift/arm64/abi.h`): their `FpOp`s then stand
/// for the whole operation and are not followed by the NaN handling. A
/// runtime change that lets a host NaN through for one of them must first
/// make `Fp::exact` false for it (docs/abi.md 10.1).
pub fn exact_host<T>(f: impl FnOnce() -> T) -> T {
    struct Reset(bool);
    impl Drop for Reset {
        fn drop(&mut self) {
            EXACT_HOST.with(|e| e.set(self.0));
        }
    }
    let _reset = Reset(EXACT_HOST.with(|e| e.replace(true)));
    f()
}

/// The floating-point cut: arithmetic, comparisons and min/max on 16-, 32-
/// and 64-bit values with FPCR zero (round to nearest, no flush, NaNs
/// propagated), as Arm's `FPProcessNaNs` and `FPDefaultNaN` describe.
/// FPSR flags: the IEEE operations raise them on the host; compares,
/// min/max and the estimates raise theirs through `system::FP_RAISE`, under
/// the condition the instruction runs them in ([`Fp::guarded`]); the steps
/// and fixed-point scalings run only the host operations whose flags Arm
/// raises.
pub struct Fp {
    w: Width,
    sign: u128,
    inf: u128,
    quiet: u128,
    guard: Option<Value>,
}

impl Fp {
    /// The format of `w` bits (16, 32 or 64). Half precision follows FPCR.FZ16, not FZ: its operations are not
    /// exact under FZ in the sense of [`fz_scope`].
    pub fn new(w: u32) -> Fp {
        if w == 16 {
            not_fz_exact();
        }
        let (e, f) = match w {
            16 => (5, 10),
            32 => (8, 23),
            _ => (11, 52),
        };
        Fp {
            w: Width::new(w),
            sign: 1u128 << (w - 1),
            inf: mask(e) << f,
            quiet: 1u128 << (f - 1),
            guard: None,
        }
    }

    /// The same format, for an operation the instruction runs only when `g`
    /// is 1 (a conditional compare): its flags are raised only then.
    pub fn guarded(mut self, g: Option<Value>) -> Fp {
        self.guard = g;
        self
    }

    /// `h`, `s` or `d` by the format's width.
    fn pick<T>(&self, h: T, s: T, d: T) -> T {
        match self.w.bits() {
            16 => h,
            32 => s,
            _ => d,
        }
    }

    fn k(&self, b: &mut Builder, v: u128) -> Value {
        b.konst(self.w, v)
    }

    fn magnitude(&self, b: &mut Builder, x: Value) -> Value {
        let m = self.k(b, !self.sign & mask(self.w.bits()));
        b.and(x, m)
    }

    /// Whether `x` is a NaN.
    pub fn is_nan(&self, b: &mut Builder, x: Value) -> Value {
        let m = self.magnitude(b, x);
        let inf = self.k(b, self.inf);
        b.cmp(CmpOp::Ult, inf, m)
    }

    fn is_snan(&self, b: &mut Builder, x: Value) -> Value {
        let n = self.is_nan(b, x);
        let q = self.k(b, self.quiet);
        let qb = b.and(x, q);
        let z = self.k(b, 0);
        let s = b.cmp(CmpOp::Eq, qb, z);
        b.and(n, s)
    }

    fn is_inf(&self, b: &mut Builder, x: Value) -> Value {
        let m = self.magnitude(b, x);
        let inf = self.k(b, self.inf);
        b.cmp(CmpOp::Eq, m, inf)
    }

    fn is_zero(&self, b: &mut Builder, x: Value) -> Value {
        let m = self.magnitude(b, x);
        let z = self.k(b, 0);
        b.cmp(CmpOp::Eq, m, z)
    }

    fn quieted(&self, b: &mut Builder, x: Value) -> Value {
        let q = self.k(b, self.quiet);
        b.or(x, q)
    }

    fn default_nan(&self, b: &mut Builder) -> Value {
        self.k(b, self.inf | self.quiet)
    }

    /// `r` with any NaN replaced by the default NaN.
    fn canonical(&self, b: &mut Builder, r: Value) -> Value {
        let n = self.is_nan(b, r);
        let d = self.default_nan(b);
        b.select(n, d, r)
    }

    /// `FPProcessNaNs` over `ops` in order, else `r`.
    fn nans(&self, b: &mut Builder, ops: &[Value], r: Value) -> Value {
        let mut out = r;
        for x in ops.iter().rev() {
            let n = self.is_nan(b, *x);
            out = b.select(n, *x, out);
        }
        for x in ops.iter().rev() {
            let s = self.is_snan(b, *x);
            let q = self.quieted(b, *x);
            out = b.select(s, q, out);
        }
        out
    }

    /// `x` as `FPUnpack` reads it: under FPCR.FZ (the FPCR of [`fz_scope`]) a denormal is the zero of its sign,
    /// raising IDC. Unchanged where the block runs only with FPCR zero.
    fn flush(&self, b: &mut Builder, x: Value) -> Value {
        let (x, idc) = self.flush_quiet(b, x);
        self.raise(b, &idc);
        x
    }

    /// [`Fp::flush`] that leaves its IDC to the caller: the flushed value and the flag to raise with the
    /// instruction's others, so the instruction raises once.
    fn flush_quiet(&self, b: &mut Builder, x: Value) -> (Value, Vec<(Value, u128)>) {
        let Some(fpcr) = FZ_FPCR.with(|c| c.get()) else {
            return (x, Vec::new());
        };
        let fz = b.extract(fpcr, 24, Width::new(1));
        let inf = self.k(b, self.inf);
        let e = b.and(x, inf);
        let z = self.k(b, 0);
        let tiny = b.cmp(CmpOp::Eq, e, z);
        let m = self.magnitude(b, x);
        let nz = b.cmp(CmpOp::Ne, m, z);
        let den = b.and(tiny, nz);
        let flush = b.and(fz, den);
        let s = self.k(b, self.sign);
        let zero = b.and(x, s);
        (b.select(flush, zero, x), vec![(flush, FPSR_IDC)])
    }

    /// Both operands of a two-operand operation flushed as [`Fp::flush_quiet`] does, with their IDC.
    fn flush_pair(
        &self,
        b: &mut Builder,
        x: Value,
        y: Value,
    ) -> (Value, Value, Vec<(Value, u128)>) {
        let (x, mut f) = self.flush_quiet(b, x);
        let (y, fy) = self.flush_quiet(b, y);
        f.extend(fy);
        (x, y, f)
    }

    /// Whether the host operation already gives the Arm result.
    fn exact(&self) -> bool {
        self.w.bits() != 16 && EXACT_HOST.with(|e| e.get())
    }

    /// A two-operand IEEE operation with Arm NaN handling.
    pub fn bin(&self, b: &mut Builder, op: FpOp, x: Value, y: Value) -> Value {
        let r = b.fp(op, &[x, y], self.w);
        if self.exact() {
            return r;
        }
        let r = self.canonical(b, r);
        self.nans(b, &[x, y], r)
    }

    /// `FPMulX` (FMULX): `FPMul`, except that infinity times zero (a denormal
    /// is a zero under FZ) is 2.0 of the product's sign and raises nothing
    /// but the operands' Input Denormal. The host multiplies zeros there.
    pub fn mul_x(&self, b: &mut Builder, x: Value, y: Value) -> Value {
        let (fx, fy, idc) = self.flush_pair(b, x, y);
        let (ix, iy) = (self.is_inf(b, fx), self.is_inf(b, fy));
        let (zx, zy) = (self.is_zero(b, fx), self.is_zero(b, fy));
        let p = b.and(ix, zy);
        let q = b.and(zx, iy);
        let special = b.or(p, q);
        let zero = self.k(b, 0);
        let ox = b.select(special, zero, x);
        let oy = b.select(special, zero, y);
        let r = self.bin(b, FpOp::Mul, ox, oy);
        if !idc.is_empty() {
            let flags: Vec<(Value, u128)> = idc
                .into_iter()
                .map(|(c, f)| (b.and(c, special), f))
                .collect();
            self.raise(b, &flags);
        }
        let s = self.k(b, self.sign);
        let sx = b.xor(x, y);
        let sign = b.and(sx, s);
        let two = self.k(b, self.pick(0x4000, 0x4000_0000, 0x4000_0000_0000_0000));
        let two = b.or(two, sign);
        b.select(special, two, r)
    }

    /// The square root with Arm NaN handling.
    pub fn sqrt(&self, b: &mut Builder, x: Value) -> Value {
        let r = b.fp(FpOp::Sqrt, &[x], self.w);
        if self.exact() {
            return r;
        }
        let r = self.canonical(b, r);
        self.nans(b, &[x], r)
    }

    /// `FPMulAdd(addend, x, y)`: `addend + x * y` with one rounding.
    pub fn mul_add(&self, b: &mut Builder, addend: Value, x: Value, y: Value) -> Value {
        let r = b.fp(FpOp::MulAdd, &[x, y, addend], self.w);
        if self.exact() {
            return r;
        }
        let r = self.canonical(b, r);
        let r = self.nans(b, &[addend, x, y], r);
        let an = self.is_nan(b, addend);
        let asn = self.is_snan(b, addend);
        let nasn = b.not(asn);
        let aq = b.and(an, nasn);
        let (fx, fy) = (self.flush(b, x), self.flush(b, y));
        let (ix, iy) = (self.is_inf(b, fx), self.is_inf(b, fy));
        let (zx, zy) = (self.is_zero(b, fx), self.is_zero(b, fy));
        let p = b.and(ix, zy);
        let q = b.and(zx, iy);
        let pq = b.or(p, q);
        let invalid = b.and(aq, pq);
        let d = self.default_nan(b);
        b.select(invalid, d, r)
    }

    fn key(&self, b: &mut Builder, x: Value) -> Value {
        let s = self.k(b, self.sign);
        let sb = b.and(x, s);
        let z = self.k(b, 0);
        let neg = b.cmp(CmpOp::Ne, sb, z);
        let nx = b.not(x);
        let px = b.or(x, s);
        b.select(neg, nx, px)
    }

    /// `(unordered, equal, less)` for `x` against `y`.
    fn order(&self, b: &mut Builder, x: Value, y: Value) -> (Value, Value, Value) {
        let nx = self.is_nan(b, x);
        let ny = self.is_nan(b, y);
        let un = b.or(nx, ny);
        let both = b.or(x, y);
        let bz = self.is_zero(b, both);
        let same = b.cmp(CmpOp::Eq, x, y);
        let eq0 = b.or(same, bz);
        let ord = b.not(un);
        let eq = b.and(ord, eq0);
        let (kx, ky) = (self.key(b, x), self.key(b, y));
        let lt0 = b.cmp(CmpOp::Ult, kx, ky);
        let ne = b.not(eq0);
        let lt1 = b.and(lt0, ne);
        let lt = b.and(ord, lt1);
        (un, eq, lt)
    }

    /// Raises IOC (FPSR bit 0) when `cond` is 1, in programs that produce
    /// FPSR flags (`system::FP_RAISE`; free in the others).
    fn raise_ioc(&self, b: &mut Builder, cond: Value) {
        self.raise(b, &[(cond, FPSR_IOC)]);
    }

    /// Raises the FPSR flags of each `(cond, bits)` whose `cond` is 1, as
    /// [`Fp::raise_ioc`] does.
    fn raise(&self, b: &mut Builder, flags: &[(Value, u128)]) {
        let zero = b.konst(Width::W32, 0);
        let mut m = None;
        for &(cond, bits) in flags {
            let cond = match self.guard {
                Some(g) => b.and(cond, g),
                None => cond,
            };
            let k = b.konst(Width::W32, bits);
            let f = b.select(cond, k, zero);
            m = Some(match m {
                Some(m) => b.or(m, f),
                None => f,
            });
        }
        let m = m.unwrap_or(zero);
        b.intrinsic(crate::lift::system::FP_RAISE, &[m], None);
    }

    /// Whether a signaling NaN is among `ops` (not empty).
    fn any_snan(&self, b: &mut Builder, ops: &[Value]) -> Value {
        let mut any = None;
        for x in ops {
            let s = self.is_snan(b, *x);
            any = Some(match any {
                Some(a) => b.or(a, s),
                None => s,
            });
        }
        any.expect("operands")
    }

    /// `FPCompare`: NZCV as four bits; `signal` (FCMPE) raises IOC for any
    /// NaN, else only for a signaling one.
    pub fn compare(&self, b: &mut Builder, x: Value, y: Value, signal: bool) -> Value {
        let (x, y, mut flags) = self.flush_pair(b, x, y);
        let (un, eq, lt) = self.order(b, x, y);
        let ioc = if signal {
            un
        } else {
            self.any_snan(b, &[x, y])
        };
        flags.push((ioc, FPSR_IOC));
        self.raise(b, &flags);
        let w4 = Width::new(4);
        let gt = b.konst(w4, 0b0010);
        let l = b.konst(w4, 0b1000);
        let e = b.konst(w4, 0b0110);
        let u = b.konst(w4, 0b0011);
        let r = b.select(lt, l, gt);
        let r = b.select(eq, e, r);
        b.select(un, u, r)
    }

    /// `FPCompareEQ`, `FPCompareGE` or `FPCompareGT` (`kind` 0, 1, 2).
    pub fn compare_bool(&self, b: &mut Builder, x: Value, y: Value, kind: u32) -> Value {
        let (x, y, mut flags) = self.flush_pair(b, x, y);
        let (un, eq, lt) = self.order(b, x, y);
        let ioc = if kind == 0 {
            self.any_snan(b, &[x, y])
        } else {
            un
        };
        flags.push((ioc, FPSR_IOC));
        self.raise(b, &flags);
        let ord = b.not(un);
        match kind {
            0 => eq,
            1 => {
                let nlt = b.not(lt);
                b.and(ord, nlt)
            }
            _ => {
                let nlt = b.not(lt);
                let neq = b.not(eq);
                let g = b.and(nlt, neq);
                b.and(ord, g)
            }
        }
    }

    /// `FPMax` or `FPMin` without the alternative behaviors.
    pub fn max_min(&self, b: &mut Builder, x: Value, y: Value, max: bool) -> Value {
        let (x, y, flags) = self.flush_pair(b, x, y);
        self.max_min_flushed(b, x, y, max, flags)
    }

    /// [`Fp::max_min`] of operands already flushed, raising `flags` (their IDC) with its own.
    fn max_min_flushed(
        &self,
        b: &mut Builder,
        x: Value,
        y: Value,
        max: bool,
        mut flags: Vec<(Value, u128)>,
    ) -> Value {
        let ioc = self.any_snan(b, &[x, y]);
        flags.push((ioc, FPSR_IOC));
        self.raise(b, &flags);
        let (_, _, lt) = self.order(b, x, y);
        let (_, eq, _) = self.order(b, x, y);
        let r = if max {
            let gt0 = b.not(lt);
            let neq = b.not(eq);
            let gt = b.and(gt0, neq);
            b.select(gt, x, y)
        } else {
            b.select(lt, x, y)
        };
        let both = b.or(x, y);
        let bz = self.is_zero(b, both);
        let z = if max { b.and(x, y) } else { b.or(x, y) };
        let r = b.select(bz, z, r);
        self.nans(b, &[x, y], r)
    }

    /// `FPMaxNum` or `FPMinNum`: a quiet NaN against a non-quiet-NaN operand
    /// becomes the infinity that loses.
    pub fn max_min_num(&self, b: &mut Builder, x: Value, y: Value, max: bool) -> Value {
        let (x, y, flags) = self.flush_pair(b, x, y);
        let ninf = self.k(b, self.inf | if max { self.sign } else { 0 });
        let (nx, ny) = (self.is_nan(b, x), self.is_nan(b, y));
        let (sx, sy) = (self.is_snan(b, x), self.is_snan(b, y));
        let (nsx, nsy) = (b.not(sx), b.not(sy));
        let qx = b.and(nx, nsx);
        let qy = b.and(ny, nsy);
        let (nqx, nqy) = (b.not(qx), b.not(qy));
        let rx = b.and(qx, nqy);
        let ry = b.and(nqx, qy);
        let x2 = b.select(rx, ninf, x);
        let y2 = b.select(ry, ninf, y);
        self.max_min_flushed(b, x2, y2, max, flags)
    }

    /// `FPCompareEQ`.
    pub fn compare_eq(&self, b: &mut Builder, x: Value, y: Value) -> Value {
        self.compare_bool(b, x, y, 0)
    }

    /// `FPCompareGE`.
    pub fn compare_ge(&self, b: &mut Builder, x: Value, y: Value) -> Value {
        self.compare_bool(b, x, y, 1)
    }

    /// `FPCompareGT`.
    pub fn compare_gt(&self, b: &mut Builder, x: Value, y: Value) -> Value {
        self.compare_bool(b, x, y, 2)
    }

    /// `FPMax`.
    pub fn max(&self, b: &mut Builder, x: Value, y: Value) -> Value {
        self.max_min(b, x, y, true)
    }

    /// `FPMin`.
    pub fn min(&self, b: &mut Builder, x: Value, y: Value) -> Value {
        self.max_min(b, x, y, false)
    }

    /// `FPMaxNum`.
    pub fn max_num(&self, b: &mut Builder, x: Value, y: Value) -> Value {
        self.max_min_num(b, x, y, true)
    }

    /// `FPMinNum`.
    pub fn min_num(&self, b: &mut Builder, x: Value, y: Value) -> Value {
        self.max_min_num(b, x, y, false)
    }

    fn pow2(&self, b: &mut Builder, k: u32) -> Value {
        let (bias, f) = self.pick((15, 10), (127, 23), (1023, 52));
        self.k(b, u128::from(bias + k) << f)
    }

    /// `FPToFixed`: `x * 2^fbits` rounded by `r` to an `out`-bit integer,
    /// saturating, NaN giving 0. A finite `x` of at least `2^(out - fbits)`
    /// saturates; scaling it could overflow and raise OFC and IXC, which
    /// Arm's exact scaling does not, so it is scaled as the smallest such
    /// value of its sign.
    pub fn fp_to_fixed(
        &self,
        b: &mut Builder,
        x: Value,
        fbits: u32,
        signed: bool,
        r: FpRound,
        out: u32,
    ) -> Value {
        let x = if fbits == 0 {
            x
        } else {
            let f = self.frac_bits();
            let bias = (self.inf >> f) >> 1;
            let lim = self.k(b, (bias + u128::from(out - fbits)) << f);
            let m = self.magnitude(b, x);
            let big = b.cmp(CmpOp::Ule, lim, m);
            let n = self.is_nan(b, x);
            let num = b.not(n);
            let sat = b.and(big, num);
            let s = self.sign_of(b, x);
            let edge = b.or(s, lim);
            let x = b.select(sat, edge, x);
            let k = self.pow2(b, fbits);
            b.fp(FpOp::Mul, &[x, k], self.w)
        };
        let op = if signed {
            FpOp::ToSInt(r)
        } else {
            FpOp::ToUInt(r)
        };
        b.fp(op, &[x], Width::new(out))
    }

    /// `FixedToFP`: the integer `x` divided by `2^fbits`, rounded to nearest
    /// even in this format.
    pub fn fixed_to_fp(&self, b: &mut Builder, x: Value, fbits: u32, signed: bool) -> Value {
        let op = if signed {
            FpOp::FromSInt
        } else {
            FpOp::FromUInt
        };
        let r = b.fp(op, &[x], self.w);
        if fbits == 0 {
            return r;
        }
        let k = self.pow2(b, fbits);
        b.fp(FpOp::Div, &[r, k], self.w)
    }

    /// `FPRoundInt`: `x` rounded by `r` to an integral value; `exact`
    /// (FRINTX) raises IXC when that changes the value.
    pub fn round_int(&self, b: &mut Builder, x: Value, r: FpRound, exact: bool) -> Value {
        if exact {
            not_fz_exact();
        }
        let v = b.fp(FpOp::RoundInt(r), &[x], self.w);
        if exact {
            let n = self.is_nan(b, x);
            let num = b.not(n);
            let moved = b.cmp(CmpOp::Ne, v, x);
            let ixc = b.and(num, moved);
            self.raise(b, &[(ixc, FPSR_IXC)]);
        }
        self.nans(b, &[x], v)
    }

    /// `FPRoundIntN` (FRINT32*, FRINT64*): `x` rounded to an integral value
    /// by `r`; a NaN, an infinity or a result outside the `n`-bit signed
    /// range gives the most negative `n`-bit integer, `-2^(n-1)`.
    pub fn round_int_n(&self, b: &mut Builder, x: Value, r: FpRound, n: u32) -> Value {
        let v = b.fp(FpOp::RoundInt(r), &[x], self.w);
        let f = self.quiet.trailing_zeros() + 1;
        let bias = (self.inf >> f) >> 1;
        // |v| >= 2^(n-1) in its bits, with NaNs and infinities above.
        let lim = (bias + u128::from(n) - 1) << f;
        let m = self.magnitude(b, v);
        let l = self.k(b, lim);
        let out = b.cmp(CmpOp::Ule, l, m);
        let k = self.k(b, self.sign | lim);
        b.select(out, k, v)
    }

    /// `FPConvert` to the format `to`, rounding to nearest even; a NaN keeps
    /// its sign and the top of its payload and becomes quiet.
    pub fn convert(&self, b: &mut Builder, x: Value, to: &Fp) -> Value {
        let r = b.fp(FpOp::Convert, &[x], to.w);
        let n = self.is_nan(b, x);
        let (fw, tw) = (self.w.bits(), to.w.bits());
        let (ff, tf) = (
            self.quiet.trailing_zeros() + 1,
            to.quiet.trailing_zeros() + 1,
        );
        let frac = self.k(b, self.quiet * 2 - 1);
        let fx = b.and(x, frac);
        let s = self.k(b, self.sign);
        let sx = b.and(x, s);
        let (fx, sx) = if fw > tw {
            let fsh = self.k(b, u128::from(ff - tf));
            let ssh = self.k(b, u128::from(fw - tw));
            let fx = b.bin(relift_ir::BinOp::LShr, fx, fsh);
            let sx = b.bin(relift_ir::BinOp::LShr, sx, ssh);
            (b.trunc(fx, to.w), b.trunc(sx, to.w))
        } else {
            let fx = b.zext(fx, to.w);
            let sx = b.zext(sx, to.w);
            let fsh = to.k(b, u128::from(tf - ff));
            let ssh = to.k(b, u128::from(tw - fw));
            (
                b.bin(relift_ir::BinOp::Shl, fx, fsh),
                b.bin(relift_ir::BinOp::Shl, sx, ssh),
            )
        };
        let q = to.k(b, to.inf | to.quiet);
        let nan = b.or(sx, fx);
        let nan = b.or(nan, q);
        b.select(n, nan, r)
    }

    /// `FPConvert` to the narrower format `to` rounding to odd (FCVTXN):
    /// the value truncated, with its lowest bit set when inexact, so an
    /// overflow gives the largest normal number and a nonzero value too small
    /// for `to` its smallest subnormal. Built from the nearest-even
    /// conversion, which converts back exactly.
    pub fn convert_odd(&self, b: &mut Builder, x: Value, to: &Fp) -> Value {
        not_fz_exact();
        let r = self.convert(b, x, to);
        let back = b.fp(FpOp::Convert, &[r], self.w);
        let (mx, mb) = (self.magnitude(b, x), self.magnitude(b, back));
        let exact = b.cmp(CmpOp::Eq, mb, mx);
        let above = b.cmp(CmpOp::Ult, mx, mb);
        let one = to.k(b, 1);
        let down = b.sub(r, one);
        let t = b.select(above, down, r);
        let odd = b.or(t, one);
        let n = self.is_nan(b, x);
        let keep = b.or(exact, n);
        b.select(keep, r, odd)
    }

    fn k64(b: &mut Builder, v: u64) -> Value {
        b.konst(Width::W64, u128::from(v))
    }

    fn op64(b: &mut Builder, op: BinOp, x: Value, k: u64) -> Value {
        let k = Fp::k64(b, k);
        b.bin(op, x, k)
    }

    fn frac_bits(&self) -> u32 {
        self.quiet.trailing_zeros() + 1
    }

    /// The fraction widened to 52 bits and the biased exponent, as 64-bit
    /// values.
    fn unpack52(&self, b: &mut Builder, x: Value) -> (Value, Value) {
        let f = self.frac_bits();
        let x64 = if self.w == Width::W64 {
            x
        } else {
            b.zext(x, Width::W64)
        };
        let frac = Fp::op64(b, BinOp::And, x64, (1u64 << f) - 1);
        let frac = Fp::op64(b, BinOp::Shl, frac, u64::from(52 - f));
        let e = Fp::op64(b, BinOp::LShr, x64, u64::from(f));
        let emask = (self.inf >> f) as u64;
        let exp = Fp::op64(b, BinOp::And, e, emask);
        (frac, exp)
    }

    fn pack(&self, b: &mut Builder, sign: Value, exp: Value, frac52: Value) -> Value {
        let f = self.frac_bits();
        let emask = (self.inf >> f) as u64;
        let e = Fp::op64(b, BinOp::And, exp, emask);
        let e = Fp::op64(b, BinOp::Shl, e, u64::from(f));
        let fr = Fp::op64(b, BinOp::LShr, frac52, u64::from(52 - f));
        let r = b.or(e, fr);
        let r = if self.w == Width::W64 {
            r
        } else {
            b.trunc(r, self.w)
        };
        b.or(r, sign)
    }

    fn sign_of(&self, b: &mut Builder, x: Value) -> Value {
        let s = self.k(b, self.sign);
        b.and(x, s)
    }

    /// `FPRecipEstimate` (FRECPE) for FPCR zero or FZ: under FZ a denormal operand is a zero and an operand of at least
    /// `2^(emax - 1)`, whose reciprocal would be denormal, gives the zero of its sign and UFC.
    pub fn recip_estimate(&self, b: &mut Builder, x: Value) -> Value {
        let x = self.flush(b, x);
        let sign = self.sign_of(b, x);
        let (frac, exp) = self.unpack52(b, x);
        let zero64 = Fp::k64(b, 0);
        let e0 = b.cmp(CmpOp::Eq, exp, zero64);
        let b51 = Fp::op64(b, BinOp::LShr, frac, 51);
        let top = b.trunc(b51, Width::W1);
        let f_a = Fp::op64(b, BinOp::And, frac, (1u64 << 50) - 1);
        let f_a = Fp::op64(b, BinOp::Shl, f_a, 2);
        let f_b = Fp::op64(b, BinOp::And, frac, (1u64 << 51) - 1);
        let f_b = Fp::op64(b, BinOp::Shl, f_b, 1);
        let fsub = b.select(top, f_b, f_a);
        let minus1 = Fp::k64(b, u64::MAX);
        let esub = b.select(top, zero64, minus1);
        let frac = b.select(e0, fsub, frac);
        let exp = b.select(e0, esub, exp);
        let hi = Fp::op64(b, BinOp::LShr, frac, 44);
        let scaled = Fp::op64(b, BinOp::Or, hi, 256);
        let est = recip_est9(b, scaled);
        let c = self.pick(29, 253, 2045);
        let ck = Fp::k64(b, c);
        let rexp = b.bin(BinOp::Sub, ck, exp);
        let fr = Fp::op64(b, BinOp::And, est, 0xff);
        let fr = Fp::op64(b, BinOp::Shl, fr, 44);
        let f1 = Fp::op64(b, BinOp::LShr, fr, 1);
        let f1 = Fp::op64(b, BinOp::Or, f1, 1 << 51);
        let f2 = Fp::op64(b, BinOp::LShr, fr, 2);
        let f2 = Fp::op64(b, BinOp::Or, f2, 1 << 50);
        let r0 = b.cmp(CmpOp::Eq, rexp, zero64);
        let rm1 = b.cmp(CmpOp::Eq, rexp, minus1);
        let fr = b.select(r0, f1, fr);
        let fr = b.select(rm1, f2, fr);
        let rexp = b.select(rm1, zero64, rexp);
        let normal = self.pack(b, sign, rexp, fr);
        let tiny_k = self.pick(1u128 << 8, 1u128 << 21, 1u128 << 50);
        let m = self.magnitude(b, x);
        let tk = self.k(b, tiny_k);
        let tiny = b.cmp(CmpOp::Ult, m, tk);
        let inf = self.k(b, self.inf);
        let sinf = b.or(sign, inf);
        let r = b.select(tiny, sinf, normal);
        let isinf = self.is_inf(b, x);
        let r = b.select(isinf, sign, r);
        let big = match FZ_FPCR.with(|c| c.get()) {
            Some(fpcr) => {
                let fz = b.extract(fpcr, 24, Width::new(1));
                let f = self.frac_bits();
                let emax = (self.inf >> f) - 1;
                let lim = self.k(b, (emax - 1) << f);
                let large = b.cmp(CmpOp::Ule, lim, m);
                let fin = b.cmp(CmpOp::Ult, m, inf);
                let large = b.and(large, fin);
                b.and(fz, large)
            }
            None => b.konst(Width::new(1), 0),
        };
        let r = b.select(big, sign, r);
        let sn = self.is_snan(b, x);
        let iz = self.is_zero(b, x);
        let nz = b.not(iz);
        let ovf = b.and(tiny, nz);
        self.raise(
            b,
            &[
                (sn, FPSR_IOC),
                (iz, FPSR_DZC),
                (ovf, FPSR_OFC | FPSR_IXC),
                (big, FPSR_UFC),
            ],
        );
        self.nans(b, &[x], r)
    }

    /// `FPRecpX` (FRECPX) for FPCR zero or FZ: the sign, the operand's own
    /// exponent inverted (all ones but the lowest bit for a zero exponent) and
    /// a zero fraction; a NaN as `FPProcessNaN` gives it. Under FZ a denormal
    /// operand raises Input Denormal.
    pub fn recp_x(&self, b: &mut Builder, x: Value) -> Value {
        let (_, mut flags) = self.flush_quiet(b, x);
        let sn = self.is_snan(b, x);
        flags.push((sn, FPSR_IOC));
        self.raise(b, &flags);
        let inf = self.k(b, self.inf);
        let e = b.and(x, inf);
        let zero = self.k(b, 0);
        let e0 = b.cmp(CmpOp::Eq, e, zero);
        let inv = b.xor(e, inf);
        let low = self.k(b, self.inf & !(self.inf - 1));
        let max_m1 = b.xor(inf, low);
        let exp = b.select(e0, max_m1, inv);
        let sign = self.sign_of(b, x);
        let r = b.or(exp, sign);
        self.nans(b, &[x], r)
    }

    /// `FPRSqrtEstimate` (FRSQRTE) for FPCR zero or FZ (a denormal operand is a zero).
    pub fn rsqrt_estimate(&self, b: &mut Builder, x: Value) -> Value {
        let x = self.flush(b, x);
        let sign = self.sign_of(b, x);
        let (frac, exp) = self.unpack52(b, x);
        let zero64 = Fp::k64(b, 0);
        let e0 = b.cmp(CmpOp::Eq, exp, zero64);
        let lz = b.un(UnOp::Clz, frac);
        let lz52 = Fp::op64(b, BinOp::Sub, lz, 12);
        let sh = Fp::op64(b, BinOp::Add, lz52, 1);
        let fsub = b.bin(BinOp::Shl, frac, sh);
        let fsub = Fp::op64(b, BinOp::And, fsub, (1u64 << 52) - 1);
        let esub = b.bin(BinOp::Sub, zero64, lz52);
        let frac = b.select(e0, fsub, frac);
        let exp = b.select(e0, esub, exp);
        let odd = b.trunc(exp, Width::W1);
        let s_even = Fp::op64(b, BinOp::LShr, frac, 44);
        let s_even = Fp::op64(b, BinOp::Or, s_even, 256);
        let s_odd = Fp::op64(b, BinOp::LShr, frac, 45);
        let s_odd = Fp::op64(b, BinOp::Or, s_odd, 128);
        let a = b.select(odd, s_odd, s_even);
        let est = rsqrt_est9(b, a);
        let c = self.pick(44, 380, 3068);
        let ck = Fp::k64(b, c);
        let d = b.bin(BinOp::Sub, ck, exp);
        let rexp = Fp::op64(b, BinOp::LShr, d, 1);
        let fr = Fp::op64(b, BinOp::And, est, 0xff);
        let fr = Fp::op64(b, BinOp::Shl, fr, 44);
        let zero = self.k(b, 0);
        let normal = self.pack(b, zero, rexp, fr);
        let isinf = self.is_inf(b, x);
        let r = b.select(isinf, zero, normal);
        let neg = b.cmp(CmpOp::Ne, sign, zero);
        let dn = self.default_nan(b);
        let r = b.select(neg, dn, r);
        let iz = self.is_zero(b, x);
        let inf = self.k(b, self.inf);
        let sinf = b.or(sign, inf);
        let r = b.select(iz, sinf, r);
        let sn = self.is_snan(b, x);
        let n = self.is_nan(b, x);
        let num = b.not(n);
        let nz = b.not(iz);
        let negnum = b.and(neg, num);
        let negnum = b.and(negnum, nz);
        let ioc = b.or(sn, negnum);
        self.raise(b, &[(ioc, FPSR_IOC), (iz, FPSR_DZC)]);
        self.nans(b, &[x], r)
    }

    /// The fused steps. Only the computation whose result is chosen gets the
    /// operands and the others get zeros, which raise nothing, so the host
    /// raises the flags of that one alone, as Arm does. Under FZ the operands
    /// are flushed first; `base + x * y` of two binary32 or binary64 values is
    /// zero or far from the denormals, so the host's FZ result is Arm's.
    fn step(
        &self,
        b: &mut Builder,
        x: Value,
        y: Value,
        base: u128,
        special: u128,
        halve: bool,
    ) -> Value {
        let (x, y) = (self.flush(b, x), self.flush(b, y));
        let s = self.k(b, self.sign);
        let nx = b.xor(x, s);
        let (ix, iy) = (self.is_inf(b, nx), self.is_inf(b, y));
        let (zx, zy) = (self.is_zero(b, nx), self.is_zero(b, y));
        let p = b.and(ix, zy);
        let q = b.and(zx, iy);
        let inv = b.or(p, q);
        let anyinf = b.or(ix, iy);
        let sx = b.xor(nx, y);
        let sxs = b.and(sx, s);
        let inf = self.k(b, self.inf);
        let sinf = b.or(sxs, inf);
        let zero = self.k(b, 0);
        let ox = b.select(inv, zero, nx);
        let oy = b.select(inv, zero, y);
        let kb = self.k(b, base);
        let r = if halve {
            let half = self.k(b, self.pick(0x3800, 0x3f00_0000, 0x3fe0_0000_0000_0000));
            let two = self.k(b, self.pick(0x4000, 0x4000_0000, 0x4000_0000_0000_0000));
            let kh = self.k(b, special);
            let f = self.frac_bits();
            let lowest = self.k(b, 2u128 << f);
            let (mx, my) = (self.magnitude(b, nx), self.magnitude(b, y));
            let xn = b.cmp(CmpOp::Ule, lowest, mx);
            let yn = b.cmp(CmpOp::Ule, lowest, my);
            let nxn = b.not(xn);
            let on_y = b.and(nxn, yn);
            let either = b.or(xn, yn);
            let (fx, fy) = (b.select(either, zero, ox), b.select(either, zero, oy));
            let full = b.fp(FpOp::MulAdd, &[fx, fy, kb], self.w);
            let slow = b.fp(FpOp::Div, &[full, two], self.w);
            let (ax, ay) = (b.select(xn, ox, zero), b.select(xn, oy, zero));
            let hx = b.fp(FpOp::Mul, &[ax, half], self.w);
            let rx = b.fp(FpOp::MulAdd, &[hx, ay, kh], self.w);
            let (bx, by) = (b.select(on_y, ox, zero), b.select(on_y, oy, zero));
            let hy = b.fp(FpOp::Mul, &[by, half], self.w);
            let ry = b.fp(FpOp::MulAdd, &[bx, hy, kh], self.w);
            let r = b.select(yn, ry, slow);
            b.select(xn, rx, r)
        } else {
            b.fp(FpOp::MulAdd, &[ox, oy, kb], self.w)
        };
        let r = b.select(anyinf, sinf, r);
        let sp = self.k(b, special);
        let r = b.select(inv, sp, r);
        self.nans(b, &[nx, y], r)
    }

    /// `FPRecipStepFused` (FRECPS): `2 - x * y` with one rounding.
    pub fn recip_step(&self, b: &mut Builder, x: Value, y: Value) -> Value {
        let two = self.pick(0x4000, 0x4000_0000, 0x4000_0000_0000_0000);
        self.step(b, x, y, two, two, false)
    }

    /// `FPRSqrtStepFused` (FRSQRTS): `(3 - x * y) / 2`.
    pub fn rsqrt_step(&self, b: &mut Builder, x: Value, y: Value) -> Value {
        let (three, one5) = self.pick(
            (0x4200, 0x3e00),
            (0x4040_0000, 0x3fc0_0000),
            (0x4008_0000_0000_0000, 0x3ff8_0000_0000_0000),
        );
        self.step(b, x, y, three, one5, true)
    }
}

/// `RecipEstimate` without increased precision: the 9-bit estimate for the
/// 64-bit index `a` (256 to 511), as a 64-bit value.
fn recip_est9(b: &mut Builder, a: Value) -> Value {
    let a2 = Fp::op64(b, BinOp::Shl, a, 1);
    let a2 = Fp::op64(b, BinOp::Or, a2, 1);
    let num = Fp::k64(b, 1 << 19);
    let q = b.bin(BinOp::UDiv, num, a2);
    let q = Fp::op64(b, BinOp::Add, q, 1);
    Fp::op64(b, BinOp::LShr, q, 1)
}

/// `UnsignedRecipEstimate` (URECPE) of the 32-bit `x`: all ones when bit 31
/// is clear, else the 9-bit estimate of bits 31 to 23 in the top bits.
pub fn urecpe(b: &mut Builder, x: Value) -> Value {
    unsigned_estimate(b, x, false)
}

/// `UnsignedRSqrtEstimate` (URSQRTE) of the 32-bit `x`: all ones when bits
/// 31 and 30 are clear, else the 9-bit estimate of bits 31 to 23 in the top
/// bits.
pub fn ursqrte(b: &mut Builder, x: Value) -> Value {
    unsigned_estimate(b, x, true)
}

fn unsigned_estimate(b: &mut Builder, x: Value, rsqrt: bool) -> Value {
    let x64 = b.zext(x, Width::W64);
    let a = Fp::op64(b, BinOp::LShr, x64, 23);
    let est = if rsqrt {
        rsqrt_est9(b, a)
    } else {
        recip_est9(b, a)
    };
    let r = Fp::op64(b, BinOp::Shl, est, 23);
    let r = b.trunc(r, Width::W32);
    let top = Fp::op64(b, BinOp::LShr, x64, if rsqrt { 30 } else { 31 });
    let zero = Fp::k64(b, 0);
    let small = b.cmp(CmpOp::Eq, top, zero);
    let ones = b.konst(Width::W32, mask(32));
    b.select(small, ones, r)
}

/// `RecipSqrtEstimate` without increased precision: the 9-bit estimate for
/// the 64-bit index `a` (128 to 511), as a 64-bit value.
fn rsqrt_est9(b: &mut Builder, a: Value) -> Value {
    let k256 = Fp::k64(b, 256);
    let small = b.cmp(CmpOp::Ult, a, k256);
    let a_s = Fp::op64(b, BinOp::Shl, a, 1);
    let a_s = Fp::op64(b, BinOp::Or, a_s, 1);
    let a_l = Fp::op64(b, BinOp::And, a, !1);
    let a_l = Fp::op64(b, BinOp::Add, a_l, 1);
    let a_l = Fp::op64(b, BinOp::Shl, a_l, 1);
    let a2 = b.select(small, a_s, a_l);
    let mut lo = Fp::k64(b, 512);
    let mut hi = Fp::k64(b, 1023);
    let limit = Fp::k64(b, 1 << 28);
    for _ in 0..10 {
        let sum = b.add(lo, hi);
        let mid = Fp::op64(b, BinOp::LShr, sum, 1);
        let m1 = Fp::op64(b, BinOp::Add, mid, 1);
        let sq = b.bin(BinOp::Mul, m1, m1);
        let prod = b.bin(BinOp::Mul, a2, sq);
        let below = b.cmp(CmpOp::Ult, prod, limit);
        let next_lo = Fp::op64(b, BinOp::Add, mid, 1);
        lo = b.select(below, next_lo, lo);
        hi = b.select(below, hi, mid);
    }
    let r = Fp::op64(b, BinOp::Add, lo, 1);
    Fp::op64(b, BinOp::LShr, r, 1)
}
