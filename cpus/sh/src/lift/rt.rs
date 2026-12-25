//! What the generated templates call: the guest state as the instruction
//! sees it while it runs, its data accesses in the variant's byte order,
//! its clock, its delay slot and its exit. The hand-written side of the
//! cut line (`cpus/sh/gen/src/cut.rs`); it holds no instruction semantics.

use relift_ir::{Builder, CmpOp, Endian, Flow, FpOp, FpRound, IoKind, Next, Reg, Value, Width};

use super::{
    CACHE, FPSCR_MODE, FPSCR_MODE_BITS, FPU_DISABLED, LDTLB, LiftError, PREF, SLEEP,
    SLOT_FPU_DISABLED, generated,
};
use crate::{Variant, decode, regs};

/// Where a branch goes.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    /// A known address.
    Const(u32),
    /// A computed address.
    Dynamic(Value),
}

/// The kind of a branch.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A jump.
    Jump,
    /// A call returning after the instruction (and its delay slot).
    Call,
    /// A return.
    Return,
}

enum Active {
    Always,
    If(Value),
}

/// The guest state of one instruction (with its delay slot) while its
/// template runs.
pub struct St {
    variant: Variant,
    endian: Endian,
    words: [u16; 2],
    start: u32,
    pc: u32,
    ret: Option<u32>,
    in_slot: bool,
    slot_next: Option<Value>,
    cur: Vec<Option<Value>>,
    cycles: u32,
    guarded: Vec<(u32, Value)>,
    exit: Option<(Target, Option<Value>, Kind)>,
    bad: Option<&'static str>,
    fp_mode: u32,
    fpu_checked: bool,
    /// Whether the delay slot holds an FPU instruction, whose checks the
    /// block must make before the branch's effects ([`St::slot_fpu_check`]).
    pub slot_fpu: bool,
    /// Whether the template ran a delay slot.
    pub slot: bool,
    /// Whether the template called [`SLEEP`].
    pub slept: bool,
}

/// How an instruction left off.
pub struct Finished {
    /// Where execution goes.
    pub next: Next,
    /// The transfer kind.
    pub flow: Flow,
    /// The length in bytes: 2, or 4 with a delay slot.
    pub len: u32,
}

impl St {
    /// The state for the instruction `words[0]` at `pc`, `words[1]` the
    /// word after it (its delay slot, if it has one).
    pub fn new(variant: Variant, endian: Endian, words: [u16; 2], pc: u32) -> St {
        St {
            variant,
            endian,
            words,
            start: pc,
            pc,
            ret: None,
            in_slot: false,
            slot_next: None,
            cur: Vec::new(),
            cycles: 0,
            guarded: Vec::new(),
            exit: None,
            bad: None,
            fp_mode: 0,
            fpu_checked: false,
            slot_fpu: false,
            slot: false,
            slept: false,
        }
    }

    /// Makes an entry template's return address the constant `ret` (an
    /// illegal instruction's) instead of [`regs::RET`].
    pub fn set_ret(&mut self, ret: u32) {
        self.ret = Some(ret);
    }

    /// Lifts for FPSCR `fpscr`: its mode bits (SZ, PR, DN, RM) are the
    /// lift-time `FpMode` (SH-4).
    pub fn set_fp_mode(&mut self, fpscr: u32) {
        self.fp_mode = fpscr & FPSCR_MODE_BITS;
    }

    /// The FPSCR mode bits the block is lifted for.
    pub fn fp_mode(&self) -> u128 {
        u128::from(self.fp_mode)
    }

    /// The address of the instruction running: the slot's in a delay slot.
    pub fn pc(&self) -> u128 {
        u128::from(self.pc)
    }

    /// The PC a PC-relative data operand reads: the instruction's address
    /// plus 4, or in a delay slot the address execution goes to after the
    /// slot plus 2.
    pub fn pc_data(&mut self, b: &mut Builder) -> Value {
        match (self.in_slot, self.slot_next) {
            (true, Some(n)) => {
                let two = b.konst(Width::W32, 2);
                b.bin(relift_ir::BinOp::Add, n, two)
            }
            _ => b.konst(Width::W32, u128::from(self.pc.wrapping_add(4))),
        }
    }

