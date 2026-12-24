//! The TLCS-900/H frontend of the Neo Geo Pocket: every instruction ends
//! in a sync point under the machine's address map, and every sync point
//! calls `rl_ngp_sync` with its kind of transfer and a call's return
//! address, so the runtime keeps a shadow stack of the calls and redirects
//! a return that does not go back to its call. Code lifted from work RAM
//! also names its group, so it goes on without dispatch only while RAM
//! still holds the bytes of the next instruction it was lifted from.

use relift_cpu_tlcs900h::{SyncPolicy, Tlcs900h};
use relift_guest::{Frontend, Home, LiftFailure, WasmIntrinsic};
use relift_ir::{Block, CryptoOp, Flow, FpOp, Reg, RegFile, Width};

/// The frontend for one unit: `ram` is the RAM group it lifts, if any.
#[derive(Clone, Debug)]
pub struct Ngp {
    inner: Tlcs900h,
    ram: Option<u32>,
}

impl Ngp {
    /// The frontend of cartridge code and the interrupt entries.
    #[must_use]
    pub fn cart() -> Ngp {
        Ngp::with(None)
    }

    /// The frontend of RAM group `group`.
    #[must_use]
    pub fn ram(group: u32) -> Ngp {
        Ngp::with(Some(group))
    }

    fn with(ram: Option<u32>) -> Ngp {
        let mut inner = Tlcs900h::new(relift_ngp_analyze::io_map());
        inner.sync = SyncPolicy::Every;
        inner.prefetch = true;
        Ngp { inner, ram }
    }
}

/// The kind of a call's sync point.
pub const SYNC_CALL: u32 = 1;
/// The kind of a return's sync point.
pub const SYNC_RETURN: u32 = 2;
/// Set for code of a RAM group.
pub const SYNC_RAM: u32 = 4;
/// The shift of the RAM group.
pub const SYNC_GROUP_SHIFT: u32 = 8;

/// The info word of `b`'s sync point in a unit of RAM group `ram`, if any.
#[must_use]
pub fn sync_info(b: &Block, ram: Option<u32>) -> u32 {
    let kind = match b.exit.flow {
        Flow::Call { .. } => SYNC_CALL,
        Flow::Return => SYNC_RETURN,
        Flow::Jump | Flow::Trap(_) => 0,
    };
    kind | ram.map_or(0, |g| SYNC_RAM | g << SYNC_GROUP_SHIFT)
}

impl Frontend for Ngp {
    fn granule(&self) -> u64 {
        self.inner.granule()
    }

    fn regs(&self) -> RegFile {
        self.inner.regs()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        self.inner.stack_pointer()
    }

    fn preserved(&self) -> Vec<Reg> {
        self.inner.preserved()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        self.inner.lift(bytes, pc)
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/tlcs900h/abi.h", "relift/ngp/run.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        self.inner.home(reg)
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        self.inner.intrinsic(name, args)
    }

    fn wasm_intrinsic(&self, name: &str) -> Option<WasmIntrinsic> {
        self.inner.wasm_intrinsic(name)
    }

    fn clocked_intrinsic(&self, name: &str) -> bool {
        self.inner.clocked_intrinsic(name)
    }

    fn clock(&self) -> Option<&'static str> {
        self.inner.clock()
    }

    fn sync_call(&self, b: &Block, next: &str) -> Option<String> {
        Some(format!(
            "rl_ngp_sync(c, mem, {next}, UINT32_C({:#x}), UINT32_C({:#x}))",
            sync_info(b, self.ram),
            match b.exit.flow {
                Flow::Call { ret } => ret & 0xFF_FFFF,
                _ => 0,
            }
        ))
    }

    fn sync_always(&self) -> bool {
        true
    }

    fn trap(&self, code: u32) -> String {
        self.inner.trap(code)
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        self.inner.undefined(pc, insn)
    }

    fn monitor(&self) -> &'static str {
        self.inner.monitor()
    }

    fn fp(
        &self,
        op: FpOp,
        from: Width,
        to: Width,
        args: &[String],
        reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        self.inner.fp(op, from, to, args, reg)
    }

    fn crypto(&self, op: CryptoOp, arg: &str) -> Option<String> {
        self.inner.crypto(op, arg)
    }

    fn fp_state(&self) -> Vec<Reg> {
        self.inner.fp_state()
    }

    fn guard_state(&self, code: u32) -> Option<Reg> {
        self.inner.guard_state(code)
    }

    fn guard_slow(&self, code: u32, pc: u64, insn: u64) -> Option<String> {
        self.inner.guard_slow(code, pc, insn)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_sync_names_its_kind_its_return_and_a_ram_group() {
        let nop = Ngp::cart().lift(&[0x00; 12], 0x20_0000).expect("NOP lifts");
        assert_eq!(
            Ngp::cart().sync_call(&nop, "n").as_deref(),
            Some("rl_ngp_sync(c, mem, n, UINT32_C(0x0), UINT32_C(0x0))")
        );
        assert_eq!(
            Ngp::ram(3).sync_call(&nop, "n").as_deref(),
            Some("rl_ngp_sync(c, mem, n, UINT32_C(0x304), UINT32_C(0x0))")
        );
        let mut call = [0u8; 12];
        call[..4].copy_from_slice(&[0x1D, 0x00, 0x10, 0x20]);
        let b = Ngp::cart().lift(&call, 0x20_0100).expect("CALL lifts");
        assert_eq!(
            Ngp::cart().sync_call(&b, "n").as_deref(),
            Some("rl_ngp_sync(c, mem, n, UINT32_C(0x1), UINT32_C(0x200104))")
        );
        let ret = Ngp::cart().lift(&[0x0E; 12], 0x20_0100).expect("RET lifts");
        assert_eq!(sync_info(&ret, None), SYNC_RETURN);
        assert!(Ngp::cart().sync_always());
    }

    #[test]
    fn the_clock_goes_through_the_prefetch_queue_and_keeps_the_budget_local() {
        use relift_cpu_tlcs900h::{ACCESS, FETCH, FLUSH, INVALIDATE, SPEND};
        let nop = Ngp::cart().lift(&[0x00; 12], 0x20_0000).expect("NOP lifts");
        let names: Vec<&str> = nop
            .insts
            .iter()
            .filter_map(|i| match &i.op {
                relift_ir::Op::Intrinsic(c) => Some(c.name),
                _ => None,
            })
            .collect();
        assert_eq!(names, [FETCH, SPEND]);
        assert!(
            !nop.insts
                .iter()
                .any(|i| matches!(i.op, relift_ir::Op::Tick(_)))
        );
        for name in [SPEND, FETCH, FLUSH, ACCESS, INVALIDATE] {
            assert!(Ngp::cart().clocked_intrinsic(name), "{name}");
        }
    }
}
