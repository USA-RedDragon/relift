//! Lifting IA-32 instructions to `relift-ir` from the templates generated
//! from the Sail x86 model (`cpus/x86/gen`). One instruction is one block.
//!
//! A fault the model raises always (an invalid opcode, `HLT` at CPL 3)
//! ends the block in a trap with code [`FAULT_BASE`] plus the vector and
//! EIP at the instruction; one it raises under a run-time condition (a
//! divide error) is an IR guard with the same code, before any effect.
//! `INT n` ends the block in a trap with code [`INT_BASE`] plus `n` and EIP
//! after the instruction.

mod generated;
pub mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, Next, Width};

use crate::decode::{DecodeError, Map, head};
use crate::regs;
use rt::{End, St};

/// Added to an exception vector to give its trap or guard code.
pub const FAULT_BASE: u32 = 0x100;

/// Added to the vector of `INT n` to give its trap code; `INT 0x80` is
/// `INT_BASE + 0x80`.
pub const INT_BASE: u32 = 0x200;

/// The trap code of `int 0x80`.
pub const TRAP_INT80: u32 = INT_BASE + 0x80;

/// The trap code of `SYSENTER`, with EIP after the instruction: the
/// guest layer's system call entry (relift recompiles user code, so the
/// model's switch to the kernel through the SYSENTER MSRs is the guest
/// layer's, not the CPU's).
pub const TRAP_SYSENTER: u32 = 0x300;

/// The intrinsic every trap block calls first: `x86.eip(eip)` records the
/// EIP the trap reports (at the instruction for a fault, after it for
/// `INT n` and `SYSENTER`) in the context.
pub const EIP: &str = "x86.eip";

/// The intrinsic of a segment register load: `x86.load_seg(seg, sel)`
/// (the model's segment number, ES CS SS DS FS GS, and the selector, both
/// 32 bits) gives the segment's new base. The guest layer resolves the
/// selector in its descriptor tables; a selector it refuses ends the run
/// with a pending fault.
pub const LOAD_SEG: &str = "x86.load_seg";

/// Why an instruction was not lifted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// The bytes do not hold a whole instruction.
    Decode(DecodeError),
    /// The opcode has no template yet.
    NoTemplate(Map, u8),
    /// The model raises #UD for this form (lifted as a trap by
    /// [`lift_bytes`]).
    Undefined(generated::Encoding),
    /// The model leaves a value undefined at this site and no native
    /// measurement says what the CPU gives.
    Unmeasured(&'static str),
    /// The form of this template the generator could not build (one of a
    /// template's split cases).
    Unsupported(generated::Encoding),
    /// A combination `St` cannot express.
    Inexpressible(&'static str),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => write!(f, "{e:?}"),
            LiftError::NoTemplate(m, op) => write!(f, "no template for {m:?} {op:#04x}"),
            LiftError::Undefined(e) => write!(f, "{e:?} raises #UD"),
            LiftError::Unmeasured(s) => write!(f, "an unmeasured undefined value in {s}"),
            LiftError::Unsupported(e) => write!(f, "a form of {e:?} is not generated"),
            LiftError::Inexpressible(what) => write!(f, "{what} is not lifted"),
        }
    }
}

impl core::error::Error for LiftError {}

impl From<DecodeError> for LiftError {
    fn from(e: DecodeError) -> LiftError {
        LiftError::Decode(e)
    }
}

/// A generated template: emits the instruction's operations.
type GenFn = fn(u32, &mut Builder, &mut St<'_>) -> Result<(), LiftError>;

/// One lifted instruction.
#[derive(Clone, Debug)]
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The instruction length in bytes.
    pub len: u32,
}

/// The kind of transfer an instruction's branch is.
fn flow_of(map: Map, opcode: u8, modrm: u8, after: u64) -> Flow {
    let reg = (modrm >> 3) & 7;
    match (map, opcode) {
        (Map::Base, 0xE8) => Flow::Call { ret: after },
        (Map::Base, 0xFF) if reg == 2 => Flow::Call { ret: after },
        (Map::Base, 0xC3 | 0xC2) => Flow::Return,
        _ => Flow::Jump,
    }
}

/// Lifts the instruction at `pc` whose bytes start `bytes` (15 are enough
/// for any instruction).
///
/// # Errors
///
/// The bytes do not hold an instruction a template lifts.
pub fn lift_bytes(bytes: &[u8], pc: u32) -> Result<Lifted, LiftError> {
    let h = head(bytes)?;
    let map = h.map();
    if map == Map::M0f && h.opcode() == 0x34 && h.prefixes == 0 {
        return Ok(trap(pc, 2, pc.wrapping_add(2), TRAP_SYSENTER));
    }
    let template =
        generated::template(map as u8, h.opcode()).ok_or(LiftError::NoTemplate(map, h.opcode()))?;
    let mut b = Builder::new(regs::regs(), Width::W32, u64::from(pc));
    let mut st = St::new(bytes, h, pc);
    match template(h.word, &mut b, &mut st) {
        Ok(()) => {}
        Err(LiftError::Undefined(_)) => return Ok(trap_ud(bytes, pc, h.after_opcode)),
        Err(e) => return Err(e),
    }
    let fin = st.finish(&mut b).map_err(LiftError::Inexpressible)?;
    let after = u64::from(pc.wrapping_add(fin.len));
    match fin.end {
        End::Fault(_) => eip(&mut b, pc),
        End::Int(_) => eip(&mut b, pc.wrapping_add(fin.len)),
        End::Normal => {}
    }
    let flow = match fin.end {
        End::Fault(v) => Flow::Trap(FAULT_BASE + u32::from(v)),
        End::Int(n) => Flow::Trap(INT_BASE + u32::from(n)),
        End::Normal => match fin.next {
            Next::Const(n) if n == after => Flow::Jump,
            _ => flow_of(map, h.opcode(), h.modrm(), after),
        },
    };
    let block = b.finish(
        fin.len,
        Exit {
            next: fin.next,
            flow,
        },
    );
    Ok(Lifted {
        block,
        len: fin.len,
    })
}

/// The block of an instruction the model raises #UD for: a trap with EIP
/// at the instruction. Its length covers the prefixes and opcode.
fn trap_ud(_bytes: &[u8], pc: u32, len: usize) -> Lifted {
    trap(pc, len as u32, pc, FAULT_BASE + 6)
}

/// A block of `len` bytes that only traps with `code`, EIP `eip`, and goes
/// on at `eip`.
fn trap(pc: u32, len: u32, eip_at: u32, code: u32) -> Lifted {
    let mut b = Builder::new(regs::regs(), Width::W32, u64::from(pc));
    eip(&mut b, eip_at);
    let block = b.finish(
        len,
        Exit {
            next: Next::Const(u64::from(eip_at)),
            flow: Flow::Trap(code),
        },
    );
    Lifted { block, len }
}

/// Calls [`EIP`] with `at`.
fn eip(b: &mut Builder, at: u32) {
    let k = b.konst(Width::W32, u128::from(at));
    b.intrinsic(EIP, &[k], None);
}
