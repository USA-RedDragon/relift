//! The SuperH [`Frontend`]: lifting through [`crate::lift_bytes`], and the
//! context layout of `runtime/cpus/sh` (`relift/sh/abi.h`).
//!
//! Each register slot is a field of the context with the slot's name, and
//! the SR slots are the bits of the 32-bit field `sr` as the CPU has them
//! (M bit 9, Q bit 8, the mask in bits 7 to 4, S bit 1, T bit 0).

use relift_guest::{Frontend, Home, LiftFailure, WasmIntrinsic};
use relift_ir::{Block, CryptoOp, FpOp, IoMap, Reg, RegFile, Width};

use crate::{Options, SLEEP, SyncPolicy, Variant, lift_bytes, regs};

/// The SuperH frontend for a machine whose address space is classified by
/// `map` (the guest's [`IoMap`]).
#[derive(Clone, Debug)]
pub struct Sh {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go besides control transfers.
    pub sync: SyncPolicy,
    /// The CPU.
    pub variant: Variant,
}

impl Sh {
    /// A frontend for `variant` over `map`.
    #[must_use]
    pub fn new(map: IoMap, variant: Variant) -> Sh {
        Sh {
            map,
            sync: SyncPolicy::default(),
            variant,
        }
    }
}

/// The SR bit of each one-bit SR slot.
const SR_BITS: [(Reg, u32); 8] = [
    (regs::MD, 30),
    (regs::RB, 29),
    (regs::BL, 28),
    (regs::FD, 15),
    (regs::M, 9),
    (regs::Q, 8),
    (regs::S, 1),
    (regs::T, 0),
];

impl Frontend for Sh {
    fn granule(&self) -> u64 {
        2
    }

    fn regs(&self) -> RegFile {
        regs::file(self.variant)
    }

    fn address_bits(&self) -> u32 {
        32
    }

    fn stack_pointer(&self) -> Option<Reg> {
        Some(regs::SP)
    }

    fn link_register(&self) -> Option<Reg> {
        Some(regs::PR)
    }

    fn preserved(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let opts = Options {
            map: self.map.clone(),
            sync: self.sync,
            variant: self.variant,
            endian: None,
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
        &["relift/sh/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        if let Some((_, bit)) = SR_BITS.iter().find(|(r, _)| *r == reg) {
            return Home::Flag {
                word: "c->sr".into(),
                bit: *bit,
            };
        }
        Home::Field(format!("c->{}", regs::SH4_DECLS[reg.index()].name))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (SLEEP, []) => "rl_sh_sleep(c, mem)".to_string(),
            _ => return None,
        })
    }

    fn wasm_intrinsic(&self, name: &str) -> Option<WasmIntrinsic> {
        (name == SLEEP).then_some(WasmIntrinsic::Import)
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_slot_has_a_home_and_sr_bits_are_the_cpus() {
        let f = Sh::new(IoMap::memory(), Variant::Sh2);
        assert_eq!(f.home(regs::r(3)), Home::Field("c->r3".into()));
        assert_eq!(
            f.home(regs::T),
            Home::Flag {
                word: "c->sr".into(),
                bit: 0
            }
        );
        assert_eq!(f.home(regs::IMASK), Home::Field("c->imask".into()));
        for r in 0..regs::DECLS.len() {
            let _ = f.home(Reg(r as u16));
        }
    }
}
