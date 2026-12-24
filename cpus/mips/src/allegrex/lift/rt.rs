//! The run-time side of the Allegrex templates: `St` holds the lift-time
//! state of one block over the shared core (`crate::common::rt`) and turns
//! the cut calls of the templates into IR.
//!
//! - The model is 64-bit and the register file 32-bit: a read of a general
//!   register, HI, LO, EPC or BadVAddr is the slot sign-extended to 64
//!   bits, and a write keeps the low word. Every Allegrex register is a
//!   sign-extended word, so the model's 32-bit operations see the values
//!   they expect. Status and Cause are read and written as 32-bit words and
//!   the link register `CP0LLAddr` as the 64-bit value.
//! - Addresses are 32 bits: the PC the templates see is the sign-extended
//!   instruction address, and a branch target keeps its low word. A virtual
//!   address translates by the console's fixed map: the kernel segments
//!   (0x80000000 and up) and the user and uncached mirrors all keep their
//!   low 29 bits. There is no TLB.
//! - Memory is little-endian and every access is an I/O access of kind
//!   `Any`: the guest's I/O map decides which physical addresses are plain
//!   memory. There is no load delay slot.
//! - The effects the runtime owns are intrinsics: `allegrex_syscall(code,
//!   runs)` (the 20-bit SYSCALL code, the HLE call index),
//!   `allegrex_cache(op, va, runs)`, `allegrex_cp0_sync(runs)`,
//!   `allegrex_sys_read(space, rd)` and `allegrex_sys_write(space, rd, v,
//!   runs)`. Space 0 is a COP0 register the lifter keeps no slot for, space
//!   1 an interrupt controller register (MFIC and MTIC), and a write of
//!   space 2 is HALT.

use relift_ir::{BinOp, Builder, CmpOp, Endian, FpOp, FpRound, Reg, Value, Width};

use crate::allegrex::regs;
use crate::common::rt::Core;
pub use crate::common::rt::{Access, EXC_GUARD, Exc, IN_DELAY, Target, lshr, sext, shl, sint};

/// The lift-time state of one block.
pub struct St {
    core: Core,
}

impl St {
    /// The state for the instruction at `pc`.
    pub fn new(pc: u64) -> St {
        St {
            core: Core::new(pc, None, Endian::Little),
        }
    }

    pub(crate) fn core(&mut self) -> &mut Core {
        &mut self.core
    }

    /// The exception raised whenever the block runs, if any.
    pub fn exception_static(&self) -> Option<Exc> {
        self.core.exception_static()
    }

    /// The instruction's address, sign-extended to the model's 64 bits.
    pub fn pc(&self) -> u128 {
        sext(self.core.pc(), 32, 64)
    }

    /// Whether the instruction is a delay slot.
    pub fn in_delay(&self) -> bool {
        self.core.in_delay()
    }

    fn named(name: &str) -> Reg {
        regs::slot(name).unwrap_or_else(|| panic!("the register file has no {name}"))
    }

    fn get64(&mut self, b: &mut Builder, r: Reg) -> Value {
        let v = self.core.get(b, r);
        b.sext(v, Width::W64)
    }

    fn word(name: &str) -> bool {
        matches!(name, "HI" | "LO" | "CP0EPC" | "CP0BadVAddr")
    }

    /// General register `n`, sign-extended.
    pub fn gpr(&mut self, b: &mut Builder, n: u8) -> Value {
        if n == 0 {
            return b.konst(Width::W64, 0);
        }
        self.get64(b, regs::gpr(n))
    }

    /// Writes the low word of `v` to general register `n` (a write to `r0`
    /// is dropped).
    pub fn set_gpr(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        if n != 0 {
            let v = b.trunc(v, Width::W32);
            self.core.set(b, regs::gpr(n), v, g);
        }
    }

    /// FPU register `n` (32 bits) as the 64-bit value of the model's
    /// `rFPR`, zero-extended.
    pub fn fpr(&mut self, b: &mut Builder, n: u8) -> Value {
        let v = self.core.get(b, regs::fpr(n));
        b.zext(v, Width::W64)
    }

    /// Writes the low 32 bits of `v` (the model's `wFPR`) to FPU register
    /// `n`.
    pub fn set_fpr(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        let v = b.trunc(v, Width::W32);
        self.core.set(b, regs::fpr(n), v, g);
    }

    /// VFPU register `n`.
    pub fn vr(&mut self, b: &mut Builder, n: u8) -> Value {
        self.core.get(b, regs::vr(n))
    }