    /// The address an entry block returns to.
    pub fn ret(&mut self, b: &mut Builder) -> Value {
        match self.ret {
            Some(r) => b.konst(Width::W32, u128::from(r)),
            None => self.get(b, regs::RET),
        }
    }

    /// The level of the interrupt an entry block takes.
    pub fn level(&mut self, b: &mut Builder) -> Value {
        self.get(b, regs::LEVEL)
    }

    fn active(&mut self, g: Option<Value>) -> Active {
        match g {
            None => Active::Always,
            Some(g) => Active::If(g),
        }
    }

    /// The current value of `r`.
    pub fn get(&mut self, b: &mut Builder, r: Reg) -> Value {
        if let Some(Some(v)) = self.cur.get(r.index()) {
            return *v;
        }
        b.get(r)
    }

    /// Writes `v` to `r`, under the condition `g` when given.
    pub fn set(&mut self, b: &mut Builder, r: Reg, v: Value, g: Option<Value>) {
        let v = match self.active(g) {
            Active::Always => v,
            Active::If(g) => {
                let old = self.get(b, r);
                b.select(g, v, old)
            }
        };
        b.set(r, v);
        if self.cur.len() <= r.index() {
            self.cur.resize(r.index() + 1, None);
        }
        self.cur[r.index()] = Some(v);
    }

    /// General register `n`.
    pub fn r(&mut self, b: &mut Builder, n: u32) -> Value {
        self.get(b, regs::r(n as u16))
    }

    /// Writes general register `n`.
    pub fn set_r(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        self.set(b, regs::r(n as u16), v, g);
    }

    /// Reads `size` bytes at `addr` in the variant's byte order.
    pub fn read(&mut self, b: &mut Builder, addr: Value, size: u32, g: Option<Value>) -> Value {
        if g.is_some() {
            self.bad = Some("a read under a run-time condition");
            return b.konst(Width::new(size * 8), 0);
        }
        b.io_load(addr, Width::new(size * 8), self.endian, IoKind::Any)
    }

