//! The SPC700 [`Frontend`]: lifting through [`crate::lift`]. Each register
//! slot is a field of the context with the slot's name; the context layout
//! is `runtime/cpus/spc700`'s `relift/spc700/abi.h`. SLEEP and STOP are
//! calls into that layer with the instruction's address, which halt
//! through the scheduler.

use relift_guest::{Frontend, Home, LiftFailure, WasmIntrinsic};
use relift_ir::{Block, CryptoOp, FpOp, IoMap, Reg, RegFile, Width};

use crate::{IDLE, Options, SLEEP, STOP, SyncPolicy, lift_bytes, regs};

/// The SPC700 frontend for a machine whose address space is classified by
/// `map` (the guest's [`IoMap`]).
#[derive(Clone, Debug)]
pub struct Spc700 {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go besides control transfers.
    pub sync: SyncPolicy,
}

impl Spc700 {
    /// A frontend over `map`.
    pub fn new(map: IoMap) -> Spc700 {
        Spc700 {
            map,
            sync: SyncPolicy::default(),
        }
    }
}

impl Frontend for Spc700 {
    fn granule(&self) -> u64 {
        1
    }

    fn regs(&self) -> RegFile {
        regs::regs()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::SP)
    }

    fn preserved(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let opts = Options {
            map: self.map.clone(),
            sync: self.sync,
            trace: false,
        };
        lift_bytes(bytes, pc, &opts)
            .map(|l| l.block)
            .map_err(|e| LiftFailure {
                insn: bytes
                    .iter()
                    .take(3)
                    .fold(0u64, |acc, b| (acc << 8) | u64::from(*b)),
                message: e.to_string(),
            })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/spc700/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        Home::Field(format!("c->{}", regs::DECLS[reg.index()].name))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (SLEEP, [pc]) => format!("rl_spc700_sleep(c, mem, {pc})"),
            (STOP, [pc]) => format!("rl_spc700_stop(c, mem, {pc})"),
            (IDLE, [on]) => format!("rl_spc700_idle(c, mem, {on})"),
            _ => return None,
        })
    }

    fn wasm_intrinsic(&self, name: &str) -> Option<WasmIntrinsic> {
        match name {
            SLEEP | STOP => Some(WasmIntrinsic::Import),
            IDLE => Some(WasmIntrinsic::Nop),
            _ => None,
        }
    }

    fn clock(&self) -> Option<&'static str> {
        Some("c->time")
    }

    fn trap(&self, code: u32) -> String {
        format!("rl_trap(c, mem, {code:#x}u)")
    }

    fn undefined(&self, pc: u64, insn: u64) -> String {
        format!("rl_undefined(c, mem, UINT64_C({pc:#x}), {insn:#x}u)")
    }

    fn monitor(&self) -> &'static str {
        "NULL"
    }

    fn fp(
        &self,
        _op: FpOp,
        _from: Width,
        _to: Width,
        _args: &[String],
        _reg: &dyn Fn(Reg) -> String,
    ) -> Option<String> {
        None
    }

    fn crypto(&self, _op: CryptoOp, _arg: &str) -> Option<String> {
        None
    }

    fn fp_state(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn guard_state(&self, _code: u32) -> Option<Reg> {
        None
    }

    fn guard_slow(&self, _code: u32, _pc: u64, _insn: u64) -> Option<String> {
        None
    }
}
