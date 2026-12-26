//! What the generated ARMv4T templates call: the guest state as the
//! instruction sees it, the condition guard, branch exits and the bus
//! events that become the block's cycle cost.

use relift_ir::{BinOp, Builder, CmpOp, Exit, Flow, Next, Reg, Value, Width};

use crate::decode::Profile;
use crate::regs::{self, Bank, Mode};

/// The slow-path code of a guard that leaves when the instruction's
/// condition fails: the instruction does nothing and costs 1S.
pub const COND_FAIL: u32 = 0x434f_4e44;

/// The slow-path code of a guard that leaves when FPSCR's vector mode
/// (LEN and STRIDE) is not the one the block was lifted for: the runtime
/// lifts the block again for the mode it finds, or stops with a report.
pub const VFP_VECTOR: u32 = 0x5646_5056;

/// FPSCR.QC, the cumulative saturation bit of ARMv7 (kept in
/// `FPSCR_STAT`).
pub const V7_QC: u32 = 1 << 27;
/// FPSCR.AHP, the alternative half-precision bit of ARMv7 (kept in
/// `FPSCR_CTRL`).
pub const V7_AHP: u32 = 1 << 26;

/// The FPSCR short-vector mode a block is lifted for: `len` elements
/// (FPSCR.LEN + 1) `stride` registers apart (1, or 2 for STRIDE 11).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct VecMode {
    /// The vector length, 1 to 8.
    pub len: u32,
    /// The stride, 1 or 2.
    pub stride: u32,
}

impl VecMode {
    /// Scalar operation (LEN and STRIDE zero).
    pub const SCALAR: VecMode = VecMode { len: 1, stride: 1 };

    /// The mode of FPSCR value `fpscr`; `None` for the reserved STRIDE
    /// values 01 and 10.
    pub fn of(fpscr: u32) -> Option<VecMode> {
        let stride = match fpscr >> 20 & 3 {
            0 => 1,
            3 => 2,
            _ => return None,
        };
        Some(VecMode {
            len: (fpscr >> 16 & 7) + 1,
            stride,
        })
    }

    /// FPSCR's LEN and STRIDE bits for this mode.
    pub fn bits(self) -> u32 {
        (self.len - 1) << 16 | if self.stride == 2 { 3 << 20 } else { 0 }
    }
}

/// A floating-point function of the VFP cut (see [`super::vfp`]).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VfpOp {
    /// `FPAdd`.
    Add,
    /// `FPSub`.
    Sub,
    /// `FPMul`.
    Mul,
    /// `FPDiv`.
    Div,
    /// `FPSqrt`.
    Sqrt,
    /// `FPCompare`, signaling (VCMPE) or quiet: NZCV as four bits.
    Compare(bool),
    /// `FPConvert` to a format of this many bits.
    Convert(u32),
    /// `FPToFixed` to a 32-bit integer, rounding toward zero or by FPSCR.
    ToInt {
        /// The integer is signed.
        signed: bool,
        /// Round toward zero (else by FPSCR.RMode).
        zero: bool,
    },
    /// `FixedToFP` from a 32-bit integer, rounding by FPSCR.RMode.
    FromInt {
        /// The integer is signed.
        signed: bool,
    },
    /// `FPToFixed` to a fixed-point value of `size` bits (16 or 32) with
    /// `fbits` fraction bits, rounding toward zero.
    ToFixed {
        /// The fixed-point value is signed.
        signed: bool,
        /// The fraction bits.
        fbits: u32,
        /// Its width.
        size: u32,
    },
    /// `FixedToFP` from a fixed-point value of `size` bits (16 or 32) with
    /// `fbits` fraction bits, rounding to nearest or by FPSCR.RMode.
    FromFixed {
        /// The fixed-point value is signed.
        signed: bool,
        /// The fraction bits.
        fbits: u32,
        /// Its width.
        size: u32,
        /// Round to nearest, ties to even (else by FPSCR.RMode).
        nearest: bool,
    },
    /// `FPMax`.
    Max,
    /// `FPMin`.
    Min,
    /// `FPCompareEQ`, as one bit.
    CmpEq,
    /// `FPCompareGE`, as one bit.
    CmpGe,
    /// `FPCompareGT`, as one bit.
    CmpGt,
    /// `FPRecipEstimate`.
    RecipEstimate,
    /// `FPRSqrtEstimate`.
    RSqrtEstimate,
    /// `FPRecipStep` (Standard FPSCR value).
    RecipStep,
    /// `FPRSqrtStep` (Standard FPSCR value).
    RSqrtStep,
    /// `UnsignedRecipEstimate`.
    URecipEstimate,
    /// `UnsignedRSqrtEstimate`.
    URSqrtEstimate,
}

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

/// One bus cycle of the instruction, in order (GBATEK "ARM CPU Instruction
/// Cycle Times"): N and S accesses of code or data and internal cycles.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Bus {
    /// A code fetch; `true` when sequential.
    Code(bool, u32),
    /// A data read; `true` when sequential, with the width in bytes.
    Read(bool, u32),
    /// A data write.
    Write(bool, u32),
    /// Internal cycles.
    I(u32),
    /// Internal cycles taken only at run time (multiply early termination).
    IDyn(u32),
}

/// The guest state of one instruction while its template runs; see the
/// A64 `St` for why writes are kept until [`St::finish`].
#[derive(Debug)]
pub struct St {
    cur: Vec<Option<Value>>,
    exit: Option<(Next, Kind)>,
    thumb: bool,
    /// The bus events so far.
    pub bus: Vec<Bus>,
    force_n: bool,
    /// The instruction ends at a sync point (a coprocessor write).
    sync: bool,
    /// The CPU has the ARMv5 rules (the Q flag).
    v5: bool,
    /// The CPU has the ARMv6 rules (the GE and E bits).
    v6: bool,
    /// The CPU has a Thumb state (not ARMv3, where PSR bit 5 is reserved).
    t_bit: bool,
    /// The CPU has the ARMv7 FPSCR (QC and AHP kept).
    v7: bool,
    /// The FPSCR vector mode the instruction is lifted for.
    vec: VecMode,
    /// The instruction depends on the vector mode.
    vec_used: bool,
    /// The vector mode makes the instruction UNPREDICTABLE.
    vec_bad: bool,
    /// The instruction is a 32-bit Thumb one (ARMv7).
    pub(crate) wide: bool,
    /// The IT state the instruction runs in (ARMv7 Thumb; 0 outside an IT
    /// block).
    pub(crate) it: u8,
    /// The IT state an IT instruction sets.
    pub(crate) it_next: Option<u8>,
}

