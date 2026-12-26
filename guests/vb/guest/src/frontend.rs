//! The V810 frontend of the Virtual Boy: the NVC under the console's
//! address map (`relift_vb_analyze::io_map`), and every sync point calls
//! `rl_vb_sync` with its kind of transfer and a call's return address, so
//! the runtime keeps a shadow stack of the calls, redirects a return that
//! does not go back to its call and runs the fatal entry of a fatal
//! exception the instruction took.

use relift_cpu_v810::V810;
use relift_guest::{Frontend, Home, LiftFailure, WasmIntrinsic};
use relift_ir::{Block, CryptoOp, Flow, FpOp, Reg, RegFile, Width};

/// The frontend of the cartridge code and the entry blocks.
#[derive(Clone, Debug)]
pub struct Vb {
    inner: V810,
}

impl Default for Vb {
    fn default() -> Vb {
        Vb::new()
    }
}

impl Vb {
    /// The frontend.
    #[must_use]
    pub fn new() -> Vb {
        let o = relift_vb_analyze::options();
        let mut inner = V810::new(o.map, o.variant);
        inner.sync = o.sync;
        inner.io = o.io;
        inner.bus = o.bus;
        Vb { inner }
    }
}

/// The kind of a call's sync point.
pub const SYNC_CALL: u32 = 1;
/// The kind of a return's sync point.
pub const SYNC_RETURN: u32 = 2;

/// The info word of `b`'s sync point.
#[must_use]
pub fn sync_info(b: &Block) -> u32 {
    match b.exit.flow {
        Flow::Call { .. } => SYNC_CALL,
        Flow::Return => SYNC_RETURN,
        Flow::Jump | Flow::Trap(_) => 0,
    }
}

impl Frontend for Vb {
    fn granule(&self) -> u64 {
        self.inner.granule()
    }

    fn regs(&self) -> RegFile {
        self.inner.regs()
    }

    fn address_bits(&self) -> u32 {
        self.inner.address_bits()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        self.inner.stack_pointer()
    }

    fn link_register(&self) -> Option<Reg> {
        self.inner.link_register()
    }

    fn preserved(&self) -> Vec<Reg> {
        self.inner.preserved()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        self.inner.lift(bytes, pc)
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/v810/abi.h", "relift/vb/run.h"]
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

    fn run_intrinsic(&self, name: &str) -> bool {
        self.inner.run_intrinsic(name)
    }

    fn run_guard(&self, run: &[&Block], local: fn(Reg) -> String) -> Option<String> {
        self.inner.run_guard(run, local)
    }

    fn run_statement(&self, block: &Block, mode: bool, continued: bool) -> Option<String> {
        self.inner.run_statement(block, mode, continued)
    }

    fn clock(&self) -> Option<&'static str> {
        self.inner.clock()
    }

    fn sync_call(&self, b: &Block, next: &str) -> Option<String> {
        Some(format!(
            "rl_vb_sync(c, mem, {next}, UINT32_C({:#x}), UINT32_C({:#x}))",
            sync_info(b),
            match b.exit.flow {
                Flow::Call { ret } => ret & 0xFFFF_FFFF,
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
    fn every_sync_names_its_kind_and_a_calls_return() {
        let fe = Vb::new();
        let nop = fe
            .lift(&[0x00, 0x00, 0, 0], 0x0700_0000)
            .expect("MOV r0, r0 lifts");
        let jal = fe
            .lift(&[0x00, 0xAC, 0x10, 0x00], 0x0700_0100)
            .expect("JAL lifts");
        assert_eq!(sync_info(&jal), SYNC_CALL);
        assert_eq!(
            fe.sync_call(&jal, "n").as_deref(),
            Some("rl_vb_sync(c, mem, n, UINT32_C(0x1), UINT32_C(0x7000104))")
        );
        assert_eq!(sync_info(&nop), 0);
        assert_eq!(fe.abi_headers()[1], "relift/vb/run.h");
    }

    #[test]
    fn the_fetch_and_cache_intrinsics_charge_the_clock_through_the_wrapper() {
        let fe = Vb::new();
        for name in [relift_cpu_v810::FETCH, relift_cpu_v810::CACHE] {
            assert!(fe.clocked_intrinsic(name), "{name}");
            assert_eq!(
                fe.clocked_intrinsic(name),
                V810::new(relift_ir::IoMap::memory(), relift_cpu_v810::Variant::Nvc)
                    .clocked_intrinsic(name),
                "{name}"
            );
        }
        assert!(!fe.clocked_intrinsic(relift_cpu_v810::HALT));
    }
}
