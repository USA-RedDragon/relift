//! The V30MZ frontend of the WonderSwan: every instruction ends in a sync
//! point under the machine's address map, and every sync point calls
//! `rl_ws_sync` with its kind of transfer, a call's return address and the
//! code's source, so the runtime keeps a shadow stack of the calls, goes on
//! without dispatch only while the ROM bank the code was lifted from is
//! still mapped (or internal RAM still holds the bytes of a RAM group), and
//! redirects a return that does not go back to its call.

use relift_cpu_x86_v30mz::{SyncPolicy, V30mz};
use relift_guest::{Frontend, Home, LiftFailure, WasmIntrinsic};
use relift_ir::{Block, CryptoOp, Flow, FpOp, Reg, RegFile, Width};

/// Where a unit's code comes from.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Source {
    /// The interrupt entries.
    Entries,
    /// A 64 KiB bank of the image (the image offset `>> 16`).
    Bank(u16),
    /// A group of code in internal RAM.
    Iram(u32),
}

/// The frontend for one unit.
#[derive(Clone, Debug)]
pub struct Ws {
    inner: V30mz,
    src: Source,
}

impl Ws {
    /// The frontend of the code of `src`.
    #[must_use]
    pub fn new(src: Source) -> Ws {
        let mut inner = V30mz::new(relift_ws_analyze::io_map());
        inner.sync = SyncPolicy::Every;
        Ws { inner, src }
    }
}

/// The kind of a call's sync point.
pub const SYNC_CALL: u32 = 1;
/// The kind of a return's sync point.
pub const SYNC_RETURN: u32 = 2;
/// Set for code of a ROM bank; the bank is at [`SYNC_SOURCE_SHIFT`].
pub const SYNC_BANK: u32 = 4;
/// Set for code of an internal RAM group; the group is at
/// [`SYNC_SOURCE_SHIFT`].
pub const SYNC_IRAM: u32 = 8;
/// The shift of the bank or RAM group.
pub const SYNC_SOURCE_SHIFT: u32 = 8;

/// The info word of `b`'s sync point in a unit of `src`.
#[must_use]
pub fn sync_info(b: &Block, src: Source) -> u32 {
    let kind = match b.exit.flow {
        Flow::Call { .. } => SYNC_CALL,
        Flow::Return => SYNC_RETURN,
        Flow::Jump | Flow::Trap(_) => 0,
    };
    kind | match src {
        Source::Entries => 0,
        Source::Bank(n) => SYNC_BANK | u32::from(n) << SYNC_SOURCE_SHIFT,
        Source::Iram(g) => SYNC_IRAM | g << SYNC_SOURCE_SHIFT,
    }
}

impl Frontend for Ws {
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
        &["relift/v30mz/abi.h", "relift/ws/run.h"]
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
            "rl_ws_sync(c, mem, {next}, UINT32_C({:#x}), UINT32_C({:#x}))",
            sync_info(b, self.src),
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
    fn every_sync_names_its_kind_its_return_and_its_source() {
        let nop = Ws::new(Source::Bank(3))
            .lift(&[0x90; 16], 0x4000_0000)
            .expect("NOP lifts");
        assert_eq!(
            Ws::new(Source::Bank(3)).sync_call(&nop, "n").as_deref(),
            Some("rl_ws_sync(c, mem, n, UINT32_C(0x304), UINT32_C(0x0))")
        );
        assert_eq!(sync_info(&nop, Source::Iram(2)), 0x208);
        let mut call = [0x90u8; 16];
        call[..5].copy_from_slice(&[0x9A, 0x10, 0x00, 0x00, 0x50]);
        let b = Ws::new(Source::Bank(0))
            .lift(&call, 0x4000_0100)
            .expect("CALL far lifts");
        assert_eq!(
            Ws::new(Source::Bank(0)).sync_call(&b, "n").as_deref(),
            Some("rl_ws_sync(c, mem, n, UINT32_C(0x5), UINT32_C(0x40000105))")
        );
        let ret = Ws::new(Source::Entries)
            .lift(&[0xC3; 16], 0x4000_0100)
            .expect("RET lifts");
        assert_eq!(sync_info(&ret, Source::Entries), SYNC_RETURN);
        assert!(Ws::new(Source::Entries).sync_always());
    }
}