    /// Writes VFPU register `n`.
    pub fn set_vr(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        let v = b.trunc(v, Width::W32);
        self.core.set(b, regs::vr(n), v, g);
    }

    /// The IR operation of the model's `MIPS_Fp(op, fmt, p, q)`: `op` is
    /// the COP1 funct field and `fmt` 0x10 (single), 0x11 (double, the
    /// overlay's exact intermediate), or 0x14 (a word, for CVT.S.W). The
    /// operation rounds to nearest even; the overlay adjusts the result
    /// for the other rounding modes, flushing and the flags.
    pub fn fp(
        &mut self,
        b: &mut Builder,
        op: u32,
        fmt: u32,
        p: Value,
        q: Value,
        _g: Option<Value>,
    ) -> Value {
        let w = if fmt == 0x11 { Width::W64 } else { Width::W32 };
        let x = b.extract(p, 0, w);
        let y = b.extract(q, 0, w);
        let to_int = |r: FpRound| (FpOp::ToSInt(r), Width::W32);
        let (fop, ow) = match (op, fmt) {
            (0, _) => (FpOp::Add, w),
            (1, _) => (FpOp::Sub, w),
            (2, _) => (FpOp::Mul, w),
            (3, _) => (FpOp::Div, w),
            (4, _) => (FpOp::Sqrt, w),
            (12, 0x10) => to_int(FpRound::TiesEven),
            (13, 0x10) => to_int(FpRound::Zero),
            (14, 0x10) => to_int(FpRound::Ceil),
            (15, 0x10) => to_int(FpRound::Floor),
            (32, 0x14) => (FpOp::FromSInt, Width::W32),
            (32, 0x11) => (FpOp::Convert, Width::W32),
            (33, 0x10) => (FpOp::Convert, Width::W64),
            _ => panic!("the Allegrex overlay has no FPU operation {op:#x} of format {fmt:#x}"),
        };
        let args = if fop.arity() == 2 {
            vec![x, y]
        } else {
            vec![x]
        };
        let r = b.fp(fop, &args, ow);
        if ow == Width::W64 {
            r
        } else {
            b.zext(r, Width::W64)
        }
    }

    /// The model register `name`: HI, LO, EPC and BadVAddr sign-extended to
    /// 64 bits, the other registers as they are.
    pub fn reg(&mut self, b: &mut Builder, name: &str) -> Value {
        if St::word(name) {
            self.get64(b, St::named(name))
        } else {
            self.core.get(b, St::named(name))
        }
    }

    /// Writes the model register `name`; a word register keeps the low
    /// word of `v`.
    pub fn set_reg(&mut self, b: &mut Builder, name: &str, v: Value, g: Option<Value>) {
        let v = if St::word(name) {
            b.trunc(v, Width::W32)
        } else {
            v
        };
        self.core.set(b, St::named(name), v, g);
    }

    /// Raises `e` under `g`; `_addr` is the BadVaddr of an address error,
    /// which the runtime recomputes.
    pub fn exception(&mut self, b: &mut Builder, e: Exc, _addr: Option<Value>, g: Option<Value>) {
        self.core.exception(b, e, g);
    }

    /// Leaves with a coprocessor unusable exception when coprocessor `n` is
    /// not usable: its CU bit in Status, and for COP0 also kernel mode
    /// (KSU 0, EXL or ERL).
    pub fn check_cop(&mut self, b: &mut Builder, n: u32, g: Option<Value>) {
        let st = self.core.get(b, regs::STATUS);
        let cu = b.extract(st, 28 + n, Width::W1);
        let ok = if n == 0 {
            let ksu = b.extract(st, 3, Width::new(2));
            let z = b.konst(Width::new(2), 0);
            let k = b.cmp(CmpOp::Eq, ksu, z);
            let exl = b.extract(st, 1, Width::W1);
            let erl = b.extract(st, 2, Width::W1);
            let k = b.or(k, exl);
            let k = b.or(k, erl);
            b.or(k, cu)
        } else {
            cu
        };
        let bad = b.not(ok);
        let code = self.core.exc_code(Exc::CpU);
        self.core.exit_if(b, bad, g, code);
    }

    /// The physical address of `va`: its low 29 bits.
    pub fn translate(
        &mut self,
        b: &mut Builder,
        va: Value,
        _a: Access,
        _g: Option<Value>,
    ) -> Value {
        let va = b.trunc(va, Width::W32);
        let m = b.konst(Width::W32, 0x1FFF_FFFF);
        let pa = b.bin(BinOp::And, va, m);
        b.zext(pa, Width::W64)
    }

