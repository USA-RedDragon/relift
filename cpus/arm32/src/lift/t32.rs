//! ARMv7 Thumb lifting: 32-bit Thumb instructions and the IT state.
//!
//! The IT state is a lift-time input: [`lift_thumb`] takes the state the
//! instruction runs in and gives the state the next instruction runs in.
//! An instruction in an IT block starts with a guard on the block's current
//! condition (leaving for [`COND_FAIL`](super::COND_FAIL) when it fails),
//! and its 16-bit data-processing forms do not set the flags (the model's
//! `InITBlock`).

use relift_ir::{Builder, Value, Width};

use super::rt::{St, VFP_VECTOR, VecMode};
use super::{LiftError, Lifted, generated};
use crate::decode::{self, Encoding, Profile};
use crate::regs;

/// The IT state after an instruction that ran in state `it` and did not set
/// it: the next condition of the block, or 0 after its last instruction.
pub fn advance(it: u8) -> u8 {
    if it & 0x7 == 0 {
        0
    } else {
        (it & 0xe0) | ((it << 1) & 0x1f)
    }
}

/// One lifted Thumb instruction and the IT state after it.
pub struct ThumbLifted {
    /// The instruction.
    pub lifted: Lifted,
    /// Its length in bytes: 2 or 4.
    pub len: u32,
    /// The IT state the next instruction runs in.
    pub it_next: u8,
}

/// A table branch (TBB or TBH): the base and index registers and whether
/// the table holds halfwords. Discovery reads the table to find the
/// targets, `PC + 4 + 2 * entry`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct TableBranch {
    /// The table's base register (15: the instruction address plus 4).
    pub rn: u32,
    /// The index register.
    pub rm: u32,
    /// TBH: halfword entries at `Rn + 2 * Rm`; TBB: bytes at `Rn + Rm`.
    pub half: bool,
}

/// The table branch of the 32-bit Thumb word `w` (first halfword in bits
/// 31 to 16), if it is one, from its TBB encoding's fields.
pub fn table_branch(w: u32, profile: Profile) -> Option<TableBranch> {
    (decode::decode_t32_for(w, profile) == Some(Encoding::TBB_T1)).then_some(TableBranch {
        rn: w >> 16 & 0xf,
        rm: w & 0xf,
        half: w >> 4 & 1 == 1,
    })
}

impl St {
    /// Whether the instruction is in an IT block.
    pub fn in_it(&self) -> bool {
        self.it & 0xf != 0
    }

    /// Whether the instruction is the last of an IT block.
    pub fn last_in_it(&self) -> bool {
        self.it & 0xf == 0x8
    }

    /// The IT instruction: the IT state of the next instruction.
    pub fn it_set(&mut self, it: u32) {
        self.it_next = Some(it as u8);
    }

    /// In an IT block, leaves for `COND_FAIL` unless the block's current
    /// condition holds.
    pub fn it_guard(&mut self, b: &mut Builder) {
        if self.in_it() {
            self.cond_guard(b, u128::from(self.it >> 4));
        }
    }
}

/// Lifts the Thumb instruction at `pc` on `profile` in IT state `it`, for
/// the FPSCR vector mode `vec`: the first halfword is the low 16 bits of
/// `word`, and the second (read only when the first starts a 32-bit
/// instruction) the high 16 bits.
pub fn lift_thumb(
    word: u32,
    pc: u32,
    profile: Profile,
    vec: VecMode,
    it: u8,
) -> Result<ThumbLifted, LiftError> {
    let h1 = word & 0xffff;
    let wide = decode::is_t32(h1 as u16)
        && match profile {
            Profile::V7 => true,
            Profile::V4t | Profile::V5te | Profile::V6k | Profile::V3 | Profile::Xscale => false,
        };
    let (w, enc) = if wide {
        let w = h1 << 16 | word >> 16;
        (w, decode::decode_t32_for(w, profile))
    } else {
        (h1, decode::decode_t16_for(h1 as u16, profile))
    };
    let enc = enc.ok_or(LiftError::Unallocated(w))?;
    let f = generated::template(enc, profile).ok_or(LiftError::Unsupported(enc))?;
    let run = |guard: bool| -> Result<(Builder, St), LiftError> {
        let mut b = Builder::new(regs::regs_for(profile), Width::W32, u64::from(pc));
        if guard {
            vec_guard(&mut b, vec);
        }
        let mut st = St::for_profile(true, profile).with_vec(vec);
        st.wide = wide;
        st.it = it;
        f(w, &mut b, &mut st)?;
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
    let it_next = st.it_next.unwrap_or_else(|| advance(it));
    let len = if wide { 4 } else { 2 };
    let (exit, bus) = st.finish(&mut b);
    Ok(ThumbLifted {
        lifted: Lifted {
            enc,
            block: b.finish(len, exit),
            bus,
        },
        len,
        it_next,
    })
}

fn vec_guard(b: &mut Builder, vec: VecMode) {
    let c: Value = b.get(regs::FPSCR_CTRL);
    let k = b.konst(Width::W32, 0x0037_0000);
    let mode = b.and(c, k);
    let want = b.konst(Width::W32, u128::from(vec.bits()));
    let other = b.cmp(relift_ir::CmpOp::Ne, mode, want);
    b.guard(other, VFP_VECTOR);
}