impl St {
    /// A state that has written nothing, on an ARMv4T CPU.
    pub fn new(thumb: bool) -> St {
        St::for_profile(thumb, Profile::V4t)
    }

    /// A state that has written nothing, on a CPU of `profile`.
    pub fn for_profile(thumb: bool, profile: Profile) -> St {
        St {
            cur: Vec::new(),
            exit: None,
            thumb,
            bus: Vec::new(),
            force_n: false,
            sync: false,
            v5: match profile {
                Profile::V5te | Profile::V6k | Profile::V7 | Profile::Xscale => true,
                Profile::V4t | Profile::V3 => false,
            },
            v6: match profile {
                Profile::V6k | Profile::V7 => true,
                Profile::V4t | Profile::V5te | Profile::V3 | Profile::Xscale => false,
            },
            t_bit: match profile {
                Profile::V3 => false,
                Profile::V4t | Profile::V5te | Profile::V6k | Profile::V7 | Profile::Xscale => true,
            },
            v7: match profile {
                Profile::V7 => true,
                Profile::V4t | Profile::V5te | Profile::V6k | Profile::V3 | Profile::Xscale => {
                    false
                }
            },
            vec: VecMode::SCALAR,
            vec_used: false,
            vec_bad: false,
            wide: false,
            it: 0,
            it_next: None,
        }
    }

    /// The same state, lifting for the FPSCR vector mode `vec`.
    pub fn with_vec(mut self, vec: VecMode) -> St {
        self.vec = vec;
        self
    }

    /// Whether the instruction depends on FPSCR's vector mode, and whether
    /// that mode makes it UNPREDICTABLE.
    pub fn vec_dependence(&self) -> (bool, bool) {
        (self.vec_used, self.vec_bad)
    }

    fn len(&self) -> u64 {
        if self.thumb && !self.wide { 2 } else { 4 }
    }

    /// The current value of `r`.
    pub fn get(&mut self, b: &mut Builder, r: Reg) -> Value {
        if let Some(Some(v)) = self.cur.get(r.index()) {
            return *v;
        }
        b.get(r)
    }

    /// Writes `v` to `r`, or under `g` keeps the old value when `g` is 0.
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

    /// `R[n]` of the current mode, n from 0 to 14 (the overlay's `R_read`
    /// gives the PC values).
    /// A template may compute the read of R15 on a path a static condition
    /// then discards; it reads as 0.
    pub fn r_read(&mut self, b: &mut Builder, n: u32) -> Value {
        if n == 15 {
            return b.konst(Width::W32, 0);
        }
        self.get(b, regs::r(n))
    }

    /// Writes `R[n]`; a write of R15 is a jump.
    pub fn r_set(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        if n == 15 {
            self.branch(b, Target::Dynamic(v), Kind::Jump, g);
            return;
        }
        self.set(b, regs::r(n), v, g);
    }

    /// Writes the Thumb bit.
    pub fn set_thumb(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        self.set(b, regs::T, v, g);
    }

    fn mode_is(&mut self, b: &mut Builder, m: Value, mode: Mode) -> Value {
        let k = b.konst(Width::W8, u128::from(mode.bits()));
        b.cmp(CmpOp::Eq, m, k)
    }

    fn any_mode(&mut self, b: &mut Builder, m: Value, modes: &[Mode]) -> Value {
        let mut acc = b.konst(Width::W1, 0);
        for &x in modes {
            let e = self.mode_is(b, m, x);
            acc = b.or(acc, e);
        }
        acc
    }

    fn and_guard(b: &mut Builder, c: Value, g: Option<Value>) -> Value {
        match g {
            Some(g) => b.and(c, g),
            None => c,
        }
    }

    /// Whether mode `m` keeps register `n` (8 to 14) in `bank`.
    fn in_bank(&mut self, b: &mut Builder, m: Value, n: u32, bank: Bank) -> Value {
        let modes: Vec<Mode> = Mode::ALL
            .into_iter()
            .filter(|x| x.bank(n) == bank)
            .collect();
        self.any_mode(b, m, &modes)
    }

    /// Whether the current mode has an SPSR.
    pub fn has_spsr(&mut self, b: &mut Builder) -> Value {
        let m = self.get(b, regs::M);
        let none = self.any_mode(b, m, &[Mode::Usr, Mode::Sys]);
        let one = b.konst(Width::W1, 1);
        b.xor(none, one)
    }

    /// Changes the mode bits to `new` (when `g` is 1): the current view of
    /// `r8` to `r14` goes to the banks of the old mode and comes from the
    /// banks of the new one.
    pub fn switch_mode(&mut self, b: &mut Builder, new: Value, g: Option<Value>) {
        let old = self.get(b, regs::M);
        let new = match g {
            Some(g) => b.select(g, new, old),
            None => new,
        };
        let one = b.konst(Width::W1, 1);
        for n in 8..15 {
            let cur = self.get(b, regs::r(n));
            let mut view = cur;
            for bank in Bank::ALL {
                let Some(slot) = bank.slot(n) else {
                    continue;
                };
                let was = self.in_bank(b, old, n, bank);
                let will = self.in_bank(b, new, n, bank);
                let not_will = b.xor(will, one);
                let not_was = b.xor(was, one);
                let save = b.and(was, not_will);
                let load = b.and(will, not_was);
                let kept = self.get(b, slot);
                view = b.select(load, kept, view);
                self.set(b, slot, cur, Some(save));
            }
            self.set(b, regs::r(n), view, None);
        }
        self.set(b, regs::M, new, None);
    }

    /// The CPSR.
    pub fn cpsr(&mut self, b: &mut Builder) -> Value {
        let mut acc = self.get(b, regs::PSR_RSVD);
        for (r, bit) in [
            (regs::N, 31),
            (regs::Z, 30),
            (regs::C, 29),
            (regs::V, 28),
            (regs::I, 7),
            (regs::F, 6),
            (regs::T, 5),
        ] {
            let v = self.get(b, r);
            let v = b.zext(v, Width::W32);
            let k = b.konst(Width::W32, bit);
            let v = b.bin(BinOp::Shl, v, k);
            acc = b.or(acc, v);
        }
        let m = self.get(b, regs::M);
        let m = b.zext(m, Width::W32);
        let k = b.konst(Width::W32, 0x1f);
        let m = b.and(m, k);
        b.or(acc, m)
    }

