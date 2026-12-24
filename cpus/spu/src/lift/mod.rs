//! Lifting SPU instructions to `relift-ir` from the templates generated
//! from the Sail model (`generated.rs`, see `cpus/spu/gen/README.md`).
//!
//! One instruction is one block. Local store addresses are IR addresses
// coverage: ps3/modules spu.ls
//! from 0 to [`crate::LS_SIZE`]: the runtime runs the block with the
//! SPU thread's local store as its memory, so an access is the SPU's own
//! 16-byte aligned quadword, big-endian.
//!
//! The block's exit is the branch the template recorded (a known target, a
//! computed one, or either under a condition), a trap for `stop` and
//! `stopd`, or the next instruction. `brsl`, `brasl` and `bisl` are calls;
//! `bi` through r0, the ABI's link register, is a return.

mod generated;
pub mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, Next, Width};

use crate::decode::{DecodeError, Encoding, decode};
use crate::regs;
use rt::{St, Target};

/// The trap code of `stop` and `stopd`: `STOP | signal`, where the signal
/// is the instruction's 14-bit stop and signal type, or [`STOPD`] for
/// `stopd`. The SPU stops after the instruction.
pub const STOP: u32 = 0x1_0000;

/// The signal of `stopd` within [`STOP`]'s trap code, apart from every
/// stop and signal type.
pub const STOPD: u32 = 0x4000;

/// The guard code of a halt instruction whose condition holds: the SPU
/// stops at the instruction.
pub const HALT: u32 = 0x300;

/// The guard code of a floating-point instruction or operand whose result
/// on the PS3's Cell no source gives (a `cflts` or `cfltu` slot whose
/// exponent plus scale passes 413 or 414): the runtime stops with a report
/// at the instruction.
pub const FP_UNKNOWN: u32 = 0x400;

/// The guard code of an instruction the PS3's Cell does not have (the
/// optional double-precision compares and `dftsv` of ISA 1.2): the SPU
/// stops at the instruction, as the console's does.
pub const INVALID: u32 = 0x500;

// coverage: ps3/modules spu.channel-lift
/// `spu.rdch(ca: u8) -> u128`: reads channel `ca` (may wait).
pub const RDCH: &str = "spu.rdch";
/// `spu.wrch(ca: u8, v: u128)`: writes channel `ca` (may wait).
pub const WRCH: &str = "spu.wrch";
/// `spu.rchcnt(ca: u8) -> u32`: the count of channel `ca`.
pub const RCHCNT: &str = "spu.rchcnt";
// coverage: ps3/modules spu.interrupts
/// `spu.ext_cond() -> u1`: 1 when an SPU event is pending (`bisled`).
pub const EXT_COND: &str = "spu.ext_cond";
/// `spu.set_interrupts(taken: u8, enable: u8)`: when `taken` is 1,
/// enables (1) or disables (0) interrupts at the branch target.
pub const SET_INTERRUPTS: &str = "spu.set_interrupts";

/// Why an instruction was not lifted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// The word did not decode.
    Decode(DecodeError),
    /// The model leaves the encoding undefined (an indirect branch with
    /// both E and D set).
    Undefined(Encoding),
    /// A combination the templates cannot express.
    Unsupported(Encoding),
    /// The template did something the lifter cannot express.
    Cut(&'static str),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => e.fmt(f),
            LiftError::Undefined(e) => write!(f, "{e:?} with these fields is undefined"),
            LiftError::Unsupported(e) => write!(f, "{e:?} with these fields is not lifted"),
            LiftError::Cut(what) => write!(f, "{what} is not lifted"),
        }
    }
}

impl core::error::Error for LiftError {}

impl From<DecodeError> for LiftError {
    fn from(e: DecodeError) -> LiftError {
        LiftError::Decode(e)
    }
}

/// Whether `enc` has a generated template.
pub fn has_template(enc: Encoding) -> bool {
    generated::template(enc).is_some()
}

/// A generated template: emits the instruction's operations.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), LiftError>;

/// One lifted instruction.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The encoding.
    pub encoding: Encoding,
}

/// Lifts the word `word` at local store address `pc`. A branch that sets
/// the link register to its own next instruction (`brsl $r, .+4`, the
/// position-independent code's read of its address) is a jump, not a
/// call: nothing returns to it.
///
/// # Errors
///
/// The word does not decode, or its template cannot lift it.
pub fn lift_word(word: u32, pc: u32) -> Result<Lifted, LiftError> {
    let enc = decode(word)?;
    let template = generated::template(enc).ok_or(LiftError::Unsupported(enc))?;
    let mut b = Builder::new(regs::regs(), Width::W64, u64::from(pc));
    let mut st = St::new(pc);
    template(word, &mut b, &mut st)?;
    if let Some(e) = st.bad {
        return Err(LiftError::Cut(e));
    }
    let after = u64::from(pc.wrapping_add(4) & (crate::LS_SIZE - 1));
    let exit = if let Some(sig) = st.stop {
        Exit {
            next: Next::Const(after),
            flow: Flow::Trap(STOP | sig),
        }
    } else {
        match st.branch {
            None => Exit {
                next: Next::Const(after),
                flow: Flow::Jump,
            },
            Some((t, g)) => {
                let next = match (t, g) {
                    (Target::Const(c), None) => Next::Const(u64::from(c)),
                    (Target::Dynamic(v), None) => Next::Dynamic(b.zext(v, Width::W64)),
                    (Target::Const(c), Some(g)) => Next::Select {
                        cond: g,
                        taken: u64::from(c),
                        not_taken: after,
                    },
                    (Target::Dynamic(v), Some(g)) => {
                        let v = b.zext(v, Width::W64);
                        let n = b.konst(Width::W64, u128::from(after));
                        Next::Dynamic(b.select(g, v, n))
                    }
                };
                let reads_pc = matches!(t, Target::Const(c) if u64::from(c) == after);
                let call =
                    matches!(enc, Encoding::Brsl | Encoding::Brasl | Encoding::Bisl) && !reads_pc;
                let ret = enc == Encoding::Bi && (word >> 7) & 0x7F == 0;
                let flow = match g {
                    None if call => Flow::Call { ret: after },
                    None if ret => Flow::Return,
                    _ => Flow::Jump,
                };
                Exit { next, flow }
            }
        }
    };
    let block = relift_ir::dce(&relift_ir::simplify(&b.finish(4, exit)));
    Ok(Lifted {
        block,
        encoding: enc,
    })
}

/// Lifts the instruction at the start of `bytes` (big-endian) at `pc`.
///
/// # Errors
///
/// Fewer than four bytes, or [`lift_word`]'s errors.
pub fn lift(bytes: &[u8], pc: u32) -> Result<Lifted, LiftError> {
    let w: [u8; 4] = bytes
        .get(..4)
        .and_then(|s| s.try_into().ok())
        .ok_or(LiftError::Cut("an instruction past the end of the bytes"))?;
    lift_word(u32::from_be_bytes(w), pc)
}
