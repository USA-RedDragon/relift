//! The run-time side of the R3000A templates: `St` holds the lift-time
//! state of one block over the shared core (`crate::common::rt`) and turns
//! the cut calls of the templates into IR.
//!
//! - The model is 64-bit and the register file 32-bit: a read of a general
//!   register, HI, LO, a COP0 or a GTE register is the slot sign-extended
//!   to 64 bits, and a write keeps the low word. MIPS I keeps every
//!   register sign-extended, so the model's 32-bit operations see the
//!   values they expect.
//! - Addresses are 32 bits: the PC the templates see is the sign-extended
//!   instruction address, and a branch target keeps its low word. A
//!   virtual address translates by its segment: kuseg and kseg2 are
//!   physical as they are, kseg0 drops bit 31 and kseg1 drops the top
//!   three bits. There is no TLB and no address check by privilege level.
//! - Memory is little-endian and every access is an I/O access of kind
//!   `Any`: the guest's I/O map decides which physical addresses are plain
//!   memory.
//! - Load delay. The value of a load reaches its register one instruction
//!   late. A block is one instruction or a branch with its slot, so a load
//!   is in flight across a block boundary only: a load that is the last
//!   instruction of a block leaves with its register in `LoadReg` and its
//!   value in `LoadVal` (see [`St::pending_out`]), and a block entered with
// coverage: ps1/modes cpu.delay.load
//!   a load in flight ([`St::with_pending`]) applies it after its first
//!   instruction, dropped when that instruction wrote the same register.
//!   A block that does not take a load in flight reads and writes
//!   `LoadReg` only to leave it 0. An exception leaves with `LoadReg` and
//!   `LoadVal` as they were at entry: the runtime applies a load in flight
//!   before it enters the handler.

use relift_ir::{BinOp, Builder, CmpOp, Endian, Op, Reg, Value, Width};

use crate::common::rt::Core;
pub use crate::common::rt::{Access, EXC_GUARD, Exc, IN_DELAY, Target, sext, sint};
use crate::r3000a::regs;

/// The cycles of a load from RAM, the instruction included.
///
/// inferred: the ps1-tests cpu/access-time hardware log measures 5.14 to
/// 5.3 cycles for RAM loads; 5 is that rounded, the fraction taken to be
/// DRAM refresh, which is not modeled.
pub const LOAD_CYCLES: u32 = 5;

/// The lift-time state of one block.
pub struct St {
    core: Core,
    pending_in: Option<u8>,
    pending_out: Option<(u8, Value)>,
    wrote: Vec<u8>,
    pub(super) wait_before_memory: bool,
}

impl St {
    /// The state for the instruction at `pc`.
    pub fn new(pc: u64) -> St {
        St {
            core: Core::new(pc, None, Endian::Little),
            pending_in: None,
            pending_out: None,
            wrote: Vec::new(),
            wait_before_memory: false,
        }
    }

    /// The state for the instruction at `pc` when general register `reg`
    /// (1 to 31) has a load in flight: its value is in `LoadVal`.
    pub fn with_pending(pc: u64, reg: u8) -> St {
        let mut st = St::new(pc);
        st.pending_in = Some(reg);
        st
    }

    pub(crate) fn core(&mut self) -> &mut Core {
        &mut self.core
    }

    /// The exception raised whenever the block runs, if any.
    pub fn exception_static(&self) -> Option<Exc> {
        self.core.exception_static()
    }

