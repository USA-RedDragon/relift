//! The TLCS-900/H [`Frontend`]: lifting through [`crate::lift`], and the
//! context layout of `relift/tlcs900h/abi.h`.
//!
//! Each register slot is a field of the context with the slot's name, the
//! flag slots of F are the bits of the byte `f` (S Z 0 H 0 V N C from bit 7
//! to bit 0) and the slot of the interrupt entries' return address is the
//! field `ret`.

use relift_guest::{Frontend, Home, LiftFailure, WasmIntrinsic};
use relift_ir::{Block, CryptoOp, FpOp, IoMap, Reg, RegFile, Width};

use crate::{HALT, IFF, Options, SyncPolicy, lift_bytes, regs};

/// The TLCS-900/H frontend for a machine whose address space is classified
/// by `map` (the guest's [`IoMap`]).
#[derive(Clone, Debug)]
pub struct Tlcs900h {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go besides control transfers.
    pub sync: SyncPolicy,
}

impl Tlcs900h {
    /// A frontend over `map`.
    pub fn new(map: IoMap) -> Tlcs900h {
        Tlcs900h {
            map,
            sync: SyncPolicy::default(),
        }
    }
}

impl Frontend for Tlcs900h {
    fn granule(&self) -> u64 {
        1
    }

    fn regs(&self) -> RegFile {
        regs::regs()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::XSP)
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
        &["relift/tlcs900h/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        if let Some(i) = regs::F_BITS.iter().position(|r| *r == Some(reg)) {
            return Home::Flag {
                word: "c->f".into(),
                bit: 7 - i as u32,
            };
        }
        Home::Field(format!("c->{}", regs::DECLS[reg.index()].name))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (IFF, [v]) => format!("rl_tlcs900h_iff(c, (uint8_t)({v}))"),
            (HALT, []) => "rl_tlcs900h_wait(c, mem)".to_string(),
            _ => return None,
        })
    }

    fn wasm_intrinsic(&self, name: &str) -> Option<WasmIntrinsic> {
        matches!(name, HALT | IFF).then_some(WasmIntrinsic::Import)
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