    /// The SPSR of the current mode; in user and system mode, which have
    /// none, the CPSR.
    pub fn spsr(&mut self, b: &mut Builder) -> Value {
        let mut acc = self.cpsr(b);
        let m = self.get(b, regs::M);
        for x in Mode::ALL {
            let Some(slot) = x.spsr() else {
                continue;
            };
            let is = self.mode_is(b, m, x);
            let v = self.get(b, slot);
            acc = b.select(is, v, acc);
        }
        acc
    }

    fn set_psr_bit(&mut self, b: &mut Builder, r: Reg, v: Value, bit: u32, g: Option<Value>) {
        let x = b.extract(v, bit, Width::W1);
        self.set(b, r, x, g);
    }

    fn set_flags_from(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        for (r, bit) in [(regs::N, 31), (regs::Z, 30), (regs::C, 29), (regs::V, 28)] {
            self.set_psr_bit(b, r, v, bit, g);
        }
    }

    /// MSR to the CPSR with field mask `mask` (bit 0 c, bit 3 f): the f
    /// field writes the flags; the c field writes the mode and the
    /// interrupt masks outside user mode (not the Thumb bit). ARMv4T has no
    /// storage behind the x and s fields.
    pub fn write_cpsr(&mut self, b: &mut Builder, v: Value, mask: u32, g: Option<Value>) {
        if mask & 1 != 0 {
            let m = self.get(b, regs::M);
            let usr = self.mode_is(b, m, Mode::Usr);
            let one = b.konst(Width::W1, 1);
            let priv_ = b.xor(usr, one);
            let gg = Self::and_guard(b, priv_, g);
            self.set_psr_bit(b, regs::I, v, 7, Some(gg));
            self.set_psr_bit(b, regs::F, v, 6, Some(gg));
            let k = b.konst(Width::W32, 0x1f);
            let nm = b.and(v, k);
            let nm = b.trunc(nm, Width::W8);
            self.switch_mode(b, nm, Some(gg));
        }
        if mask & 8 != 0 {
            self.set_flags_from(b, v, g);
            if self.v5 {
                let q = b.extract(v, 27, Width::W1);
                self.set_q(b, q, g);
            }
        }
        if self.v6 {
            self.write_cpsr_v6(b, v, mask, g);
        }
    }

    /// ARMv6: the s field writes GE (any mode); the x field writes E (any
    /// mode) and A (outside user mode).
    fn write_cpsr_v6(&mut self, b: &mut Builder, v: Value, mask: u32, g: Option<Value>) {
        if mask & 4 != 0 {
            let ge = b.extract(v, 16, Width::new(4));
            self.set_ge(b, ge, g);
        }
        if mask & 2 != 0 {
            let e = b.extract(v, 9, Width::W1);
            self.set_e(b, e, g);
            let m = self.get(b, regs::M);
            let usr = self.mode_is(b, m, Mode::Usr);
            let one = b.konst(Width::W1, 1);
            let priv_ = b.xor(usr, one);
            let gg = Self::and_guard(b, priv_, g);
            let a = b.extract(v, 8, Width::W1);
            self.set_rsvd_bits(b, a, 8, 1, Some(gg));
        }
    }

    /// MSR to the SPSR of the current mode with field mask `mask`; the
    /// mode field's bit 4 reads 1 after a write of the c field (measured on
    /// an AGB-001).
    pub fn write_spsr(&mut self, b: &mut Builder, v: Value, mask: u32, g: Option<Value>) {
        let mut keep = 0u128;
        if mask & 1 != 0 {
            keep |= 0xff;
        }
        if mask & 8 != 0 {
            keep |= if self.v5 { 0xf800_0000 } else { 0xf000_0000 };
        }
        if self.v6 {
            if mask & 2 != 0 {
                keep |= 0xff00;
            }
            if mask & 4 != 0 {
                keep |= 0x00ff_0000;
            }
        }
        let force = if mask & 1 != 0 { 0x10 } else { 0 };
        let m = self.get(b, regs::M);
        let kk = b.konst(Width::W32, keep);
        let nk = b.konst(Width::W32, !keep & 0xffff_ffff);
        let fk = b.konst(Width::W32, force);
        let part = b.and(v, kk);
        for x in Mode::ALL {
            let Some(slot) = x.spsr() else {
                continue;
            };
            let is = self.mode_is(b, m, x);
            let gg = Self::and_guard(b, is, g);
            let old = self.get(b, slot);
            let kept = b.and(old, nk);
            let new = b.or(kept, part);
            let new = b.or(new, fk);
            self.set(b, slot, new, Some(gg));
        }
    }

    /// CPSR := SPSR in a mode with an SPSR (keeping the Thumb bit set when
    /// `keep_t`); nothing in user and system mode. ARMv3 stays in ARM state.
    pub fn restore_cpsr(&mut self, b: &mut Builder, keep_t: bool, g: Option<Value>) {
        let has = self.has_spsr(b);
        let gg = Self::and_guard(b, has, g);
        let sp = self.spsr(b);
        self.set_flags_from(b, sp, Some(gg));
        self.set_psr_bit(b, regs::I, sp, 7, Some(gg));
        self.set_psr_bit(b, regs::F, sp, 6, Some(gg));
        if self.t_bit && keep_t {
            let one = b.konst(Width::W1, 1);
            self.set(b, regs::T, one, Some(gg));
        } else if self.t_bit {
            self.set_psr_bit(b, regs::T, sp, 5, Some(gg));
        }
        let k = b.konst(Width::W32, 0x0fff_ff00);
        let rsvd = b.and(sp, k);
        self.set(b, regs::PSR_RSVD, rsvd, Some(gg));
        let k = b.konst(Width::W32, 0x1f);
        let nm = b.and(sp, k);
        let nm = b.trunc(nm, Width::W8);
        self.switch_mode(b, nm, Some(gg));
    }

