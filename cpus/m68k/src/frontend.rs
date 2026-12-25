//! The 68000 [`Frontend`]: lifting through [`crate::lift_bytes`], and the
//! context layout of `runtime/cpus/m68k` (`relift/m68k/abi.h`).
//!
//! Each register slot is a field of the context with the slot's name, the
//! SR slots are the bits of the 16-bit field `sr` as the CPU has them
//! (T bit 15, S bit 13, the mask in bits 10-8, X N Z V C in bits 4-0), and
//! the guards of exception sites leave the function through
//! `rl_m68k_retake`: the runtime runs the block that takes the exception as
//! a nested call and goes on where the handler's `RTE` returns.

use relift_guest::{Frontend, Home, LiftFailure, WasmIntrinsic};
use relift_ir::{Block, CryptoOp, FpOp, IoMap, Reg, RegFile, Width};

use crate::lift::{RESET, STOP, TAS, Variant, rt};
use crate::{Options, SyncPolicy, lift_bytes, regs};

/// The 68000 frontend for a machine whose address space is classified by
/// `map` (the guest's [`IoMap`]).
#[derive(Clone, Debug)]
pub struct M68k {
    /// Which addresses are memory and which reach a device.
    pub map: IoMap,
    /// Where sync points go besides control transfers.
    pub sync: SyncPolicy,
    /// The CPU.
    pub variant: Variant,
}

impl M68k {
    /// A 68000 frontend over `map`.
    #[must_use]
    pub fn new(map: IoMap) -> M68k {
        M68k {
            map,
            sync: SyncPolicy::default(),
            variant: Variant::M68000,
        }
    }
}

/// The SR bit of each one-bit SR slot, and the mask's lowest bit.
const SR_BITS: [(Reg, u32); 7] = [
    (regs::T1, 15),
    (regs::S, 13),
    (regs::X, 4),
    (regs::N, 3),
    (regs::Z, 2),
    (regs::V, 1),
    (regs::C, 0),
];

impl Frontend for M68k {
    fn granule(&self) -> u64 {
        2
    }

    fn regs(&self) -> RegFile {
        regs::file()
    }

    fn address_bits(&self) -> u32 {
        32
    }

    fn stack_pointer(&self) -> Option<Reg> {
        None
    }

    fn return_on_stack(&self) -> bool {
        true
    }

    fn preserved(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let opts = Options {
            map: self.map.clone(),
            sync: self.sync,
            variant: self.variant,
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
        &["relift/m68k/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        if let Some((_, bit)) = SR_BITS.iter().find(|(r, _)| *r == reg) {
            return Home::Flag {
                word: "c->sr".into(),
                bit: *bit,
            };
        }
        if reg == regs::IPL {
            return Home::Field("c->ipl".into());
        }
        Home::Field(format!("c->{}", regs::DECLS[reg.index()].name))
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        Some(match (name, args) {
            (STOP, [mask]) => format!("rl_m68k_stop(c, mem, (uint8_t)({mask}))"),
            (RESET, []) => "rl_m68k_reset(c, mem)".to_string(),
            (TAS, [addr]) => format!("rl_m68k_tas(c, mem, (uint32_t)({addr}))"),
            _ => return None,
        })
    }

    fn wasm_intrinsic(&self, name: &str) -> Option<WasmIntrinsic> {
        matches!(name, STOP | RESET | TAS).then_some(WasmIntrinsic::Import)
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

    fn guard_exit(&self, code: u32, pc: u64, _insn: u64) -> Option<String> {
        is_site(code).then(|| format!("rl_m68k_retake(c, UINT64_C({pc:#x}), {code:#x}u)"))
    }

    fn guard_ends(&self, code: u32) -> bool {
        is_site(code)
    }
}

/// Whether guard `code` is an exception site's.
fn is_site(code: u32) -> bool {
    (rt::SITE..rt::XSITE + 0x100).contains(&code)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_slot_has_a_home_and_sr_bits_are_the_cpus() {
        let f = M68k::new(IoMap::memory());
        assert_eq!(f.home(regs::dreg(3)), Home::Field("c->d3".into()));
        assert_eq!(f.home(regs::ISP), Home::Field("c->isp".into()));
        assert_eq!(
            f.home(regs::S),
            Home::Flag {
                word: "c->sr".into(),
                bit: 13
            }
        );
        assert_eq!(f.home(regs::RET), Home::Field("c->ret".into()));
        for r in 0..regs::DECLS.len() {
            let _ = f.home(Reg(r as u16));
        }
    }

    #[test]
    fn other_variants_name_their_overlay() {
        let mut f = M68k::new(IoMap::memory());
        f.variant = Variant::M68EC000;
        let e = f.lift(&[0x4e, 0x71], 0x100).unwrap_err();
        assert!(e.message.contains("m68ec000.sail"), "{}", e.message);
    }

    #[test]
    fn the_scc68070_lifts_at_a_32_bit_address() {
        let mut f = M68k::new(IoMap::memory());
        f.variant = Variant::M68070;
        let b = f.lift(&[0x4e, 0x71], 0x8000_0100).unwrap();
        assert_eq!(b.pc, 0x8000_0100);
    }

    #[test]
    fn the_mc68008_wraps_the_next_pc_at_20_bits() {
        let mut f = M68k::new(IoMap::memory());
        f.variant = Variant::M68008;
        let b = f.lift(&[0x4e, 0x71], 0xF_FFFE).unwrap();
        assert_eq!(b.pc, 0xF_FFFE);
        assert_eq!(b.exit.next, relift_ir::Next::Const(0));
    }
}