    /// Writes the `size` bytes of `v` to `addr` in the variant's byte order.
    pub fn write(&mut self, b: &mut Builder, addr: Value, size: u32, v: Value, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a write under a run-time condition");
            return;
        }
        debug_assert_eq!(b.width(v).bits(), size * 8);
        b.io_store(addr, v, self.endian, IoKind::Any);
    }

    /// The instruction takes `n` issue cycles, when `g` holds.
    pub fn cycles(&mut self, _b: &mut Builder, n: u32, g: Option<Value>) {
        match g {
            None => self.cycles += n,
            Some(g) => self.guarded.push((n, g)),
        }
    }

    /// Records a branch to `t`, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, _b: &mut Builder, t: Target, k: Kind, g: Option<Value>) {
        if self.in_slot {
            self.bad = Some("a branch in a delay slot");
        }
        self.exit = Some((t, g, k));
    }

    /// `SLEEP`: the per-CPU layer waits for an interrupt or a reset.
    pub fn sleep(&mut self, b: &mut Builder, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("SLEEP under a run-time condition");
            return;
        }
        self.slept = true;
        b.intrinsic(SLEEP, &[], None);
    }

    /// R`n` of the bank R0 to R7 do not hold (SH-4).
    pub fn bank(&mut self, b: &mut Builder, n: u32) -> Value {
        self.get(b, regs::bank(n as u16))
    }

    /// Writes R`n` of the other bank (SH-4).
    pub fn set_bank(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        self.set(b, regs::bank(n as u16), v, g);
    }

    /// FPU register FR`n` (SH-4).
    pub fn fr(&mut self, b: &mut Builder, n: u32) -> Value {
        self.get(b, regs::fr(n as u16))
    }

    /// Writes FR`n` (SH-4).
    pub fn set_fr(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        self.set(b, regs::fr(n as u16), v, g);
    }

    /// FPU register XF`n`, the other bank (SH-4).
    pub fn xf(&mut self, b: &mut Builder, n: u32) -> Value {
        self.get(b, regs::xf(n as u16))
    }

    /// Writes XF`n` (SH-4).
    pub fn set_xf(&mut self, b: &mut Builder, n: u32, v: Value, g: Option<Value>) {
        self.set(b, regs::xf(n as u16), v, g);
    }

    /// The checks an FPU instruction starts with: it leaves the block for
    /// [`FPU_DISABLED`] when SR.FD is set and for [`FPSCR_MODE`] when FPSCR's
    /// mode bits are not those the block is lifted for. In a delay slot the
    /// block makes them first ([`St::slot_fpu_check`]).
    pub fn fpu_check(&mut self, b: &mut Builder, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("an FPU check under a run-time condition");
            return;
        }
        if self.in_slot {
            if !self.fpu_checked {
                self.slot_fpu = true;
            }
            return;
        }
        self.guards(b, FPU_DISABLED);
    }

    /// The checks of an FPU instruction in the delay slot, before the
    /// branch's own effects; the FPU disabled code is the slot's.
    pub fn slot_fpu_check(&mut self, b: &mut Builder) {
        self.guards(b, SLOT_FPU_DISABLED);
        self.fpu_checked = true;
    }

    fn guards(&mut self, b: &mut Builder, disabled: u32) {
        let fd = self.get(b, regs::FD);
        b.guard(fd, disabled);
        let fpscr = self.get(b, regs::FPSCR);
        let bits = b.konst(Width::W32, u128::from(FPSCR_MODE_BITS));
        let mode = b.and(fpscr, bits);
        let want = b.konst(Width::W32, u128::from(self.fp_mode));
        let differs = b.cmp(CmpOp::Ne, mode, want);
        b.guard(differs, FPSCR_MODE);
    }

    /// `x` op `y` on `w`-bit floats, op `k` 0 add, 1 sub, 2 mul, 3 div.
    pub fn fp2(&mut self, b: &mut Builder, k: u32, w: u32, x: Value, y: Value) -> Value {
        let op = [FpOp::Add, FpOp::Sub, FpOp::Mul, FpOp::Div][k as usize & 3];
        b.fp(op, &[x, y], Width::new(w))
    }

    /// `x * y + z` on `w`-bit floats with one rounding.
    pub fn fma(&mut self, b: &mut Builder, w: u32, x: Value, y: Value, z: Value) -> Value {
        b.fp(FpOp::MulAdd, &[x, y, z], Width::new(w))
    }

    /// The square root of the `w`-bit float `x`.
    pub fn sqrt(&mut self, b: &mut Builder, w: u32, x: Value) -> Value {
        b.fp(FpOp::Sqrt, &[x], Width::new(w))
    }

    /// A conversion: `k` 0 single to double, 1 double to single, 2 and 3
    /// the signed integer to single and double, 4 double to a signed
    /// integer toward zero (saturating, a NaN 0).
    pub fn fcvt(&mut self, b: &mut Builder, k: u32, x: Value) -> Value {
        let (op, w) = match k {
            0 => (FpOp::Convert, Width::W64),
            1 => (FpOp::Convert, Width::W32),
            2 => (FpOp::FromSInt, Width::W32),
            3 => (FpOp::FromSInt, Width::W64),
            _ => (FpOp::ToSInt(FpRound::Zero), Width::W32),
        };
        b.fp(op, &[x], w)
    }

    fn call(&mut self, b: &mut Builder, name: &'static str, args: &[Value], g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a cache or TLB operation under a run-time condition");
            return;
        }
        b.intrinsic(name, args, None);
    }

    /// `PREF @Rn` (SH-4): the address and whether it is in the store queue
    /// area ([`PREF`]).
    pub fn pref(&mut self, b: &mut Builder, addr: Value, sq: Value, g: Option<Value>) {
        self.call(b, PREF, &[addr, sq], g);
    }

    /// A cache operation (SH-4, [`CACHE`]): `op` 0 OCBI, 1 OCBP, 2 OCBWB,
    /// 3 MOVCA.L, on the line of `addr`.
    pub fn cache(&mut self, b: &mut Builder, op: u32, addr: Value, g: Option<Value>) {
        let k = b.konst(Width::new(2), u128::from(op & 3));
        self.call(b, CACHE, &[k, addr], g);
    }

    /// `LDTLB` (SH-4, [`LDTLB`]).
    pub fn ldtlb(&mut self, b: &mut Builder, g: Option<Value>) {
        self.call(b, LDTLB, &[], g);
    }

    /// Runs the delay slot: the template of the word after the instruction,
    /// at its address, in the same block; `next` is where execution goes
    /// after the slot.
    ///
    /// # Errors
    ///
    /// [`LiftError::SlotIllegal`] when the slot holds an illegal word or an
    /// instruction that may not be in a slot (one that branches); the
    /// lifter then lifts the slot illegal instruction exception instead.
    pub fn delay_slot(
        &mut self,
        b: &mut Builder,
        next: Value,
        g: Option<Value>,
    ) -> Result<(), LiftError> {
        if g.is_some() || self.in_slot || self.slot {
            return Err(LiftError::SlotIllegal(u64::from(self.start)));
        }
        let word = self.words[1];
        let at = self.start.wrapping_add(2);
        let f = slot_template(self.variant, self.endian, word, at)
            .ok_or(LiftError::SlotIllegal(u64::from(self.start)))?;
        self.slot = true;
        self.in_slot = true;
        self.slot_next = Some(next);
        self.pc = at;
        let r = f(u32::from(word), b, self);
        self.in_slot = false;
        self.pc = self.start;
        r
    }

    /// Charges the guarded part of the clock and gives the exit.
    ///
    /// # Errors
    ///
    /// The template did something `St` cannot express.
    pub fn finish(mut self, b: &mut Builder) -> Result<Finished, &'static str> {
        if let Some(e) = self.bad {
            return Err(e);
        }
        let mut n = self.cycles;
        if !self.guarded.is_empty() {
            let base = self.guarded.iter().map(|(n, _)| *n).min().unwrap_or(0);
            n += base;
            for (k, g) in std::mem::take(&mut self.guarded) {
                if k > base {
                    b.tick_if(g, k - base);
                }
            }
        }
        if n > 0 {
            b.tick(n);
        }
        let len = if self.slot { 4 } else { 2 };
        let after = u64::from(self.start.wrapping_add(len));
        let (next, kind) = match self.exit {
            None => (Next::Const(after), Kind::Jump),
            Some((Target::Const(c), None, k)) => (Next::Const(u64::from(c)), k),
            Some((Target::Dynamic(v), None, k)) => (Next::Dynamic(v), k),
            Some((Target::Const(c), Some(g), Kind::Jump)) => (
                Next::Select {
                    cond: g,
                    taken: u64::from(c),
                    not_taken: after,
                },
                Kind::Jump,
            ),
            Some((Target::Dynamic(v), Some(g), Kind::Jump)) => {
                let k = b.konst(Width::W32, u128::from(after));
                (Next::Dynamic(b.select(g, v, k)), Kind::Jump)
            }
            Some((_, Some(_), _)) => return Err("a conditional call or return"),
        };
        let flow = match kind {
            Kind::Jump => Flow::Jump,
            Kind::Call => Flow::Call { ret: after },
            Kind::Return => Flow::Return,
        };
        Ok(Finished { next, flow, len })
    }
}