    /// The register of the load the block leaves in flight, if any.
    pub fn pending_out(&self) -> Option<u8> {
        self.pending_out.map(|(n, _)| n)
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

    /// The low 32 bits of `v`, computed in 32 bits where `v` is a sum,
    /// difference or bitwise operation of extended words: the model works
    /// in 64 bits and the register file keeps 32, so the wide operation and
    /// its extensions would only be dropped again.
    fn narrow(b: &mut Builder, v: Value, depth: u32) -> Value {
        let op = b.op(v).cloned();
        match op {
            Some(Op::Ext(_, a)) if b.width(a).bits() >= 32 => b.trunc(a, Width::W32),
            Some(Op::Const(k)) => b.konst(Width::W32, k.get() & 0xFFFF_FFFF),
            Some(Op::Bin(o, x, y))
                if depth < 4
                    && matches!(
                        o,
                        BinOp::Add | BinOp::Sub | BinOp::And | BinOp::Or | BinOp::Xor
                    ) =>
            {
                let nx = St::narrow(b, x, depth + 1);
                let ny = St::narrow(b, y, depth + 1);
                b.bin(o, nx, ny)
            }
            _ => b.trunc(v, Width::W32),
        }
    }

    fn set32(&mut self, b: &mut Builder, r: Reg, v: Value, g: Option<Value>) {
        let v = St::narrow(b, v, 0);
        self.core.set(b, r, v, g);
    }

    /// General register `n`, sign-extended.
    pub fn gpr(&mut self, b: &mut Builder, n: u8) -> Value {
        if n == 0 {
            return b.konst(Width::W64, 0);
        }
        self.get64(b, regs::gpr(n))
    }

    /// General register `n` as LWL and LWR merge it: the value of the load
    /// in flight when it is a load of `n`, else the register.
    pub fn gpr_merge(&mut self, b: &mut Builder, n: u8) -> Value {
        if n != 0 && self.pending_in == Some(n) && !self.wrote.contains(&n) {
            return self.get64(b, regs::LOAD_VAL);
        }
        self.gpr(b, n)
    }

    /// Writes the low word of `v` to general register `n` (a write to `r0`
    /// is dropped).
    pub fn set_gpr(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        if n != 0 {
            self.wrote.push(n);
            self.set32(b, regs::gpr(n), v, g);
        }
    }

    /// A load of the low word of `v` into general register `n`: it takes
    /// effect after the next instruction.
    pub fn set_gpr_load(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        if n == 0 {
            return;
        }
        self.wrote.push(n);
        let mut v = b.trunc(v, Width::W32);
        if let Some(g) = self.core.guard(b, g) {
            let old = self.core.get(b, regs::gpr(n));
            v = b.select(g, v, old);
        }
        self.pending_out = Some((n, v));
    }

    /// After the first instruction of the block: a load in flight takes
    /// effect unless that instruction wrote its register.
    pub fn after_first(&mut self, b: &mut Builder) {
        let Some(n) = self.pending_in else {
            return;
        };
        if !self.wrote.contains(&n) {
            let k = b.konst(Width::W32, u128::from(n));
            let lr = self.core.get(b, regs::LOAD_REG);
            let still = b.cmp(relift_ir::CmpOp::Eq, lr, k);
            let v = self.core.get(b, regs::LOAD_VAL);
            let cur = self.core.get(b, regs::gpr(n));
            let land = b.select(still, v, cur);
            self.core.set(b, regs::gpr(n), land, None);
        }
        self.wrote.retain(|w| *w != n);
    }

    /// GTE data register `n`, raw.
    pub fn gd(&mut self, b: &mut Builder, n: u8) -> Value {
        self.core.get(b, regs::gte_data(n))
    }

    /// Writes GTE data register `n`.
    pub fn set_gd(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        self.core.set(b, regs::gte_data(n), v, g);
    }

    /// GTE control register `n`, raw.
    pub fn gc(&mut self, b: &mut Builder, n: u8) -> Value {
        self.core.get(b, regs::gte_ctrl(n))
    }

    /// Writes GTE control register `n`.
    pub fn set_gc(&mut self, b: &mut Builder, n: u8, v: Value, g: Option<Value>) {
        self.core.set(b, regs::gte_ctrl(n), v, g);
    }

    /// The model register `name`: HI and LO sign-extended to 64 bits (the
    /// model multiplies in 64), the COP0 and debug registers at their 32
    /// bits (the model's Mfc0 and Mtc0 mask and select them as words).
    pub fn reg(&mut self, b: &mut Builder, name: &str) -> Value {
        if name == "HI" || name == "LO" {
            self.get64(b, St::named(name))
        } else {
            self.core.get(b, St::named(name))
        }
    }

    /// Writes the low word of `v` to the model register `name`.
    pub fn set_reg(&mut self, b: &mut Builder, name: &str, v: Value, g: Option<Value>) {
        self.set32(b, St::named(name), v, g);
    }

    /// Raises `e` under `g`; `_addr` is the BadVaddr of an address error,
    /// which the runtime recomputes.
    pub fn exception(&mut self, b: &mut Builder, e: Exc, _addr: Option<Value>, g: Option<Value>) {
        self.core.exception(b, e, g);
    }

    /// Leaves with a coprocessor unusable exception when coprocessor `n`
    /// is not usable: its SR.CU bit, and for COP0 also kernel mode
    /// (SR.KUc, bit 1, clear).
    pub fn check_cop(&mut self, b: &mut Builder, n: u32, g: Option<Value>) {
        let sr = self.core.get(b, regs::STATUS);
        let cu = b.extract(sr, 28 + n, Width::W1);
        let ok = if n == 0 {
            let ku = b.extract(sr, 1, Width::W1);
            let kernel = b.not(ku);
            b.or(kernel, cu)
        } else {
            cu
        };
        let bad = b.not(ok);
        let code = self.core.exc_code(Exc::CpU);
        self.core.exit_if(b, bad, g, code);
    }

    /// The physical address of `va` by its segment, computed in 32 bits.
    pub fn translate(
        &mut self,
        b: &mut Builder,
        va: Value,
        _a: Access,
        _g: Option<Value>,
    ) -> Value {
        let va = St::narrow(b, va, 0);
        let top = b.extract(va, 29, Width::new(3));
        let k4 = b.konst(Width::new(3), 4);
        let k5 = b.konst(Width::new(3), 5);
        let is4 = b.cmp(CmpOp::Eq, top, k4);
        let is5 = b.cmp(CmpOp::Eq, top, k5);
        let m_all = b.konst(Width::W32, 0xFFFF_FFFF);
        let m4 = b.konst(Width::W32, 0x7FFF_FFFF);
        let m5 = b.konst(Width::W32, 0x1FFF_FFFF);
        let m = b.select(is4, m4, m_all);
        let m = b.select(is5, m5, m);
        let pa = b.bin(BinOp::And, va, m);
        b.zext(pa, Width::W64)
    }

    /// Lets the guest runtime charge the cache cost at the real guest PC,
    /// not the synthetic address of a load-delay twin.
    pub(super) fn icache_fetch(b: &mut Builder, pc: u32) -> [usize; 2] {
        let addr = b.konst(Width::W32, u128::from(pc));
        let fetch = b.intrinsic("ps1_fetch", &[addr], None);
        [addr.index(), fetch.index()]
    }

    /// Waits for the current geometry command before a COP2 access.
    pub(super) fn gte_wait(b: &mut Builder) {
        b.intrinsic("ps1_gte_wait", &[], None);
    }

    /// Issue a command after the previous one finishes. The CPU pays its
    /// normal issue cycle and independently executes until the next COP2 access.
    pub(super) fn gte_command(b: &mut Builder, word: u32) {
        // psx-spx, GTE Command Summary. Unrecognized functions are no-ops.
        let cycles = match word & 0x3F {
            0x01 => 15,
            0x06 => 8,
            0x0C => 6,
            0x10 | 0x11 | 0x12 | 0x29 => 8,
            0x13 => 19,
            0x14 => 13,
            0x16 => 44,
            0x1B => 17,
            0x1C => 11,
            0x1E => 14,
            0x20 => 30,
            0x28 | 0x2D | 0x3D | 0x3E => 5,
            0x2A => 17,
            0x2E => 6,
            0x30 => 23,
            0x3F => 39,
            _ => 1,
        };
        Self::gte_wait(b);
        let n = b.konst(Width::W32, cycles);
        b.intrinsic("ps1_gte_issue", &[n], None);
    }

    /// A little-endian load of `n` bytes at `pa` under `g`; the
    /// instruction takes [`LOAD_CYCLES`] in all (a load from RAM, from the
    /// ps1-tests cpu/access-time hardware log), and a load the runtime
    /// makes from a device adds or gives back the difference.
    pub fn load(
        &mut self,
        b: &mut Builder,
        pa: Value,
        n: u32,
        _ll: bool,
        g: Option<Value>,
    ) -> Value {
        let pa = b.trunc(pa, Width::W32);
        if self.wait_before_memory {
            Self::gte_wait(b);
        }
        self.core.cycles(b, LOAD_CYCLES - 1, g);
        self.core.load(b, pa, n, Exc::AdEL, g)
    }

    /// A little-endian store of `n` bytes of `v` at `pa` under `g`.
    pub fn store(&mut self, b: &mut Builder, pa: Value, n: u32, v: Value, g: Option<Value>) {
        let pa = b.trunc(pa, Width::W32);
        if self.wait_before_memory {
            Self::gte_wait(b);
        }
        self.core.store(b, pa, n, v, Exc::AdES, g);
    }

    /// A write to Status or Cause: the block ends and the runtime checks
    /// for interrupts. The runtime sees the register change itself.
    pub fn cp0_sync(&mut self, _b: &mut Builder, _g: Option<Value>) {}

    /// A branch to `t` under `g`, after the delay slot; the target keeps
    /// its low word.
    pub fn branch(&mut self, b: &mut Builder, t: Target, g: Option<Value>) {
        let t = match t {
            Target::Const(a) => Target::Const(a & 0xFFFF_FFFF),
            Target::Dynamic(v) => Target::Dynamic(b.trunc(v, Width::W32)),
        };
        self.core.branch(b, t, g);
    }

    /// A branch not taken: the slot runs, then the next instruction.
    pub fn delay_slot(&mut self, _b: &mut Builder, _g: Option<Value>) {
        self.core.delay_slot();
    }

    /// Enters the delay slot of the branch lifted so far.
    pub fn enter_delay_slot(&mut self, b: &mut Builder) {
        self.core.enter_delay_slot(b);
    }

    /// Leaves the load in flight, or clears the one this block took.
    pub fn before_finish(&mut self, b: &mut Builder) {
        match self.pending_out {
            Some((n, v)) => {
                let k = b.konst(Width::W32, u128::from(n));
                self.core.set(b, regs::LOAD_REG, k, None);
                self.core.set(b, regs::LOAD_VAL, v, None);
            }
            None if self.pending_in.is_some() => {
                let z = b.konst(Width::W32, 0);
                self.core.set(b, regs::LOAD_REG, z, None);
            }
            None => {}
        }
    }
}
