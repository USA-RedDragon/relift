//! Lifting SPU instructions to `relift-ir` from the templates generated
//! from the Sail model (`generated.rs`, see `cpus/spu/gen/README.md`).
//!
//! One instruction is one block. Local store addresses are IR addresses
//! from 0 to [`crate::LS_SIZE`]: the runtime runs the block with the
//! SPU thread's local store as its memory, so an access is the SPU's own
//! 16-byte aligned quadword, big-endian.

mod generated;
pub mod rt;

use core::fmt;

use relift_ir::{Block, Builder, Exit, Flow, Next, Width};

use crate::decode::{DecodeError, Encoding, decode};
use crate::regs;
use rt::St;

/// Why an instruction was not lifted.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// The word did not decode.
    Decode(DecodeError),
    /// A combination the templates cannot express.
    Unsupported(Encoding),
    /// The template did something the lifter cannot express.
    Cut(&'static str),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Decode(e) => e.fmt(f),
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

/// A generated template: emits the instruction's operations.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), LiftError>;

/// One lifted instruction.
pub struct Lifted {
    /// The block.
    pub block: Block,
    /// The encoding.
    pub encoding: Encoding,
}

/// Lifts the word `word` at local store address `pc`.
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
    let exit = Exit {
        next: Next::Const(after),
        flow: Flow::Jump,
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