/// The template of the slot word `word` at `at`, when it may be in a delay
/// slot: a legal word whose template neither branches nor has a slot of its
/// own (found by lifting it alone).
fn slot_template(variant: Variant, endian: Endian, word: u16, at: u32) -> Option<super::GenFn> {
    let f = generated::template(variant, decode(word, variant)?)?;
    let mut probe = Builder::new(regs::file(variant), Width::W32, u64::from(at));
    let mut st = St::new(variant, endian, [word, 0], at);
    st.in_slot = true;
    f(u32::from(word), &mut probe, &mut st).ok()?;
    (st.exit.is_none() && !st.slot && st.bad.is_none()).then_some(f)
}

/// The low `w` bits of `x` sign-extended to `n` bits.
pub fn sext(x: u128, w: u32, n: u32) -> u128 {
    let s = 128 - w;
    let v = (((x << s) as i128) >> s) as u128;
    v & mask(n)
}

/// The all-ones value of `w` bits.
pub fn mask(w: u32) -> u128 {
    if w >= 128 {
        u128::MAX
    } else {
        (1u128 << w) - 1
    }
}

/// `x << n` within `w` bits.
pub fn shl(x: u128, n: i128, w: u32) -> u128 {
    x.checked_shl(n.clamp(0, 255) as u32).unwrap_or(0) & mask(w)
}
