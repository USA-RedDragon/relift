//! The CP1610 [`Frontend`]: lifting through [`crate::lift`]. Each register
//! slot is a field of the context with the slot's name; the context layout
//! belongs to the per-CPU runtime (`runtime/cpus/cp1610`, `relift/cp1610/abi.h`).
//!
//! Addresses are word addresses; the bytes the frontend gets hold one
//! little-endian 16-bit word per address.

use relift_guest::{Frontend, Home, LiftFailure, WasmIntrinsic};
use relift_ir::{Block, CryptoOp, FpOp, IoMap, Reg, RegFile, Width};

use crate::{BEXT, HLT, Options, SIN, SyncPolicy, TCI, lift_words, regs};

/// The CP1610 frontend for a machine whose address space is classified by
/// `map` (the guest's [`IoMap`]).
#[derive(Clone, Debug)]
pub struct Cp1610 {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go besides control transfers.
    pub sync: SyncPolicy,
}

impl Cp1610 {
    /// A frontend over `map`.
    pub fn new(map: IoMap) -> Cp1610 {
        Cp1610 {
            map,
            sync: SyncPolicy::default(),
        }
    }
}

/// The words in `bytes`, little-endian pairs.
pub fn words(bytes: &[u8]) -> Vec<u16> {
    bytes
        .as_chunks::<2>()
        .0
        .iter()
        .map(|p| u16::from_le_bytes(*p))
        .collect()
}

impl Frontend for Cp1610 {
    fn granule(&self) -> u64 {
        1
    }

    fn regs(&self) -> RegFile {
        regs::regs()
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::R6)
    }

    fn preserved(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let opts = Options {
            map: self.map.clone(),
            sync: self.sync,
        };
        let w = words(bytes);
        lift_words(&w, pc, &opts)
            .map(|l| l.block)
            .map_err(|e| LiftFailure {
                insn: w
                    .iter()
                    .take(3)
                    .fold(0u64, |acc, x| (acc << 16) | u64::from(*x)),
                message: e.to_string(),
            })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/cp1610/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        Home::Field(format!("c->{}", regs::DECLS[reg.index()].name))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (HLT, []) => "rl_cp1610_hlt(c, mem)".to_string(),
            (TCI, []) => "rl_cp1610_tci(c, mem)".to_string(),
            (SIN, []) => "rl_cp1610_sin(c, mem)".to_string(),
            (BEXT, [e]) => format!("rl_cp1610_bext(c, mem, {e})"),
            _ => return None,
        })
    }

    fn wasm_intrinsic(&self, name: &str) -> Option<WasmIntrinsic> {
        [HLT, TCI, SIN, BEXT]
            .contains(&name)
            .then_some(WasmIntrinsic::Import)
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