    /// `r[n]` of the user bank: the current `r[n]` in user and system mode
    /// and for `r0` to `r7`.
    pub fn user_read(&mut self, b: &mut Builder, n: u32) -> Value {
        let cur = self.r_read(b, n);
        let Some(slot) = Bank::Usr.slot(n) else {
            return cur;
        };
        let m = self.get(b, regs::M);
        let view = self.in_bank(b, m, n, Bank::Usr);
        let kept = self.get(b, slot);
        b.select(view, cur, kept)
    }

    /// Writes `r[n]` of the user bank.
    pub fn user_set(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        let Some(slot) = Bank::Usr.slot(n) else {
            self.r_set(b, n, v, g);
            return;
        };
        let m = self.get(b, regs::M);
        let view = self.in_bank(b, m, n, Bank::Usr);
        let one = b.konst(Width::W1, 1);
        let away = b.xor(view, one);
        let g1 = Self::and_guard(b, view, g);
        let g2 = Self::and_guard(b, away, g);
        self.set(b, regs::r(n), v, Some(g1));
        self.set(b, slot, v, Some(g2));
    }

    /// A branch to `addr` with the low bits the Thumb bit (as the
    /// instruction left it) ignores.
    pub fn branch_aligned(&mut self, b: &mut Builder, addr: Value, g: Option<Value>) {
        let t = self.get(b, regs::T);
        let k1 = b.konst(Width::W32, 0xffff_fffe);
        let k2 = b.konst(Width::W32, 0xffff_fffc);
        let mask = b.select(t, k1, k2);
        let target = b.and(addr, mask);
        self.branch(b, Target::Dynamic(target), Kind::Jump, g);
    }

    /// The software interrupt: SPSR_svc := CPSR, supervisor mode in ARM
    /// state with IRQs masked, `r14_svc` the next instruction, PC 0x08.
    pub fn svc(&mut self, b: &mut Builder, g: Option<Value>) {
        let old = self.cpsr(b);
        let svc = b.konst(Width::W8, u128::from(Mode::Svc.bits()));
        self.switch_mode(b, svc, g);
        let next = b.pc().wrapping_add(self.len());
        let lr = b.konst(Width::W32, u128::from(next));
        self.set(b, regs::r(14), lr, g);
        if let Some(slot) = Mode::Svc.spsr() {
            self.set(b, slot, old, g);
        }
        let zero = b.konst(Width::W1, 0);
        let one = b.konst(Width::W1, 1);
        self.set(b, regs::T, zero, g);
        self.set(b, regs::I, one, g);
        self.branch(b, Target::Const(0x08), Kind::Call, g);
    }

    /// ARMv5TE: the sticky overflow flag Q, bit 27 of the CPSR (kept in
    /// `psr_rsvd`).
    pub fn q(&mut self, b: &mut Builder) -> Value {
        let r = self.get(b, regs::PSR_RSVD);
        b.extract(r, 27, Width::W1)
    }

    /// Writes Q (an instruction only ever sets it; MSR writes it).
    pub fn set_q(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        let r = self.get(b, regs::PSR_RSVD);
        let k = b.konst(Width::W32, 0xf7ff_ffff);
        let kept = b.and(r, k);
        let x = b.zext(v, Width::W32);
        let s27 = b.konst(Width::W32, 27);
        let x = b.bin(BinOp::Shl, x, s27);
        let new = b.or(kept, x);
        self.set(b, regs::PSR_RSVD, new, g);
    }

    fn set_rsvd_bits(&mut self, b: &mut Builder, v: Value, lo: u32, n: u32, g: Option<Value>) {
        let r = self.get(b, regs::PSR_RSVD);
        let field = ((1u128 << n) - 1) << lo;
        let k = b.konst(Width::W32, !field & 0xffff_ffff);
        let kept = b.and(r, k);
        let x = b.zext(v, Width::W32);
        let s = b.konst(Width::W32, u128::from(lo));
        let x = b.bin(BinOp::Shl, x, s);
        let new = b.or(kept, x);
        self.set(b, regs::PSR_RSVD, new, g);
    }

    /// ARMv6: the SIMD flags GE, CPSR bits 19 to 16 (kept in `psr_rsvd`).
    pub fn ge(&mut self, b: &mut Builder) -> Value {
        let r = self.get(b, regs::PSR_RSVD);
        b.extract(r, 16, Width::new(4))
    }

    /// Writes GE.
    pub fn set_ge(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        self.set_rsvd_bits(b, v, 16, 4, g);
    }

    /// ARMv6: the data endianness bit E, CPSR bit 9 (kept in `psr_rsvd`).
    pub fn e(&mut self, b: &mut Builder) -> Value {
        let r = self.get(b, regs::PSR_RSVD);
        b.extract(r, 9, Width::W1)
    }

    /// Writes E.
    pub fn set_e(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        self.set_rsvd_bits(b, v, 9, 1, g);
    }

    /// `r[n]` as mode `mode` (the mode bits) sees it: the current `r[n]`
    /// when the current mode shares the bank, else the banked copy. An
    /// invalid mode reads the current register.
    pub fn mode_read(&mut self, b: &mut Builder, n: u32, mode: u128) -> Value {
        let cur = self.r_read(b, n);
        let Some(target) = Mode::ALL.into_iter().find(|x| u128::from(x.bits()) == mode) else {
            return cur;
        };
        let Some(slot) = target.bank(n).slot(n) else {
            return cur;
        };
        let m = self.get(b, regs::M);
        let view = self.in_bank(b, m, n, target.bank(n));
        let kept = self.get(b, slot);
        b.select(view, cur, kept)
    }

    /// Writes `r[n]` of mode `mode`.
    pub fn mode_set(&mut self, b: &mut Builder, n: u32, mode: u128, v: Value, g: Option<Value>) {
        let Some(target) = Mode::ALL.into_iter().find(|x| u128::from(x.bits()) == mode) else {
            self.r_set(b, n, v, g);
            return;
        };
        let Some(slot) = target.bank(n).slot(n) else {
            self.r_set(b, n, v, g);
            return;
        };
        let m = self.get(b, regs::M);
        let view = self.in_bank(b, m, n, target.bank(n));
        let one = b.konst(Width::W1, 1);
        let away = b.xor(view, one);
        let g1 = Self::and_guard(b, view, g);
        let g2 = Self::and_guard(b, away, g);
        self.set(b, regs::r(n), v, Some(g1));
        self.set(b, slot, v, Some(g2));
    }

