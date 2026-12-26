//! What the generated templates call: the guest state as the instruction
//! sees it, its memory accesses, its branch and its system call. The
//! hand-written side of the cut line (`cpus/ppc/gen/src/cut.rs`); it holds
//! no instruction semantics beyond the profile's values for results the ISA
//! leaves undefined.

use relift_ir::{BinOp, Builder, CmpOp, Endian, Order, Reg, Value, Width};

use crate::{Profile, regs};

/// Where a branch goes.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    /// A known address.
    Const(u64),
    /// An address computed in the block.
    Dynamic(Value),
}

/// The guest state of one instruction while its template runs.
pub struct St {
    pc: u64,
    profile: Profile,
    mode64: bool,
    cur: Vec<Option<Value>>,
    pub(super) branch: Option<(Target, Option<Value>)>,
    pub(super) syscall: bool,
    pub(super) bad: Option<&'static str>,
    pub(super) supervisor: bool,
}

impl St {
    /// The state of the instruction at `pc` on `profile`, in 64-bit mode
    /// when `mode64`.
    pub fn new(pc: u64, profile: Profile, mode64: bool) -> St {
        St {
            pc,
            profile,
            mode64,
            cur: Vec::new(),
            branch: None,
            syscall: false,
            bad: None,
            supervisor: false,
        }
    }

    /// The instruction's address.
    pub fn pc(&self) -> u128 {
        u128::from(self.pc)
    }

    /// 1 when the profile runs in 64-bit mode.
    pub fn mode64(&self) -> u128 {
        u128::from(self.mode64)
    }

    /// 1 when the program runs privileged (MSR[PR] = 0).
    pub fn supervisor(&self) -> u128 {
        u128::from(self.supervisor)
    }

    /// 1 when the CPU has the 750CL extensions ([`Profile::has_paired_singles`]).
    pub fn paired(&self) -> u128 {
        u128::from(self.profile.has_paired_singles())
    }

    /// The processor version register ([`Profile::pvr`]), 0 where the
    /// profile has none modelled.
    pub fn pvr(&self) -> u128 {
        u128::from(self.profile.pvr().unwrap_or(0))
    }

    /// The guest layer's operation `op` on run-time state with operand
    /// `a`, run when `g` holds (or always): the intrinsic [`super::SUP`].
    /// A user program (not [`St::supervisor`]) has no guest layer for these:
    /// the only one it reaches is `icbi`'s, which is then a no-op giving 0.
    pub fn sup(&mut self, b: &mut Builder, op: i128, a: Value, g: Option<Value>) -> Value {
        if !self.supervisor {
            return b.konst(Width::W64, 0);
        }
        let k = b.konst(Width::W32, op as u128);
        let c = match g {
            Some(g) => b.zext(g, Width::W32),
            None => b.konst(Width::W32, 1),
        };
        b.intrinsic(super::SUP, &[k, a, c], Some(Width::W64))
    }

    /// The program interrupt of an illegal instruction when `g` holds (or
    /// always): a guard with [`super::ILLEGAL`].
    pub fn illegal(&mut self, b: &mut Builder, g: Option<Value>) {
        let c = match g {
            Some(g) => g,
            None => b.konst(Width::W1, 1),
        };
        b.guard(c, super::ILLEGAL);
    }

    /// The alignment interrupt when `g` holds (or always): a guard with
    /// [`super::ALIGNMENT`].
    pub fn alignment(&mut self, b: &mut Builder, g: Option<Value>) {
        let c = match g {
            Some(g) => g,
            None => b.konst(Width::W1, 1),
        };
        b.guard(c, super::ALIGNMENT);
    }

    /// 1 when the CPU is a 64-bit implementation.
    pub fn impl64(&self) -> u128 {
        u128::from(self.profile.is_64())
    }

    /// 1 when the CPU has VMX (and VRSAVE).
    pub fn has_vmx(&self) -> u128 {
        u128::from(self.profile.has_vmx())
    }

    /// 1 when `dcbz` zeroes 128 bytes whatever its L field says (the Cell
    /// PPE).
    pub fn dcbz128(&self) -> u128 {
        u128::from(self.profile.dcbz_bytes() == 128)
    }

    /// The current value of slot `r`.
    pub fn get(&mut self, b: &mut Builder, r: Reg) -> Value {
        if let Some(Some(v)) = self.cur.get(r.index()) {
            return *v;
        }
        b.get(r)
    }

