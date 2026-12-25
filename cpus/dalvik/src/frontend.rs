//! The Dalvik [`Frontend`] for the code of methods with one frame size:
//! lifting through [`crate::lift`], and the context layout the Android
//! guest's runtime gives a frame.
//!
//! Register `vi` of the frame is the context field `c->v[i]` and the result
//! register is `c->res`; the emitter keeps both in C locals inside a
//! function. A runtime primitive (`rl_j_*` or `rl_dvk_*`) is the C function of that name
//! taking the context and the decoded operands.

use relift_guest::{Frontend, Home, LiftFailure};
use relift_ir::{Block, CryptoOp, FpOp, Reg, RegFile, Width};

use crate::lift::{TRAP_DIV_ZERO, TRAP_THROW, lift};
use crate::regs;

/// The frontend for methods whose frames have `registers` registers.
#[derive(Clone, Copy, Debug)]
pub struct Dalvik {
    /// The frame size.
    pub registers: u16,
}

impl Frontend for Dalvik {
    fn granule(&self) -> u64 {
        2
    }

    fn regs(&self) -> RegFile {
        regs::frame(self.registers)
    }

    fn stack_pointer(&self) -> Option<Reg> {
        None
    }

    fn preserved(&self) -> Vec<Reg> {
        Vec::new()
    }

    fn lift(&self, bytes: &[u8], pc: u64) -> Result<Block, LiftFailure> {
        let code: Vec<u16> = bytes
            .as_chunks::<2>()
            .0
            .iter()
            .map(|c| u16::from_le_bytes(*c))
            .collect();
        lift(&code, 0, pc, self.registers)
            .map(|l| l.block)
            .map_err(|e| LiftFailure {
                insn: code.first().copied().map_or(0, u64::from),
                message: e.to_string(),
            })
    }

    fn abi_headers(&self) -> &'static [&'static str] {
        &["relift/dalvik/abi.h"]
    }

    fn home(&self, reg: Reg) -> Home {
        if reg == regs::res(self.registers) {
            Home::Field("c->res".into())
        } else {
            Home::Field(format!("c->v[{}]", reg.0))
        }
    }

    fn intrinsic(&self, name: &str, args: &[String]) -> Option<String> {
        if !name.starts_with("rl_dvk_") && !name.starts_with("rl_j_") {
            return None;
        }
        let mut all = vec!["c".to_string()];
        all.extend(args.iter().cloned());
        Some(format!("{name}({})", all.join(", ")))
    }

    fn clock(&self) -> Option<&'static str> {
        None
    }

    fn trap(&self, code: u32) -> String {
        match code {
            TRAP_DIV_ZERO => "rl_j_throw_arith(c)".into(),
            TRAP_THROW => "rl_dvk_unwind(c)".into(),
            _ => format!("rl_trap(c, mem, {code:#x}u)"),
        }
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