    /// LDREX: loads `size` bytes at `addr` and marks the exclusive monitor,
    /// by the runtime's `arm.excl_load` hook (the value zero-extended).
    pub fn excl_load(&mut self, b: &mut Builder, addr: Value, size: u32) -> Value {
        self.data(false, size);
        let k = b.konst(Width::W32, u128::from(size));
        b.intrinsic("arm.excl_load", &[addr, k], Some(Width::W64))
    }

    /// STREX: stores the low `size` bytes of `v` at `addr` if the monitor
    /// passes, by the runtime's `arm.excl_store` hook; gives 0 when it
    /// stored and 1 when not.
    pub fn excl_store(&mut self, b: &mut Builder, addr: Value, size: u32, v: Value) -> Value {
        self.data(true, size);
        let k = b.konst(Width::W32, u128::from(size));
        let v = b.zext(v, Width::W64);
        b.intrinsic("arm.excl_store", &[addr, k, v], Some(Width::W32))
    }

    /// A hint or CLREX: the runtime's `name` hook, called with 1 when the
    /// instruction runs (`g`).
    pub fn hint(&mut self, b: &mut Builder, name: &'static str, g: Option<Value>) {
        let one = b.konst(Width::W1, 1);
        let g = g.unwrap_or(one);
        b.intrinsic(name, &[g], None);
    }

    /// VFP single register `n` (0 to 31), half of double register `n / 2`.
    /// A template may compute a read past S31 (D31) on a path a static
    /// condition then discards; it reads as 0.
    pub fn s_read(&mut self, b: &mut Builder, n: u32) -> Value {
        if n >= 32 {
            return b.konst(Width::W32, 0);
        }
        let d = self.d_read(b, n / 2);
        b.extract(d, 32 * (n % 2), Width::W32)
    }

    /// Writes VFP single register `n`.
    pub fn s_set(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        let d = self.get(b, regs::d(n / 2));
        let other = b.extract(d, 32 * (1 - n % 2), Width::W32);
        let new = if n.is_multiple_of(2) {
            b.concat(other, v)
        } else {
            b.concat(v, other)
        };
        self.set(b, regs::d(n / 2), new, g);
    }

    /// VFP double register `n` (0 to 31; past D31 as [`St::s_read`]).
    pub fn d_read(&mut self, b: &mut Builder, n: u32) -> Value {
        if n >= 32 {
            return b.konst(Width::W64, 0);
        }
        self.get(b, regs::d(n))
    }

    /// Writes VFP double register `n`.
    pub fn d_set(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        self.set(b, regs::d(n), v, g);
    }

    /// FPSCR.
    pub fn fpscr(&mut self, b: &mut Builder) -> Value {
        let c = self.get(b, regs::FPSCR_CTRL);
        let s = self.get(b, regs::FPSCR_STAT);
        b.or(c, s)
    }

    /// VMSR FPSCR: the mode and status bits of `v`; the others read as
    /// zero.
    pub fn set_fpscr(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        let (ctrl, stat) = if self.v7 {
            (
                regs::FPSCR_CTRL_MASK | V7_AHP,
                regs::FPSCR_STAT_MASK | V7_QC,
            )
        } else {
            (regs::FPSCR_CTRL_MASK, regs::FPSCR_STAT_MASK)
        };
        let k = b.konst(Width::W32, u128::from(ctrl));
        let c = b.and(v, k);
        self.set(b, regs::FPSCR_CTRL, c, g);
        let k = b.konst(Width::W32, u128::from(stat));
        let s = b.and(v, k);
        self.set(b, regs::FPSCR_STAT, s, g);
    }

    /// D register `n` as the instruction found it (an Advanced SIMD
    /// instruction's `Din`).
    pub fn d_in(&mut self, b: &mut Builder, n: u32) -> Value {
        if n >= 32 {
            return b.konst(Width::W64, 0);
        }
        b.get(regs::d(n))
    }

    /// Sets FPSCR.QC (a saturation, ARMv7) when `g` is 1 (always without
    /// `g`).
    pub fn set_qc(&mut self, b: &mut Builder, g: Option<Value>) {
        let old = self.get(b, regs::FPSCR_STAT);
        let k = b.konst(Width::W32, u128::from(V7_QC));
        let new = b.or(old, k);
        self.set(b, regs::FPSCR_STAT, new, g);
    }

    /// FPEXC, by the runtime's `arm.fpexc_read` hook.
    pub fn fpexc(&mut self, b: &mut Builder) -> Value {
        b.intrinsic("arm.fpexc_read", &[], Some(Width::W32))
    }

    /// VMSR FPEXC, by the runtime's `arm.fpexc_write` hook (called with 1
    /// when the instruction runs); the block ends at a sync point.
    pub fn set_fpexc(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        let one = b.konst(Width::W1, 1);
        let g = g.unwrap_or(one);
        b.intrinsic("arm.fpexc_write", &[v, g], None);
        self.sync = true;
    }

    /// The number of elements of a short-vector operation whose destination
    /// is register `d` of `esize` bits: 1 in bank 0 (S0 to S7, D0 to D3),
    /// else the lift-time vector mode's length, which the instruction then
    /// depends on.
    pub fn vec_len(&mut self, d: u32, esize: u32) -> i128 {
        let bank = if esize == 64 { 4 } else { 8 };
        if d < bank {
            return 1;
        }
        self.vec_used = true;
        if self.vec.len * self.vec.stride > bank {
            self.vec_bad = true;
        }
        i128::from(self.vec.len)
    }

    /// The register of element `i` of a short-vector operand whose first
    /// register is `r`: `r` stepped by the stride within its bank, or `r`
    /// itself when `scalar_bank0` and `r` is in bank 0 (the second operand
    /// of a mixed operation).
    pub fn vec_reg(&mut self, r: u32, i: u32, esize: u32, scalar_bank0: bool) -> i128 {
        let bank = if esize == 64 { 4 } else { 8 };
        if scalar_bank0 && r < bank {
            return i128::from(r);
        }
        let base = r & !(bank - 1);
        i128::from(base + (r - base + i * self.vec.stride) % bank)
    }