    /// Writes `v` to slot `r`, under the condition `g` when given.
    pub fn set(&mut self, b: &mut Builder, r: Reg, v: Value, g: Option<Value>) {
        let v = match g {
            None => v,
            Some(g) => {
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
    pub fn gpr(&mut self, b: &mut Builder, n: u8) -> Value {
        self.get(b, regs::gpr(n))
    }

    /// Writes general register `n`; a 32-bit profile keeps only the low
    /// word, as its registers have no other.
    pub fn set_gpr(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        let v = if self.profile.is_64() {
            v
        } else {
            let lo = b.extract(v, 0, Width::W32);
            b.zext(lo, Width::W64)
        };
        self.set(b, regs::gpr(n), v, g);
    }

    /// Floating-point register `n`.
    pub fn fpr(&mut self, b: &mut Builder, n: u8) -> Value {
        self.get(b, regs::fpr(n))
    }

    /// Writes floating-point register `n`.
    pub fn set_fpr(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        self.set(b, regs::fpr(n), v, g);
    }

    /// Vector register `n` of Xenon.
    pub fn vr(&mut self, b: &mut Builder, n: u8) -> Value {
        self.get(b, regs::vr(n))
    }

    /// Writes vector register `n`.
    pub fn set_vr(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        self.set(b, regs::vr(n), v, g);
    }

    /// The second half (ps1) of floating-point register `n` on the 750.
    pub fn ps1(&mut self, b: &mut Builder, n: u8) -> Value {
        self.get(b, regs::ps1(n))
    }

    /// Writes the second half (ps1) of floating-point register `n`.
    pub fn set_ps1(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        self.set(b, regs::ps1(n), v, g);
    }

    /// The IEEE arithmetic of `op` on finite operands, rounded under `ctl`:
    /// the pure intrinsic [`crate::fpcore::FCORE`].
    pub fn fp_core(
        &mut self,
        b: &mut Builder,
        op: u8,
        x: Value,
        y: Value,
        z: Value,
        ctl: Value,
    ) -> Value {
        let k = b.konst(Width::W8, u128::from(op));
        let c = b.zext(ctl, Width::W8);
        b.intrinsic(crate::fpcore::FCORE, &[k, x, y, z, c], Some(Width::new(69)))
    }

    /// Leaves through [`super::FP_UNKNOWN`] when `g` holds (or always): no
    /// source gives the CPU's result for this operand.
    pub fn fp_unknown(&mut self, b: &mut Builder, g: Option<Value>) {
        let c = match g {
            Some(g) => g,
            None => b.konst(Width::W1, 1),
        };
        b.guard(c, super::FP_UNKNOWN);
    }

    /// Condition register bit `i` (ISA bit `32 + i`).
    pub fn cr(&mut self, b: &mut Builder, i: u8) -> Value {
        self.get(b, regs::cr(i))
    }

    /// Writes condition register bit `i`.
    pub fn set_cr(&mut self, b: &mut Builder, i: u8, v: Value, g: Option<Value>) {
        self.set(b, regs::cr(i), v, g);
    }

    /// A big-endian load of `n` bytes at `addr`.
    pub fn load(&mut self, b: &mut Builder, addr: Value, n: i128, g: Option<Value>) -> Value {
        let w = Width::new(8 * n as u32);
        if let Some(g) = g {
            let g = b.zext(g, Width::W64);
            let k = b.konst(Width::W64, n as u128);
            let v = b.intrinsic(super::LOAD_IF, &[g, addr, k], Some(Width::W128));
            return if n == 16 { v } else { b.trunc(v, w) };
        }
        b.load(addr, w, Endian::Big, Order::Plain)
    }

    /// A big-endian store of the `n` bytes of `v` at `addr`.
    pub fn store(&mut self, b: &mut Builder, addr: Value, n: i128, v: Value, g: Option<Value>) {
        debug_assert_eq!(b.width(v).bits(), 8 * n as u32);
        if let Some(g) = g {
            let g = b.zext(g, Width::W64);
            let v = if n == 16 { v } else { b.zext(v, Width::W128) };
            let k = b.konst(Width::W64, n as u128);
            b.intrinsic(super::STORE_IF, &[g, addr, v, k], None);
            return;
        }
        b.store(addr, v, Endian::Big, Order::Plain);
    }

    /// `lwarx` and `ldarx`: a big-endian load of `n` bytes at `addr` that
    /// sets the reservation (the IR's exclusive monitor).
    pub fn load_reserve(
        &mut self,
        b: &mut Builder,
        addr: Value,
        n: i128,
        g: Option<Value>,
    ) -> Value {
        let w = Width::new(8 * n as u32);
        if g.is_some() {
            self.bad = Some("a load and reserve under a run-time condition");
            return b.konst(w, 0);
        }
        b.load_exclusive(addr, w, Endian::Big, Order::Plain)
    }

    /// `stwcx.` and `stdcx.`: stores when the reservation holds; 1 when it
    /// stored. Either way the reservation is cleared.
    pub fn store_conditional(
        &mut self,
        b: &mut Builder,
        addr: Value,
        n: i128,
        v: Value,
        g: Option<Value>,
    ) -> Value {
        debug_assert_eq!(b.width(v).bits(), 8 * n as u32);
        if g.is_some() {
            self.bad = Some("a store conditional under a run-time condition");
            return b.konst(Width::W1, 0);
        }
        b.store_exclusive(addr, v, Endian::Big, Order::Plain)
    }

    /// `sync`, `lwsync`, `eieio` and `isync`.
    pub fn fence(&mut self, b: &mut Builder, order: Order, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a fence under a run-time condition");
            return;
        }
        b.fence(order);
    }

    /// A trap instruction whose condition holds (`g`, or always): the
    /// program interrupt, a guard to the runtime with [`super::TRAP`].
    pub fn trap(&mut self, b: &mut Builder, g: Option<Value>) {
        let c = match g {
            Some(g) => g,
            None => b.konst(Width::W1, 1),
        };
        b.guard(c, super::TRAP);
    }

    /// The time base, which the runtime keeps.
    pub fn time_base(&mut self, b: &mut Builder) -> Value {
        b.intrinsic(super::TIME_BASE, &[], Some(Width::W64))
    }

    /// A write of NIA: a branch to `t`, taken when `g` is 1.
    pub fn branch(&mut self, _b: &mut Builder, t: Target, g: Option<Value>) {
        self.branch = Some((t, g));
    }

    /// `sc`: a trap to the runtime.
    pub fn syscall(&mut self, _b: &mut Builder, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a system call under a run-time condition");
        }
        self.syscall = true;
    }

    /// `x / y`, truncating; the model only takes the quotient when the
    /// divisor is not zero and, signed, the division does not overflow,
    /// so those divisors are replaced by 1 to keep the operation defined.
    pub fn div(&mut self, b: &mut Builder, x: Value, y: Value, signed: bool) -> Value {
        let w = b.width(y);
        let zero = b.konst(w, 0);
        let one = b.konst(w, 1);
        let mut bad = b.cmp(CmpOp::Eq, y, zero);
        if signed {
            let min = b.konst(w, 1u128 << (w.bits() - 1));
            let all = b.konst(w, u128::MAX >> (128 - w.bits()));
            let xm = b.cmp(CmpOp::Eq, x, min);
            let ym = b.cmp(CmpOp::Eq, y, all);
            let ov = b.and(xm, ym);
            bad = b.or(bad, ov);
        }
        let d = b.select(bad, one, y);
        b.bin(if signed { BinOp::SDiv } else { BinOp::UDiv }, x, d)
    }

    /// The quotient the CPU gives for a division the ISA leaves undefined
    /// (a zero divisor, or a signed overflow): on the 750 family (Gekko,
    /// Broadway) all ones when a signed dividend is negative, else zero
    /// (Dolphin's interpreter, checked by its hardware tests). Xenon is
    /// taken to behave the same; this is not yet checked on Xenon.
    pub fn undef_div(&mut self, b: &mut Builder, x: Value, _y: Value, signed: bool) -> Value {
        let w = b.width(x);
        let zero = b.konst(w, 0);
        if !signed {
            return zero;
        }
        let all = b.konst(w, u128::MAX >> (128 - w.bits()));
        let neg = b.cmp(CmpOp::Slt, x, zero);
        b.select(neg, all, zero)
    }

    /// The high word of a 32-bit `mulhw` (`k` 0), `mulhwu` (1), `divw` (2)
    /// or `divwu` (3) result `lo`, which the ISA leaves undefined on a 64-bit
    /// implementation: on Xenon the sign of `mulhw`'s word and zero otherwise, as
    /// Xenia gives (not yet checked on hardware); a 32-bit profile has no
    /// high word.
    pub fn undef_high(&mut self, b: &mut Builder, lo: Value, k: i128) -> Value {
        if self.profile.is_64() && k == 0 {
            let s = b.extract(lo, 31, Width::W1);
            let all = b.konst(Width::W32, u128::from(u32::MAX));
            let zero = b.konst(Width::W32, 0);
            return b.select(s, all, zero);
        }
        b.konst(Width::W32, 0)
    }
}

/// The low `w` bits of `x` sign-extended to `n` bits.
pub fn sext(x: u128, w: u32, n: u32) -> u128 {
    let s = 128 - w;
    let v = (((x << s) as i128) >> s) as u128;
    if n >= 128 { v } else { v & ((1u128 << n) - 1) }
}

/// The low `w` bits of `x` as a signed integer.
pub fn sint(x: u128, w: u32) -> i128 {
    if w == 0 || w >= 128 {
        return x as i128;
    }
    let s = 128 - w;
    ((x << s) as i128) >> s
}

fn amount(n: i128) -> u32 {
    u32::try_from(n).unwrap_or(u32::MAX)
}

fn mask(w: u32) -> u128 {
    if w >= 128 {
        u128::MAX
    } else {
        (1u128 << w) - 1
    }
}

/// Logical `x >> n`.
pub fn lshr(x: u128, n: i128) -> u128 {
    x.checked_shr(amount(n)).unwrap_or(0)
}

/// `x << n` within `w` bits.
pub fn shl(x: u128, n: i128, w: u32) -> u128 {
    x.checked_shl(amount(n)).unwrap_or(0) & mask(w)
}
