//! Lifting with the generated templates.

mod generated;
pub mod rt;
pub mod t32;
pub mod vfp;

use std::fmt;

use relift_ir::{Block, Builder, Width};

use crate::decode::{self, Encoding, Profile};
use crate::regs;
pub use rt::{Bus, COND_FAIL, St, VFP_VECTOR, VecMode};

/// Why an instruction did not lift.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {
    /// No encoding of the profile matches the word.
    Unallocated(u32),
    /// The encoding has no template yet.
    Unsupported(Encoding),
    /// The field values make the instruction UNDEFINED.
    Undefined(Encoding),
    /// The field values make it UNPREDICTABLE and the overlay pins no
    /// behavior for the CPU.
    Unpredictable(Encoding),
}

impl fmt::Display for LiftError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            LiftError::Unallocated(w) => write!(f, "{w:#010x} is unallocated"),
            LiftError::Unsupported(e) => write!(f, "{} has no template", e.name()),
            LiftError::Undefined(e) => write!(f, "{} is UNDEFINED", e.name()),
            LiftError::Unpredictable(e) => write!(f, "{} is UNPREDICTABLE", e.name()),
        }
    }
}

/// A generated template.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), LiftError>;

/// Whether `enc` has an ARMv4T template.
pub fn has_template(enc: Encoding) -> bool {
    has_template_for(enc, Profile::V4t)
}

/// Whether `enc` has a template on `profile`.
pub fn has_template_for(enc: Encoding, profile: Profile) -> bool {
    generated::template(enc, profile).is_some()
}

/// One lifted instruction.
pub struct Lifted {
    /// Its encoding.
    pub enc: Encoding,
    /// The block.
    pub block: Block,
    /// Its bus events, in order (the cost the block's `Tick`s add up).
    pub bus: Vec<Bus>,
}

/// Lifts the ARMv4T A32 word or Thumb halfword `word` at `pc`.
pub fn lift(word: u32, pc: u32, thumb: bool) -> Result<Lifted, LiftError> {
    lift_for(word, pc, thumb, Profile::V4t)
}

/// Lifts the A32 word or Thumb halfword `word` at `pc` on `profile`, for
/// scalar VFP operation (FPSCR.LEN and STRIDE zero).
pub fn lift_for(word: u32, pc: u32, thumb: bool, profile: Profile) -> Result<Lifted, LiftError> {
    lift_vec(word, pc, thumb, profile, VecMode::SCALAR)
}

/// [`lift_for`] for the FPSCR vector mode `vec`. In Thumb state only the low
/// halfword of `word` is the instruction; the upper 16 bits are dropped
/// before decoding, so no template can read past it. A VFP instruction whose
/// operation depends on the mode (a short-vector operation, ARMv6K) starts
/// with a guard that leaves for [`VFP_VECTOR`] when FPSCR has another
/// mode; a mode that makes it UNPREDICTABLE is refused.
pub fn lift_vec(
    word: u32,
    pc: u32,
    thumb: bool,
    profile: Profile,
    vec: VecMode,
) -> Result<Lifted, LiftError> {
    let word = if thumb { word & 0xffff } else { word };
    let enc = if thumb {
        decode::decode_t16_for(word as u16, profile)
    } else {
        decode::decode_a32_for(word, profile)
    }
    .ok_or(LiftError::Unallocated(word))?;
    if matches!(enc, Encoding::LDREXD_A1 | Encoding::STREXD_A1) {
        let n = (word >> 16) & 15;
        let d = (word >> 12) & 15;
        let store = enc == Encoding::STREXD_A1;
        let t = if store { word & 15 } else { d };
        if n == 15
            || t & 1 != 0
            || t == 14
            || (store && (d == 15 || d == n || d == t || d == t + 1))
        {
            return Err(LiftError::Unpredictable(enc));
        }
    }
    let f = generated::template(enc, profile).ok_or(LiftError::Unsupported(enc))?;
    let run = |guard: bool| -> Result<(Builder, St), LiftError> {
        let mut b = Builder::new(regs::regs_for(profile), Width::W32, u64::from(pc));
        if guard {
            let c = b.get(regs::FPSCR_CTRL);
            let k = b.konst(Width::W32, 0x0037_0000);
            let mode = b.and(c, k);
            let want = b.konst(Width::W32, u128::from(vec.bits()));
            let other = b.cmp(relift_ir::CmpOp::Ne, mode, want);
            b.guard(other, VFP_VECTOR);
        }
        let mut st = St::for_profile(thumb, profile).with_vec(vec);
        f(word, &mut b, &mut st)?;
        Ok((b, st))
    };
    let (mut b, mut st) = run(false)?;
    let (used, bad) = st.vec_dependence();
    if bad {
        return Err(LiftError::Unpredictable(enc));
    }
    if used {
        (b, st) = run(true)?;
    }
    let (exit, bus) = st.finish(&mut b);
    Ok(Lifted {
        enc,
        block: b.finish(if thumb { 2 } else { 4 }, exit),
        bus,
    })
}