    /// Runs the floating-point function `op` on `args` (values of `w` bits)
    /// for the FPSCR value `fpscr`, raising its cumulative bits into FPSCR
    /// when `g` is 1 (always without `g`).
    pub fn vfp(
        &mut self,
        b: &mut Builder,
        op: VfpOp,
        w: u32,
        args: &[Value],
        fpscr: Value,
        g: Option<Value>,
    ) -> Value {
        use super::vfp::{Mode, Vfp};
        let m = Mode::of(b, fpscr);
        let f = Vfp::new(w);
        let (r, flags) = match op {
            VfpOp::Add => f.add(b, args[0], args[1], false, m),
            VfpOp::Sub => f.add(b, args[0], args[1], true, m),
            VfpOp::Mul => f.mul(b, args[0], args[1], m),
            VfpOp::Div => f.div(b, args[0], args[1], m),
            VfpOp::Sqrt => f.sqrt(b, args[0], m),
            VfpOp::Compare(signal) => f.compare(b, args[0], args[1], signal, m),
            VfpOp::Convert(to) => f.convert(b, args[0], &Vfp::new(to), m),
            VfpOp::ToInt { signed, zero } => {
                let m = if zero { m.toward_zero(b) } else { m };
                f.to_int(b, args[0], signed, m)
            }
            VfpOp::FromInt { signed } => f.from_int(b, args[0], signed, m),
            VfpOp::ToFixed {
                signed,
                fbits,
                size,
            } => {
                let m = m.toward_zero(b);
                f.to_fixed(b, args[0], signed, fbits, size, m)
            }
            VfpOp::Max => f.max_min(b, args[0], args[1], true, m),
            VfpOp::Min => f.max_min(b, args[0], args[1], false, m),
            VfpOp::CmpEq => f.compare_op(b, args[0], args[1], 0, m),
            VfpOp::CmpGe => f.compare_op(b, args[0], args[1], 1, m),
            VfpOp::CmpGt => f.compare_op(b, args[0], args[1], 2, m),
            VfpOp::RecipEstimate => f.recip_estimate(b, args[0], m),
            VfpOp::RSqrtEstimate => f.rsqrt_estimate(b, args[0], m),
            VfpOp::RecipStep => f.step(b, args[0], args[1], false, m),
            VfpOp::RSqrtStep => f.step(b, args[0], args[1], true, m),
            VfpOp::URecipEstimate => (super::vfp::urecpe(b, args[0]), b.konst(Width::W32, 0)),
            VfpOp::URSqrtEstimate => (super::vfp::ursqrte(b, args[0]), b.konst(Width::W32, 0)),
            VfpOp::FromFixed {
                signed,
                fbits,
                nearest,
                ..
            } => {
                let m = if nearest { m.nearest(b) } else { m };
                f.from_fixed(b, args[0], signed, fbits, m)
            }
        };
        let old = self.get(b, regs::FPSCR_STAT);
        let new = b.or(old, flags);
        self.set(b, regs::FPSCR_STAT, new, g);
        r
    }

    /// iWMMXt data register `wR[n]` (XScale; past wR15 as
    /// [`St::s_read`]).
    pub fn wr_read(&mut self, b: &mut Builder, n: u32) -> Value {
        if n >= 16 {
            return b.konst(Width::W64, 0);
        }
        self.get(b, regs::wr(n))
    }

    /// Writes `wR[n]`.
    pub fn wr_set(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        if n < 16 {
            self.set(b, regs::wr(n), v, g);
        }
    }

    /// iWMMXt control register `n` by its architected number: 0 wCID (the
    /// PXA27x's constant, [`WCID`]), 1 wCon, 2 wCSSF, 3 wCASF, 8 to 11
    /// wCGR0 to wCGR3; any other number reads as 0.
    pub fn wc_read(&mut self, b: &mut Builder, n: u32) -> Value {
        match wc_slot(n) {
            Some(r) => self.get(b, r),
            None if n == 0 => b.konst(Width::W32, u128::from(WCID)),
            None => b.konst(Width::W32, 0),
        }
    }

    /// Writes control register `n` (wCID and unnamed numbers ignore it).
    pub fn wc_set(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        if let Some(r) = wc_slot(n) {
            self.set(b, r, v, g);
        }
    }

    /// Ends the block at a sync point after the instruction.
    pub fn sync(&mut self) {
        self.sync = true;
    }

    /// MCRR: the 64-bit coprocessor register `key` (coproc bit 0, opc1,
    /// CRm from bit 8 down) := `v`, by the runtime's hook; syncs.
    pub fn cp_write64(&mut self, b: &mut Builder, key: u32, v: Value, g: Option<Value>) {
        let k = b.konst(Width::W32, u128::from(key));
        let one = b.konst(Width::W1, 1);
        let g = g.unwrap_or(one);
        b.intrinsic("arm.cp_write64", &[k, v, g], None);
        self.sync = true;
    }

    /// MRRC: the 64-bit coprocessor register `key`, by the runtime's hook.
    pub fn cp_read64(&mut self, b: &mut Builder, key: u32) -> Value {
        let k = b.konst(Width::W32, u128::from(key));
        b.intrinsic("arm.cp_read64", &[k], Some(Width::W64))
    }

    /// CPS outside user mode (nothing in user mode): sets the A, I and F
    /// bits in `set` (bits 2 to 0), clears those in `clear`, and with bit 5
    /// of `mode` changes the mode to its low five bits. Syncs: unmasking may
    /// let an interrupt in.
    pub fn cps(&mut self, b: &mut Builder, set: u32, clear: u32, mode: u32, g: Option<Value>) {
        let m = self.get(b, regs::M);
        let usr = self.mode_is(b, m, Mode::Usr);
        let one = b.konst(Width::W1, 1);
        let priv_ = b.xor(usr, one);
        let gg = Self::and_guard(b, priv_, g);
        for (bit, r) in [(2, None), (1, Some(regs::I)), (0, Some(regs::F))] {
            let v = if set >> bit & 1 != 0 {
                1
            } else if clear >> bit & 1 != 0 {
                0
            } else {
                continue;
            };
            let k = b.konst(Width::W1, v);
            match r {
                Some(r) => self.set(b, r, k, Some(gg)),
                None => self.set_rsvd_bits(b, k, 8, 1, Some(gg)),
            }
        }
        if mode & 0x20 != 0 {
            let nm = b.konst(Width::W8, u128::from(mode & 0x1f));
            self.switch_mode(b, nm, Some(gg));
        }
        self.sync = true;
    }

