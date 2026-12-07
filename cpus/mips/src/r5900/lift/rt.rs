//! The run-time side of the R5900 templates: `St` holds the lift-time
//! state of one block over the shared core (`crate::common::rt`) and turns
//! the cut calls of the templates into IR.
//!
//! - The general registers are 128 bits. The model's `rGPR` and `wGPR`
//!   (every MIPS III instruction) read the low 64 bits and write them,
//!   keeping bits 127..64: on the R5900 only the MMI, LQ, SQ and the
//!   128-bit moves touch the upper half. The MMI's own cuts `rGPRq` and
//!   `wGPRq` read and write all 128 bits.
//! - `HI`, `LO`, `HI1`, `LO1`, `SA` and the COP0 registers are slots of the
//!   model register's own width, read and written as they are.
//! - The FPU registers are 32-bit slots; the model's `rFPR` and `wFPR`
//!   carry them in the low half of a 64-bit value.
//! - Addresses are 32 bits: the PC the templates see is the sign-extended
//!   instruction address.

use relift_ir::{Builder, CmpOp, Endian, Reg, Value, Width};

use crate::common::rt::Core;
pub use crate::common::rt::{Access, EXC_GUARD, Exc, IN_DELAY, Target, sext, sint};
use crate::r5900::regs;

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

    /// Bits 63..0 of general register `n`.
    pub fn gpr(&mut self, b: &mut Builder, n: u8) -> Value {
        if n == 0 {
            return b.konst(Width::W64, 0);
        }
        let v = self.core.get(b, regs::gpr(n));
        b.trunc(v, Width::W64)
    }

    /// Writes `v` (64 bits) to bits 63..0 of general register `n`, keeping
    /// bits 127..64 (a write to `r0` is dropped).
    pub fn set_gpr(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        if n == 0 {
            return;
        }
        let old = self.core.get(b, regs::gpr(n));
        let hi = b.extract(old, 64, Width::W64);
        let v = b.concat(hi, v);
        self.core.set(b, regs::gpr(n), v, g);
    }

    /// General register `n`, all 128 bits.
    pub fn gpr128(&mut self, b: &mut Builder, n: u8) -> Value {
        if n == 0 {
            return b.konst(Width::W128, 0);
        }
        self.core.get(b, regs::gpr(n))
    }

    /// Writes all 128 bits of general register `n` (a write to `r0` is
    /// dropped).
    pub fn set_gpr128(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        if n != 0 {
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

    /// Whether coprocessor `n` is usable: its CU bit in Status, and for
    /// COP0 also kernel mode (KSU 0, EXL or ERL).
    fn cop_usable(&mut self, b: &mut Builder, n: u32) -> Value {
        let st = self.core.get(b, regs::STATUS);
        let cu = b.extract(st, 28 + n, Width::W1);
        if n != 0 {
            return cu;
        }
        let ksu = b.extract(st, 3, Width::new(2));
        let z = b.konst(Width::new(2), 0);
        let k = b.cmp(CmpOp::Eq, ksu, z);
        let exl = b.extract(st, 1, Width::W1);
        let erl = b.extract(st, 2, Width::W1);
        let k = b.or(k, exl);
        let k = b.or(k, erl);
        b.or(k, cu)
    }

    /// Leaves with a coprocessor unusable exception when coprocessor `n` is
    /// not usable.
    pub fn check_cop(&mut self, b: &mut Builder, n: u32, g: Option<Value>) {
        let ok = self.cop_usable(b, n);
        let bad = b.not(ok);
        let code = self.core.exc_code(Exc::CpU);
        self.core.exit_if(b, bad, g, code);
    }

    /// The model register `name`.
    pub fn reg(&mut self, b: &mut Builder, name: &str) -> Value {
        self.core.get(b, St::named(name))
    }

    /// Writes the model register `name`.
    pub fn set_reg(&mut self, b: &mut Builder, name: &str, v: Value, g: Option<Value>) {
        self.core.set(b, St::named(name), v, g);
    }

    /// Raises `e` under `g`; `_addr` is the BadVaddr of an address error,
    /// which the runtime recomputes.
    pub fn exception(&mut self, b: &mut Builder, e: Exc, _addr: Option<Value>, g: Option<Value>) {
        self.core.exception(b, e, g);
    }

    /// Enters the delay slot of the branch lifted so far.
    pub fn enter_delay_slot(&mut self, b: &mut Builder) {
        self.core.enter_delay_slot(b);
    }
}
