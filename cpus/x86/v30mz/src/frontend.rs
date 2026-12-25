//! The V30MZ [`Frontend`]: lifting through [`crate::lift`], and the context
//! layout of `relift/v30mz/abi.h`.
//!
//! Each register slot is a field of the context with the slot's name, the
//! flag slots are the bits of the 16-bit `psw` field (the PSW's own bit
//! positions) and the slot of the interrupt entries' return IP is the
//! field `ret`.

use relift_guest::{BUDGET, Frontend, Home, LiftFailure, WasmIntrinsic};
use relift_ir::{Block, CryptoOp, FpOp, IoMap, Reg, RegFile, Width};

use crate::{BUS, HALT, Options, PORT, SyncPolicy, lift_bytes, regs};

/// The V30MZ frontend for a machine whose address space is classified by
/// `map` (the guest's [`IoMap`]).
#[derive(Clone, Debug)]
pub struct V30mz {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go besides control transfers.
    pub sync: SyncPolicy,
}

impl V30mz {
    /// A frontend over `map`.
    pub fn new(map: IoMap) -> V30mz {
        V30mz {
            map,
            sync: SyncPolicy::default(),
        }
    }
}

impl Frontend for V30mz {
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
        };
        lift_bytes(bytes, pc, &opts)
            .map(|l| l.block)
            .map_err(|e| LiftFailure {
                insn: bytes
                    .iter()
                    .take(4)
                    .fold(0u64, |acc, b| (acc << 8) | u64::from(*b)),
                message: e.to_string(),
            })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/v30mz/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        if let Some(i) = regs::PSW_BITS.iter().position(|r| *r == Some(reg)) {
            return Home::Flag {
                word: "c->psw".into(),
                bit: 15 - i as u32,
            };
        }
        Home::Field(format!("c->{}", regs::DECLS[reg.index()].name))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (HALT, []) => "rl_v30mz_wait(c, mem)".to_string(),
            (BUS, [a, h]) => {
                format!("rl_v30mz_bus(c, &{BUDGET}, (uint32_t)({a}), (unsigned)({h}))")
            }
            (PORT, [a, h]) => {
                format!("rl_v30mz_port(c, &{BUDGET}, (uint32_t)({a}), (unsigned)({h}))")
            }
            _ => return None,
        })
    }

    fn clocked_intrinsic(&self, name: &str) -> bool {
        matches!(name, BUS | PORT)
    }

    fn wasm_intrinsic(&self, name: &str) -> Option<WasmIntrinsic> {
        matches!(name, HALT | BUS | PORT).then_some(WasmIntrinsic::Import)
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