    /// RFE: CPSR := `psr` (every field) and a branch to `pc` aligned by the
    /// new Thumb bit.
    pub fn return_from(&mut self, b: &mut Builder, pc: Value, psr: Value, g: Option<Value>) {
        self.set_flags_from(b, psr, g);
        self.set_psr_bit(b, regs::I, psr, 7, g);
        self.set_psr_bit(b, regs::F, psr, 6, g);
        self.set_psr_bit(b, regs::T, psr, 5, g);
        let k = b.konst(Width::W32, 0x0fff_ff00);
        let rsvd = b.and(psr, k);
        self.set(b, regs::PSR_RSVD, rsvd, g);
        let k = b.konst(Width::W32, 0x1f);
        let nm = b.and(psr, k);
        let nm = b.trunc(nm, Width::W8);
        self.switch_mode(b, nm, g);
        self.branch_aligned(b, pc, g);
    }

    /// MCR: the coprocessor register `key` (coproc bit 0, opc1, CRn, CRm,
    /// opc2 from bit 14 down) := `v`, by the runtime's hook. The block ends
    /// at a sync point after it: a CP15 write may move the TCMs, change the
    /// MPU regions or wait for an interrupt.
    pub fn cp_write(&mut self, b: &mut Builder, key: u32, v: Value, g: Option<Value>) {
        let k = b.konst(Width::W32, u128::from(key));
        let one = b.konst(Width::W1, 1);
        let g = g.unwrap_or(one);
        b.intrinsic("arm.cp_write", &[k, v, g], None);
        self.sync = true;
    }

    /// MRC: the coprocessor register `key`, by the runtime's hook.
    pub fn cp_read(&mut self, b: &mut Builder, key: u32) -> Value {
        let k = b.konst(Width::W32, u128::from(key));
        b.intrinsic("arm.cp_read", &[k], Some(Width::W32))
    }

    /// LDC: the coprocessor `key` (coproc, CRd, D from bit 8 down) takes the
    /// word `v` the template loaded from `addr`, by the runtime's
    /// `arm.cp_load` hook. sail-arm models only CP14's DBGDTR forms (CRd 5,
    /// D 0), one word each; other keys are UNDEFINED before they get here.
    /// The block ends at a sync point after it.
    pub fn cp_load(&mut self, b: &mut Builder, key: u32, addr: Value, v: Value, g: Option<Value>) {
        let k = b.konst(Width::W32, u128::from(key));
        let one = b.konst(Width::W1, 1);
        let g = g.unwrap_or(one);
        b.intrinsic("arm.cp_load", &[k, addr, v, g], None);
        self.sync = true;
    }

    /// STC: the word the coprocessor `key` (as for `cp_load`) gives for a
    /// store to `addr`, by the runtime's `arm.cp_store` hook; the template
    /// writes it. The hook is not called when the guard `g` is false.
    pub fn cp_store(&mut self, b: &mut Builder, key: u32, addr: Value, g: Option<Value>) -> Value {
        let k = b.konst(Width::W32, u128::from(key));
        let one = b.konst(Width::W1, 1);
        let g = g.unwrap_or(one);
        b.intrinsic("arm.cp_store", &[k, addr, g], Some(Width::W32))
    }

    /// An exception entry: SPSR_mode := CPSR, mode `mode` in ARM state
    /// with IRQs masked, `r14_mode` the instruction address plus `off`,
    /// PC `vector` (the runtime adds the CP15 vector base).
    pub fn exception(
        &mut self,
        b: &mut Builder,
        mode: u32,
        vector: u32,
        off: i128,
        g: Option<Value>,
    ) {
        let old = self.cpsr(b);
        let m = b.konst(Width::W8, u128::from(mode));
        self.switch_mode(b, m, g);
        let lr = b.pc().wrapping_add(off as u64) & 0xffff_ffff;
        let lr = b.konst(Width::W32, u128::from(lr));
        self.set(b, regs::r(14), lr, g);
        if let Some(slot) = Mode::ALL
            .iter()
            .find(|x| u32::from(x.bits()) == mode)
            .and_then(|x| x.spsr())
        {
            self.set(b, slot, old, g);
        }
        let zero = b.konst(Width::W1, 0);
        let one = b.konst(Width::W1, 1);
        self.set(b, regs::T, zero, g);
        self.set(b, regs::I, one, g);
        self.branch(b, Target::Const(u64::from(vector)), Kind::Call, g);
    }

    /// Leaves for [`COND_FAIL`] unless condition `cond` (the four-bit A32
    /// field) holds; 1110 always holds and 1111 never does on ARMv4T.
    pub fn cond_guard(&mut self, b: &mut Builder, cond: u128) {
        let one = b.konst(Width::W1, 1);
        let holds = match cond >> 1 {
            _ if cond == 0b1110 => return,
            _ if cond == 0b1111 => b.konst(Width::W1, 0),
            0b000 => self.get(b, regs::Z),
            0b001 => self.get(b, regs::C),
            0b010 => self.get(b, regs::N),
            0b011 => self.get(b, regs::V),
            0b100 => {
                let c = self.get(b, regs::C);
                let z = self.get(b, regs::Z);
                let nz = b.bin(BinOp::Xor, z, one);
                b.and(c, nz)
            }
            0b101 => {
                let n = self.get(b, regs::N);
                let v = self.get(b, regs::V);
                b.cmp(CmpOp::Eq, n, v)
            }
            _ => {
                let n = self.get(b, regs::N);
                let v = self.get(b, regs::V);
                let z = self.get(b, regs::Z);
                let ge = b.cmp(CmpOp::Eq, n, v);
                let nz = b.bin(BinOp::Xor, z, one);
                b.and(ge, nz)
            }
        };
        let holds = if cond & 1 == 1 && cond != 0b1111 {
            b.bin(BinOp::Xor, holds, one)
        } else {
            holds
        };
        let fails = b.bin(BinOp::Xor, holds, one);
        b.guard(fails, COND_FAIL);
    }