    /// A little-endian load of `n` bytes at `pa` under `g`.
    pub fn load(
        &mut self,
        b: &mut Builder,
        pa: Value,
        n: u32,
        _ll: bool,
        g: Option<Value>,
    ) -> Value {
        let pa = b.trunc(pa, Width::W32);
        self.core.load(b, pa, n, Exc::AdEL, g)
    }

    /// A little-endian store of `n` bytes of `v` at `pa` under `g`.
    pub fn store(&mut self, b: &mut Builder, pa: Value, n: u32, v: Value, g: Option<Value>) {
        let pa = b.trunc(pa, Width::W32);
        self.core.store(b, pa, n, v, Exc::AdES, g);
    }

    /// SC: the overlay calls this only when LLbit is set, and the store
    /// always succeeds.
    pub fn store_cond(
        &mut self,
        b: &mut Builder,
        pa: Value,
        n: u32,
        v: Value,
        g: Option<Value>,
    ) -> Value {
        self.store(b, pa, n, v, g);
        b.konst(Width::W1, 1)
    }

    /// A branch to `t` under `g`, after the delay slot; the target keeps
    /// its low word.
    pub fn branch(&mut self, b: &mut Builder, t: Target, g: Option<Value>) {
        let t = match t {
            Target::Const(a) => Target::Const(a & 0xFFFF_FFFF),
            Target::Dynamic(v) => Target::Dynamic(b.trunc(v, Width::W32)),
        };
        self.core.branch(b, t, g);
    }

    /// A likely branch not taken under `g`: its slot is annulled.
    pub fn annul(&mut self, b: &mut Builder, _next: u64, g: Option<Value>) {
        self.core.annul(b, g);
    }

    /// A branch not taken: the slot runs, then the next instruction.
    pub fn delay_slot(&mut self, _b: &mut Builder, _g: Option<Value>) {
        self.core.delay_slot();
    }

    /// Enters the delay slot of the branch lifted so far.
    pub fn enter_delay_slot(&mut self, b: &mut Builder) {
        self.core.enter_delay_slot(b);
    }

    /// A write of Status or Cause: the intrinsic `allegrex_cp0_sync(runs)`
    /// lets the runtime take an interrupt that is now due.
    pub fn cp0_sync(&mut self, b: &mut Builder, g: Option<Value>) {
        let r = self.core.runs(b, g);
        b.intrinsic("allegrex_cp0_sync", &[r], None);
    }

    /// CACHE with operation `op` at `va`: the intrinsic
    /// `allegrex_cache(op, va, runs)`.
    pub fn cache(&mut self, b: &mut Builder, op: u32, va: Value, g: Option<Value>) {
        let k = b.konst(Width::W32, u128::from(op));
        let va = b.trunc(va, Width::W32);
        let r = self.core.runs(b, g);
        b.intrinsic("allegrex_cache", &[k, va, r], None);
    }

    /// SYSCALL with its 20-bit `code`: the intrinsic
    /// `allegrex_syscall(code, runs)`.
    pub fn syscall(&mut self, b: &mut Builder, code: Value, g: Option<Value>) {
        let c = b.zext(code, Width::W32);
        let r = self.core.runs(b, g);
        b.intrinsic("allegrex_syscall", &[c, r], None);
    }

    /// A read of register `rd` of `space` the runtime keeps: the intrinsic
    /// `allegrex_sys_read(space, rd)`.
    pub fn sys_read(&mut self, b: &mut Builder, space: u128, rd: Value) -> Value {
        let s = b.konst(Width::W32, space);
        let rd = b.zext(rd, Width::W32);
        b.intrinsic("allegrex_sys_read", &[s, rd], Some(Width::W32))
    }

    /// A write of register `rd` of `space` the runtime keeps: the
    /// intrinsic `allegrex_sys_write(space, rd, v, runs)`.
    pub fn sys_write(
        &mut self,
        b: &mut Builder,
        space: u128,
        rd: Value,
        v: Value,
        g: Option<Value>,
    ) {
        let s = b.konst(Width::W32, space);
        let rd = b.zext(rd, Width::W32);
        let r = self.core.runs(b, g);
        b.intrinsic("allegrex_sys_write", &[s, rd, v, r], None);
    }
}
