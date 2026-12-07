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

use relift_ir::{BinOp, Builder, CmpOp, Endian, IoKind, Reg, Value, Width};

/// The EE address of VU0 data memory.
pub const VU0_MEM: u128 = 0x1100_4000;

/// The size of main RAM: physical addresses below it are RAM.
pub const RAM_SIZE: u64 = 0x0200_0000;
/// The physical address the scratchpad (16 KiB at virtual 0x70000000) has
/// in the lifted code's memory window: right after RAM.
pub const SPR_PHYS: u64 = RAM_SIZE;
/// The scratchpad's size.
pub const SPR_SIZE: u64 = 0x4000;

use crate::common::rt::Core;
pub use crate::common::rt::{
    Access, EXC_GUARD, Exc, IN_DELAY, Target, ashr, lshr, mask, sext, shl, sint,
};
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

    /// VU0 vector register `n`; `vf0` reads 0, 0, 0, 1.0.
    pub fn vf(&mut self, b: &mut Builder, n: u8) -> Value {
        if n == 0 {
            return b.konst(Width::W128, 0x3F80_0000 << 96);
        }
        self.core.get(b, regs::vf(n))
    }

    /// Writes VU0 vector register `n` (a write to `vf0` is dropped).
    pub fn set_vf(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        if n != 0 {
            self.core.set(b, regs::vf(n), v, g);
        }
    }

    /// VU0 integer register `n` (the field's low 4 bits); `vi0` reads 0.
    pub fn vi(&mut self, b: &mut Builder, n: u8) -> Value {
        let n = n & 15;
        if n == 0 {
            return b.konst(Width::new(16), 0);
        }
        self.core.get(b, regs::vi(n))
    }

    /// Writes VU0 integer register `n` (a write to `vi0` is dropped).
    pub fn set_vi(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        let n = n & 15;
        if n != 0 {
            self.core.set(b, regs::vi(n), v, g);
        }
    }

    /// The EE address of quadword `q` of VU0 data memory (4 KiB at
    /// 0x11004000, the index wrapping at 256).
    fn vu_addr(b: &mut Builder, q: Value) -> Value {
        let q = b.zext(q, Width::W32);
        let m = b.konst(Width::W32, 0xFF);
        let q = b.and(q, m);
        let four = b.konst(Width::W32, 4);
        let off = b.bin(relift_ir::BinOp::Shl, q, four);
        let base = b.konst(Width::W32, VU0_MEM);
        b.add(base, off)
    }

    /// Quadword `q` of VU0 data memory.
    pub fn vu_load(&mut self, b: &mut Builder, q: Value, g: Option<Value>) -> Value {
        let _ = self.core.guard(b, g);
        let pa = St::vu_addr(b, q);
        b.io_load(pa, Width::W128, Endian::Little, IoKind::Any)
    }

    /// Writes quadword `q` of VU0 data memory under `g`.
    pub fn vu_store(&mut self, b: &mut Builder, q: Value, v: Value, g: Option<Value>) {
        let g = self.core.guard(b, g);
        let pa = St::vu_addr(b, q);
        let v = match g {
            Some(c) => {
                let old = b.io_load(pa, Width::W128, Endian::Little, IoKind::Any);
                b.select(c, v, old)
            }
            None => v,
        };
        b.io_store(pa, v, Endian::Little, IoKind::Any);
    }

    /// A VU control register the runtime owns (26 TPC, 29 VPU-STAT, 30):
    /// the intrinsic `r5900_vu_ctrl(n)`.
    pub fn vu_ctrl(&mut self, b: &mut Builder, n: u128) -> Value {
        let k = b.konst(Width::W32, n);
        b.intrinsic("r5900_vu_ctrl", &[k], Some(Width::W32))
    }

    /// Writes a VU control register the runtime owns (28 FBRST, 31
    /// CMSAR1, which starts VU1): the intrinsic `r5900_vu_set_ctrl(n, v,
    /// runs)`.
    pub fn set_vu_ctrl(&mut self, b: &mut Builder, n: u128, v: Value, g: Option<Value>) {
        let k = b.konst(Width::W32, n);
        let r = self.core.runs(b, g);
        b.intrinsic("r5900_vu_set_ctrl", &[k, v, r], None);
    }

    /// VCALLMS and VCALLMSR: the intrinsic `r5900_vu_callms(index, runs)`
    /// starts VU0 at that instruction index.
    pub fn vu_callms(&mut self, b: &mut Builder, at: Value, g: Option<Value>) {
        let r = self.core.runs(b, g);
        b.intrinsic("r5900_vu_callms", &[at, r], None);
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

    /// The physical address of `va` in the kernel's fixed map (the TLB
    /// entries the EE kernel sets up and leaves): kseg0 and kseg1 take
    /// their low 29 bits, the uncached (0x20000000) and uncached
    /// accelerated (0x30000000) mirrors of RAM their low 25 bits, the
    /// scratchpad at 0x70000000 goes to [`SPR_PHYS`], and every other
    /// address (RAM at 0, the registers at 0x10000000 and up) is its own.
    /// Addresses are 32 bits.
    pub fn translate(
        &mut self,
        b: &mut Builder,
        va: Value,
        _a: Access,
        _g: Option<Value>,
    ) -> Value {
        let va = b.trunc(va, Width::W32);
        let seg = b.extract(va, 28, Width::new(4));
        let top = b.extract(va, 29, Width::new(3));
        let k1 = b.konst(Width::new(3), 1);
        let k4 = b.konst(Width::new(3), 4);
        let k5 = b.konst(Width::new(3), 5);
        let uncached = b.cmp(CmpOp::Eq, top, k1);
        let kseg0 = b.cmp(CmpOp::Eq, top, k4);
        let kseg1 = b.cmp(CmpOp::Eq, top, k5);
        let kseg = b.or(kseg0, kseg1);
        let all = b.konst(Width::W32, 0xFFFF_FFFF);
        let m_ram = b.konst(Width::W32, 0x01FF_FFFF);
        let m_k = b.konst(Width::W32, 0x1FFF_FFFF);
        let m = b.select(uncached, m_ram, all);
        let m = b.select(kseg, m_k, m);
        let pa = b.bin(BinOp::And, va, m);
        let k7 = b.konst(Width::new(4), 7);
        let seg7 = b.cmp(CmpOp::Eq, seg, k7);
        let page = b.extract(va, 14, Width::new(14));
        let z = b.konst(Width::new(14), 0);
        let low = b.cmp(CmpOp::Eq, page, z);
        let spr = b.and(seg7, low);
        let off = b.konst(Width::W32, SPR_SIZE as u128 - 1);
        let off = b.bin(BinOp::And, va, off);
        let base = b.konst(Width::W32, u128::from(SPR_PHYS));
        let sp = b.bin(BinOp::Or, base, off);
        let pa = b.select(spr, sp, pa);
        b.zext(pa, Width::W64)
    }

    /// A little-endian load of `n` bytes at `pa` under `g`: RAM and the
    /// scratchpad are memory, the rest the runtime's bus.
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

    /// A jump to `v` without a delay slot under `g` (ERET).
    pub fn jump_now(&mut self, b: &mut Builder, v: Value, g: Option<Value>) {
        let v = b.trunc(v, Width::W32);
        self.core.jump_now(b, v, g);
    }

    /// A write of Status, EI, DI or ERET: the intrinsic
    /// `r5900_cp0_sync(runs)` lets the runtime take an interrupt that is
    /// now due at the block's sync point.
    pub fn cp0_sync(&mut self, b: &mut Builder, g: Option<Value>) {
        let r = self.core.runs(b, g);
        b.intrinsic("r5900_cp0_sync", &[r], None);
    }

    /// TLBR (0), TLBWI (1), TLBWR (2) or TLBP (3): the intrinsic
    /// `r5900_tlb(op, runs)`.
    pub fn tlb(&mut self, b: &mut Builder, op: u32, g: Option<Value>) {
        let k = b.konst(Width::W32, u128::from(op));
        let r = self.core.runs(b, g);
        b.intrinsic("r5900_tlb", &[k, r], None);
    }

    /// CACHE with operation `op` at `va`: the intrinsic
    /// `r5900_cache(op, va, runs)`.
    pub fn cache(&mut self, b: &mut Builder, op: u32, va: Value, g: Option<Value>) {
        let k = b.konst(Width::W32, u128::from(op));
        let va = b.trunc(va, Width::W32);
        let r = self.core.runs(b, g);
        b.intrinsic("r5900_cache", &[k, va, r], None);
    }

    /// MFC0 of a register the runtime keeps (`rd`, with the selector bits
    /// `low`): the intrinsic `r5900_cop0_read(rd, low)`.
    pub fn cop0_read(&mut self, b: &mut Builder, rd: u128, low: u32) -> Value {
        let r = b.konst(Width::W32, rd);
        let l = b.konst(Width::W32, u128::from(low));
        b.intrinsic("r5900_cop0_read", &[r, l], Some(Width::W32))
    }

    /// MTC0 of a register the runtime keeps: the intrinsic
    /// `r5900_cop0_write(rd, low, v, runs)`.
    pub fn cop0_write(&mut self, b: &mut Builder, rd: u128, low: u32, v: Value, g: Option<Value>) {
        let r = b.konst(Width::W32, rd);
        let l = b.konst(Width::W32, u128::from(low));
        let run = self.core.runs(b, g);
        b.intrinsic("r5900_cop0_write", &[r, l, v, run], None);
    }

    /// CPCOND0, the DMAC's condition BC0F and BC0T test: the intrinsic
    /// `r5900_cpcond0()`.
    pub fn cpcond0(&mut self, b: &mut Builder) -> Value {
        b.intrinsic("r5900_cpcond0", &[], Some(Width::W1))
    }
}