    /// Records a data access of `size` bytes: the first of the instruction
    /// is nonsequential, the next ones sequential unless [`St::force_n`].
    pub fn data(&mut self, write: bool, size: u32) {
        let seq = !self.force_n
            && self
                .bus
                .iter()
                .any(|e| matches!(e, Bus::Read(..) | Bus::Write(..)));
        self.force_n = false;
        self.bus.push(if write {
            Bus::Write(seq, size)
        } else {
            Bus::Read(seq, size)
        });
    }

    /// Makes the next data access nonsequential (SWP's write).
    pub fn force_n(&mut self) {
        self.force_n = true;
    }

    /// Records `n` internal cycles.
    pub fn internal(&mut self, n: u32) {
        self.bus.push(Bus::I(n));
    }

    /// Records an internal cycle taken when `c` is 1 and ticks it.
    pub fn internal_if(&mut self, b: &mut Builder, c: Value) {
        b.tick_if(c, 1);
        self.bus.push(Bus::IDyn(1));
    }

    /// Records a branch to `t`, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, b: &mut Builder, t: Target, k: Kind, g: Option<Value>) {
        let fall = b.pc().wrapping_add(self.len());
        // A second branch under its own condition (the two arms of a
        // dynamic `if`): the earlier one stays the target when `g` is 0.
        if let (Some(g), Some((old, _))) = (g, self.exit) {
            let old = match old {
                Next::Const(c) => b.konst(Width::W32, u128::from(c)),
                Next::Dynamic(v) => v,
                Next::Select {
                    cond,
                    taken,
                    not_taken,
                } => {
                    let t = b.konst(Width::W32, u128::from(taken));
                    let n = b.konst(Width::W32, u128::from(not_taken));
                    b.select(cond, t, n)
                }
            };
            let new = match t {
                Target::Const(c) => b.konst(Width::W32, u128::from(c)),
                Target::Dynamic(v) => v,
            };
            self.exit = Some((Next::Dynamic(b.select(g, new, old)), k));
            return;
        }
        let next = match (t, g) {
            (Target::Const(c), None) => Next::Const(c),
            (Target::Dynamic(v), None) => Next::Dynamic(v),
            (Target::Const(c), Some(g)) => Next::Select {
                cond: g,
                taken: c,
                not_taken: fall,
            },
            (Target::Dynamic(v), Some(g)) => {
                let f = b.konst(Width::W32, u128::from(fall));
                Next::Dynamic(b.select(g, v, f))
            }
        };
        self.exit = Some((next, k));
    }

    /// Whether the instruction writes the PC.
    pub fn branches(&self) -> bool {
        self.exit.is_some()
    }

    /// Emits the writes and the cycle cost, and gives the exit. The cost is
    /// every bus event at one cycle (no waitstates: the region map is the
    /// runtime's); the code side is the prefetch of the next instruction
    /// (1S) plus the refill after a PC write (1N + 1S).
    pub fn finish(mut self, b: &mut Builder) -> (Exit, Vec<Bus>) {
        let w = self.len() as u32;
        let mut bus = vec![Bus::Code(true, w)];
        bus.append(&mut self.bus);
        if self.exit.is_some() {
            bus.push(Bus::Code(false, w));
            bus.push(Bus::Code(true, w));
        }
        let fixed: u32 = bus
            .iter()
            .map(|e| match e {
                Bus::I(n) => *n,
                Bus::IDyn(_) => 0,
                _ => 1,
            })
            .sum();
        b.tick(fixed);
        for (i, v) in self.cur.iter().enumerate() {
            if let Some(v) = v {
                b.set(Reg(i as u16), *v);
            }
        }
        if self.sync {
            b.sync();
        }
        let fall = b.pc().wrapping_add(self.len());
        let exit = match self.exit {
            None => Exit {
                next: Next::Const(fall),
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
        };
        (exit, bus)
    }
}

/// wCID of the PXA27x's iWMMXt coprocessor, as `qemu-arm -cpu pxa270`
/// (QEMU 8.2.10) reads it; no Intel document was at hand to confirm it.
pub const WCID: u32 = 0x6905_1051;

fn wc_slot(n: u32) -> Option<Reg> {
    match n {
        1 => Some(regs::wc(0)),
        2 => Some(regs::wc(1)),
        3 => Some(regs::wc(2)),
        8..=11 => Some(regs::wc(n - 5)),
        _ => None,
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

#[test]
fn scalar_template_shifts_clamp_negative_counts_and_saturate_large_counts() {
    assert_eq!(shl(0x1ff, -1, 8), 0xff);
    assert_eq!(lshr(7, i128::MIN), 7);
    assert_eq!(ashr(0x80, 128, 8), 255);
    assert_eq!(shl(1, 128, 128), 0);
    assert_eq!(lshr(u128::MAX, i128::MAX), 0);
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

/// Remainder of truncating division.
pub fn tmod(a: i128, b: i128) -> i128 {
    if b == 0 { a } else { a.wrapping_rem(b) }
}

/// Floor division.
pub fn fdiv(a: i128, b: i128) -> i128 {
    if b == 0 { 0 } else { a.div_euclid(b) }
}

/// Euclidean remainder.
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

/// `a >> n` on integers.
pub fn shr_int(a: i128, n: i128) -> i128 {
    a >> amount(n).min(127)
}

/// `x << n` on Sail integers held in 128 bits (see the A64 `rt`).
pub fn shl_int_ir(b: &mut Builder, x: Value, n: Value) -> Value {
    let w = Width::W128;
    let exact = b.bin(BinOp::Shl, x, n);
    let back = b.bin(BinOp::AShr, exact, n);
    let k128 = b.konst(w, 128);
    let in_range = b.cmp(CmpOp::Ult, n, k128);
    let same = b.cmp(CmpOp::Eq, back, x);
    let small = b.and(in_range, same);
    let zero = b.konst(w, 0);
    let is_zero = b.cmp(CmpOp::Eq, x, zero);
    let neg = b.cmp(CmpOp::Slt, x, zero);
    let hi_pos = b.konst(w, (u128::MAX >> 1) & !u128::from(u64::MAX));
    let hi_neg = b.konst(w, 1u128 << 127);
    let sat = b.select(neg, hi_neg, hi_pos);
    let big = b.select(is_zero, zero, sat);
    b.select(small, exact, big)
}
